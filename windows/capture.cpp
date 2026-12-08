#include "capture.h"
#include "graphics_capture.h"
#include <libyuv/convert.h>
#include <libyuv/rotate.h>
#include <mmsystem.h>
#include <avrt.h>
#include <algorithm>
#include <chrono>

using Clock = std::chrono::steady_clock;

static libyuv::RotationMode panel_angle(DWORD orientation)
{
    return static_cast<libyuv::RotationMode>(90 * ((panel_upright_orientation + 4 - orientation) % 4));
}

static void convert_panel_pixels(const BYTE *pixels, int canvas_w, int canvas_h, libyuv::RotationMode rotation,
                                 std::vector<BYTE> &logical_i420, std::vector<BYTE> &frame)
{
    // 固定的竖屏 HEVC 帧同时包含画面和光标，板端可直接扫描输出。
    if (rotation != libyuv::kRotate0) logical_i420.resize(frame_bytes);
    BYTE *y = rotation == libyuv::kRotate0 ? frame.data() : logical_i420.data();
    BYTE *u = y + width*height, *v = u + width*height/4;
    if (libyuv::ARGBToI420(pixels, canvas_w*4, y, canvas_w, u, canvas_w/2, v, canvas_w/2, canvas_w, canvas_h))
        throw CastError{L"桌面像素转换失败。"};
    if (rotation != libyuv::kRotate0) {
        BYTE *dy = frame.data(), *du = dy + width*height, *dv = du + width*height/4;
        if (libyuv::I420Rotate(y, canvas_w, u, canvas_w/2, v, canvas_w/2, dy, width, du, width/2, dv, width/2,
                              canvas_w, canvas_h, rotation)) throw CastError{L"旋转设备画面失败。"};
    }
}

class Desktop {
    const std::wstring &name;
    const bool follow_orientation;
    Clock::time_point next_mode_check{};
    DWORD orientation = panel_upright_orientation;
    int source_w = 0, source_h = 0;
    int canvas_w = 0, canvas_h = 0;
    std::vector<BYTE> logical_i420;
    HMONITOR monitor = nullptr;
    HDC screen = GetDC(nullptr);
    HDC memory = CreateCompatibleDC(screen);
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    BYTE *pixels = nullptr;
    int previous_w = 0, previous_h = 0;

    static BOOL CALLBACK find_monitor(HMONITOR handle, HDC, LPRECT, LPARAM context) {
        auto &desktop = *reinterpret_cast<Desktop *>(context);
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (GetMonitorInfoW(handle, &info) && desktop.name == info.szDevice) {
            desktop.monitor = handle;
            return FALSE;
        }
        return TRUE;
    }
    void resize_canvas(int w, int h) {
        if (w == canvas_w && h == canvas_h) return;
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
        HBITMAP replacement = CreateDIBSection(screen, &info, DIB_RGB_COLORS, reinterpret_cast<void **>(&pixels), nullptr, 0);
        if (!replacement) win_error(L"创建屏幕采集缓冲");
        HGDIOBJ old = SelectObject(memory, replacement);
        if (!old || old == HGDI_ERROR) {
            DeleteObject(replacement);
            win_error(L"选择屏幕采集缓冲");
        }
        if (bitmap) DeleteObject(bitmap);
        else previous = old;
        bitmap = replacement;
        canvas_w = w;
        canvas_h = h;
        previous_w = previous_h = 0;
    }

    libyuv::RotationMode panel_rotation(int sw, int sh) {
        if (!follow_orientation) return libyuv::kRotate0;
        auto now = Clock::now();
        if (sw != source_w || sh != source_h || now >= next_mode_check) {
            DEVMODEW mode{};
            mode.dmSize = sizeof(mode);
            if (EnumDisplaySettingsW(name.c_str(), ENUM_CURRENT_SETTINGS, &mode) &&
                (mode.dmFields & DM_DISPLAYORIENTATION) && mode.dmDisplayOrientation <= DMDO_270) {
                orientation = mode.dmDisplayOrientation;
                next_mode_check = now + std::chrono::milliseconds(150);
            }
            source_w = sw;
            source_h = sh;
        }
        return panel_angle(orientation);
    }
public:
    Desktop(const std::wstring &source, bool follow) : name(source), follow_orientation(follow) {}
    HMONITOR handle() const { return monitor; }
    ~Desktop() {
        if (previous) SelectObject(memory, previous);
        if (bitmap) DeleteObject(bitmap);
        if (memory) DeleteDC(memory);
        if (screen) ReleaseDC(nullptr, screen);
    }
    void open() {
        EnumDisplayMonitors(nullptr, nullptr, find_monitor, reinterpret_cast<LPARAM>(this));
        if (!monitor) throw CastError{L"所选屏幕已断开，请重新选择。"};
        if (!screen || !memory) win_error(L"创建屏幕采集上下文");
        SetStretchBltMode(memory, HALFTONE);
        SetBrushOrgEx(memory, 0, 0, nullptr);
    }
    GraphicsCapture::Result capture(std::vector<BYTE> &frame, GraphicsCapture *graphics) {
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info) || name != info.szDevice) {
            monitor = nullptr;
            // Windows 切换显示方向时，旧 HMONITOR 与新 HMONITOR 可能短暂都不可用。
            for (int i = 0; i < 30; ++i) {
                EnumDisplayMonitors(nullptr, nullptr, find_monitor, reinterpret_cast<LPARAM>(this));
                if (monitor && GetMonitorInfoW(monitor, &info)) break;
                monitor = nullptr;
                Sleep(30);
            }
            if (!monitor) throw CastError{L"所选屏幕已断开，请重新选择。"};
            if (graphics) return GraphicsCapture::Result::unavailable;
        }
        RECT bounds = info.rcMonitor;
        int sx = bounds.left, sy = bounds.top, sw = bounds.right-sx, sh = bounds.bottom-sy;
        if (sw <= 0 || sh <= 0) throw CastError{L"屏幕尺寸无效。"};
        auto rotation = panel_rotation(sw, sh);
        bool swap = rotation == libyuv::kRotate90 || rotation == libyuv::kRotate270;
        resize_canvas(swap ? height : width, swap ? width : height);
        int dw = std::clamp(MulDiv(sw, canvas_h, sh), 1, canvas_w);
        int dh = std::clamp(MulDiv(sh, canvas_w, sw), 1, canvas_h);
        int left = (canvas_w - dw) / 2, top = (canvas_h - dh) / 2;
        if (dw != previous_w || dh != previous_h) {
            PatBlt(memory, 0, 0, canvas_w, canvas_h, BLACKNESS);
            GdiFlush();
            previous_w = dw;
            previous_h = dh;
        }
        bool draw_cursor = true;
        if (graphics) {
            auto result = graphics->read(frame, pixels + 4*(top*canvas_w+left), canvas_w*4, dw, dh,
                                         rotation == libyuv::kRotate0, draw_cursor);
            if (result != GraphicsCapture::Result::bgra) return result;
        } else {
            constexpr DWORD operation = SRCCOPY | CAPTUREBLT;
            BOOL ok = (dw == sw && dh == sh)
                ? BitBlt(memory, left, top, dw, dh, screen, sx, sy, operation)
                : StretchBlt(memory, left, top, dw, dh, screen, sx, sy, sw, sh, operation);
            if (!ok) win_error(L"读取桌面图像");
        }
        CURSORINFO cursor{};
        cursor.cbSize = sizeof(cursor);
        if (draw_cursor && GetCursorInfo(&cursor) && (cursor.flags & CURSOR_SHOWING) && PtInRect(&bounds, cursor.ptScreenPos)) {
            ICONINFO icon{};
            if (GetIconInfo(cursor.hCursor, &icon)) {
                BITMAP shape{};
                GetObjectW(icon.hbmColor ? icon.hbmColor : icon.hbmMask, sizeof(shape), &shape);
                int ch = icon.hbmColor ? shape.bmHeight : shape.bmHeight / 2;
                // 光标可能跨过屏幕边缘，裁剪后不会在固定黑边留下残影。
                int saved = SaveDC(memory);
                IntersectClipRect(memory, left, top, left+dw, top+dh);
                DrawIconEx(memory, left + MulDiv(cursor.ptScreenPos.x-sx-(int)icon.xHotspot, dw, sw),
                           top + MulDiv(cursor.ptScreenPos.y-sy-(int)icon.yHotspot, dh, sh), cursor.hCursor,
                           std::max(1, MulDiv(shape.bmWidth, dw, sw)), std::max(1, MulDiv(ch, dh, sh)),
                           0, nullptr, DI_NORMAL);
                RestoreDC(memory, saved);
                if (icon.hbmColor) DeleteObject(icon.hbmColor);
                if (icon.hbmMask) DeleteObject(icon.hbmMask);
            }
        }
        GdiFlush();
        convert_panel_pixels(pixels, canvas_w, canvas_h, rotation, logical_i420, frame);
        return GraphicsCapture::Result::frame;
    }
};

class FrameTimer {
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_MODIFY_STATE | SYNCHRONIZE);
    // DXGI 的超时等待也受进程时钟粒度影响，独立于高精度 waitable timer。
    bool fine_period = timeBeginPeriod(1) == TIMERR_NOERROR;
    DWORD task_index = 0;
    HANDLE capture_task = AvSetMmThreadCharacteristicsW(L"Capture", &task_index);
public:
    ~FrameTimer() {
        if (capture_task) AvRevertMmThreadCharacteristics(capture_task);
        if (timer) CloseHandle(timer);
        if (fine_period) timeEndPeriod(1);
    }
    void wait(Clock::time_point deadline) {
        auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - Clock::now()).count();
        if (ns <= 0) return;
        LARGE_INTEGER due;
        due.QuadPart = -std::max<long long>(1, ns / 100);
        if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, INFINITE);
        else std::this_thread::sleep_until(deadline);
    }
};

ScreenCapture::ScreenCapture(const std::wstring &name, bool fixed_count, bool follow_orientation)
    : worker(&ScreenCapture::run, this, name, fixed_count, follow_orientation) {}

void ScreenCapture::run(const std::wstring &name, bool fixed_count, bool follow_orientation)
{
    try {
        Desktop desktop(name, follow_orientation);
        desktop.open();
        std::unique_ptr<GraphicsCapture> graphics;
        FrameTimer timer;
        auto deadline = Clock::now();
        auto next_probe = deadline;
        auto first_deadline = deadline;
        auto last_update = deadline;
        int attempts = 5;
        bool received = false;
        std::vector<BYTE> frame(frame_bytes);
        std::vector<BYTE> last;
        Clock::duration total{};
        unsigned count = 0;
        while (!ending.load()) {
            auto start = Clock::now();
            if (!graphics && attempts && start >= next_probe) {
                --attempts;
                graphics = GraphicsCapture::open(desktop.handle());
                next_probe = start + std::chrono::milliseconds(350);
                first_deadline = start + std::chrono::seconds(1);
                received = false;
                if (graphics) backend = "DXGI";
            }
            bool publish = true, display_tick = false;
            if (graphics) {
                auto status = desktop.capture(frame, graphics.get());
                if (status == GraphicsCapture::Result::frame) {
                    received = true;
                    attempts = 5;
                    last_update = Clock::now();
                    display_tick = graphics->paced_by_display();
                    if (fixed_count) last = frame;
                } else if (status == GraphicsCapture::Result::unavailable || (!received && start >= first_deadline)) {
                    graphics.reset();
                    // 新建的虚拟屏在模式切换后会使首个 duplication 对象失效。
                    next_probe = Clock::now() + std::chrono::milliseconds(150);
                    backend = "GDI";
                } else if (fixed_count && received && Clock::now() - last_update >= std::chrono::milliseconds(250)) {
                    frame = last;
                } else {
                    publish = false;
                }
            }
            if (!graphics) desktop.capture(frame, nullptr);
            if (!publish) continue;
            total += Clock::now() - start;
            ++count;
            {
                std::lock_guard guard(lock);
                // 编码或 USB 繁忙时，仅覆盖尚未编码的旧画面。
                frame.swap(pending);
                ready = true;
            }
            changed.notify_one();
            if (display_tick) {
                deadline = Clock::now();
                continue;
            }
            deadline += std::chrono::nanoseconds(1000000000 / fps);
            deadline = std::max(deadline, start);
            timer.wait(deadline);
        }
        if (count) average_ms = std::chrono::duration<double, std::milli>(total).count() / count;
    } catch (...) {
        std::lock_guard guard(lock);
        error = std::current_exception();
        changed.notify_one();
    }
}

bool ScreenCapture::next(std::vector<BYTE> &frame)
{
    std::unique_lock guard(lock);
    if (!changed.wait_for(guard, std::chrono::milliseconds(100), [&] { return ready || error; })) return false;
    if (error) std::rethrow_exception(error);
    frame.swap(pending);
    ready = false;
    return true;
}

double ScreenCapture::finish()
{
    ending = true;
    if (worker.joinable()) worker.join();
    return average_ms;
}

ScreenCapture::~ScreenCapture() { finish(); }
