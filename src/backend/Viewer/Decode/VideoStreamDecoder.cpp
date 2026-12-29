#include "VideoStreamDecoder.h"

#include "DecodedPicture.h"
#include "FrameMemory.h"
#include "FrameStream.h"
#include "HardwareDecoding.h"
#include "SequenceStream.h"
#include "backend/Proxy/ProxyFile.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/mathematics.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QLoggingCategory>

#include <algorithm>
#include <cstdlib>
#include <thread>

Q_LOGGING_CATEGORY(lcStreamDecoder, "fx.video.decode")

namespace {

// Frames ahead that are read through instead of seeking (a seek flushes the
// decoder), also when a keyframe lies in between.
constexpr std::int64_t ReadThroughFrames = 8;
// The same for streams without an index of their keyframes.
constexpr std::int64_t ReadThroughFramesUnindexed = 60;
constexpr int MaximumSeekAttempts = 5;
constexpr int MaximumBrokenPackets = 100;
constexpr int MaximumSoftwareThreads = 8;
constexpr AVRational Microseconds{1, 1000000};

QString text(const char* source) {
    return QCoreApplication::translate("VideoStreamDecoder", source);
}

QString ffmpegError(int code) {
    char message[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, message, sizeof(message));
    return QString::fromUtf8(message);
}

struct FrameDeleter {
    void operator()(AVFrame* frame) const { av_frame_free(&frame); }
};
using FramePointer = std::unique_ptr<AVFrame, FrameDeleter>;

// AVCodecContext::opaque of a session: frame memory and wanted surface.
struct CodecCallbacks {
    FrameMemory* memory = nullptr;
    AVPixelFormat surface = AV_PIX_FMT_NONE;

    static int getBuffer(AVCodecContext* context, AVFrame* frame, int flags) {
        return static_cast<CodecCallbacks*>(context->opaque)->memory->getBuffer(context, frame, flags);
    }

    // The hardware surface if it is offered (FFmpeg asks again without it when
    // the driver refuses the stream), else the first software format.
    static AVPixelFormat getFormat(AVCodecContext* context, const AVPixelFormat* formats) {
        const AVPixelFormat surface = static_cast<CodecCallbacks*>(context->opaque)->surface;
        AVPixelFormat software = AV_PIX_FMT_NONE;
        for (const AVPixelFormat* format = formats; *format != AV_PIX_FMT_NONE; ++format) {
            if (*format == surface) {
                return surface;
            }
            const AVPixFmtDescriptor* description = av_pix_fmt_desc_get(*format);
            if (software == AV_PIX_FMT_NONE && description && !(description->flags & AV_PIX_FMT_FLAG_HWACCEL)) {
                software = *format;
            }
        }
        return software;
    }
};

// A video file through FFmpeg.
class FileStream final : public FrameStream {
public:
    explicit FileStream(VideoStreamDecoder::Options options) : memory(std::move(options.allocator)), allowHardware(options.hardware), scale(options.scale) {
        callbacks.memory = &memory;
    }

    ~FileStream() override {
        sws_freeContext(conversion);
        av_packet_free(&packet);
        av_packet_free(&skipped);
        avcodec_free_context(&codec);
        avformat_close_input(&format);
    }

    AVStream* stream() const { return format->streams[streamIndex]; }
    qint64 toUs(std::int64_t timestamp) const {
        return av_rescale_q(timestamp - startTime, stream()->time_base, Microseconds);
    }
    std::int64_t toTimestamp(qint64 positionUs) const {
        return startTime + av_rescale_q(std::max<qint64>(0, positionUs), Microseconds, stream()->time_base);
    }

    bool open(const QString& path, QString* error) override {
        const QByteArray encodedPath = path.toUtf8();
        int result = avformat_open_input(&format, encodedPath.constData(), nullptr, nullptr);
        if (result >= 0) {
            result = avformat_find_stream_info(format, nullptr);
        }
        if (result < 0) {
            *error = text("Could not open video %1: %2").arg(path, ffmpegError(result));
            return false;
        }
        streamIndex = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (streamIndex < 0) {
            *error = text("%1 contains no decodable video stream.").arg(path);
            return false;
        }
        for (unsigned int index = 0; index < format->nb_streams; ++index) {
            if (static_cast<int>(index) != streamIndex) {
                format->streams[index]->discard = AVDISCARD_ALL; // no audio packets
            }
        }
        AVStream* video = stream();
        const AVCodecDescriptor* description = avcodec_descriptor_get(video->codecpar->codec_id);
        intraCodec = description && (description->props & AV_CODEC_PROP_INTRA_ONLY);
        startTime = video->start_time != AV_NOPTS_VALUE ? video->start_time : 0;
        rotation = DecodedPicture::displayRotation(*video);
        pixelAspect = DecodedPicture::pixelAspect(format, video);
        proxySource = ProxyFile::sourceSize(format->metadata);
        const AVRational rate = av_guess_frame_rate(format, video, nullptr);
        if (rate.num > 0 && rate.den > 0) {
            frameDuration = std::max<std::int64_t>(1, av_rescale_q(1, av_inv_q(rate), video->time_base));
            durationUs = av_rescale_q(1, av_inv_q(rate), Microseconds);
        }
        packet = av_packet_alloc();
        skipped = av_packet_alloc();
        frame.reset(av_frame_alloc());
        if (!packet || !skipped || !frame) {
            *error = text("Could not allocate FFmpeg frame buffers.");
            return false;
        }
        if (allowHardware && openScaled()) {
            return true;
        }
        if (allowHardware && openCodec(HardwareDecoding::choose(video->codecpar->codec_id), nullptr)) {
            return true;
        }
        return openCodec({}, error);
    }

    // Whether pictures at 1 / `wanted` of the size save something here.
    bool scales(int wanted) const {
        const AVCodecParameters& parameters = *stream()->codecpar;
        const AVRational rate = stream()->avg_frame_rate;
        // The scaling decoders tell no durations: constant frame rates only.
        const bool constantRate = rate.num > 0 && av_cmp_q(rate, stream()->r_frame_rate) == 0;
        return wanted > 1 && allowHardware && proxySource.isEmpty() && constantRate &&
               std::int64_t{parameters.width} * parameters.height > VideoStreamDecoder::ScaledFrom &&
               parameters.width % (2 * wanted) == 0 && parameters.height % (2 * wanted) == 0;
    }

    // At 1 / scale of the size, if the hardware can.
    bool openScaled() {
        if (!scales(scale)) {
            return false;
        }
        const HardwareDecoding::Choice choice = HardwareDecoding::chooseScaling(stream()->codecpar->codec_id);
        if (!choice) {
            return false;
        }
        scaleNow = scale;
        if (!openCodec(choice, nullptr)) {
            scaleNow = 1;
        }
        return scaleNow > 1;
    }

    // After the hardware refused the stream: without scaling, then without it.
    bool reopen(QString* error) {
        const bool scaled = scaleNow > 1;
        scaleNow = 1;
        qCInfo(lcStreamDecoder) << "The hardware does not decode this stream"
                                << (scaled ? "scaled; at full size:" : "; using software:") << ffmpegError(lastError);
        return (scaled && openCodec(HardwareDecoding::choose(stream()->codecpar->codec_id), nullptr)) ||
               openCodec({}, error);
    }

    // The decoder of `hardware`, or the software decoder when it is empty.
    bool openCodec(const HardwareDecoding::Choice& hardware, QString* error) {
        const AVCodecParameters* parameters = stream()->codecpar;
        const AVCodec* decoder = hardware ? hardware.codec : avcodec_find_decoder(parameters->codec_id);
        if (!decoder || (!hardware && !error)) {
            if (error) {
                *error = text("FFmpeg has no decoder for %1.")
                             .arg(QString::fromLatin1(avcodec_get_name(parameters->codec_id)));
            }
            return false;
        }
        avcodec_free_context(&codec);
        codec = avcodec_alloc_context3(decoder);
        int result = codec ? avcodec_parameters_to_context(codec, parameters) : AVERROR(ENOMEM);
        if (result >= 0) {
            callbacks.surface = hardware ? hardware.surface : AV_PIX_FMT_NONE;
            codec->opaque = &callbacks;
            codec->get_buffer2 = &CodecCallbacks::getBuffer;
            codec->pkt_timebase = stream()->time_base;
            if (hardware) {
                codec->get_format = &CodecCallbacks::getFormat;
                codec->hw_device_ctx = av_buffer_ref(hardware.device);
                // Held by frameAt(). The scaling decoders copy into a pool of
                // their own and would add these again after every seek, until
                // the hardware refuses.
                codec->extra_hw_frames = scaleNow > 1 ? 0 : 4;
                codec->thread_count = 1;
            } else {
                // Slices keep single frames free of pipeline delay; frame
                // threads carry long GOPs.
                codec->thread_count = intraCodec
                    ? 0
                    : std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, MaximumSoftwareThreads);
                codec->thread_type = intraCodec ? FF_THREAD_SLICE : FF_THREAD_FRAME | FF_THREAD_SLICE;
            }
            AVDictionary* settings = nullptr;
            if (scaleNow > 1) {
                av_dict_set(&settings, "resize", QByteArray::number(parameters->width / scaleNow)
                                                     .append('x')
                                                     .append(QByteArray::number(parameters->height / scaleNow))
                                                     .constData(), 0);
            }
            result = avcodec_open2(codec, decoder, &settings);
            av_dict_free(&settings);
        }
        if (result < 0) {
            avcodec_free_context(&codec);
            if (error) {
                *error = text("Could not start the video decoder: %1").arg(ffmpegError(result));
            }
            return false;
        }
        onHardware = static_cast<bool>(hardware);
        lastPts = AV_NOPTS_VALUE;
        pending.reset();
        qCInfo(lcStreamDecoder).nospace()
            << "Opened " << decoder->name << " " << codec->width << "x" << codec->height << ", "
            << (onHardware ? hardware.name : "software") << ", threads " << codec->thread_count
            << (intraCodec ? ", intra only" : ", long GOP");
        return true;
    }

    bool suits(int wanted) const override { return scaleNow == wanted || (scaleNow == 1 && !scales(wanted)); }
    int storedScale() const noexcept override { return scaleNow; }
    bool intraOnly() const noexcept override { return intraCodec; }
    bool usesHardware() const noexcept override { return onHardware; }
    qint64 frameDurationUs() const noexcept override { return durationUs; }
    int seeks() const noexcept override { return seekCount; }
    bool continuesTo(qint64 positionUs) const override { return reachesByReading(toTimestamp(positionUs)); }
    bool endsBefore(qint64 positionUs) const override {
        const std::int64_t duration = stream()->duration;
        return duration > 0 && toTimestamp(positionUs) + frameDuration / 4 >= startTime + duration;
    }
    qint64 estimatedCostUs(qint64 positionUs) const override {
        if (frameDuration <= 0) {
            return 0;
        }
        const std::int64_t target = toTimestamp(positionUs);
        std::int64_t frames = 1;
        if (reachesByReading(target)) {
            frames = (target - lastPts) / frameDuration;
        } else if (!intraCodec) {
            const std::int64_t keyframe = keyframeBefore(target);
            frames = keyframe == AV_NOPTS_VALUE ? ReadThroughFramesUnindexed : (target - keyframe) / frameDuration + 1;
        }
        return static_cast<qint64>(static_cast<double>(std::max<std::int64_t>(1, frames)) * costPerFrameUs);
    }

    // --- Demuxing and decoding ---------------------------------------------

    enum class Pull { Frame, End, HardwareRefused, Error };

    // The next frame of the decoder into `frame`. Packets of intra-only
    // streams before `skipBefore` are not decoded.
    Pull pull(std::int64_t skipBefore) {
        if (pending) {
            frame = std::move(pending);
            return Pull::Frame;
        }
        if (!frame) {
            frame.reset(av_frame_alloc());
        }
        QElapsedTimer timer;
        timer.start();
        for (int broken = 0; broken < MaximumBrokenPackets;) {
            const int received = avcodec_receive_frame(codec, frame.get());
            if (received == 0) {
                if (onHardware && frame->format != callbacks.surface) {
                    return Pull::HardwareRefused;
                }
                costPerFrameUs += (static_cast<double>(timer.nsecsElapsed()) / 1000.0 - costPerFrameUs) / 16.0;
                return Pull::Frame;
            }
            if (received == AVERROR_EOF) {
                return Pull::End;
            }
            if (received != AVERROR(EAGAIN)) {
                if (onHardware) {
                    lastError = received;
                    return Pull::HardwareRefused;
                }
                lastError = received;
                ++broken;
                continue;
            }
            const int read = av_read_frame(format, packet);
            if (read < 0) {
                // End of the file: a skipped last packet is the last frame.
                const bool last = skipped->data != nullptr;
                avcodec_send_packet(codec, last ? skipped : nullptr);
                av_packet_unref(skipped);
                continue;
            }
            if (packet->stream_index != streamIndex) {
                av_packet_unref(packet);
                continue;
            }
            const std::int64_t timestamp = packet->pts != AV_NOPTS_VALUE ? packet->pts : packet->dts;
            if (firstPacket == AV_NOPTS_VALUE) {
                firstPacket = packet->dts != AV_NOPTS_VALUE ? packet->dts : timestamp;
            }
            if (intraCodec && timestamp != AV_NOPTS_VALUE && timestamp < skipBefore) {
                av_packet_unref(skipped);
                av_packet_move_ref(skipped, packet);
                continue;
            }
            av_packet_unref(skipped);
            const int sent = avcodec_send_packet(codec, packet);
            av_packet_unref(packet);
            if (sent < 0) {
                if (onHardware) {
                    lastError = sent;
                    return Pull::HardwareRefused;
                }
                lastError = sent;
                ++broken; // damaged packet: go on with the next one
            }
        }
        return Pull::Error;
    }

    bool seek(std::int64_t timestamp) {
        const int result = av_seek_frame(format, streamIndex, timestamp, AVSEEK_FLAG_BACKWARD);
        lastError = result;
        avcodec_flush_buffers(codec);
        av_packet_unref(skipped);
        pending.reset();
        lastPts = AV_NOPTS_VALUE;
        firstPacket = AV_NOPTS_VALUE;
        ++seekCount;
        return result >= 0;
    }

    // Timestamp of the keyframe at or before `target`; no index: NOPTS.
    std::int64_t keyframeBefore(std::int64_t target) const {
        const AVIndexEntry* entry =
            avformat_index_get_entry_from_timestamp(stream(), target, AVSEEK_FLAG_BACKWARD);
        return entry ? entry->timestamp : AV_NOPTS_VALUE;
    }

    bool reachesByReading(std::int64_t target) const {
        if (lastPts == AV_NOPTS_VALUE || frameDuration <= 0 ||
            target <= lastPts + std::max(lastDuration, frameDuration) - frameDuration / 2) {
            return false;
        }
        const std::int64_t ahead = (target - lastPts) / frameDuration;
        if (ahead <= ReadThroughFrames) {
            return true;
        }
        if (intraCodec) {
            return false;
        }
        const std::int64_t keyframe = keyframeBefore(target);
        return keyframe == AV_NOPTS_VALUE ? ahead <= ReadThroughFramesUnindexed : keyframe <= lastPts;
    }

    bool frameAt(qint64 positionUs, DecodedFrame* output, QString* error, const FrameSink& passed) override {
        const std::int64_t target = toTimestamp(positionUs);
        const std::int64_t half = frameDuration / 2;
        // Half a frame beyond the target, so BACKWARD lands on the wanted
        // frame itself when it is a keyframe.
        std::int64_t seekTarget = target + half;
        bool seekFirst = !reachesByReading(target);
        for (int attempt = 0; attempt < MaximumSeekAttempts; ++attempt) {
            if (seekFirst && !seek(seekTarget) && !seek(startTime)) {
                *error = text("Could not seek in the video: %1").arg(ffmpegError(lastError));
                return false;
            }
            const std::int64_t reached = firstPacket;
            FramePointer previous; // latest frame before the target
            for (;;) {
                const Pull result = pull(target - half);
                if (result == Pull::HardwareRefused) {
                    if (!reopen(error)) {
                        return false;
                    }
                    seekFirst = true;
                    break;
                }
                if (result == Pull::Error) {
                    lastPts = AV_NOPTS_VALUE;
                    *error = text("Could not decode the requested frame: %1").arg(ffmpegError(lastError));
                    return false;
                }
                if (result == Pull::End) {
                    lastPts = AV_NOPTS_VALUE; // drained: the next request seeks
                    if (previous) {
                        return finish(std::move(previous), output, error);
                    }
                    // Nothing after the seek point: start earlier.
                    seekFirst = true;
                    seekTarget = std::min(seekTarget, startTime + std::max<std::int64_t>(0, stream()->duration)) -
                                 (frameDuration > 0 ? frameDuration : 1) * (std::int64_t{8} << (2 * attempt));
                    break;
                }
                const std::int64_t pts = timestampOf(*frame);
                const bool wanted = pts >= target - half;
                if (wanted && pts > target + half) {
                    if (previous) {
                        // A longer frame is still up at the target.
                        pending = std::move(frame);
                        return finish(std::move(previous), output, error);
                    }
                    if (seekFirst && pts > startTime + half) {
                        // Reordered frames: the target belongs to the GOP
                        // before the keyframe the demuxer chose.
                        const std::int64_t from = firstPacket != AV_NOPTS_VALUE ? firstPacket : reached;
                        if (attempt + 1 < MaximumSeekAttempts && from != AV_NOPTS_VALUE && from > startTime) {
                            seekTarget = std::min(seekTarget, from) - 1 -
                                         (attempt > 0 ? frameDuration * (std::int64_t{8} << (2 * attempt)) : 0);
                            break;
                        }
                    }
                }
                advanceTo(*frame);
                if (wanted) {
                    return finish(std::move(frame), output, error);
                }
                if (passed) {
                    DecodedFrame earlier;
                    if (!finish(FramePointer(av_frame_clone(frame.get())), &earlier, error)) {
                        return false;
                    }
                    if (!passed(earlier)) {
                        error->clear();
                        return false;
                    }
                }
                previous = std::move(frame);
            }
        }
        lastPts = AV_NOPTS_VALUE;
        *error = text("No frame was decoded at the requested position.");
        return false;
    }

    bool next(DecodedFrame* output) override {
        QString error;
        if (lastPts == AV_NOPTS_VALUE) {
            return false;
        }
        const Pull result = pull(AV_NOPTS_VALUE);
        if (result != Pull::Frame) {
            const qint64 followingUs = toUs(lastPts) + durationUs;
            lastPts = AV_NOPTS_VALUE;
            return result == Pull::HardwareRefused && reopen(&error) &&
                   frameAt(followingUs, output, &error, {});
        }
        advanceTo(*frame);
        return finish(std::move(frame), output, &error);
    }

    bool keyframeAt(qint64 positionUs, DecodedFrame* output, QString* error) override {
        if (intraCodec) {
            return frameAt(positionUs, output, error, {});
        }
        if (!seek(toTimestamp(positionUs) + frameDuration / 2)) {
            return frameAt(positionUs, output, error, {});
        }
        // Exactly one packet through the decoder, then it is drained.
        while (av_read_frame(format, packet) >= 0) {
            const bool key = packet->stream_index == streamIndex && (packet->flags & AV_PKT_FLAG_KEY);
            if (!key) {
                av_packet_unref(packet);
                continue;
            }
            if (packet->pos >= 0 && packet->pos == keyStepPosition && keyStep.isValid()) {
                av_packet_unref(packet);
                *output = keyStep; // still the same keyframe
                return true;
            }
            const std::int64_t position = packet->pos;
            const int sent = avcodec_send_packet(codec, packet);
            av_packet_unref(packet);
            avcodec_send_packet(codec, nullptr);
            if (!frame) {
                frame.reset(av_frame_alloc());
            }
            const bool decoded = sent >= 0 && avcodec_receive_frame(codec, frame.get()) == 0 &&
                                 (!onHardware || frame->format == callbacks.surface);
            avcodec_flush_buffers(codec);
            if (!decoded || !finish(std::move(frame), output, error)) {
                break;
            }
            keyStep = *output;
            keyStepPosition = position;
            return true;
        }
        return frameAt(positionUs, output, error, {});
    }

    // --- Pictures -----------------------------------------------------------

    std::int64_t timestampOf(const AVFrame& decoded) const {
        if (decoded.best_effort_timestamp != AV_NOPTS_VALUE) {
            return decoded.best_effort_timestamp;
        }
        return lastPts != AV_NOPTS_VALUE ? lastPts + std::max<std::int64_t>(1, frameDuration) : startTime;
    }

    void advanceTo(const AVFrame& decoded) {
        lastPts = timestampOf(decoded);
        lastDuration = decoded.duration;
    }

    // Host memory, a layout the renderers read, and the descriptor.
    bool finish(FramePointer decoded, DecodedFrame* output, QString* error) {
        const std::int64_t pts = timestampOf(*decoded);
        output->keyframe = (decoded->flags & AV_FRAME_FLAG_KEY) != 0;
        output->durationUs = decoded->duration > 0
            ? av_rescale_q(decoded->duration, stream()->time_base, Microseconds)
            : durationUs;
        if (decoded->hw_frames_ctx) {
            decoded = download(std::move(decoded));
        }
        if (decoded && !DecodedPicture::isReadable(static_cast<AVPixelFormat>(decoded->format))) {
            decoded = convert(std::move(decoded));
        }
        if (!decoded) {
            *error = text("Could not convert the decoded frame.");
            return false;
        }
        std::shared_ptr<const FrameBufferBlock> block = memory.blockOf(*decoded);
        output->picture = VideoFrameDescriptor();
        output->picture.colorSpace =
            DecodedPicture::matrixOf(*decoded, DecodedPicture::untaggedIs709(codec->codec_id));
        if (!DecodedPicture::describe(std::shared_ptr<const AVFrame>(decoded.release(), [](const AVFrame* owned) {
                                          FrameDeleter()(const_cast<AVFrame*>(owned));
                                      }),
                                      std::move(block), &output->picture)) {
            *error = text("The decoded frame has an unusable layout.");
            return false;
        }
        output->picture.rotationDegrees = rotation;
        output->picture.pixelAspect = pixelAspect;
        if (!proxySource.isEmpty()) {
            output->picture.storedScale = ProxyFile::Scale;
            output->picture.sourceSize = proxySource;
        } else if (scaleNow > 1) {
            output->picture.storedScale = scaleNow;
            output->picture.sourceSize = QSize(stream()->codecpar->width, stream()->codecpar->height);
        }
        output->picture.ptsUs = toUs(pts);
        return true;
    }

    // Surface of the hardware decoder -> GPU-readable host memory (NV12 /
    // P010), on this thread; the renderers read it in place.
    FramePointer download(FramePointer surface) {
        const auto* frames = reinterpret_cast<const AVHWFramesContext*>(surface->hw_frames_ctx->data);
        FramePointer host(av_frame_alloc());
        if (!host) {
            return {};
        }
        host->format = frames->sw_format;
        host->width = surface->width + static_cast<int>(surface->crop_left);
        host->height = surface->height + static_cast<int>(surface->crop_top);
        if (!memory.allocate(host.get()) || av_hwframe_transfer_data(host.get(), surface.get(), 0) < 0 ||
            av_frame_copy_props(host.get(), surface.get()) < 0) {
            return {};
        }
        if (surface->crop_left > 0 || surface->crop_top > 0) {
            host->crop_right = 0;
            host->crop_bottom = 0;
            av_frame_apply_cropping(host.get(), AV_FRAME_CROP_UNALIGNED);
        }
        return host;
    }

    FramePointer convert(FramePointer source) {
        const auto sourceFormat = static_cast<AVPixelFormat>(source->format);
        const AVPixelFormat targetFormat = DecodedPicture::conversionTarget(sourceFormat);
        FramePointer target(av_frame_alloc());
        if (!target) {
            return {};
        }
        target->format = targetFormat;
        target->width = source->width;
        target->height = source->height;
        if (!memory.allocate(target.get())) {
            return {};
        }
        SwsContext* const before = conversion;
        conversion = sws_getCachedContext(conversion, source->width, source->height, sourceFormat, target->width,
                                          target->height, targetFormat, SWS_BICUBIC, nullptr, nullptr, nullptr);
        if (!conversion) {
            return {};
        }
        // RGB becomes BT.709 narrow range; YUV keeps its matrix and range.
        const bool rgb = (av_pix_fmt_desc_get(sourceFormat)->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL)) != 0;
        const int fullRange = source->color_range == AVCOL_RANGE_JPEG ? 1 : 0;
        if (conversion != before) {
            const int* matrix = sws_getCoefficients(SWS_CS_ITU709);
            sws_setColorspaceDetails(conversion, matrix, rgb ? 1 : fullRange, matrix, rgb ? 0 : fullRange, 0,
                                     1 << 16, 1 << 16);
        }
        if (sws_scale(conversion, source->data, source->linesize, 0, source->height, target->data,
                      target->linesize) != target->height ||
            av_frame_copy_props(target.get(), source.get()) < 0) {
            return {};
        }
        if (rgb) {
            target->colorspace = AVCOL_SPC_BT709;
            target->color_range = AVCOL_RANGE_MPEG;
        }
        return target;
    }

    FrameMemory memory;
    QSize proxySource; // of the original when the file is a proxy
    CodecCallbacks callbacks;
    bool allowHardware = true;
    int scale = 1;       // wanted
    int scaleNow = 1; // of the open decoder
    bool onHardware = false;
    bool intraCodec = false;
    AVFormatContext* format = nullptr;
    AVCodecContext* codec = nullptr;
    AVPacket* packet = nullptr;
    AVPacket* skipped = nullptr; // last packet skipped before the target
    FramePointer frame;
    FramePointer pending;        // decoded ahead of the last target
    SwsContext* conversion = nullptr;
    int streamIndex = -1;
    int rotation = 0;
    double pixelAspect = 1.0;
    std::int64_t startTime = 0;     // stream time base, like the next three
    std::int64_t frameDuration = 0; // 0 = unknown
    std::int64_t lastPts = AV_NOPTS_VALUE;     // last decoded frame; NOPTS: seek first
    std::int64_t lastDuration = 0;
    std::int64_t firstPacket = AV_NOPTS_VALUE; // decode time of the first packet after a seek
    qint64 durationUs = 0;
    double costPerFrameUs = 2000.0; // running mean
    DecodedFrame keyStep;
    std::int64_t keyStepPosition = -1;
    int lastError = 0;
    int seekCount = 0;
};

} // namespace

VideoStreamDecoder::VideoStreamDecoder(Options options) : options_(std::move(options)) {}

VideoStreamDecoder::~VideoStreamDecoder() = default;

bool VideoStreamDecoder::open(const QString& path, QString* error) {
    if (SequenceStream::handles(path)) {
        stream_ = std::make_unique<SequenceStream>(options_.allocator);
    } else {
        stream_ = std::make_unique<FileStream>(options_);
    }
    return stream_->open(path, error);
}

bool VideoStreamDecoder::frameAt(qint64 positionUs, DecodedFrame* output, QString* error,
                                 const FrameSink& passed) {
    return stream_->frameAt(positionUs, output, error, passed);
}

bool VideoStreamDecoder::next(DecodedFrame* output) { return stream_->next(output); }

bool VideoStreamDecoder::keyframeAt(qint64 positionUs, DecodedFrame* output, QString* error) {
    return stream_->keyframeAt(positionUs, output, error);
}

bool VideoStreamDecoder::suits(int scale) const { return stream_->suits(scale); }
int VideoStreamDecoder::storedScale() const noexcept { return stream_->storedScale(); }
bool VideoStreamDecoder::intraOnly() const noexcept { return stream_->intraOnly(); }
bool VideoStreamDecoder::usesHardware() const noexcept { return stream_->usesHardware(); }
qint64 VideoStreamDecoder::frameDurationUs() const noexcept { return stream_->frameDurationUs(); }
int VideoStreamDecoder::seeks() const noexcept { return stream_->seeks(); }
bool VideoStreamDecoder::continuesTo(qint64 positionUs) const { return stream_->continuesTo(positionUs); }
bool VideoStreamDecoder::endsBefore(qint64 positionUs) const { return stream_->endsBefore(positionUs); }
qint64 VideoStreamDecoder::estimatedCostUs(qint64 positionUs) const { return stream_->estimatedCostUs(positionUs); }
