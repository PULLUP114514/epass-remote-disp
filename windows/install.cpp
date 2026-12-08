#include "cast.h"
#include <cfgmgr32.h>
#include <newdev.h>
#include <objbase.h>
#include <setupapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <sddl.h>
#include <initguid.h>
#include <devguid.h>
#include <fstream>
#include <vector>

static constexpr wchar_t service_key[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\WUDF\\Services\\usbmmIdd";

// The dedicated instance and admin-owned journal let a new helper finish a
// previous transaction even after a crash or a reboot.
static constexpr wchar_t owner_key[] = L"SOFTWARE\\ePass.USBDisplay.TemporaryDriver";
static constexpr wchar_t borrowed_key[] = L"SOFTWARE\\ePass.USBDisplay.TemporaryDriver\\BorrowedMonitor";
static constexpr wchar_t session_mutex[] = L"Global\\ePass-USBDisplay-DriverSession";
static constexpr wchar_t instance_id[] = L"ROOT\\EPASSUSBDISPLAY\\0000";
static constexpr wchar_t hardware[] = L"usbmmidd\0";
static const std::wstring modes_key = std::wstring(service_key) + L"\\Parameters\\Monitors";
static constexpr wchar_t panel_mode[] = L"1280,720";

static void set_panel_mode(const wchar_t *slot)
{
    LONG rc = RegSetKeyValueW(HKEY_LOCAL_MACHINE, modes_key.c_str(), slot, REG_SZ, panel_mode, sizeof(panel_mode));
    if (rc) win_error(L"设置面板原生分辨率", rc);
}

static void configure_panel_modes(bool new_service)
{
    if (new_service) {
        set_panel_mode(nullptr);
        set_panel_mode(L"0");
        for (DWORD i = 1; i < 10; ++i) {
            LONG rc = RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, modes_key.c_str(), std::to_wstring(i).c_str());
            if (rc && rc != ERROR_FILE_NOT_FOUND) win_error(L"配置临时显示器模式", rc);
        }
        return;
    }
    // 复用其他应用的驱动时保留其模式，只借用一个空槽。
    DWORD available = 10;
    for (DWORD i = 0; i < 10; ++i) {
        wchar_t value[64]{};
        DWORD bytes = sizeof(value);
        LONG rc = RegGetValueW(HKEY_LOCAL_MACHINE, modes_key.c_str(), std::to_wstring(i).c_str(),
                               RRF_RT_REG_SZ, nullptr, value, &bytes);
        if (!rc && !wcscmp(value, panel_mode)) return;
        if (rc == ERROR_FILE_NOT_FOUND && available == 10) available = i;
        else if (rc && rc != ERROR_FILE_NOT_FOUND) win_error(L"读取已有显示器模式", rc);
    }
    if (available == 10) win_error(L"为面板预留 720p 模式", ERROR_NO_MORE_ITEMS);
    LONG rc = RegSetKeyValueW(HKEY_LOCAL_MACHINE, owner_key, L"ModeSlot", REG_DWORD, &available, sizeof(available));
    if (rc) win_error(L"记录借用的显示模式", rc);
    set_panel_mode(std::to_wstring(available).c_str());
}

static void release_panel_mode()
{
    DWORD slot = 10, bytes = sizeof(slot);
    LONG rc = RegGetValueW(HKEY_LOCAL_MACHINE, owner_key, L"ModeSlot", RRF_RT_REG_DWORD, nullptr, &slot, &bytes);
    if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND) return;
    if (rc || slot >= 10) win_error(L"读取临时显示模式", rc ? rc : ERROR_INVALID_DATA);
    auto key = std::to_wstring(slot);
    wchar_t current[64]{};
    bytes = sizeof(current);
    rc = RegGetValueW(HKEY_LOCAL_MACHINE, modes_key.c_str(), key.c_str(), RRF_RT_REG_SZ, nullptr, current, &bytes);
    if (!rc && !wcscmp(current, panel_mode)) rc = RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, modes_key.c_str(), key.c_str());
    if (rc && rc != ERROR_FILE_NOT_FOUND && rc != ERROR_PATH_NOT_FOUND) win_error(L"收回临时显示模式", rc);
}

struct Ownership {
    wchar_t token[39]{};
    wchar_t oem[32]{};
    BOOL node{}, service{};

    void save() const {
        LONG rc = RegSetKeyValueW(HKEY_LOCAL_MACHINE, owner_key, L"Session", REG_BINARY, this, sizeof(*this));
        if (rc) win_error(L"记录临时驱动归属", rc);
    }
    bool load() {
        DWORD bytes = sizeof(*this);
        LONG rc = RegGetValueW(HKEY_LOCAL_MACHINE, owner_key, L"Session", RRF_RT_REG_BINARY,
                               nullptr, this, &bytes);
        if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND) return false;
        if (rc) win_error(L"读取驱动清理记录", rc);
        GUID guid;
        if (bytes != sizeof(*this) || token[38] || wcslen(token) != 38 ||
            FAILED(CLSIDFromString(token, &guid)) || oem[31]) win_error(L"验证驱动清理记录", ERROR_INVALID_DATA);
        return true;
    }
};

static std::wstring staging_path(const std::wstring &token)
{
    wchar_t base[MAX_PATH];
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_PROGRAM_FILES, nullptr, SHGFP_TYPE_CURRENT, base)))
        win_error(L"定位驱动暂存目录", ERROR_PATH_NOT_FOUND);
    return std::wstring(base) + L"\\ePass-USBDisplay-" + token;
}


static std::wstring executable()
{
    wchar_t path[32768];
    DWORD n = GetModuleFileNameW(nullptr, path, 32768);
    if (!n || n >= 32768) win_error(L"定位 ePass 客户端");
    return {path,n};
}

static std::wstring event_prefix(const std::wstring &token)
{
    return L"Local\\ePass-USBDisplay-" + token;
}

static void check_started(DEVINST node)
{
    ULONG status = 0, problem = 0;
    for (int i = 0; i < 25; ++i) {
        if (CM_Get_DevNode_Status(&status, &problem, node, 0) == CR_SUCCESS && (status & DN_STARTED)) return;
        Sleep(200);
    }
    throw CastError{L"虚拟显示驱动未启动。", ERROR_DEVICE_NOT_AVAILABLE};
}

class DriverSource {
    std::wstring directory;

    void write_resource(const wchar_t *name, const wchar_t *relative) const {
        auto res = FindResourceW(nullptr, name, RT_RCDATA);
        if (!res) win_error(L"读取内置驱动资源");
        auto data = LockResource(LoadResource(nullptr, res));
        DWORD size = SizeofResource(nullptr, res);
        if (!data || !size) win_error(L"读取内置驱动文件", ERROR_INVALID_DATA);
        auto path = directory + relative;
        HANDLE handle = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) win_error(L"创建驱动安装文件");
        WinHandle file(handle);
        DWORD written = 0;
        if (!WriteFile(handle, data, size, &written, nullptr)) win_error(L"写入驱动安装文件");
        if (written != size) win_error(L"写入驱动安装文件", ERROR_WRITE_FAULT);
    }
public:
    std::wstring extract(const std::wstring &token) {
        // 提权安装只从管理员可写的全新目录读取 INF、CAT 和 DLL。
        auto path = staging_path(token);
        PSECURITY_DESCRIPTOR acl;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"O:BAD:P(A;OICI;FA;;;BA)(A;OICI;FA;;;SY)", SDDL_REVISION_1, &acl, nullptr))
            win_error(L"设置驱动暂存目录权限");
        SECURITY_ATTRIBUTES access{sizeof(access), acl, FALSE};
        BOOL created = CreateDirectoryW(path.c_str(), &access);
        DWORD error = GetLastError();
        LocalFree(acl);
        if (!created) win_error(L"创建驱动暂存目录", error);
        directory.swap(path);
        if (!CreateDirectoryW((directory + L"\\x64").c_str(), nullptr)) win_error(L"创建驱动架构目录");
        write_resource(L"EPASS_INF", L"\\usbmmIdd.inf");
        write_resource(L"EPASS_CAT", L"\\usbmmidd.cat");
        write_resource(L"EPASS_DLL", L"\\x64\\usbmmIdd.dll");
        return directory + L"\\usbmmIdd.inf";
    }
    DWORD clear_previous(const std::wstring &token) {
        directory = staging_path(token);
        return clear();
    }
    DWORD clear() {
        if (directory.empty()) return ERROR_SUCCESS;
        for (auto name : {L"\\x64\\usbmmIdd.dll", L"\\usbmmidd.cat", L"\\usbmmIdd.inf"}) {
            if (!DeleteFileW((directory + name).c_str())) {
                DWORD error = GetLastError();
                if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) return error;
            }
        }
        if (!RemoveDirectoryW((directory + L"\\x64").c_str()) && GetLastError() != ERROR_PATH_NOT_FOUND &&
            GetLastError() != ERROR_FILE_NOT_FOUND) return GetLastError();
        if (!RemoveDirectoryW(directory.c_str())) {
            DWORD error = GetLastError();
            if (error != ERROR_PATH_NOT_FOUND && error != ERROR_FILE_NOT_FOUND) return error;
        }
        directory.clear();
        return ERROR_SUCCESS;
    }
};

class DeviceList {
public:
    HDEVINFO devices;
    explicit DeviceList(DWORD flags) : devices(SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, flags)) {
        if (devices == INVALID_HANDLE_VALUE) win_error(L"枚举显示设备");
    }
    ~DeviceList() { SetupDiDestroyDeviceInfoList(devices); }
};

static bool amyuni_device(HDEVINFO devices, SP_DEVINFO_DATA &node)
{
    wchar_t ids[1024]{};
    if (!SetupDiGetDeviceRegistryPropertyW(devices, &node, SPDRP_HARDWAREID, nullptr,
            reinterpret_cast<BYTE *>(ids), sizeof(ids)-sizeof(wchar_t), nullptr)) return false;
    for (auto id = ids; *id; id += wcslen(id)+1)
        if (!_wcsicmp(id, hardware)) return true;
    return false;
}

static void install_driver(const std::wstring &inf, Ownership &owner)
{
    DeviceList list(DIGCF_PRESENT);
    SP_DEVINFO_DATA node{};
    node.cbSize = sizeof(node);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(list.devices, i, &node); ++i) {
        if (amyuni_device(list.devices, node)) {
            check_started(node.DevInst);
            return;
        }
    }
    if (GetLastError() != ERROR_NO_MORE_ITEMS) win_error(L"检查现有显示驱动");
    HKEY key;
    LONG rc = RegOpenKeyExW(HKEY_LOCAL_MACHINE, service_key, 0, KEY_READ, &key);
    if (!rc) RegCloseKey(key);
    else if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND) owner.service = TRUE;
    else win_error(L"检查虚拟显示服务", rc);
    // 完整实例 ID 由本程序专用；在注册前持久化，避免恢复时按硬件 ID 批量删除。
    if (!SetupDiCreateDeviceInfoW(list.devices, instance_id, &GUID_DEVCLASS_DISPLAY, nullptr, nullptr, 0, &node))
        win_error(L"创建 ePass 专属适配器");
    if (!SetupDiSetDeviceRegistryPropertyW(list.devices, &node, SPDRP_HARDWAREID,
            reinterpret_cast<const BYTE *>(hardware), sizeof(hardware))) win_error(L"设置虚拟显示硬件 ID");
    owner.node = TRUE;
    owner.save();
    if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, list.devices, &node)) win_error(L"注册虚拟显示适配器");
    wchar_t destination[MAX_PATH], *leaf = nullptr;
    if (SetupCopyOEMInfW(inf.c_str(), nullptr, SPOST_PATH, SP_COPY_NOOVERWRITE, destination, MAX_PATH, nullptr, &leaf)) {
        if (!leaf || wcslen(leaf) >= 32) win_error(L"记录驱动包名", ERROR_INVALID_DATA);
        wcscpy(owner.oem, leaf);
        owner.save();
    } else if (GetLastError() != ERROR_FILE_EXISTS) win_error(L"暂存虚拟显示驱动");
    BOOL reboot = FALSE;
    if (!UpdateDriverForPlugAndPlayDevicesW(nullptr, hardware, inf.c_str(), 0, &reboot)) win_error(L"安装虚拟显示驱动");
    if (reboot) win_error(L"启动虚拟显示驱动", ERROR_SUCCESS_REBOOT_REQUIRED);
    check_started(node.DevInst);
}

static void remove_owned_node()
{
    DeviceList list(0);
    SP_DEVINFO_DATA node{};
    node.cbSize = sizeof(node);
    if (!SetupDiOpenDeviceInfoW(list.devices, instance_id, nullptr, 0, &node)) {
        DWORD rc = GetLastError();
        if (rc == ERROR_NO_SUCH_DEVINST || rc == ERROR_NOT_FOUND) return;
        win_error(L"查找待清理的 ePass 适配器", rc);
    }
    if (!amyuni_device(list.devices, node)) win_error(L"验证 ePass 适配器硬件 ID", ERROR_INVALID_DATA);
    SP_REMOVEDEVICE_PARAMS remove{};
    remove.ClassInstallHeader = {sizeof(SP_CLASSINSTALL_HEADER), DIF_REMOVE};
    remove.Scope = DI_REMOVEDEVICE_GLOBAL;
    if (!SetupDiSetClassInstallParamsW(list.devices, &node, &remove.ClassInstallHeader, sizeof(remove)) ||
        !SetupDiCallClassInstaller(DIF_REMOVE, list.devices, &node)) win_error(L"移除 ePass 虚拟适配器");
    SP_DEVINSTALL_PARAMS_W params{};
    params.cbSize = sizeof(params);
    if (SetupDiGetDeviceInstallParamsW(list.devices, &node, &params) && (params.Flags & (DI_NEEDREBOOT | DI_NEEDRESTART)))
        win_error(L"移除虚拟适配器", ERROR_SUCCESS_REBOOT_REQUIRED);
}

// OEM numbers can be reused. Compare the installed INF with our embedded INF
// before deleting a package recorded by a previous Windows session.
static bool valid_oem(const std::wstring &name)
{
    if (name.size() < 8 || name.size() > 31 || _wcsnicmp(name.c_str(), L"oem", 3)) return false;
    size_t digits = wcsspn(name.c_str()+3, L"0123456789");
    return digits && !_wcsicmp(name.c_str()+3+digits, L".inf");
}

static void remove_owned_package(const wchar_t *oem)
{
    if (!valid_oem(oem)) win_error(L"验证驱动包名", ERROR_INVALID_DATA);
    wchar_t windows[MAX_PATH];
    UINT length = GetWindowsDirectoryW(windows, MAX_PATH);
    if (!length || length >= MAX_PATH) win_error(L"定位系统驱动包", ERROR_PATH_NOT_FOUND);
    auto path = std::wstring(windows) + L"\\INF\\" + oem;
    HRSRC res = FindResourceW(nullptr, L"EPASS_INF", RT_RCDATA);
    DWORD size = res ? SizeofResource(nullptr, res) : 0;
    auto bytes = res ? LockResource(LoadResource(nullptr, res)) : nullptr;
    if (!size || !bytes) win_error(L"读取内置 INF", ERROR_INVALID_DATA);
    {
        WinHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (file.value == INVALID_HANDLE_VALUE) {
            DWORD rc = GetLastError();
            file.value = nullptr;
            if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND) return;
            win_error(L"打开已发布的驱动包", rc);
        }
        LARGE_INTEGER actual{};
        if (!GetFileSizeEx(file.value, &actual)) win_error(L"检查驱动包大小");
        if (actual.QuadPart != size) return;
        std::vector<BYTE> data(size);
        DWORD read;
        if (!ReadFile(file.value, data.data(), size, &read, nullptr)) win_error(L"读取驱动包签名源文件");
        if (read != size || memcmp(data.data(), bytes, size)) return;
    }
    for (int i = 0; !SetupUninstallOEMInfW(oem, 0, nullptr); ++i) {
        DWORD rc = GetLastError();
        if (rc == ERROR_FILE_NOT_FOUND) break;
        if (i >= 50 || (rc != ERROR_INF_IN_USE_BY_DEVICES && rc != ERROR_SHARING_VIOLATION))
            win_error(L"卸载 ePass 临时驱动包", rc);
        Sleep(100);
    }
}

// SetupAPI assigns the OEM number. If it was killed between publishing and
// returning the number, accept only an explicit creation in our GUID's import.
static std::wstring interrupted_publication(const Ownership &owner)
{
    if (GetFileAttributesW(staging_path(owner.token).c_str()) == INVALID_FILE_ATTRIBUTES) return {};
    wchar_t windows[MAX_PATH];
    UINT length = GetWindowsDirectoryW(windows, MAX_PATH);
    if (!length || length >= MAX_PATH) return {};
    std::ifstream log((std::wstring(windows)+L"\\INF\\setupapi.dev.log").c_str());
    std::string token(owner.token, owner.token+38);
    std::string suffix = "\\ePass-USBDisplay-" + token + "\\usbmmIdd.inf]";
    const std::string created = "Created driver INF file object '";
    bool ours = false;
    std::string line, candidate;
    while (std::getline(log, line)) {
        if (line.rfind(">>>  [", 0) == 0)
            ours = line.rfind(">>>  [SetupCopyOEMInf - ", 0) == 0 && line.find(suffix) != std::string::npos;
        if (line.rfind("<<<", 0) == 0) ours = false;
        auto pos = line.find(created);
        if (pos == std::string::npos) continue;
        pos += created.size();
        auto end = line.find('\'', pos);
        if (end == std::string::npos || end-pos > 31) continue;
        auto name = line.substr(pos, end-pos);
        if (ours) candidate = name;
        else if (candidate == name) candidate.clear(); // later reassigned
    }
    std::wstring name(candidate.begin(), candidate.end());
    return valid_oem(name) ? name : std::wstring{};
}

// A borrowed adapter stays installed. Its target LUID is meaningful only in
// the current boot, so record it in a volatile subkey.
static void record_borrowed(const DISPLAYCONFIG_PATH_TARGET_INFO &target)
{
    HKEY key;
    LONG rc = RegCreateKeyExW(HKEY_LOCAL_MACHINE, borrowed_key, 0, nullptr, REG_OPTION_VOLATILE,
                              KEY_SET_VALUE, nullptr, &key, nullptr);
    if (rc) win_error(L"记录借用的虚拟屏", rc);
    rc = RegSetValueExW(key, L"Target", 0, REG_BINARY, reinterpret_cast<const BYTE *>(&target), sizeof(target));
    RegCloseKey(key);
    if (rc) win_error(L"保存虚拟屏目标", rc);
}

static void cleanup(const Ownership &owner)
{
    DISPLAYCONFIG_PATH_TARGET_INFO previous{};
    DWORD size = sizeof(previous);
    LONG prior = RegGetValueW(HKEY_LOCAL_MACHINE, borrowed_key, L"Target", RRF_RT_REG_BINARY,
                              nullptr, &previous, &size);
    if (!prior && size == sizeof(previous)) VirtualScreen::recover(previous);
    else if (prior != ERROR_FILE_NOT_FOUND && prior != ERROR_PATH_NOT_FOUND)
        win_error(L"读取待清理的虚拟屏", prior ? prior : ERROR_INVALID_DATA);
    release_panel_mode();
    if (owner.node) {
        remove_owned_node();
        auto name = *owner.oem ? std::wstring(owner.oem) : interrupted_publication(owner);
        if (!name.empty()) remove_owned_package(name.c_str());
    }
    if (owner.service && !virtual_driver_present()) {
        LONG rc = RegDeleteTreeW(HKEY_LOCAL_MACHINE, service_key);
        if (rc && rc != ERROR_FILE_NOT_FOUND && rc != ERROR_PATH_NOT_FOUND) win_error(L"清理临时显示服务", rc);
    }
    DriverSource source;
    DWORD files = source.clear_previous(owner.token);
    if (files) win_error(L"清理驱动暂存目录", files);
    LONG rc = RegDeleteTreeW(HKEY_LOCAL_MACHINE, owner_key);
    if (rc && rc != ERROR_FILE_NOT_FOUND && rc != ERROR_PATH_NOT_FOUND) win_error(L"清理驱动会话记录", rc);
}


int run_driver_helper(const std::wstring &pid_text, const std::wstring &token, bool cleanup_only)
{
    wchar_t *end;
    DWORD pid = wcstoul(pid_text.c_str(), &end, 10);
    GUID guid;
    if (*end || !pid || token.size() != 38 || FAILED(CLSIDFromString(token.c_str(), &guid))) return ERROR_INVALID_PARAMETER;
    if (!IsUserAnAdmin()) return ERROR_ELEVATION_REQUIRED;
    try {
        WinHandle parent(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
        if (!parent.value) return GetLastError();
        wchar_t parent_exe[32768];
        DWORD len = 32768;
        if (!QueryFullProcessImageNameW(parent.value, 0, parent_exe, &len)) return GetLastError();
        auto path = executable();
        if (_wcsicmp(path.c_str(), parent_exe)) return ERROR_INVALID_PARAMETER;
        auto prefix = event_prefix(token);
        WinHandle ready(OpenEventW(EVENT_MODIFY_STATE, FALSE, (prefix+L"-ready").c_str()));
        if (!ready.value) return GetLastError();
        WinHandle done(OpenEventW(SYNCHRONIZE, FALSE, (prefix+L"-done").c_str()));
        if (!done.value) return GetLastError();
        WinHandle session(CreateMutexW(nullptr, FALSE, session_mutex));
        if (!session.value) return GetLastError();
        DWORD lock = WaitForSingleObject(session.value, 0);
        if (lock != WAIT_OBJECT_0 && lock != WAIT_ABANDONED) return ERROR_BUSY;
        Ownership owner{};
        if (owner.load()) cleanup(owner);
        if (cleanup_only) return ERROR_SUCCESS;
        HANDLE lifetime[] = {parent.value, done.value};
        if (WaitForMultipleObjects(2, lifetime, FALSE, 0) != WAIT_TIMEOUT) return ERROR_CANCELLED;
        WinHandle mapping(OpenFileMappingW(FILE_MAP_WRITE, FALSE, (prefix+L"-source").c_str()));
        if (!mapping.value) return GetLastError();
        owner = {};
        wcscpy(owner.token, token.c_str());
        owner.save();
        DWORD result = ERROR_SUCCESS;
        try {
            DriverSource source;
            install_driver(source.extract(token), owner);
            configure_panel_modes(owner.service);
            DWORD removed = source.clear();
            if (removed) win_error(L"清理驱动暂存目录", removed);
            // 助手持有插屏句柄，父进程被强制结束时同样会先拔屏，再卸载驱动。
            VirtualScreen screen;
            auto name = screen.open();
            if (!owner.node) record_borrowed(screen.target);
            if (name.empty() || name.size() >= CCHDEVICENAME) win_error(L"取得扩展屏名称", ERROR_INVALID_DATA);
            auto view = static_cast<wchar_t *>(MapViewOfFile(mapping.value, FILE_MAP_WRITE, 0, 0, sizeof(wchar_t)*CCHDEVICENAME));
            if (!view) win_error(L"交换扩展屏名称");
            wcscpy(view, name.c_str());
            UnmapViewOfFile(view);
            if (!SetEvent(ready.value)) win_error(L"通知客户端");
            if (WaitForMultipleObjects(2, lifetime, FALSE, INFINITE) == WAIT_FAILED) win_error(L"等待投屏结束");
            screen.close();
        } catch (const CastError &e) { result = e.code; }
        catch (...) { result = ERROR_GEN_FAILURE; }
        cleanup(owner);
        return result;
    } catch (const CastError &e) { return e.code; }
}

void DriverSession::recover_abandoned()
{
    Ownership record{};
    if (!record.load()) return;
    WinHandle live(OpenMutexW(SYNCHRONIZE, FALSE, session_mutex));
    if (live.value || GetLastError() == ERROR_ACCESS_DENIED) return;
    if (GetLastError() != ERROR_FILE_NOT_FOUND) win_error(L"检查驱动会话");
    try {
        DriverSession recovery;
        recovery.start(true);
    } catch (const CastError &e) {
        // A live helper may have acquired the mutex since OpenMutex.
        if (e.code != ERROR_BUSY) throw;
    }
}

std::wstring DriverSession::start(bool cleanup_only)
{
    GUID guid;
    wchar_t token[39];
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, token, 39)) win_error(L"创建驱动会话", ERROR_GEN_FAILURE);
    auto prefix = event_prefix(token);
    WinHandle ready(CreateEventW(nullptr, TRUE, FALSE, (prefix+L"-ready").c_str()));
    if (!ready.value) win_error(L"创建驱动启动事件");
    done.value = CreateEventW(nullptr, TRUE, FALSE, (prefix+L"-done").c_str());
    if (!done.value) win_error(L"创建驱动退出事件");
    auto path = executable();
    WinHandle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(wchar_t)*CCHDEVICENAME,
                                         (prefix+L"-source").c_str()));
    if (!mapping.value) win_error(L"创建扩展屏名称交换区");
    auto args = (cleanup_only ? L"--driver-clean " : L"--driver-session ") + std::to_wstring(GetCurrentProcessId()) + L" " + token;
    SHELLEXECUTEINFOW run{};
    run.cbSize = sizeof(run);
    run.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    run.lpVerb = L"runas";
    run.lpFile = path.c_str();
    run.lpParameters = args.c_str();
    run.nShow = SW_HIDE;
    if (!ShellExecuteExW(&run)) win_error(L"授权临时扩展屏驱动");
    helper.value = run.hProcess;
    HANDLE wait[] = {helper.value, ready.value};
    DWORD state = WaitForMultipleObjects(2, wait, FALSE, INFINITE);
    if (state == WAIT_OBJECT_0 + 1) {
        auto view = static_cast<const wchar_t *>(MapViewOfFile(mapping.value, FILE_MAP_READ, 0, 0, sizeof(wchar_t)*CCHDEVICENAME));
        if (!view) win_error(L"读取扩展屏名称");
        std::wstring name(view, wcsnlen(view, CCHDEVICENAME));
        UnmapViewOfFile(view);
        if (name.empty() || name.size() == CCHDEVICENAME) win_error(L"验证扩展屏名称", ERROR_INVALID_DATA);
        return name;
    }
    DWORD code = ERROR_GEN_FAILURE;
    if (state == WAIT_OBJECT_0) GetExitCodeProcess(helper.value, &code);
    else {
        code = GetLastError();
        close();
        win_error(L"等待临时驱动安装", code);
    }
    CloseHandle(helper.value);
    helper.value = nullptr;
    if (cleanup_only && code == ERROR_SUCCESS) return {};
    win_error(cleanup_only ? L"清理临时驱动" : L"启动临时扩展屏驱动", code ? code : ERROR_CANCELLED);
    return {};
}

void DriverSession::close()
{
    if (!helper.value) return;
    // 助手存活时由它完成清理。若它先于父进程死亡，再启动一次只读归属记录的清理流程。
    bool lost = WaitForSingleObject(helper.value, 0) == WAIT_OBJECT_0;
    SetEvent(done.value);
    DWORD code = ERROR_GEN_FAILURE;
    if (WaitForSingleObject(helper.value, INFINITE) == WAIT_OBJECT_0)
        GetExitCodeProcess(helper.value, &code);
    CloseHandle(helper.value);
    helper.value = nullptr;
    if (lost) {
        DriverSession recovery;
        recovery.start(true);
        return;
    }
    if (code) throw CastError{L"清理临时扩展屏驱动失败，Windows 错误码 " + std::to_wstring(code), code, true};
}

DriverSession::~DriverSession() { try { close(); } catch (const CastError &) {} }
