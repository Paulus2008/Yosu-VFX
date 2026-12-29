#pragma once

extern "C" {
#include <libavutil/buffer.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixfmt.h>
}

struct AVCodec;

// Hardware video decoding devices (AVHWDeviceContext) of this machine:
// CUDA/NVDEC and D3D11VA on Windows, VideoToolbox on macOS, CUDA and VA-API
// on Linux; whichever the FFmpeg build and the driver offer, in this order.
// One device per process, created on first use and shared by all decoders.
namespace HardwareDecoding {

struct Choice {
    const AVCodec* codec = nullptr;       // the decoder that drives the hardware
    AVPixelFormat surface = AV_PIX_FMT_NONE; // format of its frames
    AVBufferRef* device = nullptr;        // borrowed; av_buffer_ref() to keep
    const char* name = "";
    explicit operator bool() const { return codec != nullptr; }
};

// A decoder for `codecId` on the first usable device; empty if none. Whether
// the hardware takes the stream's profile shows when its first frame is
// decoded (VideoStreamDecoder falls back to software then).
Choice choose(int codecId);
// One whose hardware also scales the pictures down (option "resize", NVDEC:
// H.264, HEVC, AV1), so only the small ones leave the GPU; empty if none.
Choice chooseScaling(int codecId);

} // namespace HardwareDecoding
