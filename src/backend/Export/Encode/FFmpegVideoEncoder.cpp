#include "FFmpegVideoEncoder.h"

#include "CudaFrameImport.h"
#include "FFmpegAudioTrack.h"
#include "FFmpegCaptionStream.h"
#include "MxfChannelLabels.h"
#include "backend/Memory/MemoryTierManager.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/mathematics.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QObject>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <thread>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace {

QString ffmpegError(int errorCode) {
    char message[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(errorCode, message, sizeof(message));
    return QString::fromLocal8Bit(message);
}

// Everything FFmpeg needs to know about one export codec. Derived from the
// normalized ExportFormat only; there is no way to pass a pixel format in.
struct CodecSetup {
    const char* encoderName = nullptr;
    const char* containerName = nullptr;
    AVPixelFormat pixelFormat = AV_PIX_FMT_NONE;
    bool rgb = false;
    // Private encoder options (name, value).
    std::vector<std::pair<const char*, const char*>> options;
    // Delivery codecs: long GOP, and options are tuning hints that an
    // encoder (or driver version) may not know.
    bool delivery = false;
    // Target bit rate per pixel and frame (see EncoderCandidate); 0 = none.
    double bitsPerPixel = 0.0;
};

// --- Delivery encoders (H.264, HEVC, AV1) ---------------------------------------

struct EncoderCandidate {
    const char* name;
    const char* label;
    bool hardware;
    // Quality-oriented constant-quality settings.
    std::vector<std::pair<const char*, const char*>> options;
    // Encoders without a constant-quality mode (OpenH264) get a target bit
    // rate of bitsPerPixel * width * height * frames per second; 0 = none.
    double bitsPerPixel = 0.0;
};

std::vector<EncoderCandidate> candidatesFor(ExportCodec codec) {
    // Hardware first (fast, driver-dependent), then software.
    if (codec == ExportCodec::H264) {
        // High profile, 8-bit 4:2:0: what every player and browser decodes.
        return {
            {"h264_nvenc", "NVIDIA NVENC", true,
             {{"preset", "p6"}, {"tune", "hq"}, {"profile", "high"}, {"rc", "vbr"}, {"cq", "19"}}},
            {"h264_amf", "AMD AMF", true,
             {{"quality", "quality"}, {"profile", "high"}, {"rc", "cqp"}, {"qp_i", "18"},
              {"qp_p", "20"}, {"qp_b", "22"}}},
            {"h264_qsv", "Intel Quick Sync", true,
             {{"preset", "slower"}, {"profile", "high"}, {"global_quality", "20"}}},
            {"h264_mf", "Windows Media Foundation", true,
             {{"rate_control", "quality"}, {"quality", "80"}, {"hw_encoding", "1"}}},
            // Constant quality only on Apple Silicon: a bit rate works on every Mac.
            {"h264_videotoolbox", "Apple VideoToolbox", true, {{"profile", "high"}}, 0.2},
            // Cisco's OpenH264: software, everywhere; constrained to a bit rate.
            {"libopenh264", "OpenH264 (software)", false,
             {{"profile", "high"}, {"rc_mode", "quality"}, {"allow_skip_frames", "0"}}, 0.2},
        };
    }
    if (codec == ExportCodec::HEVC) {
        return {
            {"hevc_nvenc", "NVIDIA NVENC", true,
             {{"preset", "p6"}, {"tune", "hq"}, {"rc", "vbr"}, {"cq", "19"}}},
            {"hevc_amf", "AMD AMF", true,
             {{"quality", "quality"}, {"rc", "cqp"}, {"vbaq", "0"}, {"qp_i", "18"}, {"qp_p", "20"}}},
            {"hevc_qsv", "Intel Quick Sync", true, {{"preset", "slower"}, {"global_quality", "20"}}},
            {"hevc_mf", "Windows Media Foundation", true,
             {{"rate_control", "quality"}, {"quality", "80"}, {"hw_encoding", "1"}}},
            {"hevc_videotoolbox", "Apple VideoToolbox", true, {}, 0.12},
        };
    }
    if (codec == ExportCodec::AV1) {
        return {
            {"av1_nvenc", "NVIDIA NVENC", true,
             {{"preset", "p6"}, {"tune", "hq"}, {"rc", "vbr"}, {"cq", "24"}}},
            {"av1_amf", "AMD AMF", true,
             {{"quality", "quality"}, {"rc", "cqp"}, {"qp_i", "80"}, {"qp_p", "90"}}},
            {"av1_qsv", "Intel Quick Sync", true, {{"preset", "slower"}, {"global_quality", "24"}}},
            // No av1_mf: NVIDIA's AV1 MFT ignores the frame size (writes 1920x1088)
            // and Media Foundation offers 8 bit only; SVT-AV1 covers software AV1.
            {"libsvtav1", "SVT-AV1 (software)", false, {{"preset", "7"}, {"crf", "24"}}},
        };
    }
    if (codec == ExportCodec::AV1Lossless) {
        // The more it does at once the more pictures it holds: 5 GB at 4K with all threads,
        // 1 GB with two. The file is the same.
        constexpr std::uint64_t Plenty = std::uint64_t(32) << 30;
        const char* const how = MemoryTierManager::freeHostMemory() < Plenty ? "lossless=1:lp=2" : "lossless=1";
        return {{"libsvtav1", "SVT-AV1 (software)", false, {{"preset", "8"}, {"svtav1-params", how}}}};
    }
    return {};
}

std::vector<AVPixelFormat> pixelFormatsFor(int bitDepth) {
    // Hardware encoders take semi-planar surfaces, software ones planar.
    return bitDepth > 8 ? std::vector<AVPixelFormat>{AV_PIX_FMT_P010LE, AV_PIX_FMT_YUV420P10LE}
                        : std::vector<AVPixelFormat>{AV_PIX_FMT_NV12, AV_PIX_FMT_YUV420P};
}

void applyOptions(AVCodecContext* context,
                  const std::vector<std::pair<const char*, const char*>>& options) {
    for (const auto& [name, value] : options) {
        // Tuning hints: an option this encoder build does not know is skipped.
        av_opt_set(context->priv_data, name, value, 0);
    }
}

// Opens `candidate` with `pixelFormat` at a representative size: the only
// reliable way to know whether the driver and GPU can encode it.
bool canOpen(const EncoderCandidate& candidate, AVPixelFormat pixelFormat) {
    const AVCodec* codec = avcodec_find_encoder_by_name(candidate.name);
    if (!codec) {
        return false;
    }
    AVCodecContext* context = avcodec_alloc_context3(codec);
    if (!context) {
        return false;
    }
    context->width = 1920;
    context->height = 1080;
    context->time_base = AVRational{1, 24};
    context->framerate = AVRational{24, 1};
    context->pix_fmt = pixelFormat;
    context->gop_size = 48;
    if (candidate.bitsPerPixel > 0.0) {
        context->bit_rate = static_cast<std::int64_t>(candidate.bitsPerPixel * 1920 * 1080 * 24);
    }
    applyOptions(context, candidate.options);
    const int previousLevel = av_log_get_level();
    av_log_set_level(AV_LOG_QUIET);
    const int openResult = avcodec_open2(context, codec, nullptr);
    const bool opened = openResult >= 0;
    av_log_set_level(previousLevel);
    if (std::getenv("FX_EXPORT_DIAG")) {
        char text[128] = {};
        av_strerror(openResult, text, sizeof(text));
        std::fprintf(stderr, "probe %s %s: %s\n", candidate.name,
                     av_get_pix_fmt_name(pixelFormat), opened ? "ok" : text);
    }
    avcodec_free_context(&context);
    return opened;
}

struct SelectedEncoder {
    ExportEncoderChoice choice;
    const char* name = nullptr;
    AVPixelFormat pixelFormat = AV_PIX_FMT_NONE;
    std::vector<std::pair<const char*, const char*>> options;
    double bitsPerPixel = 0.0;
};

SelectedEncoder selectDeliveryEncoder(ExportCodec codec, int bitDepth) {
    static QMutex mutex;
    static QHash<QString, SelectedEncoder> cache;
    const QString key = QStringLiteral("%1/%2").arg(static_cast<int>(codec)).arg(bitDepth);
    QMutexLocker locker(&mutex);
    const auto cached = cache.constFind(key);
    if (cached != cache.cend()) {
        return cached.value();
    }
    SelectedEncoder selected;
    // FX_EXPORT_DISABLE_ENCODERS=hevc_nvenc,av1_nvenc,... hides encoders (tests of
    // the fallbacks, or to work around a broken driver).
    const QStringList disabled = qEnvironmentVariable("FX_EXPORT_DISABLE_ENCODERS")
                                     .split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const EncoderCandidate& candidate : candidatesFor(codec)) {
        if (disabled.contains(QString::fromLatin1(candidate.name))) {
            continue;
        }
        for (AVPixelFormat pixelFormat : pixelFormatsFor(bitDepth)) {
            if (canOpen(candidate, pixelFormat)) {
                selected.name = candidate.name;
                selected.choice.encoderName = QString::fromLatin1(candidate.name);
                selected.choice.label = QString::fromLatin1(candidate.label);
                selected.choice.hardware = candidate.hardware;
                selected.pixelFormat = pixelFormat;
                selected.options = candidate.options;
                selected.bitsPerPixel = candidate.bitsPerPixel;
                break;
            }
        }
        if (selected.choice.available()) {
            break;
        }
    }
    if (!selected.choice.available()) {
        const QString codecLabel = exportCodecSpec(codec).label;
        selected.choice.reason = codec == ExportCodec::HEVC
            ? QObject::tr("No %1 %2-bit encoder works on this machine. HEVC needs a "
                          "hardware encoder (NVIDIA NVENC, AMD AMF, Intel Quick Sync) with a "
                          "current driver; there is no software HEVC encoder in this build.")
                  .arg(codecLabel).arg(bitDepth)
            : QObject::tr("No %1 %2-bit encoder works on this machine.")
                  .arg(codecLabel).arg(bitDepth);
    }
    // Only successes are kept: a failed probe (e.g. a busy or updating driver)
    // is retried the next time.
    if (selected.choice.available()) {
        cache.insert(key, selected);
    }
    return selected;
}

// The layout of `format` for the renderer (export_pack.comp).
std::optional<ExportPixelLayout> layoutOf(AVPixelFormat format) {
    const AVPixFmtDescriptor* description = av_pix_fmt_desc_get(format);
    if (!description) {
        return std::nullopt;
    }
    ExportPixelLayout layout;
    if (format == AV_PIX_FMT_BGRA || format == AV_PIX_FMT_BGR0) {
        layout.model = ExportPixelLayout::Model::Bgra;
        return layout;
    }
    layout.model = (description->flags & AV_PIX_FMT_FLAG_RGB) != 0 ? ExportPixelLayout::Model::Gbr
                                                                  : ExportPixelLayout::Model::Yuv;
    layout.bits = description->comp[0].depth;
    layout.sampleShift = description->comp[0].shift;
    layout.chromaShiftX = description->log2_chroma_w;
    layout.chromaShiftY = description->log2_chroma_h;
    layout.interleavedChroma = av_pix_fmt_count_planes(format) == 2;
    layout.alpha = (description->flags & AV_PIX_FMT_FLAG_ALPHA) != 0;
    return layout;
}

// What a stream says of `signal`. SDR of any curve is tagged as BT.709 video: that is
// what players and platforms take it for.
AVColorPrimaries primariesTag(const VideoSignal& signal) {
    switch (signal.primaries) {
    case SignalPrimaries::Rec709: return AVCOL_PRI_BT709;
    case SignalPrimaries::P3D65: return AVCOL_PRI_SMPTE432;
    case SignalPrimaries::Rec2020: return AVCOL_PRI_BT2020;
    case SignalPrimaries::AcesAp1:
    case SignalPrimaries::AcesAp0: break;
    }
    return AVCOL_PRI_UNSPECIFIED;
}

AVColorTransferCharacteristic transferTag(const VideoSignal& signal) {
    switch (signal.transfer) {
    case SignalTransfer::Gamma24:
    case SignalTransfer::Srgb: return AVCOL_TRC_BT709;
    case SignalTransfer::Gamma26: return AVCOL_TRC_SMPTE428;
    case SignalTransfer::Pq: return AVCOL_TRC_SMPTE2084;
    case SignalTransfer::Hlg: return AVCOL_TRC_ARIB_STD_B67;
    case SignalTransfer::Linear: return AVCOL_TRC_LINEAR;
    case SignalTransfer::AcesCct: break;
    }
    return AVCOL_TRC_UNSPECIFIED;
}

// Threads of the software encoders with fixed formats: slices of one frame,
// so no frame waits in the encoder and memory does not grow with them.
int encoderThreads() {
    return std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, 16);
}

bool codecSetup(const ExportFormat& format, CodecSetup* setup, QString* error) {
    setup->containerName = format.container == QStringLiteral("mkv") ? "matroska"
                         : format.container == QStringLiteral("mov") ? "mov"
                         : format.container == QStringLiteral("mxf") ? "mxf"
                                                                     : "mp4";
    const char* profile = exportCodecSpec(format.codec).profile;
    switch (format.codec) {
    case ExportCodec::ProRes422Proxy:
    case ExportCodec::ProRes422LT:
    case ExportCodec::ProRes422:
    case ExportCodec::ProRes422HQ:
        setup->encoderName = "prores_ks";
        setup->pixelFormat = AV_PIX_FMT_YUV422P10LE;
        setup->options = {{"profile", profile}, {"vendor", "apl0"}};
        return true;
    case ExportCodec::ProRes4444:
    case ExportCodec::ProRes4444XQ:
        setup->encoderName = "prores_ks";
        // prores_ks takes 10-bit samples; with alpha the fourth plane is
        // written with 16-bit alpha (the profile's maximum).
        setup->pixelFormat = format.alpha ? AV_PIX_FMT_YUVA444P10LE : AV_PIX_FMT_YUV444P10LE;
        setup->options = {{"profile", profile}, {"vendor", "apl0"},
                          {"alpha_bits", format.alpha ? "16" : "0"}};
        return true;
    case ExportCodec::DNxHRLB:
    case ExportCodec::DNxHRSQ:
    case ExportCodec::DNxHRHQ:
    case ExportCodec::DNxHRHQX:
    case ExportCodec::DNxHR444:
        setup->encoderName = "dnxhd";
        setup->pixelFormat = format.codec == ExportCodec::DNxHR444 ? AV_PIX_FMT_YUV444P10LE
                             : format.bitDepth > 8                 ? AV_PIX_FMT_YUV422P10LE
                                                                   : AV_PIX_FMT_YUV422P;
        setup->options = {{"profile", profile}};
        return true;
    case ExportCodec::FFV1:
        setup->encoderName = "ffv1";
        setup->rgb = true;
        if (format.alpha) {
            setup->pixelFormat = format.bitDepth == 16 ? AV_PIX_FMT_GBRAP16LE
                : format.bitDepth == 12               ? AV_PIX_FMT_GBRAP12LE
                : format.bitDepth == 10               ? AV_PIX_FMT_GBRAP10LE
                                                      : AV_PIX_FMT_BGRA;
        } else {
            setup->pixelFormat = format.bitDepth == 16 ? AV_PIX_FMT_GBRP16LE
                : format.bitDepth == 12               ? AV_PIX_FMT_GBRP12LE
                : format.bitDepth == 10               ? AV_PIX_FMT_GBRP10LE
                                                      : AV_PIX_FMT_BGR0;
        }
        setup->options = {{"level", "3"}, {"slicecrc", "1"}};
        return true;
    case ExportCodec::OpenExr:
        *error = QObject::tr("FFmpeg does not write %1.").arg(exportCodecSpec(format.codec).label);
        return false;
    case ExportCodec::H264:
    case ExportCodec::HEVC:
    case ExportCodec::AV1:
    case ExportCodec::AV1Lossless: {
        const SelectedEncoder selected = selectDeliveryEncoder(format.codec, format.bitDepth);
        if (!selected.choice.available()) {
            *error = selected.choice.reason;
            return false;
        }
        setup->encoderName = selected.name;
        setup->pixelFormat = selected.pixelFormat;
        setup->options = selected.options;
        setup->delivery = true;
        setup->bitsPerPixel = selected.bitsPerPixel;
        return true;
    }
    }
    *error = QObject::tr("Unknown export codec.");
    return false;
}

} // namespace

namespace {

FFmpegAudioSettings audioSettings(const ExportAudio& audio) {
    FFmpegAudioSettings settings;
    settings.layout = audio.layout;
    const int channels = speakerCount(audio.layout);
    const bool stereo = channels <= 2;
    switch (audio.codec) {
    case ExportAudioCodec::Pcm24:
        settings.encoderName = "pcm_s24le";
        settings.bitDepth = 24;
        return settings;
    case ExportAudioCodec::PcmFloat:
        settings.encoderName = "pcm_f32le";
        settings.bitDepth = 32;
        return settings;
    case ExportAudioCodec::Aac:
        settings.encoderName = "aac";
        settings.bitRate = channels * (stereo ? 160000 : 128000);
        break;
    case ExportAudioCodec::Ac3:
    case ExportAudioCodec::Eac3:
        settings.encoderName = audio.codec == ExportAudioCodec::Ac3 ? "ac3" : "eac3";
        settings.bitRate = stereo ? 256000 : 640000;
        break;
    case ExportAudioCodec::Opus:
        settings.encoderName = "libopus";
        settings.bitRate = channels * 96000;
        break;
    }
    settings.bitDepth = 0;
    return settings;
}

} // namespace

class FFmpegVideoEncoder::Impl final {
public:
    ~Impl() {
        release();
    }

    bool open(const QString& path, const ExportFormat& requested, const FrameRate& frameRate,
              bool includeAudio, QString* error) {
        if (format_) {
            *error = QObject::tr("The export encoder has already been opened.");
            return false;
        }
        const ExportFormat format = requested.normalized();
        CodecSetup setup;
        if (!codecSetup(format, &setup, error)) {
            return false;
        }
        if (!frameRate.isValid() || frameRate.num > INT32_MAX || frameRate.den > INT32_MAX) {
            *error = QObject::tr("The export frame rate is invalid.");
            return false;
        }
        label_ = exportCodecSpec(format.codec).label;
        path_ = path;

        const QByteArray encodedPath = path.toUtf8();
        int result = avformat_alloc_output_context2(
            &format_, nullptr, setup.containerName, encodedPath.constData());
        if (result < 0 || !format_) {
            *error = QObject::tr("Could not create the %1 output container: %2")
                         .arg(QString::fromLatin1(setup.containerName), ffmpegError(result));
            release();
            return false;
        }

        const AVCodec* videoCodec = avcodec_find_encoder_by_name(setup.encoderName);
        if (!videoCodec) {
            *error = QObject::tr("FFmpeg's %1 encoder (%2) is unavailable.")
                         .arg(label_, QString::fromLatin1(setup.encoderName));
            release();
            return false;
        }
        videoCodec_ = avcodec_alloc_context3(videoCodec);
        if (!videoCodec_) {
            *error = QObject::tr("Could not allocate the %1 encoder.").arg(label_);
            release();
            return false;
        }
        videoCodec_->width = format.resolution.width();
        videoCodec_->height = format.resolution.height();
        videoCodec_->time_base = AVRational{static_cast<int>(frameRate.den),
                                            static_cast<int>(frameRate.num)};
        videoCodec_->framerate = AVRational{static_cast<int>(frameRate.num),
                                            static_cast<int>(frameRate.den)};
        videoCodec_->pix_fmt = setup.pixelFormat;
        if (deviceId_ && std::string_view(setup.encoderName).find("_nvenc") != std::string_view::npos) {
            QString reason;
            import_ = CudaFrameImport::create(*deviceId_, format.resolution, setup.pixelFormat, &reason);
            if (import_) {
                videoCodec_->pix_fmt = AV_PIX_FMT_CUDA;
                videoCodec_->sw_pix_fmt = setup.pixelFormat;
                videoCodec_->hw_frames_ctx = av_buffer_ref(import_->frames());
            }
        }
        if (!import_) { // a CUDA surface has no depth of its own
            videoCodec_->bits_per_raw_sample = av_pix_fmt_desc_get(setup.pixelFormat)->comp[0].depth;
        }
        if (setup.delivery) {
            // Long GOP (about two seconds) and constant quality: the encoder's
            // rate control decides, no fixed bit rate.
            videoCodec_->gop_size = std::max(1, static_cast<int>(std::lround(
                                                    2.0 * frameRate.framesPerSecond())));
            videoCodec_->bit_rate = setup.bitsPerPixel > 0.0
                ? static_cast<std::int64_t>(setup.bitsPerPixel * format.resolution.width() *
                                            format.resolution.height() *
                                            frameRate.framesPerSecond())
                : 0;
        } else {
            videoCodec_->gop_size = 1;
            videoCodec_->thread_count = encoderThreads();
            videoCodec_->thread_type = FF_THREAD_SLICE;
            if (format.codec == ExportCodec::FFV1 && format.resolution.width() >= 1280) {
                videoCodec_->slices = 24; // 4 by default: as many threads
            }
        }
        videoCodec_->color_primaries = primariesTag(delivery_.signal);
        videoCodec_->color_trc = transferTag(delivery_.signal);
        if (setup.rgb) {
            videoCodec_->colorspace = AVCOL_SPC_RGB;
            videoCodec_->color_range = AVCOL_RANGE_JPEG;
        } else {
            videoCodec_->colorspace = delivery_.signal.isWide() ? AVCOL_SPC_BT2020_NCL : AVCOL_SPC_BT709;
            videoCodec_->color_range = AVCOL_RANGE_MPEG;
        }
        if ((format_->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
            videoCodec_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        }
        if (setup.delivery) {
            applyOptions(videoCodec_, setup.options);
        }
        for (const auto& [name, value] : setup.delivery
                 ? std::vector<std::pair<const char*, const char*>>{} : setup.options) {
            result = av_opt_set(videoCodec_, name, value, AV_OPT_SEARCH_CHILDREN);
            if (result < 0) {
                *error = QObject::tr("Could not set %1=%2 for %3: %4")
                             .arg(QString::fromLatin1(name), QString::fromLatin1(value),
                                  label_, ffmpegError(result));
                release();
                return false;
            }
        }
        result = like_.isEmpty() ? avcodec_open2(videoCodec_, videoCodec, nullptr) : 0;
        if (result < 0) {
            *error = QObject::tr("Could not start the %1 encoder: %2")
                         .arg(label_, ffmpegError(result));
            release();
            return false;
        }

        videoStream_ = avformat_new_stream(format_, nullptr);
        videoFrame_ = av_frame_alloc();
        packet_ = av_packet_alloc();
        if (!videoStream_ || !videoFrame_ || !packet_) {
            *error = QObject::tr("Could not allocate the %1 output stream.").arg(label_);
            release();
            return false;
        }
        videoStream_->time_base = videoCodec_->time_base;
        videoStream_->avg_frame_rate = videoCodec_->framerate;
        videoStream_->r_frame_rate = videoCodec_->framerate;
        result = avcodec_parameters_from_context(videoStream_->codecpar, videoCodec_);
        if (result >= 0 && !like_.isEmpty()) {
            Input input;
            if (!input.open(like_, error)) {
                release();
                return false;
            }
            result = avcodec_parameters_copy(videoStream_->codecpar, input.stream->codecpar);
            videoStream_->codecpar->codec_tag = 0; // the muxer knows its own
            videoStream_->sample_aspect_ratio = input.stream->sample_aspect_ratio;
        }
        if (result >= 0 && format.codec == ExportCodec::HEVC && format.container != QStringLiteral("mkv")) {
            // 'hvc1' (parameter sets in the sample description): required by
            // Apple players, accepted everywhere else.
            videoStream_->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
        }
        if (result < 0) {
            *error = QObject::tr("Could not configure the %1 output stream: %2")
                         .arg(label_, ffmpegError(result));
            release();
            return false;
        }
        videoFrame_->format = setup.pixelFormat;
        videoFrame_->width = videoCodec_->width;
        videoFrame_->height = videoCodec_->height;
        videoFrame_->color_range = videoCodec_->color_range;
        videoFrame_->colorspace = videoCodec_->colorspace;
        videoFrame_->color_primaries = videoCodec_->color_primaries;
        videoFrame_->color_trc = videoCodec_->color_trc;
        result = av_frame_get_buffer(videoFrame_, 32);
        if (result < 0) {
            *error = QObject::tr("Could not allocate the export frame planes: %1")
                         .arg(ffmpegError(result));
            release();
            return false;
        }
        rgbOutput_ = setup.rgb;
        layout_ = layoutOf(setup.pixelFormat);
        if (layout_) {
            layout_->weights = delivery_.signal.weights();
        }
        if (!delivery_.timecode.isEmpty()) {
            // MOV and MP4 write a track of it, MXF its material package, MKV a tag.
            const QByteArray timecode = delivery_.timecode.toLatin1();
            av_dict_set(&videoStream_->metadata, "timecode", timecode.constData(), 0);
            av_dict_set(&format_->metadata, "timecode", timecode.constData(), 0);
        }
        // Quick Sync may keep reading host frames for as long as it likes.
        copyPlanes_ = std::string_view(setup.encoderName).find("_qsv") != std::string_view::npos;

        if (includeAudio && !audio_.open(format_, audioSettings(format.audio), error)) {
            release();
            return false;
        }
        if (!delivery_.captions.empty() && !captions_.open(format_, std::move(delivery_.captions), delivery_.language, videoFrame_->height, error)) {
            release();
            return false;
        }
        if ((format_->oformat->flags & AVFMT_NOFILE) == 0) {
            result = avio_open(&format_->pb, encodedPath.constData(), AVIO_FLAG_WRITE);
            if (result < 0) {
                *error = QObject::tr("Could not open the export file: %1")
                             .arg(ffmpegError(result));
                release();
                return false;
            }
        }
        if (includeAudio && format.container == QStringLiteral("mxf")) {
            mxfPath_ = path;
            audioLayout_ = format.audio.layout;
            av_dict_set(&format_->metadata, MxfLabelReserveKey, mxfLabelReserve().constData(), 0);
        }
        // The index in front: players and video platforms begin before they have the whole file.
        AVDictionary* options = nullptr;
        if (format.container == QStringLiteral("mp4") || format.container == QStringLiteral("mov")) {
            av_dict_set(&options, "movflags", "+faststart", 0);
        }
        result = avformat_write_header(format_, &options);
        av_dict_free(&options);
        if (result < 0) {
            *error = QObject::tr("Could not write the file header: %1")
                         .arg(ffmpegError(result));
            release();
            return false;
        }
        encoderName_ = QString::fromLatin1(setup.encoderName);
        pixelFormatName_ = QString::fromLatin1(av_get_pix_fmt_name(setup.pixelFormat));
        headerWritten_ = true;
        return true;
    }

    bool encodeVideoFrame(const QImage& image, qint64 frameIndex, QString* error) {
        if (!headerWritten_ || !videoCodec_ || !videoFrame_ || image.isNull()) {
            *error = QObject::tr("The export encoder is not ready for video frames.");
            return false;
        }
        // 8-bit sources stay 8 bit; everything deeper goes through 16 bit per
        // channel so 10/12/16-bit outputs get real precision.
        const bool deep = image.depth() > 32;
        const QImage source = image.convertToFormat(
            deep ? QImage::Format_RGBA64 : QImage::Format_RGBA8888);
        if (source.isNull() ||
            source.bytesPerLine() > std::numeric_limits<int>::max()) {
            *error = QObject::tr("The rendered export frame has an invalid row stride.");
            return false;
        }
        int result = av_frame_make_writable(videoFrame_);
        if (result < 0) {
            *error = QObject::tr("The export frame planes are not writable: %1")
                         .arg(ffmpegError(result));
            return false;
        }
        const AVPixelFormat sourceFormat = deep ? AV_PIX_FMT_RGBA64LE : AV_PIX_FMT_RGBA;
        if (sourceFormat != scalerSourceFormat_ || source.size() != scalerSourceSize_) {
            sws_freeContext(scaler_);
            scaler_ = sws_getContext(
                source.width(), source.height(), sourceFormat,
                videoFrame_->width, videoFrame_->height,
                static_cast<AVPixelFormat>(videoFrame_->format),
                SWS_BICUBIC | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INT,
                nullptr, nullptr, nullptr);
            if (!scaler_) {
                *error = QObject::tr("Could not convert the rendered frame to %1.")
                             .arg(pixelFormatName_);
                return false;
            }
            if (!rgbOutput_) {
                // Limited range in the matrix the stream is tagged with (swscale
                // defaults to BT.601).
                const int* coefficients = sws_getCoefficients(delivery_.signal.isWide() ? SWS_CS_BT2020 : SWS_CS_ITU709);
                sws_setColorspaceDetails(scaler_, coefficients, 1, coefficients, 0,
                                         0, 1 << 16, 1 << 16);
            }
            scalerSourceFormat_ = sourceFormat;
            scalerSourceSize_ = source.size();
        }
        const std::uint8_t* sourceData[] = {source.constBits(), nullptr, nullptr, nullptr};
        const int sourceStride[] = {static_cast<int>(source.bytesPerLine()), 0, 0, 0};
        const int convertedRows = sws_scale(
            scaler_, sourceData, sourceStride, 0, source.height(),
            videoFrame_->data, videoFrame_->linesize);
        if (convertedRows != videoFrame_->height) {
            *error = QObject::tr("FFmpeg could not convert the complete export frame.");
            return false;
        }
        if (!import_) {
            return sendFrame(videoFrame_, frameIndex, error);
        }
        AVFrame* surface = av_frame_alloc();
        const bool sent = surface && av_hwframe_get_buffer(import_->frames(), surface, 0) >= 0 &&
                          av_hwframe_transfer_data(surface, videoFrame_, 0) >= 0;
        if (!sent) {
            *error = QObject::tr("Could not hand a rendered frame to NVENC.");
        }
        const bool written = sent && sendFrame(surface, frameIndex, error);
        av_frame_free(&surface);
        return written;
    }

    bool encodePlanes(const ExportPlanes& planes, qint64 frameIndex, std::function<void()> release,
                      QString* error) {
        // Owned by the frame's buffer: runs when the last reference goes.
        auto* done = new std::function<void()>(std::move(release));
        const auto free = [](void* opaque, std::uint8_t*) {
            auto* callback = static_cast<std::function<void()>*>(opaque);
            (*callback)();
            delete callback;
        };
        AVFrame* frame = av_frame_alloc();
        bool ready = headerWritten_ && frame && layout_;
        if (ready && !import_) {
            frame->buf[0] = av_buffer_create(const_cast<std::uint8_t*>(planes.data),
                                             static_cast<std::size_t>(planes.planes.bytes), free, done,
                                             AV_BUFFER_FLAG_READONLY);
        }
        if (!frame || !frame->buf[0]) {
            ready = ready && import_ && import_->copy(planes, frame, error);
            free(done, nullptr);
        } else {
            for (std::size_t plane = 0; plane < 4 && planes.planes.stride[plane] > 0; ++plane) {
                frame->data[plane] = const_cast<std::uint8_t*>(planes.data) + planes.planes.offset[plane];
                frame->linesize[plane] = planes.planes.stride[plane];
            }
            frame->format = videoFrame_->format;
            frame->width = videoFrame_->width;
            frame->height = videoFrame_->height;
            if (copyPlanes_) {
                ready = av_frame_make_writable(videoFrame_) >= 0 && av_frame_copy(videoFrame_, frame) >= 0;
            }
        }
        if (!ready && error->isEmpty()) {
            *error = QObject::tr("The export encoder is not ready for video frames.");
        }
        const bool written = ready && sendFrame(copyPlanes_ ? videoFrame_ : frame, frameIndex, error);
        av_frame_free(&frame);
        return written;
    }

    void shareDevice(const CudaFrameImport::DeviceId& uuid) { deviceId_ = uuid; }
    void setDelivery(ExportDelivery delivery) { delivery_ = std::move(delivery); }
    void setPictures(const QString& like) { like_ = like; }
    bool appendPictures(const QString& path, qint64 first, const std::function<bool(qint64, QString*)>& before, qint64* pictures, QString* error) {
        Input input;
        *pictures = 0;
        if (!headerWritten_ || like_.isEmpty()) {
            return false;
        }
        if (!input.open(path, error)) {
            *pictures = -1;
            return false;
        }
        const AVCodecParameters* own = videoStream_->codecpar;
        const AVCodecParameters* its = input.stream->codecpar;
        if (own->codec_id != its->codec_id || own->width != its->width || own->height != its->height || own->extradata_size != its->extradata_size ||
            (own->extradata_size > 0 && std::memcmp(own->extradata, its->extradata, static_cast<std::size_t>(own->extradata_size)) != 0)) {
            *error = QObject::tr("The parts of the export were not made by the same encoder: %1").arg(path);
            return false;
        }
        // In frames, whatever the container counts in.
        const auto frameOf = [&](std::int64_t time) {
            return time == AV_NOPTS_VALUE ? time : first + av_rescale_q_rnd(time, input.stream->time_base, videoCodec_->time_base, AV_ROUND_NEAR_INF);
        };
        qint64 packets = 0;
        int result = 0;
        while ((result = av_read_frame(input.format, packet_)) >= 0) {
            if (packet_->stream_index != input.stream->index) {
                av_packet_unref(packet_);
                continue;
            }
            packet_->pts = frameOf(packet_->pts);
            packet_->dts = frameOf(packet_->dts);
            packet_->duration = 1;
            packet_->pos = -1;
            av_packet_rescale_ts(packet_, videoCodec_->time_base, videoStream_->time_base);
            packet_->stream_index = videoStream_->index;
            if (!before(++packets, error) || (packet_->dts != AV_NOPTS_VALUE && !captions_.writeUntil(static_cast<double>(packet_->dts) * av_q2d(videoStream_->time_base), error))) {
                av_packet_unref(packet_);
                return false;
            }
            result = av_interleaved_write_frame(format_, packet_);
            av_packet_unref(packet_);
            if (result < 0) {
                *error = QObject::tr("Could not write an encoded packet: %1").arg(ffmpegError(result));
                return false;
            }
        }
        *pictures = result == AVERROR_EOF ? packets : -1;
        if (result != AVERROR_EOF) {
            *error = QObject::tr("Could not write an encoded packet: %1").arg(ffmpegError(result));
            return false;
        }
        return true;
    }
    std::optional<ExportPixelLayout> pixelLayout() const { return layout_; }
    bool readsDeviceMemory() const { return import_ != nullptr; }
    int heldFrames() const {
        return videoCodec_ && videoCodec_->active_thread_type == FF_THREAD_FRAME ? videoCodec_->thread_count + 1
                                                                                 : 0;
    }

    bool encodeAudioSamples(const float* samples, qint64 sampleCount, QString* error) {
        return audio_.write(samples, sampleCount, error);
    }

    bool finish(QString* error) {
        if (!headerWritten_ || finished_) {
            *error = QObject::tr("The export encoder cannot finalize this output.");
            return false;
        }
        if ((like_.isEmpty() && !writeFrame(videoCodec_, videoStream_, nullptr, error)) || !audio_.finish(error) || !captions_.finish(error)) {
            release();
            return false;
        }
        const int result = av_write_trailer(format_);
        if (result < 0) {
            *error = QObject::tr("Could not finalize the export file: %1")
                         .arg(ffmpegError(result));
            release();
            return false;
        }
        finished_ = true;
        release();
        return mxfPath_.isEmpty() || writeMxfChannelLabels(mxfPath_, audioLayout_, error);
    }

    void discard() {
        release();
        // A file that already existed stays if it was never opened.
        if (!path_.isEmpty() && (!encoderName_.isEmpty() || QFileInfo(path_).size() == 0)) {
            QFile::remove(path_);
        }
    }

    QString encoderName_;
    QString pixelFormatName_;

    static bool isReadable(const QString& path, QString* error) { return Input().open(path, error); }

private:
    // A file to copy the pictures of.
    struct Input {
        AVFormatContext* format = nullptr;
        AVStream* stream = nullptr;
        ~Input() { avformat_close_input(&format); }
        bool open(const QString& path, QString* error) {
            int result = avformat_open_input(&format, path.toUtf8().constData(), nullptr, nullptr);
            result = result < 0 ? result : avformat_find_stream_info(format, nullptr);
            result = result < 0 ? result : av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
            if (result < 0) {
                *error = QObject::tr("Could not read %1: %2").arg(path, ffmpegError(result));
                return false;
            }
            stream = format->streams[result];
            return true;
        }
    };

    bool sendFrame(AVFrame* frame, qint64 frameIndex, QString* error) {
        frame->pts = frameIndex;
        // Without a duration the MOV muxer ends the edit list at the last
        // frame's start, and players drop that frame.
        frame->duration = 1;
        frame->color_range = videoCodec_->color_range;
        frame->colorspace = videoCodec_->colorspace;
        frame->color_primaries = videoCodec_->color_primaries;
        frame->color_trc = videoCodec_->color_trc;
        return writeFrame(videoCodec_, videoStream_, frame, error);
    }

    bool writeFrame(AVCodecContext* codec, AVStream* stream, AVFrame* frame,
                    QString* error) {
        int result = avcodec_send_frame(codec, frame);
        if (result < 0 && result != AVERROR_EOF) {
            *error = QObject::tr("FFmpeg rejected an export frame: %1")
                         .arg(ffmpegError(result));
            return false;
        }
        while ((result = avcodec_receive_packet(codec, packet_)) >= 0) {
            if (packet_->duration == 0 && codec->codec_type == AVMEDIA_TYPE_VIDEO) {
                packet_->duration = 1;
            }
            av_packet_rescale_ts(packet_, codec->time_base, stream->time_base);
            packet_->stream_index = stream->index;
            if (!captions_.writeUntil(static_cast<double>(packet_->dts) * av_q2d(stream->time_base), error)) {
                return false;
            }
            result = av_interleaved_write_frame(format_, packet_);
            av_packet_unref(packet_);
            if (result < 0) {
                *error = QObject::tr("Could not write an encoded packet: %1")
                             .arg(ffmpegError(result));
                return false;
            }
        }
        av_packet_unref(packet_);
        if (result != AVERROR(EAGAIN) && result != AVERROR_EOF) {
            *error = QObject::tr("Could not retrieve an encoded export packet: %1")
                         .arg(ffmpegError(result));
            return false;
        }
        return true;
    }

    void release() {
        sws_freeContext(scaler_);
        scaler_ = nullptr;
        scalerSourceFormat_ = AV_PIX_FMT_NONE;
        scalerSourceSize_ = {};
        av_packet_free(&packet_);
        av_frame_free(&videoFrame_);
        avcodec_free_context(&videoCodec_);
        import_.reset();
        layout_.reset();
        audio_.close();
        captions_ = {};
        if (format_ && format_->pb &&
            (format_->oformat->flags & AVFMT_NOFILE) == 0) {
            avio_closep(&format_->pb);
        }
        if (format_) {
            avformat_free_context(format_);
            format_ = nullptr;
        }
        videoStream_ = nullptr;
        headerWritten_ = false;
    }

    AVFormatContext* format_ = nullptr;
    AVCodecContext* videoCodec_ = nullptr;
    AVStream* videoStream_ = nullptr;
    FFmpegAudioTrack audio_;
    FFmpegCaptionStream captions_;
    QString mxfPath_; // of an MXF file with audio, to be labelled
    SpeakerLayout audioLayout_ = SpeakerLayout::Stereo;
    AVFrame* videoFrame_ = nullptr;
    AVPacket* packet_ = nullptr;
    ExportDelivery delivery_;
    std::optional<CudaFrameImport::DeviceId> deviceId_;
    std::unique_ptr<CudaFrameImport> import_; // NVENC on the GPU that renders
    std::optional<ExportPixelLayout> layout_;
    bool copyPlanes_ = false;
    SwsContext* scaler_ = nullptr;
    AVPixelFormat scalerSourceFormat_ = AV_PIX_FMT_NONE;
    QSize scalerSourceSize_;
    QString label_;
    QString path_;
    QString like_; // setPictures()
    bool rgbOutput_ = false;
    bool headerWritten_ = false;
    bool finished_ = false;
};

FFmpegVideoEncoder::FFmpegVideoEncoder()
    : impl_(std::make_unique<Impl>()) {}

FFmpegVideoEncoder::~FFmpegVideoEncoder() = default;

bool FFmpegVideoEncoder::open(const QString& path, const ExportFormat& format,
                              const FrameRate& frameRate, bool includeAudio,
                              QString* error) {
    return impl_->open(path, format, frameRate, includeAudio, error);
}

bool FFmpegVideoEncoder::encodeVideoFrame(const QImage& image, qint64 frameIndex,
                                          QString* error) {
    return impl_->encodeVideoFrame(image, frameIndex, error);
}

void FFmpegVideoEncoder::setPictures(const QString& like) { impl_->setPictures(like); }
bool FFmpegVideoEncoder::appendPictures(const QString& path, qint64 first, const std::function<bool(qint64, QString*)>& before, qint64* pictures, QString* error) {
    return impl_->appendPictures(path, first, before, pictures, error);
}
bool FFmpegVideoEncoder::isReadable(const QString& path, QString* error) { return Impl::isReadable(path, error); }
void FFmpegVideoEncoder::shareDevice(const std::array<std::uint8_t, 16>& uuid) { impl_->shareDevice(uuid); }

void FFmpegVideoEncoder::setDelivery(ExportDelivery delivery) { impl_->setDelivery(std::move(delivery)); }

std::optional<ExportPixelLayout> FFmpegVideoEncoder::pixelLayout() const { return impl_->pixelLayout(); }

bool FFmpegVideoEncoder::readsDeviceMemory() const { return impl_->readsDeviceMemory(); }

int FFmpegVideoEncoder::heldFrames() const { return impl_->heldFrames(); }

bool FFmpegVideoEncoder::encodePlanes(const ExportPlanes& planes, qint64 frameIndex,
                                      std::function<void()> release, QString* error) {
    return impl_->encodePlanes(planes, frameIndex, std::move(release), error);
}

bool FFmpegVideoEncoder::encodeAudioSamples(const float* samples, qint64 sampleCount,
                                            QString* error) {
    return impl_->encodeAudioSamples(samples, sampleCount, error);
}

bool FFmpegVideoEncoder::finish(QString* error) {
    return impl_->finish(error);
}

void FFmpegVideoEncoder::discard() {
    impl_->discard();
}

ExportEncoderChoice FFmpegVideoEncoder::selectEncoder(const ExportFormat& requested) {
    const ExportFormat format = requested.normalized();
    const ExportCodecSpec& spec = exportCodecSpec(format.codec);
    if (!spec.runtimeEncoder) {
        ExportEncoderChoice choice;
        choice.encoderName = QStringLiteral("built-in");
        choice.label = QObject::tr("FFmpeg (software)");
        return choice;
    }
    return selectDeliveryEncoder(format.codec, format.bitDepth).choice;
}

QString FFmpegVideoEncoder::encoderName() const {
    return impl_->encoderName_;
}

QString FFmpegVideoEncoder::pixelFormatName() const {
    return impl_->pixelFormatName_;
}
