#pragma once
#include "cast.h"
#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

constexpr size_t frame_bytes = width * height * 3 / 2;

class ScreenCapture {
public:
    const char *backend = "GDI";
private:
    std::mutex lock;
    std::condition_variable changed;
    std::vector<BYTE> pending = std::vector<BYTE>(frame_bytes);
    bool ready = false;
    std::atomic_bool ending{false};
    std::exception_ptr error;
    double average_ms = 0;
    std::thread worker;
    void run(const std::wstring &name, bool fixed_count, bool follow_orientation);
public:
    explicit ScreenCapture(const std::wstring &name, bool fixed_count, bool follow_orientation);
    ~ScreenCapture();
    bool next(std::vector<BYTE> &frame);
    double finish();
};
