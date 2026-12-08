#pragma once
#include <windows.h>
#include <cfgmgr32.h>
#include <winusb.h>
#include <atomic>
#include <cstdint>
#include <string>

constexpr int width = 720, height = 1280, fps = 60;
constexpr DWORD panel_upright_orientation = DMDO_90;

struct UsbDisplay {
    HANDLE file = INVALID_HANDLE_VALUE;
    WINUSB_INTERFACE_HANDLE usb = nullptr;
    UCHAR out = 0, in = 0;
    UCHAR interface_number = 0;
    bool has_frame_status = false;
    HCMNOTIFICATION notification = nullptr;
    std::atomic_bool disconnected{false};
    ~UsbDisplay();
    void open();
    bool read_status(uint32_t &presented, bool &running, bool probe = false);
    void send(const char tag[5], const void *data = nullptr, ULONG size = 0);
    uint32_t finish();
private:
    void io_error(const wchar_t *operation, DWORD error = GetLastError());
};

struct CastError { std::wstring message; DWORD code = ERROR_GEN_FAILURE; bool cleanup = false; };
struct WinHandle {
    HANDLE value;
    explicit WinHandle(HANDLE h = nullptr) : value(h) {}
    ~WinHandle() { if (value) CloseHandle(value); }
    WinHandle(const WinHandle &) = delete;
    WinHandle &operator=(const WinHandle &) = delete;
};
struct DriverSession {
    WinHandle helper, done;
    static void recover_abandoned();
    std::wstring start(bool cleanup_only = false);
    void close();
    ~DriverSession();
};
int run_driver_helper(const std::wstring &pid, const std::wstring &token, bool cleanup_only);
int run_tray(HINSTANCE instance, const std::wstring &display);
struct VirtualScreen {
    HANDLE session = nullptr;
    HANDLE driver = INVALID_HANDLE_VALUE;
    bool added = false;
    DISPLAYCONFIG_PATH_TARGET_INFO target{};
    ~VirtualScreen();
    std::wstring open();
    void close();
    static void recover(const DISPLAYCONFIG_PATH_TARGET_INFO &target);
};
bool virtual_driver_present();
void win_error(const wchar_t *operation, DWORD code = GetLastError());
struct CastStats {
    uint32_t presented = 0;
    double seconds = 0, capture_ms = 0, encode_ms = 0, usb_ms = 0;
    const char *backend = nullptr;
    double rate() const { return seconds > 0 ? presented / seconds : 0; }
};
CastStats stream_display(const std::wstring &display, unsigned limit, const std::atomic_bool &stop);
