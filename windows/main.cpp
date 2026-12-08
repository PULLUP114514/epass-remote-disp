#include "cast.h"
#include <shellapi.h>
#include <cstdio>
#include <vector>

static constexpr char usage[] =
    "epass-cast.exe [--display virtual|primary|\\\\.\\DISPLAYn] [--frames N]\n"
    "epass-cast.exe --list | --cleanup\n";

static BOOL CALLBACK list_monitor(HMONITOR monitor, HDC, LPRECT, LPARAM)
{
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(monitor, &info)) wprintf(L"%ls\n", info.szDevice);
    return TRUE;
}

static std::wstring primary_display()
{
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(MonitorFromPoint({0,0}, MONITOR_DEFAULTTOPRIMARY), &info))
        win_error(L"读取主屏");
    return info.szDevice;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    int argc;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 1;
    std::vector<std::wstring> args(argv+1, argv+argc);
    LocalFree(argv);
    if (args.size() == 3 && (args[0] == L"--driver-session" || args[0] == L"--driver-clean"))
        return run_driver_helper(args[1], args[2], args[0] == L"--driver-clean");
    if (args.size() == 1 && args[0] == L"--help") { fputs(usage, stdout); return 0; }
    if (args.size() == 1 && args[0] == L"--list") {
        EnumDisplayMonitors(nullptr, nullptr, list_monitor, 0);
        wprintf(L"virtual\n");
        return 0;
    }

    if (args.size() == 1 && args[0] == L"--cleanup") {
        try {
            DriverSession recovery;
            recovery.start(true);
            return 0;
        } catch (const CastError &e) {
            fprintf(stderr, "ePass cleanup: Windows error %lu\n", e.code);
            return 1;
        }
    }

    std::wstring display;
    unsigned limit = 0;
    for (size_t i = 0; i < args.size(); i += 2) {
        if (i+1 >= args.size()) { fputs(usage, stderr); return 2; }
        const auto &value = args[i+1];
        if (args[i] == L"--display" && display.empty() && !value.empty()) display = value;
        else if (args[i] == L"--frames" && !limit) {
            wchar_t *end;
            long count = wcstol(value.c_str(), &end, 10);
            if (*end || count < 1 || count > 1000000) { fputs(usage, stderr); return 2; }
            limit = static_cast<unsigned>(count);
        } else { fputs(usage, stderr); return 2; }
    }
    try {
        if (display.empty()) display = L"virtual";
        if (display == L"primary") display = primary_display();
        if (!limit) return run_tray(instance, display);
        const std::atomic_bool stop{false};
        auto s = stream_display(display, limit, stop);
        printf("presented=%u\nseconds=%.3f fps=%.2f capture=%s capture_ms=%.2f encode_ms=%.2f usb_ms=%.2f\n",
               s.presented, s.seconds, s.rate(), s.backend, s.capture_ms, s.encode_ms, s.usb_ms);
        return 0;
    } catch (const CastError &e) {
        if (!limit) MessageBoxW(nullptr, e.message.c_str(), L"ePass USB 副屏", MB_OK | MB_ICONERROR);
        else {
            char utf8[2048]{};
            WideCharToMultiByte(CP_UTF8, 0, e.message.c_str(), -1, utf8, sizeof(utf8), nullptr, nullptr);
            fprintf(stderr, "%s\n", utf8);
        }
        return 1;
    }
}
