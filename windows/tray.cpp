#include "cast.h"
#include <shellapi.h>
#include <windowsx.h>
#include <thread>

static constexpr UINT tray_event = WM_APP+1, finished = WM_APP+2;
static constexpr wchar_t window_class[] = L"ePass.USBDisplay.Tray";

struct Tray {
    NOTIFYICONDATAW icon{};
    UINT taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    std::atomic_bool stop{false};
    bool icon_lost = false;

    bool add() {
        if (!Shell_NotifyIconW(NIM_ADD, &icon)) return false;
        icon.uVersion = NOTIFYICON_VERSION_4;
        return Shell_NotifyIconW(NIM_SETVERSION, &icon);
    }
    void menu(HWND window, POINT point) {
        if (stop.load()) return;
        HMENU popup = CreatePopupMenu();
        if (!popup) return;
        AppendMenuW(popup, MF_STRING, 1, L"退出");
        if (point.x == -1 && point.y == -1) GetCursorPos(&point);
        SetForegroundWindow(window);
        UINT action = TrackPopupMenuEx(popup, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                       point.x, point.y, window, nullptr);
        DestroyMenu(popup);
        PostMessageW(window, WM_NULL, 0, 0);
        if (action == 1) stop = true;
    }
};

static LRESULT CALLBACK tray_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE) {
        auto *create = reinterpret_cast<CREATESTRUCTW *>(lp);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto *tray = reinterpret_cast<Tray *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!tray) return DefWindowProcW(window, msg, wp, lp);
    if (msg == tray->taskbar_created && msg) {
        if (!tray->add()) { tray->icon_lost = true; tray->stop = true; }
        return 0;
    }
    switch (msg) {
    case tray_event:
        if (LOWORD(lp) == WM_CONTEXTMENU || LOWORD(lp) == NIN_SELECT || LOWORD(lp) == NIN_KEYSELECT)
            tray->menu(window, {GET_X_LPARAM(wp), GET_Y_LPARAM(wp)});
        return 0;
    case WM_CLOSE:
        tray->stop = true;
        return 0;
    case WM_QUERYENDSESSION:
        return TRUE;
    case WM_ENDSESSION:
        if (wp) tray->stop = true;
        return 0;
    case finished:
        EndMenu();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

int run_tray(HINSTANCE instance, const std::wstring &display)
{
    WinHandle single(CreateMutexW(nullptr, FALSE, L"Local\\ePass-USB-Display-Tray"));
    DWORD existing = GetLastError();
    if (!single.value) win_error(L"打开投屏会话", existing);
    if (existing == ERROR_ALREADY_EXISTS) return 0;

    Tray tray;
    WNDCLASSW wc{};
    wc.lpfnWndProc = tray_proc;
    wc.hInstance = instance;
    wc.lpszClassName = window_class;
    if (!RegisterClassW(&wc)) win_error(L"初始化通知区域");
    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, window_class, L"ePass USB 副屏", WS_POPUP,
                                  0, 0, 0, 0, nullptr, nullptr, instance, &tray);
    if (!window) win_error(L"创建托盘消息窗口");
    SHSTOCKICONINFO stock{};
    stock.cbSize = sizeof(stock);
    SHGetStockIconInfo(SIID_DESKTOPPC, SHGSI_ICON | SHGSI_SMALLICON, &stock);
    tray.icon.cbSize = sizeof(tray.icon);
    tray.icon.hWnd = window;
    tray.icon.uID = 1;
    tray.icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    tray.icon.uCallbackMessage = tray_event;
    tray.icon.hIcon = stock.hIcon ? stock.hIcon : LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy(tray.icon.szTip, L"ePass USB 副屏");
    std::wstring error;
    if (tray.add()) {
        std::thread worker([&] {
            try { stream_display(display, 0, tray.stop); }
            catch (const CastError &e) {
                if (e.cleanup || (!tray.stop && e.code != ERROR_DEVICE_NOT_CONNECTED && e.code != ERROR_NO_SUCH_DEVICE))
                    error = e.message;
            } catch (const std::exception &) { error = L"投屏线程意外结束。"; }
            PostMessageW(window, finished, 0, 0);
        });
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        tray.stop = true;
        worker.join();
    } else tray.icon_lost = true;
    Shell_NotifyIconW(NIM_DELETE, &tray.icon);
    DestroyWindow(window);
    if (stock.hIcon) DestroyIcon(stock.hIcon);
    if (!error.empty()) throw CastError{error};
    if (tray.icon_lost) throw CastError{L"无法在 Windows 通知区域显示退出图标。"};
    return 0;
}
