#include <jni.h>
#include <x265.h>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace {
constexpr int width = 720, height = 1280;

struct Encoder {
    x265_encoder *codec = nullptr;
    x265_picture input{};
    std::vector<uint8_t> yuv = std::vector<uint8_t>(width * height * 3 / 2);
    int64_t pts = 0;
    ~Encoder() { if (codec) x265_encoder_close(codec); }
};
}

extern "C" JNIEXPORT jlong JNICALL
Java_cc_iccmc_epass_cast_SoftwareEncoder_open(JNIEnv *, jclass) {
    auto state = std::make_unique<Encoder>();
    x265_param p;
    if (x265_param_default_preset(&p, "ultrafast", "zerolatency") < 0) return 0;
    p.sourceWidth = width;
    p.sourceHeight = height;
    p.fpsNum = 15;
    p.fpsDenom = 1;
    p.rc.rateControlMode = X265_RC_ABR;
    p.rc.bitrate = 1800;
    p.rc.vbvMaxBitrate = 2400;
    p.rc.vbvBufferSize = 1200;
    p.maxSlices = 1;
    p.bframes = 0;
    p.keyframeMax = 30;
    p.frameNumThreads = 1;
    std::strcpy(p.numaPools, "2");
    p.bRepeatHeaders = 1;
    p.bAnnexB = 1;
    p.logLevel = X265_LOG_NONE;
    state->codec = x265_encoder_open(&p);
    if (!state->codec) return 0;
    x265_picture_init(&p, &state->input);
    auto *y = state->yuv.data();
    state->input.planes[0] = y;
    state->input.planes[1] = y + width * height;
    state->input.planes[2] = y + width * height * 5 / 4;
    state->input.stride[0] = width;
    state->input.stride[1] = state->input.stride[2] = width / 2;
    return reinterpret_cast<jlong>(state.release());
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_cc_iccmc_epass_cast_SoftwareEncoder_frame(JNIEnv *env, jclass, jlong handle,
                                               jobject rgba, jint rowStride, jint pixelStride) {
    auto *s = reinterpret_cast<Encoder *>(handle);
    auto *src = static_cast<const uint8_t *>(env->GetDirectBufferAddress(rgba));
    if (!s || !src || pixelStride != 4 || rowStride < width * 4 ||
        env->GetDirectBufferCapacity(rgba) < int64_t(height - 1) * rowStride + width * 4)
        return nullptr;
    auto *y = s->yuv.data(), *u = y + width * height, *v = u + width * height / 4;
    for (int j = 0; j < height; j++) {
        const uint8_t *px = src + int64_t(j) * rowStride;
        for (int i = 0; i < width; i++, px += 4) {
            const int r = px[0], g = px[1], b = px[2];
            *y++ = uint8_t(((66*r + 129*g + 25*b + 128) >> 8) + 16);
            if (!(j & 1) && !(i & 1)) {
                *u++ = uint8_t(((-38*r - 74*g + 112*b + 128) >> 8) + 128);
                *v++ = uint8_t(((112*r - 94*g - 18*b + 128) >> 8) + 128);
            }
        }
    }
    x265_nal *units;
    uint32_t count;
    s->input.pts = s->pts++;
    if (x265_encoder_encode(s->codec, &units, &count, &s->input, nullptr) < 0) return nullptr;
    size_t length = 0;
    for (uint32_t i = 0; i < count; i++) length += units[i].sizeBytes;
    if (length > 1024 * 1024) return nullptr;
    auto result = env->NewByteArray(static_cast<jsize>(length));
    if (!result) return nullptr;
    jsize pos = 0;
    for (uint32_t i = 0; i < count; i++) {
        env->SetByteArrayRegion(result, pos, units[i].sizeBytes, reinterpret_cast<jbyte *>(units[i].payload));
        pos += units[i].sizeBytes;
    }
    return result;
}

extern "C" JNIEXPORT void JNICALL
Java_cc_iccmc_epass_cast_SoftwareEncoder_close(JNIEnv *, jclass, jlong handle) {
    delete reinterpret_cast<Encoder *>(handle);
}
