#include "FootageReader.h"

#include "backend/ImageRendering/CpuVideoFrameRenderer.h"
#include "backend/Viewer/Decode/DecodedPicture.h"
#include "backend/Viewer/Decode/SequenceStream.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/mathematics.h>
#include <libswscale/swscale.h>
}

#include <QFileInfo>
#include <QImageReader>
#include <QTransform>

#include <algorithm>
#include <cmath>
#include <thread>

namespace {

// Jumps ahead up to this many frames of the stream (its real rate) are
// decoded through instead of seeking.
constexpr std::int64_t SequentialLimit = 48;

// swscale constant of the matrix the viewer converts this frame with. The
// analysis must see the picture the viewer shows (rotation included), or its
// results are turned or tinted against it.
int viewerMatrix(const AVFrame& frame, AVCodecID codec) {
    constexpr int Constants[] = {SWS_CS_ITU601, SWS_CS_ITU709, SWS_CS_BT2020};
    return Constants[DecodedPicture::matrixOf(frame, DecodedPicture::untaggedIs709(codec))];
}

std::pair<int, int> analysisSize(int width, int height, int analysisHeight) {
    if (width <= 0 || height <= 0) {
        return {0, 0};
    }
    const int targetHeight = analysisHeight > 0 ? std::min(analysisHeight, height) : height;
    int targetWidth = static_cast<int>(
        std::lround(static_cast<double>(width) * targetHeight / static_cast<double>(height)));
    targetWidth = std::max(2, targetWidth);
    return {targetWidth, std::max(2, targetHeight)};
}

} // namespace

class FootageReader::Impl {
public:
    ~Impl() { close(); }

    void close() {
        if (sws) {
            sws_freeContext(sws);
            sws = nullptr;
        }
        av_frame_free(&frame);
        av_packet_free(&packet);
        avcodec_free_context(&codec);
        if (format) {
            avformat_close_input(&format);
        }
        sequence.reset();
        stream = -1;
        currentIndex = -1;
        current = QImage();
        currentImageIndex = -1;
        draining = false;
        still = QImage();
        open = false;
    }

    // Picture sequences: every frame is a file, read when it is asked for.
    bool openSequence(QString* error) {
        auto opened = std::make_unique<SequenceStream>(nullptr);
        QString message;
        if (!opened->open(options.path, &message)) {
            if (error) {
                *error = message;
            }
            return false;
        }
        sequence = std::move(opened);
        if (!options.sourceRate.isValid()) {
            options.sourceRate = sequence->rate();
        }
        current = ofSequence(0, error);
        currentImageIndex = 0;
        width = current.width();
        height = current.height();
        return !current.isNull();
    }

    QImage ofSequence(std::int64_t target, QString* error = nullptr) {
        DecodedFrame picture;
        QString message;
        if (!sequence->frameAt(options.sourceRate.timeOfFrame(target).toMicroseconds(), &picture, &message, {})) {
            if (error) {
                *error = message;
            }
            return {};
        }
        ++decoded;
        const bool linear = picture.picture.colorState == VideoFrameDescriptor::ColorState::Working;
        return scaledStill(CpuVideoFrameRenderer::renderVideoFrame(picture.picture, true), linear);
    }

    // `image` at the analysis size in the format of `samples`. Scene-linear
    // luma is brought to about even steps for the eye, which the trackers
    // expect; colours stay as they are.
    QImage scaledStill(const QImage& image, bool linear) const {
        const auto [w, h] = analysisSize(image.width(), image.height(), options.analysisHeight);
        QImage result = QSize(w, h) == image.size()
                            ? image
                            : image.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        const bool deep = result.pixelFormat().typeInterpretation() == QPixelFormat::FloatingPoint;
        if (samples == Samples::Color) {
            return result.convertToFormat(deep ? QImage::Format_RGBA32FPx4 : QImage::Format_RGBA64);
        }
        if (deep && linear) {
            result = result.convertToFormat(QImage::Format_RGBA32FPx4);
            QImage luma(result.size(), QImage::Format_Grayscale16);
            for (int y = 0; y < result.height(); ++y) {
                const auto* from = reinterpret_cast<const float*>(result.constScanLine(y));
                auto* to = reinterpret_cast<quint16*>(luma.scanLine(y));
                for (int x = 0; x < result.width(); ++x, from += 4) {
                    const float value = 0.2126F * from[0] + 0.7152F * from[1] + 0.0722F * from[2];
                    to[x] = static_cast<quint16>(std::lround(65535.0F * std::sqrt(std::clamp(value, 0.0F, 1.0F))));
                }
            }
            return luma;
        }
        return result.convertToFormat(QImage::Format_Grayscale16);
    }

    bool openVideo(QString* error) {
        const QByteArray path = QFileInfo(options.path).absoluteFilePath().toUtf8();
        if (avformat_open_input(&format, path.constData(), nullptr, nullptr) < 0 ||
            avformat_find_stream_info(format, nullptr) < 0) {
            if (error) {
                *error = QStringLiteral("cannot open %1").arg(options.path);
            }
            return false;
        }
        stream = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (stream < 0) {
            if (error) {
                *error = QStringLiteral("no video stream in %1").arg(options.path);
            }
            return false;
        }
        const AVStream* video = format->streams[stream];
        const AVCodec* decoder = avcodec_find_decoder(video->codecpar->codec_id);
        codec = decoder ? avcodec_alloc_context3(decoder) : nullptr;
        if (!codec || avcodec_parameters_to_context(codec, video->codecpar) < 0) {
            if (error) {
                *error = QStringLiteral("no decoder for %1").arg(options.path);
            }
            return false;
        }
        // A few threads: 4 decode ProRes 1080p in ~3 ms (16: ~2.5 ms), the
        // analysis needs ~2 ms per frame and reads ahead (PrefetchFrameSource);
        // the cores stay free for playback decoding and the GUI.
        codec->thread_count = static_cast<int>(std::clamp(std::thread::hardware_concurrency() / 2, 2U, 4U));
        if (avcodec_open2(codec, decoder, nullptr) < 0) {
            if (error) {
                *error = QStringLiteral("cannot open the decoder of %1").arg(options.path);
            }
            return false;
        }
        timeBase = video->time_base;
        startPts = video->start_time != AV_NOPTS_VALUE ? video->start_time : 0;
        rotation = options.rotationDegrees >= 0 ? ((options.rotationDegrees / 90) % 4) * 90 : DecodedPicture::displayRotation(*video);
        const bool quarter = rotation == 90 || rotation == 270;
        // The analysis size of the picture as shown (turned), scaled before
        // the turn (decodedWidth x decodedHeight).
        const auto [w, h] = analysisSize(quarter ? codec->height : codec->width,
                                         quarter ? codec->width : codec->height, options.analysisHeight);
        width = w;
        height = h;
        decodedWidth = quarter ? h : w;
        decodedHeight = quarter ? w : h;
        frame = av_frame_alloc();
        packet = av_packet_alloc();
        if (!options.sourceRate.isValid()) {
            // No rate from the timeline: the container's.
            const AVRational rate = av_guess_frame_rate(format, format->streams[stream], nullptr);
            options.sourceRate = rate.num > 0 && rate.den > 0
                                     ? FrameRate(rate.num, rate.den)
                                     : FrameRate(25, 1);
        }
        // The limit in source frames: a source time base finer than the
        // stream (e.g. millisecond ticks when the container had no exact
        // rate) must not turn every frame into a seek.
        const AVRational streamRate = av_guess_frame_rate(format, format->streams[stream], nullptr);
        sequentialLimit = SequentialLimit;
        if (streamRate.num > 0 && streamRate.den > 0) {
            const double perStreamFrame = static_cast<double>(options.sourceRate.num) * streamRate.den /
                                          (static_cast<double>(options.sourceRate.den) * streamRate.num);
            sequentialLimit = std::max<std::int64_t>(
                SequentialLimit, static_cast<std::int64_t>(std::ceil(SequentialLimit * perStreamFrame)));
        }
        return width > 0 && height > 0 && frame && packet;
    }

    bool openStill(QString* error) {
        QImage image = options.still;
        if (image.isNull()) {
            QImageReader reader(options.path);
            reader.setAutoTransform(true);
            image = reader.read();
        }
        if (image.isNull()) {
            if (error) {
                *error = QStringLiteral("cannot read %1").arg(options.path);
            }
            return false;
        }
        still = scaledStill(image, image.pixelFormat().typeInterpretation() == QPixelFormat::FloatingPoint);
        width = still.width();
        height = still.height();
        return true;
    }

    std::int64_t indexOf(std::int64_t pts) const {
        if (pts == AV_NOPTS_VALUE) {
            return currentIndex + 1;
        }
        return av_rescale_q_rnd(pts - startPts, timeBase,
                                AVRational{static_cast<int>(options.sourceRate.den),
                                           static_cast<int>(options.sourceRate.num)},
                                static_cast<AVRounding>(AV_ROUND_NEAR_INF | AV_ROUND_PASS_MINMAX));
    }

    // Next decoded frame into `frame`; false at the end or on error.
    bool decodeNext() {
        for (;;) {
            const int received = avcodec_receive_frame(codec, frame);
            if (received == 0) {
                ++decoded;
                return true;
            }
            if (received == AVERROR_EOF) {
                return false;
            }
            if (received != AVERROR(EAGAIN)) {
                return false;
            }
            if (draining) {
                return false;
            }
            const int read = av_read_frame(format, packet);
            if (read < 0) {
                draining = true;
                avcodec_send_packet(codec, nullptr);
                continue;
            }
            if (packet->stream_index == stream) {
                avcodec_send_packet(codec, packet);
            }
            av_packet_unref(packet);
        }
    }

    void seekTo(std::int64_t sourceFrame) {
        const std::int64_t target =
            startPts + av_rescale_q(sourceFrame,
                                    AVRational{static_cast<int>(options.sourceRate.den),
                                               static_cast<int>(options.sourceRate.num)},
                                    timeBase);
        av_seek_frame(format, stream, target, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(codec);
        draining = false;
        currentIndex = -1;
        ++seeks;
    }

    QImage convert() {
        const bool luma = samples == Samples::Luma;
        SwsContext* const before = sws;
        sws = sws_getCachedContext(sws, frame->width, frame->height,
                                   static_cast<AVPixelFormat>(frame->format), decodedWidth, decodedHeight,
                                   luma ? AV_PIX_FMT_GRAY16LE : AV_PIX_FMT_RGBA64LE, SWS_AREA, nullptr, nullptr,
                                   nullptr);
        if (!sws) {
            return {};
        }
        if (!luma) {
            const int matrix = viewerMatrix(*frame, codec->codec_id);
            const int full = frame->color_range == AVCOL_RANGE_JPEG ? 1 : 0;
            if (sws != before || matrix != swsMatrix || full != swsFull) {
                sws_setColorspaceDetails(sws, sws_getCoefficients(matrix), full, sws_getCoefficients(SWS_CS_DEFAULT),
                                         1, 0, 1 << 16, 1 << 16);
                swsMatrix = matrix;
                swsFull = full;
            }
        }
        QImage image(decodedWidth, decodedHeight, luma ? QImage::Format_Grayscale16 : QImage::Format_RGBA64);
        if (image.isNull()) {
            return {};
        }
        std::uint8_t* planes[4] = {image.bits(), nullptr, nullptr, nullptr};
        int strides[4] = {static_cast<int>(image.bytesPerLine()), 0, 0, 0};
        if (sws_scale(sws, frame->data, frame->linesize, 0, frame->height, planes, strides) <= 0) {
            return {};
        }
        return rotation == 0 ? image : image.transformed(QTransform().rotate(rotation));
    }

    QImage ofSourceFrame(std::int64_t target, bool fallback = true) {
        if (!current.isNull() && target == currentImageIndex) {
            return current;
        }
        if (sequence) {
            current = ofSequence(target);
            currentImageIndex = target;
            return current;
        }
        // Draining (the demuxer is at its end) is no reason to seek: the
        // decoder still delivers the frames it holds.
        if (currentIndex < 0 || target <= currentIndex ||
            target > currentIndex + sequentialLimit) {
            seekTo(target);
        }
        std::int64_t lastSeen = -1;
        for (;;) {
            if (!decodeNext()) {
                // Past the end: the last frame stands for the frames after it.
                if (fallback && lastSeen >= 0 && lastSeen < target) {
                    return ofSourceFrame(lastSeen, false);
                }
                return {};
            }
            const std::int64_t index = indexOf(frame->best_effort_timestamp);
            currentIndex = index;
            lastSeen = index;
            if (index >= target) {
                current = convert();
                currentImageIndex = index;
                av_frame_unref(frame);
                return current;
            }
            av_frame_unref(frame);
        }
    }

    Options options;
    Samples samples = Samples::Luma;
    bool open = false;
    int width = 0;  // analysis picture, as shown (turned)
    int height = 0;
    int decodedWidth = 0; // scaled decoder picture, before the turn
    int decodedHeight = 0;
    int rotation = 0;     // clockwise, as the viewer shows it
    std::int64_t sequentialLimit = SequentialLimit;
    QImage still;
    std::unique_ptr<SequenceStream> sequence;
    AVFormatContext* format = nullptr;
    AVCodecContext* codec = nullptr;
    SwsContext* sws = nullptr;
    int swsMatrix = -1; // of the context's colour conversion
    int swsFull = -1;
    AVFrame* frame = nullptr;
    AVPacket* packet = nullptr;
    int stream = -1;
    AVRational timeBase{1, 1};
    std::int64_t startPts = 0;
    std::int64_t currentIndex = -1; // the decoder's position (last decoded frame)
    QImage current;
    std::int64_t currentImageIndex = -1; // the frame `current` shows
    bool draining = false;
    int seeks = 0;
    int decoded = 0;
};

FootageReader::FootageReader() : impl_(std::make_unique<Impl>()) {}

FootageReader::~FootageReader() = default;

bool FootageReader::open(const Options& options, Samples samples, QString* error) {
    impl_->close();
    impl_->options = options;
    impl_->samples = samples;
    const bool stillImage = !options.still.isNull() || (!options.sourceRate.isValid() &&
                                                        !QImageReader::imageFormat(options.path).isEmpty());
    impl_->open = stillImage                              ? impl_->openStill(error)
                  : SequenceStream::handles(options.path) ? impl_->openSequence(error)
                                                          : impl_->openVideo(error);
    if (!impl_->open) {
        impl_->close();
    }
    return impl_->open;
}

bool FootageReader::isOpen() const noexcept { return impl_->open; }

QSize FootageReader::size() const noexcept { return {impl_->width, impl_->height}; }

const FootageReader::Options& FootageReader::options() const noexcept { return impl_->options; }

std::int64_t FootageReader::sourceFrameOf(const Options& options, std::int64_t frame) {
    if (!options.still.isNull() || !options.sourceRate.isValid() || !options.timelineRate.isValid()) {
        return 0; // a still: one picture
    }
    const RationalTime time =
        options.timelineRate.timeOfFrame(std::max<std::int64_t>(0, frame + options.frameOffset));
    return mapToSourceFrame(options.retime.isNeutral()
                                ? time : options.retime.sourceTime(time, options.timelineRate.frameDuration(),
                                                                   options.sourceRate.timeOfFrame(options.sourceFrameCount)),
                            options.sourceRate, options.retime.sampling.value_or(options.conversion), options.sourceFrameCount).frame;
}

QImage FootageReader::frame(std::int64_t frame) {
    if (!impl_->open) {
        return {};
    }
    return impl_->still.isNull() ? impl_->ofSourceFrame(sourceFrameOf(impl_->options, frame)) : impl_->still;
}

int FootageReader::rotationDegrees() const noexcept { return impl_->rotation; }

int FootageReader::seeks() const noexcept { return impl_->seeks; }

int FootageReader::decodedFrames() const noexcept { return impl_->decoded; }
