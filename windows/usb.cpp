#include "cast.h"
#include <setupapi.h>
#include <cstring>
#include <vector>

static const GUID display_guid = {0xc855816b,0x9879,0x492b,{0x9e,0x97,0xc1,0x7b,0x63,0x17,0x33,0xd4}};

void win_error(const wchar_t *operation, DWORD code)
{
    wchar_t detail[512] = {};
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, code, 0, detail, 512, nullptr);
    throw CastError{std::wstring(operation) + L" (" + std::to_wstring(code) + L") " + detail, code};
}

UsbDisplay::~UsbDisplay()
{
    if (notification) CM_Unregister_Notification(notification);
    if (usb) WinUsb_Free(usb);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
}

void UsbDisplay::io_error(const wchar_t *operation, DWORD error)
{
    // WinUSB 有时先报 ERROR_BAD_COMMAND，再收到设备移除事件。只跟踪打开的句柄，
    // 即使同一台设备马上重新枚举，新连接也不会掩盖旧会话的退出。
    for (int i = 0; i < 15 && !disconnected; ++i) Sleep(100);
    if (disconnected) win_error(operation, ERROR_DEVICE_NOT_CONNECTED);
    win_error(operation, error);
}

static DWORD CALLBACK device_event(HCMNOTIFICATION, void *context, CM_NOTIFY_ACTION action,
                                   PCM_NOTIFY_EVENT_DATA, DWORD)
{
    if (action == CM_NOTIFY_ACTION_DEVICEQUERYREMOVE || action == CM_NOTIFY_ACTION_DEVICEREMOVEPENDING ||
        action == CM_NOTIFY_ACTION_DEVICEREMOVECOMPLETE)
        static_cast<UsbDisplay *>(context)->disconnected = true;
    return ERROR_SUCCESS;
}

void UsbDisplay::open()
{
    HDEVINFO devices = SetupDiGetClassDevsW(&display_guid, nullptr, nullptr,
                                            DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devices == INVALID_HANDLE_VALUE) win_error(L"枚举 USB 副屏");
    SP_DEVICE_INTERFACE_DATA iface{};
    iface.cbSize = sizeof(iface);
    DWORD error = ERROR_NO_MORE_ITEMS;
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(devices, nullptr, &display_guid, i, &iface); ++i) {
        DWORD bytes = 0;
        SetupDiGetDeviceInterfaceDetailW(devices, &iface, nullptr, 0, &bytes, nullptr);
        if (!bytes) { error = GetLastError(); continue; }
        std::vector<BYTE> buffer(bytes);
        auto *detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W *>(buffer.data());
        detail->cbSize = sizeof(*detail);
        if (SetupDiGetDeviceInterfaceDetailW(devices, &iface, detail, bytes, nullptr, nullptr)) {
            file = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                               OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (file != INVALID_HANDLE_VALUE) break;
        }
        error = GetLastError();
    }
    SetupDiDestroyDeviceInfoList(devices);
    if (file == INVALID_HANDLE_VALUE) {
        if (error == ERROR_NO_MORE_ITEMS) throw CastError{L"未找到 ePass，请在设备上打开「USB 副屏」并连接 USB。"};
        win_error(L"打开 USB 副屏", error);
    }
    CM_NOTIFY_FILTER filter{};
    filter.cbSize = sizeof(filter);
    filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEHANDLE;
    filter.u.DeviceHandle.hTarget = file;
    CONFIGRET rc = CM_Register_Notification(&filter, this, device_event, &notification);
    if (rc != CR_SUCCESS) win_error(L"监听 USB 移除", CM_MapCrToWin32Err(rc, ERROR_GEN_FAILURE));
    if (!WinUsb_Initialize(file, &usb)) win_error(L"初始化 WinUSB");
    USB_INTERFACE_DESCRIPTOR descriptor{};
    if (!WinUsb_QueryInterfaceSettings(usb, 0, &descriptor)) win_error(L"读取 USB 接口");
    for (UCHAR i = 0; i < descriptor.bNumEndpoints; ++i) {
        WINUSB_PIPE_INFORMATION pipe{};
        if (!WinUsb_QueryPipe(usb, 0, i, &pipe)) win_error(L"读取 USB 端点");
        if (pipe.PipeType != UsbdPipeTypeBulk) continue;
        (pipe.PipeId & 0x80 ? in : out) = pipe.PipeId;
        ULONG timeout = 4000;
        if (!WinUsb_SetPipePolicy(usb, pipe.PipeId, PIPE_TRANSFER_TIMEOUT, sizeof(timeout), &timeout))
            win_error(L"设置 USB 超时");
    }
    if (!in || !out || descriptor.bInterfaceClass != 255 || descriptor.bInterfaceSubClass != 0x45 ||
        descriptor.bInterfaceProtocol != 1) throw CastError{L"设备上的 USB 副屏接口与客户端不匹配。"};
    WINUSB_SETUP_PACKET start{0x41, 0x45, 0, descriptor.bInterfaceNumber, 0};
    ULONG transferred;
    if (!WinUsb_ControlTransfer(usb, start, nullptr, 0, &transferred, nullptr)) io_error(L"开始 USB 会话");
    interface_number = descriptor.bInterfaceNumber;
    uint32_t frames = 0;
    bool running = false;
    has_frame_status = read_status(frames, running, true);
}

bool UsbDisplay::read_status(uint32_t &presented, bool &running, bool probe)
{
    struct { char tag[4]; uint32_t frames, active; } status{};
    WINUSB_SETUP_PACKET request{0xc1, 0x46, 0, interface_number, sizeof(status)};
    ULONG bytes = 0;
    if (!WinUsb_ControlTransfer(usb, request, reinterpret_cast<PUCHAR>(&status),
                                sizeof(status), &bytes, nullptr)) {
        DWORD error = GetLastError();
        // 旧固件会 STALL 未实现的控制请求，仍能在 END1 时确认总帧数。
        if (probe && (error == ERROR_GEN_FAILURE || error == ERROR_NOT_SUPPORTED ||
                      error == ERROR_INVALID_FUNCTION)) return false;
        io_error(L"读取副屏运行状态", error);
    }
    if (bytes != sizeof(status) || memcmp(status.tag, "EPS1", 4))
        throw CastError{L"副屏返回的运行状态无效。"};
    presented = status.frames;
    running = status.active != 0;
    return true;
}

void UsbDisplay::send(const char tag[5], const void *data, ULONG size)
{
    if (size > 1024 * 1024) throw CastError{L"编码帧超过设备的 1 MiB 上限。"};
    BYTE header[8];
    memcpy(header, tag, 4);
    memcpy(header + 4, &size, 4);
    auto write = [&](const void *source, ULONG length) {
        ULONG sent;
        if (!WinUsb_WritePipe(usb, out, (PUCHAR)source, length, &sent, nullptr)) io_error(L"发送 USB 视频");
        if (sent != length) throw CastError{L"USB 视频传输不完整。"};
    };
    write(header, sizeof(header));
    if (size) write(data, size);
}

uint32_t UsbDisplay::finish()
{
    send("END1");
    uint32_t presented;
    ULONG received;
    if (!WinUsb_ReadPipe(usb, in, reinterpret_cast<PUCHAR>(&presented), sizeof(presented), &received, nullptr))
        io_error(L"读取设备显示帧数");
    if (received != sizeof(presented)) throw CastError{L"设备返回的帧数不完整。"};
    return presented;
}
