#include "capture.h"
#include <x265.h>
#include <chrono>
#include <cstring>
#include <memory>

class VideoSender {
    UsbDisplay &device;
    std::vector<BYTE> payload;
    std::mutex lock;
    std::condition_variable changed;
    bool busy = false, ending = false;
    std::exception_ptr error;
    std::chrono::duration<double, std::milli> usb_time{};
    std::thread worker;
    void run() {
        std::unique_lock guard(lock);
        for (;;) {
            changed.wait(guard, [&] { return busy || ending; });
            if (!busy) return;
            guard.unlock();
            try {
                auto start = std::chrono::steady_clock::now();
                device.send("HEV1", payload.data(), payload.size());
                usb_time += std::chrono::steady_clock::now() - start;
            } catch (...) {
                guard.lock();
                error = std::current_exception();
                busy = false;
                changed.notify_one();
                return;
            }
            guard.lock();
            busy = false;
            changed.notify_one();
        }
    }
    void wait(std::unique_lock<std::mutex> &guard) {
        changed.wait(guard, [&] { return !busy; });
        if (error) std::rethrow_exception(error);
    }
public:
    explicit VideoSender(UsbDisplay &usb) : device(usb), worker(&VideoSender::run, this) {}
    ~VideoSender() {
        {
            std::lock_guard guard(lock);
            ending = true;
        }
        changed.notify_one();
        worker.join();
    }
    void submit(std::vector<BYTE> &au) {
        std::unique_lock guard(lock);
        wait(guard);
        // 已编码的参考帧必须按序送达；此处最多保留一帧正在发送的数据。
        au.swap(payload);
        busy = true;
        changed.notify_one();
    }
    double drain() {
        std::unique_lock guard(lock);
        wait(guard);
        return usb_time.count();
    }
};

static std::vector<BYTE> configuration(x265_encoder *encoder)
{
    x265_nal *nals;
    uint32_t count;
    if (x265_encoder_headers(encoder, &nals, &count) < 0) throw CastError{L"无法读取 HEVC 参数集。"};
    std::vector<BYTE> hvcc(23);
    hvcc[0] = 1;
    hvcc[13] = 0xf0;
    hvcc[15] = 0xfc;
    hvcc[16] = 0xfd; // 4:2:0
    hvcc[17] = hvcc[18] = 0xf8;
    hvcc[21] = 0x0f; // 单时间层，四字节 NAL 长度
    for (uint32_t i = 0; i < count; ++i) {
        const auto &nal = nals[i];
        if (nal.type < 32 || nal.type > 34) continue;
        if (nal.sizeBytes <= 6 || nal.sizeBytes - 4 > 65535) throw CastError{L"HEVC 参数集长度无效。"};
        const BYTE *body = nal.payload + 4;
        unsigned size = nal.sizeBytes - 4;
        if (nal.type == 33) {
            // SPS 使用防止起始码模拟的转义字节，hvcC 的 profile_tier_level 不含转义。
            BYTE rbsp[13];
            unsigned used = 0, zeros = 0;
            for (unsigned j = 2; j < size && used < sizeof(rbsp); ++j) {
                BYTE b = body[j];
                if (zeros == 2 && b == 3) { zeros = 0; continue; }
                rbsp[used++] = b;
                zeros = b == 0 ? zeros + 1 : 0;
            }
            if (used != sizeof(rbsp)) throw CastError{L"HEVC SPS 不完整。"};
            memcpy(hvcc.data()+1, rbsp+1, 12);
        }
        hvcc.insert(hvcc.end(), {BYTE(0x80 | nal.type), 0, 1, BYTE(size>>8), BYTE(size)});
        hvcc.insert(hvcc.end(), body, body+size);
        ++hvcc[22];
    }
    if (hvcc[22] != 3) throw CastError{L"编码器缺少 VPS、SPS 或 PPS。"};
    return hvcc;
}

static CastStats stream_open(UsbDisplay &device, DriverSession &driver, const std::wstring &source, bool owned_display, unsigned limit, const std::atomic_bool &stop)
{
    using namespace std::chrono;
    x265_param p{};
    x265_param_default_preset(&p, "ultrafast", "zerolatency");
    p.sourceWidth = width;
    p.sourceHeight = height;
    p.fpsNum = fps;
    p.fpsDenom = 1;
    p.frameNumThreads = 1;
    x265_param_parse(&p, "pools", "4");
    p.maxNumReferences = 1;
    p.keyframeMax = fps;
    p.bframes = 0;
    p.bAnnexB = 0;
    p.bEmitInfoSEI = 0;
    p.rc.rateControlMode = X265_RC_ABR;
    p.rc.bitrate = 16000;
    p.rc.vbvMaxBitrate = 16000;
    p.rc.vbvBufferSize = 4000;
    p.logLevel = X265_LOG_NONE;
    std::unique_ptr<x265_encoder, decltype(&x265_encoder_close)> encoder(x265_encoder_open(&p), x265_encoder_close);
    if (!encoder) throw CastError{L"无法启动 HEVC 软件编码器。"};
    auto hvcc = configuration(encoder.get());
    std::vector<BYTE> planes(frame_bytes);
    x265_picture pic{};
    x265_picture_init(&p, &pic);
    pic.stride[0] = width;
    pic.stride[1] = pic.stride[2] = width / 2;
    std::vector<BYTE> au;
    device.send("CFG1", hvcc.data(), hvcc.size());
    auto start = steady_clock::now();
    ScreenCapture capture(source, limit != 0, owned_display);
    VideoSender sender(device);
    auto last_io = start;
    auto next_status = start + seconds(1), last_progress = start;
    uint32_t confirmed = 0;
    duration<double, std::milli> encode_time{};
    unsigned sent = 0;
    while (!stop.load() && (!limit || sent < limit)) {
        if (device.disconnected) win_error(L"ePass 已断开", ERROR_DEVICE_NOT_CONNECTED);
        auto now = steady_clock::now();
        if (!sent && now - start > seconds(8))
            throw CastError{L"未能采集首帧，投屏已结束。"};
        if (device.has_frame_status && now >= next_status) {
            uint32_t frames;
            bool running;
            device.read_status(frames, running);
            if (!running || frames < confirmed)
                throw CastError{L"设备已结束投屏。"};
            // 静止桌面已全部确认时无需产生新帧。
            if (frames != confirmed || frames == sent) last_progress = now;
            if (now - last_progress > seconds(6))
                throw CastError{L"设备连续 6 秒未显示待确认的视频帧，投屏已结束。"};
            confirmed = frames;
            next_status = now + seconds(1);
        }
        if (owned_display && WaitForSingleObject(driver.helper.value, 0) != WAIT_TIMEOUT)
            win_error(L"虚拟显示助手已终止", ERROR_PROCESS_ABORTED);
        if (!capture.next(planes)) {
            if (steady_clock::now() - last_io > seconds(3)) {
                sender.drain();
                device.send("PING");
                last_io = steady_clock::now();
            }
            continue;
        }
        BYTE *y = planes.data(), *u = y + width*height;
        pic.planes[0] = y;
        pic.planes[1] = u;
        pic.planes[2] = u + width*height/4;
        auto encode_start = steady_clock::now();
        x265_nal *nals;
        uint32_t count;
        int result = x265_encoder_encode(encoder.get(), &nals, &count, &pic, nullptr);
        encode_time += steady_clock::now() - encode_start;
        ++pic.pts;
        if (result < 0) throw CastError{L"HEVC 编码失败。"};
        if (result > 0) {
            au.clear();
            for (uint32_t i = 0; i < count; ++i)
                au.insert(au.end(), nals[i].payload, nals[i].payload + nals[i].sizeBytes);
            sender.submit(au);
            last_io = steady_clock::now();
            ++sent;
        }
    }
    double usb_ms = sender.drain();
    uint32_t presented = device.finish();
    double seconds = duration<double>(steady_clock::now() - start).count();
    double capture_ms = capture.finish();
    if (presented != sent)
        throw CastError{L"已发送 " + std::to_wstring(sent) + L" 帧，设备显示 " + std::to_wstring(presented) + L" 帧。"};
    return {presented, seconds, capture_ms, sent ? encode_time.count()/sent : 0, sent ? usb_ms/sent : 0, capture.backend};
}

CastStats stream_display(const std::wstring &name, unsigned limit, const std::atomic_bool &stop)
{
    DriverSession::recover_abandoned();
    UsbDisplay device;
    device.open();
    DriverSession driver;
    bool virtual_display = name == L"virtual";
    auto source = virtual_display && !stop ? driver.start() : name;
    CastStats stats;
    try {
        if (stop) device.finish();
        else stats = stream_open(device, driver, source, virtual_display, limit, stop);
    } catch (...) {
        driver.close();
        throw;
    }
    driver.close();
    return stats;
}
