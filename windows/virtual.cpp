#include "cast.h"
#include <cfgmgr32.h>
#include <vector>
#include <algorithm>

static std::wstring driver_path()
{
    GUID guid = {0xb5ffd75f,0xda40,0x4353,{0x8f,0xf8,0xb6,0xda,0xf6,0xf1,0xd8,0xca}};
    ULONG size = 0;
    if (CM_Get_Device_Interface_List_SizeW(&size, &guid, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) ||
        size < 2) return {};
    std::vector<wchar_t> path(size);
    if (CM_Get_Device_Interface_ListW(&guid, nullptr, path.data(), size, CM_GET_DEVICE_INTERFACE_LIST_PRESENT))
        return {};
    return path.data();
}

bool virtual_driver_present() { return !driver_path().empty(); }

// 同一目标（适配器 LUID 和目标 ID）可能有多条桌面源路径。
struct DisplayConfig {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;

    explicit DisplayConfig(UINT32 flags) {
        flags |= QDC_VIRTUAL_MODE_AWARE;
        LONG rc;
        do {
            UINT32 np = 0, nm = 0;
            rc = GetDisplayConfigBufferSizes(flags, &np, &nm);
            if (rc) break;
            paths.resize(np);
            modes.resize(nm);
            rc = QueryDisplayConfig(flags, &np, paths.data(), &nm, modes.data(), nullptr);
            if (!rc) { paths.resize(np); modes.resize(nm); }
        } while (rc == ERROR_INSUFFICIENT_BUFFER);
        if (rc) win_error(L"枚举显示路径", rc);
    }
};

static bool same_adapter(LUID a, LUID b)
{
    return a.HighPart == b.HighPart && a.LowPart == b.LowPart;
}

static std::wstring source_name(const DISPLAYCONFIG_PATH_SOURCE_INFO &src)
{
    DISPLAYCONFIG_SOURCE_DEVICE_NAME info{};
    info.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(info), src.adapterId, src.id};
    if (DisplayConfigGetDeviceInfo(&info.header)) return {};
    return info.viewGdiDeviceName;
}

static std::vector<std::wstring> amyuni_sources()
{
    std::vector<std::wstring> sources;
    DISPLAY_DEVICEW adapter{};
    adapter.cb = sizeof(adapter);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &adapter, 0); ++i)
        if (!_wcsicmp(adapter.DeviceID, L"usbmmidd")) sources.emplace_back(adapter.DeviceName);
    return sources;
}

// 即使显示器正被复制或尚未加入桌面，也要枚举它可用的独立源。
static std::vector<DISPLAYCONFIG_PATH_INFO> amyuni_paths(const DisplayConfig &config)
{
    auto sources = amyuni_sources();
    std::vector<DISPLAYCONFIG_PATH_INFO> found;
    for (const auto &path : config.paths) {
        if (!path.targetInfo.targetAvailable ||
            !same_adapter(path.sourceInfo.adapterId, path.targetInfo.adapterId)) continue;
        auto name = source_name(path.sourceInfo);
        if (std::find(sources.begin(), sources.end(), name) != sources.end())
            found.push_back(path);
    }
    return found;
}

static bool same_target(const DISPLAYCONFIG_PATH_TARGET_INFO &a, const DISPLAYCONFIG_PATH_TARGET_INFO &b)
{
    return same_adapter(a.adapterId, b.adapterId) && a.id == b.id;
}

static LONG extend_desktop(DisplayConfig desktop, DISPLAYCONFIG_PATH_INFO path, bool &ready)
{
    // 保留当前其他显示器的路径和模式。Windows 刚插屏时可能自动复制主屏。
    auto &active = desktop.paths;
    active.erase(std::remove_if(active.begin(), active.end(), [&](const auto &other) {
        return same_target(other.targetInfo, path.targetInfo);
    }), active.end());

    auto name = source_name(path.sourceInfo);
    DEVMODEW current{};
    current.dmSize = sizeof(current);
    bool separate = (path.flags & DISPLAYCONFIG_PATH_ACTIVE) &&
                    EnumDisplaySettingsW(name.c_str(), ENUM_CURRENT_SETTINGS, &current);
    RECT screen{current.dmPosition.x, current.dmPosition.y,
                current.dmPosition.x + static_cast<LONG>(current.dmPelsWidth),
                current.dmPosition.y + static_cast<LONG>(current.dmPelsHeight)};
    LONG right = 0;
    for (const auto &p : active) {
        UINT32 idx = (p.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE)
                   ? p.sourceInfo.sourceModeInfoIdx : p.sourceInfo.modeInfoIdx;
        if (idx >= desktop.modes.size()) return ERROR_BAD_CONFIGURATION;
        const auto &mode = desktop.modes[idx].sourceMode;
        RECT bounds{mode.position.x, mode.position.y, mode.position.x + static_cast<LONG>(mode.width),
                    mode.position.y + static_cast<LONG>(mode.height)};
        RECT overlap;
        if (IntersectRect(&overlap, &bounds, &screen)) separate = false;
        right = std::max(right, bounds.right);
    }
    if (separate) {
        ready = current.dmDisplayOrientation == panel_upright_orientation &&
                current.dmPelsWidth == width && current.dmPelsHeight == height;
        if (ready) return ERROR_SUCCESS;
        current.dmFields = DM_DISPLAYORIENTATION | DM_PELSWIDTH | DM_PELSHEIGHT;
        current.dmDisplayOrientation = panel_upright_orientation;
        current.dmPelsWidth = width;
        current.dmPelsHeight = height;
        return ChangeDisplaySettingsExW(name.c_str(), &current, nullptr, 0, nullptr)
               == DISP_CHANGE_SUCCESSFUL ? ERROR_SUCCESS : ERROR_BAD_CONFIGURATION;
    }
    DISPLAYCONFIG_MODE_INFO mode{};
    mode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
    mode.adapterId = path.sourceInfo.adapterId;
    mode.id = path.sourceInfo.id;
    // 先以 1280×720 接入，再旋转为与面板一一对应的 720×1280 桌面。
    mode.sourceMode = {height, width, DISPLAYCONFIG_PIXELFORMAT_32BPP, {right, 0}};
    if (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE) {
        path.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        path.sourceInfo.sourceModeInfoIdx = static_cast<UINT16>(desktop.modes.size());
    } else {
        path.sourceInfo.modeInfoIdx = static_cast<UINT32>(desktop.modes.size());
    }
    path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
    path.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
    path.targetInfo.refreshRate = {0, 0};
    path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_UNSPECIFIED;
    path.flags |= DISPLAYCONFIG_PATH_ACTIVE;
    desktop.modes.push_back(mode);
    desktop.paths.push_back(path);
    return SetDisplayConfig(desktop.paths.size(), desktop.paths.data(), desktop.modes.size(),
                            desktop.modes.data(), SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_VIRTUAL_MODE_AWARE);
}

static bool plug(HANDLE driver, bool add)
{
    // Amyuni v2 的 enableidd 接口按后进先出顺序插拔屏幕。
    DWORD command = add ? 0x10 : 0, bytes = 0;
    return DeviceIoControl(driver, 0x23340c, &command, sizeof(command), nullptr, 0, &bytes, nullptr);
}

std::wstring VirtualScreen::open()
{
    session = CreateMutexW(nullptr, FALSE, L"Local\\ePass-USB-Display-Amyuni");
    if (!session) win_error(L"打开扩展屏会话");
    DWORD locked = WaitForSingleObject(session, 0);
    if (locked != WAIT_OBJECT_0 && locked != WAIT_ABANDONED) {
        CloseHandle(session);
        session = nullptr;
        throw CastError{L"另一个 ePass 客户端正在使用扩展屏。"};
    }
    auto path = driver_path();
    if (path.empty()) throw CastError{L"Windows 未启动临时虚拟显示驱动。"};
    driver = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         nullptr, OPEN_EXISTING, 0, nullptr);
    if (driver == INVALID_HANDLE_VALUE) win_error(L"打开虚拟显示驱动");
    // 驱动的控制接口可能比显示适配器先就绪，此时插屏请求虽成功却不会产生目标。
    for (int i = 0; amyuni_sources().empty(); ++i) {
        if (i == 60) win_error(L"等待虚拟显示适配器", ERROR_NOT_READY);
        Sleep(100);
    }
    if (!amyuni_paths(DisplayConfig(QDC_ALL_PATHS)).empty())
        throw CastError{L"已有 Amyuni 虚拟屏在使用。可用 --list 查看屏幕，再用 --display 指定投屏来源。"};
    if (!plug(driver, true)) win_error(L"创建独立扩展屏");
    added = true;
    LONG error = ERROR_NOT_READY;
    for (int i = 0; i < 80; ++i) {
        auto paths = amyuni_paths(DisplayConfig(QDC_ALL_PATHS));
        for (const auto &p : paths) {
            if (!same_target(paths.front().targetInfo, p.targetInfo))
                throw CastError{L"同时出现多块虚拟屏，请在显示设置中确认后选择屏幕。"};
        }
        if (!paths.empty()) {
            target = paths.front().targetInfo;
            bool ready = false;
            error = extend_desktop(DisplayConfig(QDC_ONLY_ACTIVE_PATHS), paths.front(), ready);
            if (ready) return source_name(paths.front().sourceInfo);
        } else if (i == 30 && !target.targetAvailable) {
            // 首次启动 UMDF 时还可能错过到达通知。先撤回本次请求，再插入一次。
            if (!plug(driver, false)) win_error(L"重试前收回扩展屏");
            added = false;
            Sleep(150);
            if (!amyuni_paths(DisplayConfig(QDC_ALL_PATHS)).empty())
                throw CastError{L"虚拟屏状态已改变，请重新启动投屏。"};
            if (!plug(driver, true)) win_error(L"重新创建独立扩展屏");
            added = true;
        }
        Sleep(100);
    }
    win_error(L"启用纵向扩展桌面", error ? error : ERROR_NOT_READY);
    return {};
}

void VirtualScreen::close()
{
    if (!added) return;
    auto paths = amyuni_paths(DisplayConfig(QDC_ALL_PATHS));
    for (const auto &p : paths) {
        if (!same_target(p.targetInfo, paths.front().targetInfo) ||
            (target.targetAvailable && !same_target(p.targetInfo, target)))
            throw CastError{L"虚拟屏布局已被其他程序修改，请在显示设置中确认要断开的屏幕。"};
    }
    if (!plug(driver, false)) win_error(L"收回 ePass 扩展屏");
    added = false;
    for (unsigned i = 0; target.targetAvailable && i < 40; ++i) {
        paths = amyuni_paths(DisplayConfig(QDC_ALL_PATHS));
        if (std::none_of(paths.begin(), paths.end(), [&](const auto &p) {
            return same_target(p.targetInfo, target);
        })) return;
        Sleep(50);
    }
    if (target.targetAvailable) win_error(L"等待虚拟屏断开", ERROR_TIMEOUT);
}

void VirtualScreen::recover(const DISPLAYCONFIG_PATH_TARGET_INFO &previous)
{
    auto paths = amyuni_paths(DisplayConfig(QDC_ALL_PATHS));
    if (std::none_of(paths.begin(), paths.end(), [&](const auto &p) {
        return same_target(p.targetInfo, previous);
    })) return;
    VirtualScreen screen;
    auto path = driver_path();
    screen.driver = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_EXISTING, 0, nullptr);
    if (screen.driver == INVALID_HANDLE_VALUE) win_error(L"重新打开待清理的虚拟屏");
    screen.target = previous;
    screen.added = true;
    screen.close();
}

VirtualScreen::~VirtualScreen()
{
    try { close(); } catch (const CastError &) {}
    if (driver != INVALID_HANDLE_VALUE) CloseHandle(driver);
    if (session) {
        ReleaseMutex(session);
        CloseHandle(session);
    }
}
