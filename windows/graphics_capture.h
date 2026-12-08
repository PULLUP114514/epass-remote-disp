#pragma once
#include "cast.h"
#include <memory>
#include <vector>

class GraphicsCapture {
public:
    enum class Result { frame, bgra, unchanged, unavailable };
    static std::unique_ptr<GraphicsCapture> open(HMONITOR monitor);
    virtual ~GraphicsCapture() = default;
    virtual bool paced_by_display() const = 0;
    virtual Result read(std::vector<BYTE> &i420, BYTE *dst, int dst_stride, int dw, int dh, bool allow_direct, bool &draw_cursor) = 0;
};
