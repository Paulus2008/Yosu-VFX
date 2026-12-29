#include "HardwareDecoding.h"

#include "backend/RenderCore/Device/DriverGuard.h"

extern "C" {
#include <libavcodec/avcodec.h>
}

#include <QLoggingCategory>

#include <array>
#include <mutex>
#include <utility>

Q_LOGGING_CATEGORY(lcHardwareDecoding, "fx.video.decode")

namespace HardwareDecoding {
namespace {

constexpr std::array PreferredDevices{
#if defined(_WIN32)
    AV_HWDEVICE_TYPE_CUDA, AV_HWDEVICE_TYPE_D3D11VA
#elif defined(__APPLE__)
    AV_HWDEVICE_TYPE_VIDEOTOOLBOX
#else
    AV_HWDEVICE_TYPE_CUDA, AV_HWDEVICE_TYPE_VAAPI
#endif
};

// Created once; a device that fails is not tried again until the driver has crashed, which
// takes all of them. Lives as long as the process: decoder threads may still hold references
// at exit.
AVBufferRef* sharedDevice(std::size_t index) {
    static std::mutex mutex;
    static std::array<bool, PreferredDevices.size()> tried{};
    static std::array<AVBufferRef*, PreferredDevices.size()> devices{};
    static std::uint64_t generation = DriverGuard::instance().generation();
    const std::lock_guard<std::mutex> lock(mutex);
    if (const std::uint64_t now = DriverGuard::instance().generation(); now != generation) {
        generation = now;
        tried = {};
        for (AVBufferRef*& device : devices) {
            av_buffer_unref(&device); // decoders of the old one have references of their own
        }
    }
    if (!std::exchange(tried[index], true)) {
        const int previous = av_log_get_level();
        av_log_set_level(AV_LOG_FATAL); // a missing driver is not an error
        const int result = av_hwdevice_ctx_create(&devices[index], PreferredDevices[index], nullptr, nullptr, 0);
        av_log_set_level(previous);
        qCInfo(lcHardwareDecoding).nospace()
            << "Hardware decoding with " << av_hwdevice_get_type_name(PreferredDevices[index]) << ": "
            << (result >= 0 ? "available" : "not available");
    }
    return devices[index];
}

} // namespace

Choice choose(int codecId) {
    for (std::size_t index = 0; index < PreferredDevices.size(); ++index) {
        void* cursor = nullptr;
        while (const AVCodec* codec = av_codec_iterate(&cursor)) {
            if (codec->id != codecId || !av_codec_is_decoder(codec)) {
                continue;
            }
            for (int entry = 0; const AVCodecHWConfig* config = avcodec_get_hw_config(codec, entry); ++entry) {
                if (config->device_type != PreferredDevices[index] ||
                    !(config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) {
                    continue;
                }
                if (AVBufferRef* device = sharedDevice(index)) {
                    return {codec, config->pix_fmt, device, av_hwdevice_get_type_name(config->device_type)};
                }
            }
        }
    }
    return {};
}

Choice chooseScaling(int codecId) {
    const char* name = codecId == AV_CODEC_ID_H264   ? "h264_cuvid"
                       : codecId == AV_CODEC_ID_HEVC ? "hevc_cuvid"
                       : codecId == AV_CODEC_ID_AV1  ? "av1_cuvid"
                                                     : nullptr;
    const AVCodec* codec = name ? avcodec_find_decoder_by_name(name) : nullptr;
    for (std::size_t index = 0; codec && index < PreferredDevices.size(); ++index) {
        if (PreferredDevices[index] == AV_HWDEVICE_TYPE_CUDA) {
            if (AVBufferRef* device = sharedDevice(index)) {
                return {codec, AV_PIX_FMT_CUDA, device, "cuda, scaled"};
            }
        }
    }
    return {};
}

} // namespace HardwareDecoding
