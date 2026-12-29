#include "backend/Audio/Decode/AudioSourceReader.h"
#include "backend/Export/Format/ExportFormat.h"
#include "backend/Export/Encode/FFmpegVideoEncoder.h"
#include "Support/MediaFixtures.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <QCoreApplication>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <vector>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message);
        std::fflush(stderr);
        std::exit(1);
    }
}

void testCodecRules() {
    // Codec-fixed formats ignore any other bit depth.
    ExportFormat proRes;
    proRes.codec = ExportCodec::ProRes422HQ;
    proRes.container = QStringLiteral("mp4");
    proRes.bitDepth = 16;
    const ExportFormat normalizedProRes = proRes.normalized();
    require(normalizedProRes.bitDepth == 10, "ProRes 422 HQ must stay 10 bit.");
    require(normalizedProRes.container == QStringLiteral("mov"),
            "ProRes must be written to QuickTime.");
    require(exportCodecSpec(ExportCodec::ProRes422HQ).bitDepthFixed() &&
                exportCodecSpec(ExportCodec::ProRes422HQ).chroma == QStringLiteral("4:2:2"),
            "ProRes 422 HQ must report a fixed 4:2:2 format.");
    require(exportCodecSpec(ExportCodec::DNxHRHQX).bitDepthFixed() &&
                exportCodecSpec(ExportCodec::H264).bitDepthFixed(),
            "DNxHR HQX and H.264 must have fixed bit depths.");

    // FFV1 lets the user choose; invalid values fall back to the default.
    ExportFormat ffv1;
    ffv1.codec = ExportCodec::FFV1;
    ffv1.bitDepth = 12;
    require(ffv1.normalized().bitDepth == 12, "FFV1 must accept 12 bit.");
    ffv1.bitDepth = 9;
    require(ffv1.normalized().bitDepth == 8, "FFV1 must reject 9 bit.");
    require(ffv1.normalized().container == QStringLiteral("mkv"),
            "FFV1 must be written to Matroska.");

    // H.264 keeps an allowed container; resolutions become even and bounded.
    ExportFormat h264;
    h264.container = QStringLiteral("MOV");
    h264.resolution = QSize(1921, 3);
    const ExportFormat normalizedH264 = h264.normalized();
    require(normalizedH264.container == QStringLiteral("mov"),
            "H.264 must keep the .mov container.");
    require(normalizedH264.resolution == QSize(1920, 16),
            "Export sizes must be even and at least 16 pixels.");

    // Alpha is kept only where the codec carries it.
    for (ExportCodec codec : {ExportCodec::H264, ExportCodec::ProRes422HQ,
                              ExportCodec::DNxHRHQX}) {
        ExportFormat opaque;
        opaque.codec = codec;
        opaque.alpha = true;
        require(!opaque.normalized().alpha && !exportCodecSpec(codec).alphaSupported &&
                    !exportCodecSpec(codec).alphaReason.isEmpty(),
                "Codecs without an alpha channel must drop (and explain) alpha.");
    }
    for (ExportCodec codec : {ExportCodec::ProRes4444, ExportCodec::FFV1}) {
        ExportFormat transparent;
        transparent.codec = codec;
        transparent.alpha = true;
        require(transparent.normalized().alpha, "ProRes 4444 and FFV1 must keep alpha.");
    }

    // HEVC and AV1: 10 bit by default, 8 bit selectable, 4:2:0 without alpha.
    for (ExportCodec codec : {ExportCodec::HEVC, ExportCodec::AV1}) {
        const ExportCodecSpec& spec = exportCodecSpec(codec);
        require(spec.runtimeEncoder && spec.chroma == QStringLiteral("4:2:0") &&
                    !spec.alphaSupported && !spec.bitDepthFixed(),
                "HEVC and AV1 must be 4:2:0, opaque, 8 or 10 bit, with a run-time encoder.");
        ExportFormat format;
        format.codec = codec;
        format.alpha = true;
        format.bitDepth = 12;
        format.container = QStringLiteral("avi");
        const ExportFormat normalized = format.normalized();
        require(normalized.bitDepth == 10 && !normalized.alpha &&
                    normalized.container == QStringLiteral("mp4"),
                "HEVC and AV1 must fall back to 10 bit, no alpha and MP4.");
        format.bitDepth = 8;
        format.container = QStringLiteral("mkv");
        require(format.normalized().bitDepth == 8 &&
                    format.normalized().container == QStringLiteral("mkv"),
                "HEVC and AV1 must accept 8 bit and Matroska.");
    }
    require(exportCodecFromId(QStringLiteral("hevc")) == ExportCodec::HEVC &&
                exportCodecFromId(QStringLiteral("av1")) == ExportCodec::AV1,
            "The HEVC and AV1 ids must round-trip.");

    require(exportCodecFromId(QStringLiteral("dnxhr_hqx")) == ExportCodec::DNxHRHQX &&
                exportCodecFromId(QStringLiteral("unknown")) == ExportCodec::H264,
            "Codec ids must round-trip, unknown ids fall back to H.264.");
}

void testOrientation() {
    const QSize uhd(3840, 2160);
    require(orientationOf(uhd) == ExportOrientation::Landscape, "UHD is landscape.");
    require(withOrientation(uhd, ExportOrientation::Portrait) == QSize(2160, 3840),
            "Portrait must put the long side vertically.");
    require(withOrientation(QSize(2160, 3840), ExportOrientation::Landscape) == uhd,
            "Landscape must put the long side horizontally.");
    require(withOrientation(uhd, ExportOrientation::Square) == QSize(2160, 2160),
            "Square must use the short side.");
    require(orientationOf(QSize(1080, 1080)) == ExportOrientation::Square,
            "Equal sides are square.");
}

struct StreamInfo {
    QString codec;
    QString pixelFormat;
    int width = 0;
    int height = 0;
    int bitsPerRawSample = 0;
    int frames = 0;
    int profile = 0;
};

StreamInfo probe(const QString& path) {
    StreamInfo info;
    AVFormatContext* format = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    require(avformat_open_input(&format, encodedPath.constData(), nullptr, nullptr) == 0,
            "Could not reopen an exported file.");
    require(avformat_find_stream_info(format, nullptr) >= 0,
            "Could not read the exported stream info.");
    const int index = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    require(index >= 0, "The exported file has no video stream.");
    const AVCodecParameters* parameters = format->streams[index]->codecpar;
    info.codec = QString::fromLatin1(avcodec_get_name(parameters->codec_id));
    info.profile = parameters->profile;
    info.pixelFormat = QString::fromLatin1(
        av_get_pix_fmt_name(static_cast<AVPixelFormat>(parameters->format)));
    info.width = parameters->width;
    info.height = parameters->height;
    info.bitsPerRawSample = parameters->bits_per_raw_sample;
    if (std::getenv("FX_EXPORT_DIAG")) {
        std::printf("  nb_frames=%lld duration=%lld tb=%d/%d\n",
                    static_cast<long long>(format->streams[index]->nb_frames),
                    static_cast<long long>(format->streams[index]->duration),
                    format->streams[index]->time_base.num,
                    format->streams[index]->time_base.den);
    }
    AVPacket* packet = av_packet_alloc();
    while (av_read_frame(format, packet) >= 0) {
        if (packet->stream_index == index) {
            ++info.frames;
        }
        av_packet_unref(packet);
    }
    av_packet_free(&packet);
    avformat_close_input(&format);
    return info;
}

// Decodes the first video frame of a planar GBR file and counts the distinct
// values of its red plane (plane 2).
int distinctRedValues(const QString& path) {
    AVFormatContext* format = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    require(avformat_open_input(&format, encodedPath.constData(), nullptr, nullptr) == 0 &&
                avformat_find_stream_info(format, nullptr) >= 0,
            "Could not reopen the FFV1 file.");
    const AVCodec* codec = nullptr;
    const int index = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    AVCodecContext* decoder = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(decoder, format->streams[index]->codecpar);
    require(avcodec_open2(decoder, codec, nullptr) == 0, "Could not open the FFV1 decoder.");
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    bool decoded = false;
    while (!decoded && av_read_frame(format, packet) >= 0) {
        if (packet->stream_index == index && avcodec_send_packet(decoder, packet) == 0 &&
            avcodec_receive_frame(decoder, frame) == 0) {
            decoded = true;
        }
        av_packet_unref(packet);
    }
    require(decoded && frame->format == AV_PIX_FMT_GBRP16LE,
            "The FFV1 16-bit file did not decode to gbrp16le.");
    std::vector<bool> seen(65536, false);
    int distinct = 0;
    for (int y = 0; y < frame->height; ++y) {
        const auto* row = reinterpret_cast<const std::uint16_t*>(
            frame->data[2] + static_cast<std::ptrdiff_t>(y) * frame->linesize[2]);
        for (int x = 0; x < frame->width; ++x) {
            if (!seen[row[x]]) {
                seen[row[x]] = true;
                ++distinct;
            }
        }
    }
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&decoder);
    avformat_close_input(&format);
    return distinct;
}

// Decodes the first video frame and returns one channel (0 = red, 3 = alpha)
// of three pixels on the middle row (left edge, center, right edge) in [0, 1].
std::vector<double> decodedChannel(const QString& path, int channel) {
    AVFormatContext* format = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    require(avformat_open_input(&format, encodedPath.constData(), nullptr, nullptr) == 0 &&
                avformat_find_stream_info(format, nullptr) >= 0,
            "Could not reopen an alpha export.");
    const AVCodec* codec = nullptr;
    const int index = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    AVCodecContext* decoder = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(decoder, format->streams[index]->codecpar);
    require(avcodec_open2(decoder, codec, nullptr) == 0, "Could not open the decoder.");
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    bool decoded = false;
    while (!decoded && av_read_frame(format, packet) >= 0) {
        if (packet->stream_index == index && avcodec_send_packet(decoder, packet) == 0 &&
            avcodec_receive_frame(decoder, frame) == 0) {
            decoded = true;
        }
        av_packet_unref(packet);
    }
    require(decoded, "The alpha export did not decode.");
    const AVPixFmtDescriptor* description =
        av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame->format));
    require(channel != 3 || (description && (description->flags & AV_PIX_FMT_FLAG_ALPHA)),
            "The decoded alpha export has no alpha plane.");
    SwsContext* scaler = sws_getContext(
        frame->width, frame->height, static_cast<AVPixelFormat>(frame->format),
        frame->width, frame->height, AV_PIX_FMT_RGBA64LE, SWS_POINT, nullptr, nullptr,
        nullptr);
    std::vector<std::uint16_t> rgba(static_cast<std::size_t>(frame->width) * frame->height * 4);
    std::uint8_t* target[] = {reinterpret_cast<std::uint8_t*>(rgba.data()), nullptr, nullptr,
                              nullptr};
    const int targetStride[] = {frame->width * 8, 0, 0, 0};
    sws_scale(scaler, frame->data, frame->linesize, 0, frame->height, target, targetStride);
    const int row = frame->height / 2;
    std::vector<double> alpha;
    for (int x : {0, frame->width / 2, frame->width - 1}) {
        alpha.push_back(rgba[(static_cast<std::size_t>(row) * frame->width + x) * 4 + channel] /
                        65535.0);
    }
    sws_freeContext(scaler);
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&decoder);
    avformat_close_input(&format);
    return alpha;
}

StreamInfo encode(const QString& path, const ExportFormat& format, bool deepSource) {
    FFmpegVideoEncoder encoder;
    QString error;
    if (!encoder.open(path, format, FrameRate(24, 1), true, &error)) {
        std::fprintf(stderr, "open: %s\n", qPrintable(error));
        require(false, "Could not open the export encoder.");
    }
    QImage frame(format.resolution, deepSource ? QImage::Format_RGBA64
                                               : QImage::Format_RGBA8888);
    for (int y = 0; y < frame.height(); ++y) {
        for (int x = 0; x < frame.width(); ++x) {
            // Red is a fine ramp over all pixels: 8 bit can hold at most 256
            // of its values, 16 bit thousands. Alpha ramps from transparent
            // (left) to opaque (right); opaque formats ignore it.
            frame.setPixelColor(x, y, QColor::fromRgbF(
                static_cast<float>(y * frame.width() + x) /
                    static_cast<float>(frame.width() * frame.height()),
                static_cast<float>(y) / frame.height(), 0.25F,
                static_cast<float>(x) / static_cast<float>(frame.width() - 1)));
        }
    }
    for (int index = 0; index < 3; ++index) {
        require(encoder.encodeVideoFrame(frame, index, &error),
                "Could not encode an export frame.");
    }
    const std::vector<float> silence(MaxSpeakers * 6000, 0.0F);
    if (!encoder.encodeAudioSamples(silence.data(), 6000, &error)) {
        std::fprintf(stderr, "audio: %s\n", qPrintable(error));
        require(false, "Could not encode export audio.");
    }
    require(encoder.finish(&error), "Could not finalize the export file.");
    return probe(path);
}

// Noise is the worst for an encoder that saves: a lossless one gives every sample back.
void testLosslessAv1(const QTemporaryDir& directory) {
    ExportFormat format;
    format.codec = ExportCodec::AV1Lossless;
    format.bitDepth = 10;
    format.container = QStringLiteral("mkv");
    format.resolution = QSize(256, 144);
    const QString path = directory.filePath(QStringLiteral("av1-lossless.mkv"));
    constexpr int Frames = 3;
    const auto levelAt = [](int frame, int x, int y) { // 16 bit
        std::uint32_t h = static_cast<std::uint32_t>(x * 374761393 + y * 668265263 + frame * 1274126177);
        h = (h ^ (h >> 13)) * 1103515245U;
        return static_cast<int>((h ^ (h >> 16)) & 0xffffU);
    };
    // What the encoder is given, converted as FFmpegVideoEncoder does.
    std::vector<std::array<std::vector<std::uint16_t>, 3>> given;
    SwsContext* scaler = sws_getContext(format.resolution.width(), format.resolution.height(), AV_PIX_FMT_RGBA64LE, format.resolution.width(), format.resolution.height(),
                                        AV_PIX_FMT_YUV420P10LE, SWS_BICUBIC | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INT, nullptr, nullptr, nullptr);
    sws_setColorspaceDetails(scaler, sws_getCoefficients(SWS_CS_ITU709), 1, sws_getCoefficients(SWS_CS_ITU709), 0, 0, 1 << 16, 1 << 16);
    {
        FFmpegVideoEncoder encoder;
        QString error;
        require(encoder.open(path, format, FrameRate(24, 1), false, &error), qPrintable(error));
        for (int index = 0; index < Frames; ++index) {
            QImage frame(format.resolution, QImage::Format_RGBA64);
            for (int y = 0; y < frame.height(); ++y) {
                auto* row = reinterpret_cast<QRgba64*>(frame.scanLine(y));
                for (int x = 0; x < frame.width(); ++x) {
                    row[x] = QRgba64::fromRgba64(static_cast<quint16>(levelAt(index, x, y)), static_cast<quint16>(levelAt(index + 7, x, y)),
                                                 static_cast<quint16>(levelAt(index + 13, x, y)), 0xffff);
                }
            }
            const std::size_t samples = static_cast<std::size_t>(frame.width()) * static_cast<std::size_t>(frame.height());
            auto& planes = given.emplace_back();
            planes = {std::vector<std::uint16_t>(samples), std::vector<std::uint16_t>(samples / 4), std::vector<std::uint16_t>(samples / 4)};
            const uint8_t* const from[] = {frame.constBits()};
            const int fromStride[] = {static_cast<int>(frame.bytesPerLine())};
            uint8_t* const to[] = {reinterpret_cast<uint8_t*>(planes[0].data()), reinterpret_cast<uint8_t*>(planes[1].data()), reinterpret_cast<uint8_t*>(planes[2].data())};
            const int toStride[] = {2 * frame.width(), frame.width(), frame.width()};
            sws_scale(scaler, from, fromStride, 0, frame.height(), to, toStride);
            require(encoder.encodeVideoFrame(frame, index, &error), qPrintable(error));
        }
        sws_freeContext(scaler);
        require(encoder.finish(&error), qPrintable(error));
    }
    AVFormatContext* file = nullptr;
    const AVCodec* codec = nullptr;
    require(avformat_open_input(&file, path.toUtf8().constData(), nullptr, nullptr) == 0 && avformat_find_stream_info(file, nullptr) >= 0, "Could not reopen the AV1 file.");
    const int index = av_find_best_stream(file, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    AVCodecContext* decoder = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(decoder, file->streams[index]->codecpar);
    require(avcodec_open2(decoder, codec, nullptr) == 0, "Could not open the AV1 decoder.");
    AVPacket* packet = av_packet_alloc();
    AVFrame* picture = av_frame_alloc();
    int seen = 0;
    int worst = 0;
    bool ends = false;
    while (!ends) {
        ends = av_read_frame(file, packet) < 0;
        avcodec_send_packet(decoder, ends ? nullptr : packet);
        while (avcodec_receive_frame(decoder, picture) == 0) {
            require(picture->format == AV_PIX_FMT_YUV420P10LE, "Lossless AV1 must decode to 10 bit 4:2:0.");
            for (int plane = 0; plane < 3; ++plane) {
                const int width = plane == 0 ? picture->width : picture->width / 2;
                const int height = plane == 0 ? picture->height : picture->height / 2;
                for (int y = 0; y < height; ++y) {
                    const auto* row = reinterpret_cast<const std::uint16_t*>(picture->data[plane] + y * picture->linesize[plane]);
                    for (int x = 0; x < width; ++x) {
                        const int expected = given.at(static_cast<std::size_t>(seen))[static_cast<std::size_t>(plane)][static_cast<std::size_t>(y * width + x)];
                        worst = std::max(worst, std::abs(static_cast<int>(row[x]) - expected));
                    }
                }
            }
            ++seen;
        }
        av_packet_unref(packet);
    }
    av_frame_free(&picture);
    av_packet_free(&packet);
    avcodec_free_context(&decoder);
    avformat_close_input(&file);
    std::printf("av1-lossless.mkv -> %d frames, worst error %d of 1023\n", seen, worst);
    require(seen == Frames && worst == 0, "Lossless AV1 must give every sample back.");
}

void testEncoders(const QTemporaryDir& directory) {
    struct Case {
        ExportCodec codec;
        int requestedBits;
        const char* file;
        const char* codecName;
        const char* pixelFormat;
        bool alpha = false;
    };
    const Case cases[] = {
        {ExportCodec::ProRes422HQ, 8, "prores422.mov", "prores", "yuv422p10le"},
        {ExportCodec::ProRes4444, 16, "prores4444.mov", "prores", "yuv444p12le"},
        {ExportCodec::DNxHRHQX, 12, "dnxhr.mov", "dnxhd", "yuv422p10le"},
        {ExportCodec::FFV1, 8, "ffv1-8.mkv", "ffv1", "bgr0"},
        {ExportCodec::FFV1, 10, "ffv1-10.mkv", "ffv1", "gbrp10le"},
        {ExportCodec::FFV1, 12, "ffv1-12.mkv", "ffv1", "gbrp12le"},
        {ExportCodec::FFV1, 16, "ffv1-16.mkv", "ffv1", "gbrp16le"},
        // With alpha: ProRes 4444 writes a 16-bit alpha plane next to the
        // 12-bit color, FFV1 an alpha plane at the chosen depth.
        {ExportCodec::ProRes4444, 12, "prores4444-alpha.mov", "prores", "yuva444p12le", true},
        {ExportCodec::FFV1, 8, "ffv1-8-alpha.mkv", "ffv1", "bgra", true},
        {ExportCodec::FFV1, 10, "ffv1-10-alpha.mkv", "ffv1", "gbrap10le", true},
        {ExportCodec::FFV1, 12, "ffv1-12-alpha.mkv", "ffv1", "gbrap12le", true},
        {ExportCodec::FFV1, 16, "ffv1-16-alpha.mkv", "ffv1", "gbrap16le", true},
    };
    for (const Case& testCase : cases) {
        ExportFormat format;
        format.codec = testCase.codec;
        format.bitDepth = testCase.requestedBits;
        format.alpha = testCase.alpha;
        // DNxHR needs a width that is a multiple of 16 with its macroblocks.
        format.resolution = QSize(512, 288);
        const StreamInfo info = encode(directory.filePath(QString::fromLatin1(testCase.file)),
                                       format, format.normalized().bitDepth > 8);
        std::printf("%-14s -> %s %s %dx%d %d frames\n", testCase.file,
                    qPrintable(info.codec), qPrintable(info.pixelFormat), info.width,
                    info.height, info.frames);
        require(info.codec == QString::fromLatin1(testCase.codecName),
                "The exported stream has the wrong codec.");
        require(info.pixelFormat == QString::fromLatin1(testCase.pixelFormat),
                "The exported stream has the wrong pixel format.");
        require(info.width == 512 && info.height == 288 && info.frames == 3,
                "The exported stream has the wrong size or frame count.");
        if (testCase.alpha) {
            // The source alpha ramps 0 -> 1 from left to right.
            const std::vector<double> alpha =
                decodedChannel(directory.filePath(QString::fromLatin1(testCase.file)), 3);
            std::printf("%-14s    alpha left %.3f, center %.3f, right %.3f\n", "",
                        alpha[0], alpha[1], alpha[2]);
            require(alpha[0] < 0.01 && alpha[2] > 0.99 && std::abs(alpha[1] - 0.5) < 0.02,
                    "The exported alpha channel does not match the source alpha.");
        }
    }

    const int redValues = distinctRedValues(directory.filePath(QStringLiteral("ffv1-16.mkv")));
    std::printf("ffv1-16 red plane: %d distinct values\n", redValues);
    // Opaque formats drop the source alpha without premultiplying: the left
    // edge (alpha 0) keeps its red value (~0.5 on the middle row).
    const std::vector<double> red =
        decodedChannel(directory.filePath(QStringLiteral("ffv1-16.mkv")), 0);
    std::printf("ffv1-16 red on the middle row: %.3f %.3f %.3f\n", red[0], red[1], red[2]);
    require(std::abs(red[0] - 0.5) < 0.01, "Opaque exports must not premultiply alpha.");
    require(redValues > 4096, "A 16-bit export must keep more than 8-bit precision.");
}

QString audioCodec(const QString& path) {
    AVFormatContext* format = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    require(avformat_open_input(&format, encodedPath.constData(), nullptr, nullptr) == 0 &&
                avformat_find_stream_info(format, nullptr) >= 0,
            "Could not reopen an exported file.");
    const int index = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    const QString name = index >= 0
        ? QString::fromLatin1(avcodec_get_name(format->streams[index]->codecpar->codec_id))
        : QString();
    avformat_close_input(&format);
    return name;
}

// HEVC and AV1 through the encoder FFmpeg finds at run time (NVENC, AMF,
// QSV, SVT-AV1, Media Foundation). A codec without a working encoder on this
// machine is skipped, as the export dialog disables it.
void testRuntimeEncoders(const QTemporaryDir& directory) {
    // The FFmpeg next to the executable must be vcpkg's build (SVT-AV1 is compiled
    // in whatever the hardware): Qt's FFmpeg DLLs have the same names but no
    // NVENC/AMF/SVT-AV1, and a deploy step must not swap them in.
    require(avcodec_find_encoder_by_name("libsvtav1") != nullptr,
            "The loaded FFmpeg is not the vcpkg build (no SVT-AV1): check the DLL deployment.");
    struct Case {
        ExportCodec codec;
        int bits;
        const char* container;
        const char* file;
        const char* codecName;
        const char* audio;
    };
    const Case cases[] = {
        {ExportCodec::H264, 8, "mp4", "h264.mp4", "h264", "aac"},
        {ExportCodec::H264, 8, "mov", "h264.mov", "h264", "pcm_s24le"},
        {ExportCodec::HEVC, 10, "mp4", "hevc-10.mp4", "hevc", "aac"},
        {ExportCodec::HEVC, 8, "mkv", "hevc-8.mkv", "hevc", "pcm_s24le"},
        {ExportCodec::HEVC, 10, "mov", "hevc-10.mov", "hevc", "pcm_s24le"},
        {ExportCodec::AV1, 10, "mp4", "av1-10.mp4", "av1", "aac"},
        {ExportCodec::AV1, 8, "mkv", "av1-8.mkv", "av1", "pcm_s24le"},
    };
    for (const Case& testCase : cases) {
        ExportFormat format;
        format.codec = testCase.codec;
        format.bitDepth = testCase.bits;
        format.container = QString::fromLatin1(testCase.container);
        format.resolution = QSize(512, 288);
        const ExportEncoderChoice choice = FFmpegVideoEncoder::selectEncoder(format);
        if (!choice.available()) {
            std::printf("%-14s skipped: %s\n", testCase.file, qPrintable(choice.reason));
            continue;
        }
        const QString path = directory.filePath(QString::fromLatin1(testCase.file));
        const StreamInfo info = encode(path, format, testCase.bits > 8);
        const QString audio = audioCodec(path);
        std::printf("%-14s -> %s %s %dx%d %d frames, audio %s (%s, %s)\n", testCase.file,
                    qPrintable(info.codec), qPrintable(info.pixelFormat), info.width,
                    info.height, info.frames, qPrintable(audio), qPrintable(choice.encoderName),
                    choice.hardware ? "hardware" : "software");
        require(info.codec == QString::fromLatin1(testCase.codecName),
                "The exported stream has the wrong codec.");
        const bool tenBit = info.pixelFormat.contains(QStringLiteral("10")) ||
                            info.pixelFormat == QStringLiteral("p010le");
        require(tenBit == (testCase.bits == 10),
                "The exported stream has the wrong bit depth.");
        require(info.pixelFormat.contains(QStringLiteral("420")) ||
                    info.pixelFormat == QStringLiteral("p010le") ||
                    info.pixelFormat == QStringLiteral("nv12"),
                "H.264, HEVC and AV1 exports must be 4:2:0.");
        if (testCase.codec == ExportCodec::H264) {
            // High profile 8-bit 4:2:0 plays everywhere; High 4:4:4 (what Qt
            // Multimedia used to write) does not.
            require(info.profile == AV_PROFILE_H264_HIGH && info.pixelFormat != QStringLiteral("yuv444p"),
                    "H.264 exports must use the High profile, 8-bit 4:2:0.");
        }
        require(info.width == 512 && info.height == 288 && info.frames == 3,
                "The exported stream has the wrong size or frame count.");
        require(audio == QString::fromLatin1(testCase.audio),
                "The exported audio codec does not fit the container.");
    }
}

// Every channel of an MXF file has the label of its speaker, the header still
// fits, and the reader finds the speakers by the labels.
void checkMxfLabels(const QString& path, SpeakerLayout layout, const std::vector<float>& tones,
                    const std::function<void(const QString&)>& fail) {
    const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "The MXF file cannot be opened.");
    const QByteArray head = file.read(64 * 1024);
    const auto utf16 = [](const char* text) {
        QByteArray bytes;
        for (; *text != '\0'; ++text) {
            bytes += '\0';
            bytes += *text;
        }
        return bytes;
    };
    const QByteArray channelSet = QByteArray::fromHex("060e2b34025301010d01010101016b00");
    const QByteArray groupSet = QByteArray::fromHex("060e2b34025301010d01010101016c00");
    if (head.count(channelSet) != info.channels || head.count(groupSet) != 1) {
        fail(QStringLiteral("%1 channel labels and %2 groups").arg(head.count(channelSet)).arg(head.count(groupSet)));
    }
    if (head.contains(utf16("YosuLabels"))) {
        fail(QStringLiteral("the reserve is still there"));
    }
    if (info.channels > 8) {
        const char* symbol = layout == SpeakerLayout::Surround712 ? "chLts" : "chLw";
        const char* ul = layout == SpeakerLayout::Surround712 ? "060e2b340401010d03020130010a0000"
                                                              : "060e2b34040101050e09010104010000";
        if (!head.contains(utf16(symbol)) || !head.contains(QByteArray::fromHex(ul))) {
            fail(QStringLiteral("no label ") + QLatin1String(symbol));
        }
    }
    AudioSourceReader reader;
    if (!reader.open(path, 48000, AudioSourceReader::ChannelMode::Native)) {
        fail(reader.error());
    }
    const SourceChannels& read = reader.channels();
    std::vector<float> samples(static_cast<std::size_t>(read.count) * 20000);
    if (read.count != info.channels || reader.read(samples.data(), 20000) != 20000) {
        fail(QStringLiteral("the reader finds %1 channels").arg(read.count));
    }
    for (int channel = 0; channel < info.channels; ++channel) {
        // Speakers sound alike in our order and in the one of the mask.
        int expected = info.speakers[static_cast<std::size_t>(channel)].maskBit;
        if (layout == SpeakerLayout::Surround51 && channel >= 4) {
            expected = channel == 4 ? 9 : 10; // FFmpeg takes Ls and Rs for the side pair
        }
        const auto begin = read.maskBits.begin();
        const auto found = std::find(begin, begin + read.count, expected);
        if (found == begin + read.count) {
            fail(QStringLiteral("no speaker %1").arg(expected));
        }
        const auto at = static_cast<std::size_t>(found - begin);
        double worst = 0.0;
        for (std::size_t frame = 0; frame < 20000; ++frame) {
            worst = std::max(worst, static_cast<double>(std::abs(
                samples[frame * static_cast<std::size_t>(read.count) + at] -
                tones[frame * static_cast<std::size_t>(info.channels) + static_cast<std::size_t>(channel)])));
        }
        if (worst > 1e-5) {
            fail(QStringLiteral("channel %1 is another (%2)").arg(channel + 1).arg(worst));
        }
    }
}

// The audio stream: rules, and every codec, container and layout written with
// one tone per channel and read back.
void testAudio(const QTemporaryDir& directory) {
    for (const char* container : {"mp4", "mov", "mkv", "mxf"}) {
        require(!exportAudioCodecs(QString::fromLatin1(container)).isEmpty(), "A container without audio.");
    }
    ExportFormat rules;
    rules.container = QStringLiteral("mp4");
    rules.audio = {ExportAudioCodec::Pcm24, SpeakerLayout::Surround71};
    require(rules.normalized().audio == ExportAudio{ExportAudioCodec::Aac, SpeakerLayout::Surround71},
            "PCM in MP4 must become AAC and keep 7.1.");
    rules.audio = {ExportAudioCodec::Eac3, SpeakerLayout::Surround71};
    require(rules.normalized().audio.layout == SpeakerLayout::Stereo,
            "E-AC-3 ends at 5.1: 7.1 must become stereo.");
    rules.audio = {ExportAudioCodec::Aac, SpeakerLayout::Surround91};
    require(rules.normalized().audio.layout == SpeakerLayout::Stereo, "AAC cannot hold 9.1.");
    // The export without a window: the channels of the project, as far as they fit.
    const ExportAudio film = exportAudioFor(QStringLiteral("mkv"), QStringLiteral("pcm24"), SpeakerLayout::Surround51);
    require(film.codec == ExportAudioCodec::Pcm24 && film.layout == SpeakerLayout::Surround51, "5.1 in PCM.");
    const ExportAudio copy = exportAudioFor(QStringLiteral("mp4"), QStringLiteral("pcm24"), SpeakerLayout::Surround51);
    require(copy.codec == ExportAudioCodec::Aac && copy.layout == SpeakerLayout::Surround51, "MP4 without PCM: AAC, still 5.1.");
    require(exportAudioFor(QStringLiteral("mp4"), QStringLiteral("eac3"), SpeakerLayout::Surround71).layout == SpeakerLayout::Stereo,
            "E-AC-3 ends at 5.1.");
    require(exportAudioFor(QStringLiteral("mkv"), QString(), SpeakerLayout::Headphones).layout == SpeakerLayout::Stereo,
            "The headphone layout is not written.");

    struct Video {
        ExportCodec codec;
        const char* container;
    };
    int files = 0;
    for (const Video& video : {Video{ExportCodec::ProRes422HQ, "mov"}, Video{ExportCodec::ProRes422HQ, "mxf"},
                               Video{ExportCodec::DNxHRHQX, "mxf"}, Video{ExportCodec::FFV1, "mkv"},
                               Video{ExportCodec::H264, "mp4"}}) {
        for (const ExportAudioCodec codec : exportAudioCodecs(QString::fromLatin1(video.container))) {
            for (const SpeakerLayout layout : speakerLayouts()) {
                ExportFormat format;
                format.codec = video.codec;
                format.container = QString::fromLatin1(video.container);
                format.resolution = QSize(256, 128);
                format.audio = {codec, layout};
                if (format.normalized().audio.layout != layout) {
                    continue;
                }
                if (!FFmpegVideoEncoder::selectEncoder(format).available()) {
                    continue;
                }
                const QString name = QStringLiteral("%1 %2 %3").arg(
                    format.container, exportAudioCodecSpec(codec).id,
                    QLatin1String(speakerLayoutInfo(layout).id));
                const QString path = directory.filePath(QStringLiteral("audio.") + format.container);
                const int channels = speakerCount(layout);
                FFmpegVideoEncoder encoder;
                QString error;
                const auto fail = [&](const QString& what) {
                    std::fprintf(stderr, "%s: %s\n", qPrintable(name), qPrintable(what));
                    require(false, "An audio stream is wrong.");
                };
                if (!encoder.open(path, format, FrameRate(24, 1), true, &error)) {
                    fail(error);
                }
                QImage frame(format.resolution, QImage::Format_RGBA8888);
                frame.fill(Qt::gray);
                std::vector<float> tones(static_cast<std::size_t>(channels) * 24000);
                for (int sample = 0; sample < 24000; ++sample) {
                    for (int channel = 0; channel < channels; ++channel) {
                        tones[static_cast<std::size_t>(sample * channels + channel)] = static_cast<float>(
                            0.4 * std::sin(6.283185307 * (300.0 + 170.0 * channel) * sample / 48000.0));
                    }
                }
                for (int index = 0; index < 12; ++index) {
                    if (!encoder.encodeVideoFrame(frame, index, &error) ||
                        !encoder.encodeAudioSamples(tones.data() + index * 2000 * channels, 2000, &error)) {
                        fail(error);
                    }
                }
                if (!encoder.finish(&error)) {
                    fail(error);
                }
                ++files;
                int rate = 0;
                int count = 0;
                const std::vector<float> read = fxtest::decodeAudioReference(path, &rate, &count);
                if (format.container == QStringLiteral("mxf")) {
                    checkMxfLabels(path, layout, tones, fail);
                }
                // Our own files come back with their speakers, whatever the
                // container can say.
                AudioSourceReader reader;
                if (channels > 2 && reader.open(path, 48000, AudioSourceReader::ChannelMode::Native)) {
                    std::uint64_t speakers = 0;
                    for (int channel = 0; channel < reader.channels().count; ++channel) {
                        speakers |= std::uint64_t{1} << reader.channels().maskBits[static_cast<std::size_t>(channel)];
                    }
                    if (reader.channels().ambisonicOrder != 0 ||
                        (speakers != speakerLayoutInfo(layout).channelMask() && layout != SpeakerLayout::Surround51)) {
                        fail(QStringLiteral("comes back as speakers %1").arg(speakers, 0, 16));
                    }
                }
                if (rate != 48000 || count != channels) {
                    fail(QStringLiteral("read as %1 Hz with %2 channels").arg(rate).arg(count));
                }
                for (int channel = 0; channel < channels; ++channel) {
                    const Speaker& speaker = speakerLayoutInfo(layout).speakers[static_cast<std::size_t>(channel)];
                    const fxtest::ToneAnalysis tone = fxtest::analyseChannel(
                        read, channels, channel, rate, 300.0 + 170.0 * channel,
                        300.0 + 170.0 * ((channel + 1) % channels), 6000, 9600);
                    if (tone.otherToneRatio > 0.05 || (!speaker.lowFrequency && tone.expectedToneRatio < 0.9)) {
                        fail(QStringLiteral("%1 is not in its place").arg(QLatin1String(speaker.label)));
                    }
                }
                // MOV names the speakers, 9.x and height included.
                if (format.container == QStringLiteral("mov") && codec != ExportAudioCodec::Aac) {
                    AVFormatContext* file = nullptr;
                    require(avformat_open_input(&file, path.toUtf8().constData(), nullptr, nullptr) == 0,
                            "Could not reopen a MOV file.");
                    const int stream = av_find_best_stream(file, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
                    const AVChannelLayout& written = file->streams[stream]->codecpar->ch_layout;
                    for (int channel = 0; channel < channels; ++channel) {
                        const int got = av_channel_layout_channel_from_index(&written, static_cast<unsigned>(channel));
                        const int wanted = speakerLayoutInfo(layout).speakers[static_cast<std::size_t>(channel)].maskBit;
                        // Core Audio calls the surrounds of 5.1 side.
                        if (got != wanted && !(layout == SpeakerLayout::Surround51 && got == wanted + 5)) {
                            fail(QStringLiteral("channel %1 is speaker %2, not %3").arg(channel).arg(got).arg(wanted));
                        }
                    }
                    avformat_close_input(&file);
                }
            }
        }
    }
    std::printf("audio streams: %d files, every channel in its place\n", files);
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication application(argc, argv);
    testCodecRules();
    testOrientation();
    // FX_EXPORT_TEST_OUTPUT=<dir> keeps the written files for inspection.
    QTemporaryDir directory(qEnvironmentVariableIsEmpty("FX_EXPORT_TEST_OUTPUT")
                                ? QString()
                                : qEnvironmentVariable("FX_EXPORT_TEST_OUTPUT") +
                                      QStringLiteral("/fx-export-XXXXXX"));
    require(directory.isValid(), "Could not create a temporary directory.");
    directory.setAutoRemove(qEnvironmentVariableIsEmpty("FX_EXPORT_TEST_OUTPUT"));
    testEncoders(directory);
    testLosslessAv1(directory);
    testRuntimeEncoders(directory);
    testAudio(directory);
    std::printf("output: %s\n", qPrintable(directory.path()));
    std::printf("export_format_tests passed\n");
    return 0;
}
