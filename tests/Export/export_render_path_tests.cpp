// Render paths and runtime dependencies of the export.
//
// 1. Dependencies: the FFmpeg next to the executable is the vcpkg build the
//    headers belong to (same major versions, NVENC/AMF/SVT-AV1 compiled in,
//    all encoders of the codec table, swresample),
//    OpenColorIO loads its config, glslang compiles a compute shader, and
//    every SPIR-V binary the renderers load is deployed.
// 2. Render paths: every codec of the export table goes through the real
//    export dialog (timeline with a still clip and an audio clip) on the GPU
//    path and, for comparison, on the CPU path. Each file is decoded frame by
//    frame: codec, pixel format, size, frame count, no decode errors, colour
//    of the first and last frame, alpha where the codec carries it, and the
//    audio stream (codec, duration).
// 3. 10-bit sources keep their precision; 4. effects run on the GPU.
// 5. Audio export: a timeline of WAV, MP4 (video file with its own A/V
//    offset) and muted M4A clips with a fader, exported to MP4 (AAC), MOV
//    and MKV (PCM): codec, rate, length, silence, sample-accurate clip
//    starts, levels, mute and channel assignment of the decoded file.
//
// Runs on the native platform so the GPU path has a Vulkan device; without
// one the GPU cases fall back to the CPU and are reported as such.

#include "App/Export/VideoExportDialog.h"
#include "Support/MatteModel.h"
#include "Support/StartingTracks.h"
#include "Support/MediaFixtures.h"
#include "backend/Color/ColorManagement.h"
#include "backend/Effects/Grading/ColorCorrection.h"
#include "backend/Export/Format/ExportFormat.h"
#include "backend/Export/Encode/FFmpegVideoEncoder.h"
#include "backend/Files/ProgramFiles.h"
#include "backend/RenderCore/Device/VulkanContext.h"
#include "backend/RenderCore/Device/VulkanShaderCompiler.h"
#include "backend/Viewer/Decode/FFmpegVideoDecoder.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDataStream>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QPushButton>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const QString& message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", qPrintable(message));
        std::fflush(stderr);
        ++failures;
    }
}

void require(bool condition, const QString& message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", qPrintable(message));
        std::exit(1);
    }
}

// --- 1. Dependencies ------------------------------------------------------------

void testDependencies() {
    std::printf("== dependencies\n");
    // Same major versions as the headers: a DLL of another FFmpeg build with
    // the same file name would load, but break the ABI or lack features.
    check(static_cast<int>(avcodec_version() >> 16) == LIBAVCODEC_VERSION_MAJOR &&
              static_cast<int>(avformat_version() >> 16) == LIBAVFORMAT_VERSION_MAJOR &&
              static_cast<int>(swscale_version() >> 16) == LIBSWSCALE_VERSION_MAJOR &&
              static_cast<int>(swresample_version() >> 16) == LIBSWRESAMPLE_VERSION_MAJOR,
          QStringLiteral("FFmpeg runtime and header major versions differ."));
    std::printf("FFmpeg %s\n", av_version_info());
    // Compiled into vcpkg's build whatever the hardware; Qt's FFmpeg DLLs of
    // the same names lack them.
    for (const char* name : {"libsvtav1", "hevc_nvenc", "av1_nvenc", "h264_nvenc", "hevc_amf",
                             "h264_amf", "h264_mf", "hevc_mf", "prores_ks", "dnxhd", "ffv1",
                             "aac", "pcm_s16le", "libopenh264"}) {
        check(avcodec_find_encoder_by_name(name) != nullptr,
              QStringLiteral("FFmpeg encoder %1 is missing: wrong FFmpeg DLLs deployed?")
                  .arg(QString::fromLatin1(name)));
    }
    // dav1d: software AV1 decoding (FFmpeg's own AV1 decoder needs a hardware
    // accelerator); without it exported AV1 files cannot be checked or viewed.
    check(avcodec_find_decoder_by_name("libdav1d") != nullptr,
          QStringLiteral("FFmpeg has no dav1d (software AV1) decoder."));
    for (AVCodecID decoder : {AV_CODEC_ID_PRORES, AV_CODEC_ID_H264, AV_CODEC_ID_HEVC,
                              AV_CODEC_ID_AV1, AV_CODEC_ID_DNXHD, AV_CODEC_ID_FFV1,
                              AV_CODEC_ID_AAC}) {
        check(avcodec_find_decoder(decoder) != nullptr,
              QStringLiteral("FFmpeg decoder %1 is missing.")
                  .arg(QString::fromLatin1(avcodec_get_name(decoder))));
    }

    const ColorManagement& color = ColorManagement::instance();
    std::printf("OpenColorIO: %s (%s)\n", qPrintable(color.ocioVersion()),
                color.isOcioAvailable() ? "loaded" : "not available");
    check(color.isOcioAvailable() && color.colorSpaces().size() > 10,
          QStringLiteral("OpenColorIO did not load its config."));

    QString compileError;
    const QByteArray spirv = VulkanShaderCompiler::compileCompute(
        "#version 450\nlayout(local_size_x = 1) in;\n"
        "layout(set = 0, binding = 0) buffer B { float v[]; } b;\n"
        "void main() { b.v[0] = 1.0; }\n",
        &compileError);
    check(!spirv.isEmpty() && spirv.size() % 4 == 0 &&
              *reinterpret_cast<const quint32*>(spirv.constData()) == 0x07230203U,
          QStringLiteral("glslang did not produce SPIR-V: %1").arg(compileError));
    QString brokenError;
    check(VulkanShaderCompiler::compileCompute("#version 450\nvoid main() { x = 1; }\n",
                                               &brokenError)
                  .isEmpty() &&
              brokenError.contains(QStringLiteral("x")),
          QStringLiteral("glslang must reject broken GLSL with a message."));

    const QString shaders = ProgramFiles::resource(QStringLiteral("shaders/"));
    for (const char* name :
         {"video_export.comp.spv", "video_convert.comp.spv", "video_convert.rgba16f.comp.spv",
          "video_convert.rgba32f.comp.spv",
          "video_viewer.vert.spv", "video_viewer.frag.spv"}) {
        QFile file(shaders + QString::fromLatin1(name));
        check(file.open(QIODevice::ReadOnly) && file.size() > 0 && file.size() % 4 == 0,
              QStringLiteral("Shader binary %1 is not deployed.").arg(QString::fromLatin1(name)));
    }
    check(QFile::exists(QStringLiteral(":/shaders/video_export.comp")),
          QStringLiteral("The export shader source resource is missing."));
}

// --- 2. Render paths ---------------------------------------------------------------

// 48 kHz stereo 16-bit PCM sine, `seconds` long.
void writeWav(const QString& path, double seconds) {
    const int rate = 48000;
    const int frames = static_cast<int>(seconds * rate);
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), QStringLiteral("Could not write the test WAV."));
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    const quint32 dataBytes = static_cast<quint32>(frames) * 4;
    out.writeRawData("RIFF", 4);
    out << quint32(36 + dataBytes);
    out.writeRawData("WAVEfmt ", 8);
    out << quint32(16) << quint16(1) << quint16(2) << quint32(rate) << quint32(rate * 4)
        << quint16(4) << quint16(16);
    out.writeRawData("data", 4);
    out << dataBytes;
    for (int index = 0; index < frames; ++index) {
        const auto value =
            static_cast<qint16>(std::lround(8000.0 * std::sin(2.0 * M_PI * 440.0 * index / rate)));
        out << value << value;
    }
}

struct DecodedExport {
    QString codec;
    QString pixelFormat;
    QSize size;
    int frames = 0;
    int decodeErrors = 0;
    QColor first;
    QColor last;
    double firstAlpha = 1.0;
    QString audioCodec;
    double audioSeconds = 0.0;
};

QImage toRgba(const AVFrame* frame) {
    QImage rgba(frame->width, frame->height, QImage::Format_RGBA64);
    SwsContext* scaler = sws_getContext(frame->width, frame->height,
                                        static_cast<AVPixelFormat>(frame->format), frame->width,
                                        frame->height, AV_PIX_FMT_RGBA64LE, SWS_POINT, nullptr,
                                        nullptr, nullptr);
    // Matrix and range as tagged in the stream (BT.709 if untagged).
    const int space = frame->colorspace == AVCOL_SPC_BT470BG ||
                              frame->colorspace == AVCOL_SPC_SMPTE170M
                          ? SWS_CS_ITU601
                          : SWS_CS_ITU709;
    const int* coefficients = sws_getCoefficients(space);
    sws_setColorspaceDetails(scaler, coefficients, frame->color_range == AVCOL_RANGE_JPEG ? 1 : 0,
                             coefficients, 1, 0, 1 << 16, 1 << 16);
    uint8_t* planes[4] = {rgba.bits(), nullptr, nullptr, nullptr};
    int strides[4] = {static_cast<int>(rgba.bytesPerLine()), 0, 0, 0};
    sws_scale(scaler, frame->data, frame->linesize, 0, frame->height, planes, strides);
    sws_freeContext(scaler);
    return rgba;
}

DecodedExport decodeExport(const QString& path) {
    DecodedExport result;
    AVFormatContext* format = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    if (avformat_open_input(&format, encodedPath.constData(), nullptr, nullptr) != 0 ||
        avformat_find_stream_info(format, nullptr) < 0) {
        result.decodeErrors = 1;
        if (format) {
            avformat_close_input(&format);
        }
        return result;
    }
    const int video = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    const int audio = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (audio >= 0) {
        const AVStream* stream = format->streams[audio];
        result.audioCodec =
            QString::fromLatin1(avcodec_get_name(stream->codecpar->codec_id));
    }
    if (video < 0) {
        result.decodeErrors = 1;
        avformat_close_input(&format);
        return result;
    }
    const AVCodecParameters* parameters = format->streams[video]->codecpar;
    result.codec = QString::fromLatin1(avcodec_get_name(parameters->codec_id));
    result.pixelFormat = QString::fromLatin1(
        av_get_pix_fmt_name(static_cast<AVPixelFormat>(parameters->format)));
    result.size = QSize(parameters->width, parameters->height);
    const AVCodec* decoder = avcodec_find_decoder(parameters->codec_id);
    AVCodecContext* context = avcodec_alloc_context3(decoder);
    avcodec_parameters_to_context(context, parameters);
    // Strict: report damaged bitstreams instead of concealing them.
    context->err_recognition = AV_EF_EXPLODE | AV_EF_CRCCHECK | AV_EF_BITSTREAM;
    if (avcodec_open2(context, decoder, nullptr) < 0) {
        result.decodeErrors = 1;
        avcodec_free_context(&context);
        avformat_close_input(&format);
        return result;
    }
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    std::int64_t audioSamples = 0;
    int audioRate = 0;
    const auto receive = [&] {
        while (true) {
            const int received = avcodec_receive_frame(context, frame);
            if (received == AVERROR(EAGAIN) || received == AVERROR_EOF) {
                return;
            }
            if (received < 0) {
                ++result.decodeErrors;
                return;
            }
            if ((frame->flags & AV_FRAME_FLAG_CORRUPT) != 0 || frame->decode_error_flags != 0) {
                ++result.decodeErrors;
            }
            const QImage rgba = toRgba(frame);
            const QColor centre = rgba.pixelColor(rgba.width() / 2, rgba.height() / 2);
            if (result.frames == 0) {
                result.first = centre;
                result.firstAlpha = rgba.pixelColor(2, rgba.height() / 2).alphaF();
            }
            result.last = centre;
            ++result.frames;
        }
    };
    while (av_read_frame(format, packet) >= 0) {
        if (packet->stream_index == video) {
            if (avcodec_send_packet(context, packet) < 0) {
                ++result.decodeErrors;
            }
            receive();
        } else if (packet->stream_index == audio) {
            const AVCodecParameters* audioParameters = format->streams[audio]->codecpar;
            audioRate = audioParameters->sample_rate;
            if (packet->duration > 0) {
                audioSamples += av_rescale_q(packet->duration, format->streams[audio]->time_base,
                                             AVRational{1, std::max(1, audioRate)});
            }
        }
        av_packet_unref(packet);
    }
    avcodec_send_packet(context, nullptr);
    receive();
    result.audioSeconds = audioRate > 0 ? static_cast<double>(audioSamples) / audioRate : 0.0;
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&context);
    avformat_close_input(&format);
    return result;
}

struct ExportRun {
    bool succeeded = false;
    QString status;
};

ExportRun runExport(VideoExportRequest request, const QString& path) {
    VideoExportDialog dialog(std::move(request), path);
    dialog.show();
    ExportRun run;
    // The dialog turns its button into "Close" when it completes or fails.
    auto* button = dialog.findChild<QPushButton*>(QStringLiteral("exportClose"));
    auto* status = dialog.findChild<QLabel*>(QStringLiteral("exportStatus"));
    require(button && status, QStringLiteral("The export dialog has no status widgets."));
    const bool finished = QTest::qWaitFor(
        [&] { return button->text() == QStringLiteral("Close"); }, 300000);
    run.status = finished ? status->text() : QStringLiteral("timed out: ") + status->text();
    run.succeeded = dialog.succeeded();
    dialog.close();
    return run;
}

bool close(const QColor& a, const QColor& b, double tolerance) {
    return std::abs(a.redF() - b.redF()) <= tolerance &&
           std::abs(a.greenF() - b.greenF()) <= tolerance &&
           std::abs(a.blueF() - b.blueF()) <= tolerance;
}

struct Case {
    ExportCodec codec;
    int bits;
    const char* container;
    bool alpha;
    const char* expectedCodec;
};

void testRenderPaths(const QTemporaryDir& directory) {
    std::printf("== render paths\n");
    constexpr int Frames = 24; // 1 s at 24 fps
    const QColor sourceColor(200, 120, 60);
    QImage still(320, 180, QImage::Format_RGBA8888);
    still.fill(sourceColor);
    // Left quarter transparent: alpha codecs must keep it.
    for (int y = 0; y < still.height(); ++y) {
        for (int x = 0; x < still.width() / 4; ++x) {
            still.setPixelColor(x, y, QColor(200, 120, 60, 0));
        }
    }
    const QString stillPath = QStringLiteral("still.png");
    const QString wavPath = directory.filePath(QStringLiteral("tone.wav"));
    writeWav(wavPath, 1.0);

    const Case cases[] = {
        {ExportCodec::H264, 8, "mp4", false, "h264"},
        {ExportCodec::H264, 8, "mov", false, "h264"},
        {ExportCodec::HEVC, 10, "mp4", false, "hevc"},
        {ExportCodec::AV1, 10, "mkv", false, "av1"},
        {ExportCodec::ProRes422HQ, 10, "mov", false, "prores"},
        {ExportCodec::ProRes4444, 12, "mov", true, "prores"},
        {ExportCodec::DNxHRHQX, 10, "mov", false, "dnxhd"},
        {ExportCodec::FFV1, 16, "mkv", true, "ffv1"},
    };
    const bool vulkan = VulkanContext::shared(nullptr) != nullptr;
    for (const Case& testCase : cases) {
        for (const VideoExportRequest::Renderer renderer :
             {VideoExportRequest::Renderer::Auto, VideoExportRequest::Renderer::Cpu}) {
            VideoExportRequest request;
            TimelineClip clip;
            clip.id = 1;
            clip.sourcePath = stillPath.toStdString();
            clip.trackId = fxtest::FirstVideoTrack;
            clip.durationFrames = Frames;
            TimelineClip sound;
            sound.id = 2;
            sound.sourcePath = wavPath.toStdString();
            sound.trackId = fxtest::FirstAudioTrack;
            sound.durationFrames = Frames;
            request.timeline = TimelineModel::of({clip, sound});
            request.stillMedia.insert(stillPath, still);
            request.mediaTypes.insert(stillPath, QStringLiteral("image"));
            request.mediaTypes.insert(wavPath, QStringLiteral("audio"));
            request.totalFrames = Frames;
            request.frameRate = FrameRate(24, 1);
            request.format.codec = testCase.codec;
            request.format.bitDepth = testCase.bits;
            request.format.container = QString::fromLatin1(testCase.container);
            request.format.alpha = testCase.alpha;
            request.format.resolution = QSize(640, 360);
            request.format = request.format.normalized();
            request.renderer = renderer;
            const bool cpu = renderer == VideoExportRequest::Renderer::Cpu;
            const QString label = QStringLiteral("%1 %2 bit .%3%4 [%5]")
                                      .arg(exportCodecSpec(testCase.codec).label)
                                      .arg(request.format.bitDepth)
                                      .arg(request.format.container,
                                           testCase.alpha ? QStringLiteral(" alpha") : QString(),
                                           cpu ? QStringLiteral("CPU") : QStringLiteral("GPU"));
            if (exportCodecSpec(testCase.codec).runtimeEncoder &&
                !FFmpegVideoEncoder::selectEncoder(request.format).available()) {
                std::printf("%-40s skipped: no encoder\n", qPrintable(label));
                continue;
            }
            const QString path =
                directory.filePath(QStringLiteral("%1-%2-%3.%4")
                                       .arg(exportCodecSpec(testCase.codec).id)
                                       .arg(request.format.bitDepth)
                                       .arg(cpu ? QStringLiteral("cpu") : QStringLiteral("gpu"),
                                            request.format.container));
            const ExportRun run = runExport(request, path);
            const DecodedExport decoded = decodeExport(path);
            std::printf("%-40s %s | %s %s %dx%d, %d frames, %d errors, rgb %.3f %.3f %.3f, "
                        "alpha %.2f, audio %s %.2f s\n",
                        qPrintable(label), qPrintable(run.status), qPrintable(decoded.codec),
                        qPrintable(decoded.pixelFormat), decoded.size.width(),
                        decoded.size.height(), decoded.frames, decoded.decodeErrors,
                        decoded.first.redF(), decoded.first.greenF(), decoded.first.blueF(),
                        decoded.firstAlpha, qPrintable(decoded.audioCodec),
                        decoded.audioSeconds);
            std::fflush(stdout);
            check(run.succeeded, label + QStringLiteral(": export did not complete: ") +
                                     run.status);
            if (!cpu && vulkan) {
                check(run.status.contains(QStringLiteral("GPU")),
                      label + QStringLiteral(": did not render on the GPU."));
            }
            if (cpu) {
                check(run.status.contains(QStringLiteral("0 GPU")),
                      label + QStringLiteral(": the CPU path used the GPU."));
            }
            check(decoded.codec == QString::fromLatin1(testCase.expectedCodec),
                  label + QStringLiteral(": wrong codec %1.").arg(decoded.codec));
            check(decoded.size == QSize(640, 360), label + QStringLiteral(": wrong size."));
            check(decoded.frames == Frames,
                  label + QStringLiteral(": %1 decodable frames instead of %2.")
                              .arg(decoded.frames)
                              .arg(Frames));
            check(decoded.decodeErrors == 0,
                  label + QStringLiteral(": %1 decode errors.").arg(decoded.decodeErrors));
            const double tolerance = request.format.bitDepth > 8 ? 0.012 : 0.025;
            check(close(decoded.first, sourceColor, tolerance) &&
                      close(decoded.last, sourceColor, tolerance),
                  label + QStringLiteral(": colour differs from the source."));
            if (testCase.alpha) {
                check(decoded.firstAlpha < 0.01,
                      label + QStringLiteral(": the transparent area lost its alpha."));
            }
            check(!decoded.audioCodec.isEmpty() && std::abs(decoded.audioSeconds - 1.0) < 0.05,
                  label + QStringLiteral(": audio stream missing or wrong length (%1 s).")
                              .arg(decoded.audioSeconds));
        }
    }
}

// --- 3. 10-bit 4:2:0 sources ---------------------------------------------------------

// A 10-bit HEVC (AV1 without HEVC encoder) source: horizontal grey ramp over
// 1024 columns, so every 10-bit code appears once.
QString writeTenBitSource(const QTemporaryDir& directory) {
    ExportFormat format;
    format.codec = ExportCodec::HEVC;
    format.bitDepth = 10;
    format.container = QStringLiteral("mkv");
    format.resolution = QSize(1024, 64);
    if (!FFmpegVideoEncoder::selectEncoder(format).available()) {
        format.codec = ExportCodec::AV1;
    }
    const QString path = directory.filePath(QStringLiteral("ten-bit-source.mkv"));
    FFmpegVideoEncoder encoder;
    QString error;
    require(encoder.open(path, format, FrameRate(24, 1), false, &error),
            QStringLiteral("Could not open the 10-bit source encoder: ") + error);
    QImage ramp(1024, 64, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < ramp.height(); ++y) {
        auto* pixels = reinterpret_cast<float*>(ramp.scanLine(y));
        for (int x = 0; x < ramp.width(); ++x) {
            const float value = 0.1F + 0.8F * static_cast<float>(x) / 1023.0F;
            pixels[x * 4] = pixels[x * 4 + 1] = pixels[x * 4 + 2] = value;
            pixels[x * 4 + 3] = 1.0F;
        }
    }
    for (int frame = 0; frame < 24; ++frame) {
        require(encoder.encodeVideoFrame(ramp, frame, &error),
                QStringLiteral("Could not encode the 10-bit source: ") + error);
    }
    require(encoder.finish(&error), QStringLiteral("Could not finish the 10-bit source: ") + error);
    return path;
}

// Distinct green values along the middle row of the first decoded frame.
int distinctLevels(const QString& path) {
    AVFormatContext* format = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    require(avformat_open_input(&format, encodedPath.constData(), nullptr, nullptr) == 0 &&
                avformat_find_stream_info(format, nullptr) >= 0,
            QStringLiteral("Could not open the 16-bit export."));
    const int index = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    const AVCodecParameters* parameters = format->streams[index]->codecpar;
    const AVCodec* decoder = avcodec_find_decoder(parameters->codec_id);
    AVCodecContext* context = avcodec_alloc_context3(decoder);
    avcodec_parameters_to_context(context, parameters);
    avcodec_open2(context, decoder, nullptr);
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    bool decoded = false;
    while (!decoded && av_read_frame(format, packet) >= 0) {
        if (packet->stream_index == index && avcodec_send_packet(context, packet) >= 0) {
            decoded = avcodec_receive_frame(context, frame) >= 0;
        }
        av_packet_unref(packet);
    }
    require(decoded, QStringLiteral("Could not decode the 16-bit export."));
    const QImage image = toRgba(frame);
    QSet<quint16> fine;
    const auto* row = reinterpret_cast<const quint16*>(image.constScanLine(image.height() / 2));
    for (int x = 0; x < image.width(); ++x) {
        fine.insert(row[x * 4 + 1]);
    }
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&context);
    avformat_close_input(&format);
    return fine.size();
}

void testTenBitSources(const QTemporaryDir& directory) {
    std::printf("== 10-bit 4:2:0 sources\n");
    const QString source = writeTenBitSource(directory);

    // Viewer path: hardware and software decoders both deliver 10-bit YUV.
    for (const bool hardware : {true, false}) {
        FFmpegVideoDecoder::Options options;
        options.hardware = hardware;
        FFmpegVideoDecoder decoder(options, nullptr);
        VideoFrameDescriptor frame;
        QString message;
        QObject::connect(&decoder, &FFmpegVideoDecoder::frameDecoded, &decoder,
                         [&](const QString&, quint64, const VideoFrameDescriptor& decoded) { frame = decoded; });
        QObject::connect(&decoder, &FFmpegVideoDecoder::decodeFailed, &decoder,
                         [&](const QString&, quint64, const QString& error) { message = error; });
        decoder.startProcessing();
        decoder.enqueueFrame(source, 0, 1);
        (void)QTest::qWaitFor([&] { return !frame.size.isEmpty() || !message.isEmpty(); }, 10000);
        std::printf("viewer decoder (%s): %d bit, chroma shift %d/%d, step %d, matrix %d\n",
                    decoder.statistics().hardware ? "hardware" : "software", frame.sampleBits, frame.chromaShiftX,
                    frame.chromaShiftY, frame.chromaStep, frame.colorSpace);
        check(frame.sampleBits == 10 && frame.chromaShiftY == 1,
              QStringLiteral("A 10-bit 4:2:0 source must reach the GPU as 10-bit YUV. %1").arg(message));
    }

    // Export path: the ramp keeps more than 8-bit precision in a 16-bit file.
    for (const VideoExportRequest::Renderer renderer :
         {VideoExportRequest::Renderer::Auto, VideoExportRequest::Renderer::Cpu}) {
        const bool cpu = renderer == VideoExportRequest::Renderer::Cpu;
        VideoExportRequest request;
        TimelineClip clip;
        clip.id = 1;
        clip.sourcePath = source.toStdString();
        clip.trackId = fxtest::FirstVideoTrack;
        clip.durationFrames = 2;
        clip.sourceRate = FrameRate(24, 1);
        clip.sourceFrameCount = 24;
        request.timeline = TimelineModel::of({clip});
        request.mediaTypes.insert(source, QStringLiteral("video"));
        request.totalFrames = 2;
        request.frameRate = FrameRate(24, 1);
        request.format.codec = ExportCodec::FFV1;
        request.format.bitDepth = 16;
        request.format.container = QStringLiteral("mkv");
        request.format.resolution = QSize(1024, 64);
        request.format = request.format.normalized();
        request.renderer = renderer;
        const QString path = directory.filePath(cpu ? QStringLiteral("ramp-cpu.mkv")
                                                    : QStringLiteral("ramp-gpu.mkv"));
        const ExportRun run = runExport(request, path);
        check(run.succeeded, QStringLiteral("10-bit source export failed: ") + run.status);
        if (!run.succeeded) {
            continue;
        }
        const int levels = distinctLevels(path);
        std::printf("10-bit source -> FFV1 16 bit [%s]: %d distinct levels over 1024 columns (%s)\n",
                    cpu ? "CPU" : "GPU", levels, qPrintable(run.status));
        // An 8-bit detour leaves at most ~205 levels on this 0.1..0.9 ramp.
        check(levels > 600, QStringLiteral("The 10-bit source lost precision on the %1 path.")
                                .arg(cpu ? QStringLiteral("CPU") : QStringLiteral("GPU")));
    }
}

// --- 4. Working-space effects -------------------------------------------------------

// Grade, blur, vignette and a fade-in in the export: on the GPU path as
// compute passes (status "effects: GPU compute"), on the CPU path via the
// reference kernels; both files agree frame by frame (the fade changes
// per frame).
void testEffects(const QTemporaryDir& directory) {
    std::printf("== working-space effects\n");
    const QString stillPath = QStringLiteral("grade.png");
    QImage still(320, 180, QImage::Format_RGBA8888);
    still.fill(QColor(120, 90, 60));
    ColorCorrection grade;
    grade.exposureStops = 0.7F;
    grade.saturation = 1.4F;
    grade.slope = {1.0F, 0.9F, 1.1F};
    QColor colours[2];
    for (int index = 0; index < 2; ++index) {
        const bool cpu = index == 1;
        VideoExportRequest request;
        TimelineClip clip;
        clip.id = 1;
        clip.sourcePath = stillPath.toStdString();
        clip.trackId = fxtest::FirstVideoTrack;
        clip.durationFrames = 3;
        request.timeline = TimelineModel::of({clip});
        request.stillMedia.insert(stillPath, still);
        request.mediaTypes.insert(stillPath, QStringLiteral("image"));
        request.totalFrames = 3;
        request.frameRate = FrameRate(24, 1);
        request.format.codec = ExportCodec::FFV1;
        request.format.bitDepth = 16;
        request.format.container = QStringLiteral("mkv");
        request.format.resolution = QSize(320, 180);
        request.format = request.format.normalized();
        request.effects.append(grade.toInstance());
        request.effects.append(QStringLiteral("blur.gaussian"));
        request.effects.append(QStringLiteral("stylize.vignette"));
        EffectInstance fade{QStringLiteral("transition.fadeIn"), {2.0F, 0.0F, 0.0F, 0.0F}, true};
        request.effects.append(fade);
        request.renderer = cpu ? VideoExportRequest::Renderer::Cpu : VideoExportRequest::Renderer::Auto;
        const QString path = directory.filePath(cpu ? QStringLiteral("grade-cpu.mkv")
                                                    : QStringLiteral("grade-gpu.mkv"));
        const ExportRun run = runExport(request, path);
        const DecodedExport decoded = decodeExport(path);
        colours[index] = decoded.last;
        std::printf("effects, last frame [%s]: %s | rgb %.4f %.4f %.4f\n", cpu ? "CPU" : "GPU",
                    qPrintable(run.status), decoded.last.redF(), decoded.last.greenF(),
                    decoded.last.blueF());
        check(run.succeeded && decoded.frames == 3,
              QStringLiteral("The graded export failed: ") + run.status);
        if (!cpu && VulkanContext::shared(nullptr)) {
            check(run.status.contains(QStringLiteral("effects: GPU compute")),
                  QStringLiteral("The effects did not run as GPU compute passes."));
            check(decoded.first.redF() < 0.02 && decoded.first.greenF() < 0.02,
                  QStringLiteral("The fade-in did not start black."));
        }
    }
    check(close(colours[0], colours[1], 0.002), QStringLiteral("GPU and CPU grading differ."));
    check(!close(colours[0], QColor(120, 90, 60), 0.05),
          QStringLiteral("The colour correction had no effect."));
}

// AI Core Matte in an export: exact on every frame, on both render paths; a
// model that is missing stops the export instead of writing unkeyed frames.
void testMatteExport(const QTemporaryDir& directory) {
    std::printf("== AI core matte\n");
    const QString stillPath = QStringLiteral("actor.png");
    QImage still(320, 180, QImage::Format_RGBA8888);
    still.fill(QColor(100, 130, 90)); // alpha 1 + 4 (100 - 130) / 255 = 0.529
    const QString model = fxtest::writeMatteModel(directory.path());
    const auto request = [&](const QString& file, bool cpu) {
        VideoExportRequest result;
        TimelineClip clip;
        clip.id = 1;
        clip.sourcePath = stillPath.toStdString();
        clip.trackId = fxtest::FirstVideoTrack;
        clip.durationFrames = 2;
        clip.effects = std::make_shared<const EffectStack>([&] {
            EffectStack stack;
            EffectInstance node = EffectStack::instanceOf(QStringLiteral("key.ai"));
            node.values[1] = 0.0F; // 0 to 1
            node.text = file;
            stack.append(std::move(node));
            return stack;
        }());
        result.timeline = TimelineModel::of({clip});
        result.stillMedia.insert(stillPath, still);
        result.mediaTypes.insert(stillPath, QStringLiteral("image"));
        result.totalFrames = 2;
        result.frameRate = FrameRate(24, 1);
        result.format.codec = ExportCodec::ProRes4444;
        result.format.resolution = QSize(320, 180);
        result.format.alpha = true;
        result.format = result.format.normalized();
        result.renderer = cpu ? VideoExportRequest::Renderer::Cpu : VideoExportRequest::Renderer::Auto;
        return result;
    };
    for (const bool cpu : {false, true}) {
        const QString path = directory.filePath(cpu ? QStringLiteral("matte-cpu.mov") : QStringLiteral("matte-gpu.mov"));
        const ExportRun run = runExport(request(model, cpu), path);
        const DecodedExport decoded = decodeExport(path);
        std::printf("matte [%s]: %s | alpha %.4f\n", cpu ? "CPU" : "GPU", qPrintable(run.status), decoded.firstAlpha);
        check(run.succeeded && decoded.frames == 2, QStringLiteral("The matte export failed: ") + run.status);
        check(std::abs(decoded.firstAlpha - (1.0 - 120.0 / 255.0)) < 0.01,
              QStringLiteral("The exported alpha is not the matte."));
    }
    const ExportRun missing = runExport(request(model + QStringLiteral(".gone"), false),
                                        directory.filePath(QStringLiteral("matte-missing.mov")));
    check(!missing.succeeded && missing.status.contains(QStringLiteral("AI Core Matte")),
          QStringLiteral("A missing model must stop the export with a reason: ") + missing.status);
}

// --- 5. Audio export -------------------------------------------------------------------

// Audio of one exported file, decoded with FFmpeg (fxtest reference decoder).
struct ExportedAudio {
    QString codec;
    int sampleRate = 0;
    int channels = 0;
    std::vector<float> samples; // interleaved, `channels` per frame
};

ExportedAudio decodeExportedAudio(const QString& path) {
    ExportedAudio audio;
    const fxtest::AudioStreamInfo info = fxtest::probeAudio(path);
    audio.codec = info.codec;
    audio.samples = fxtest::decodeAudioReference(path, &audio.sampleRate, &audio.channels);
    return audio;
}

// First frame at or after `from` whose level exceeds `threshold` (-1: none).
qint64 onsetAfter(const std::vector<float>& samples, int channels, qint64 from, double threshold) {
    if (channels <= 0) {
        return -1;
    }
    for (std::size_t index = static_cast<std::size_t>(std::max<qint64>(0, from)) * channels;
         index < samples.size(); ++index) {
        if (std::abs(samples[index]) > threshold) {
            return static_cast<qint64>(index / channels);
        }
    }
    return -1;
}

// The timeline audio as it leaves the export, for every audio container:
//   A1  tone.wav      (L 440 Hz / R 660 Hz)  frames 12..36  -> 0.5 s .. 1.5 s
//   A2  phone.mp4     (H.264 + AAC whose audio starts 0.25 s after the
//                      video, L 550 / R 770 Hz) frames 48..72, fader -6 dB
//                      -> tone from 2.25 s (the file's own A/V offset)
//   A3  noise.m4a     (1000 Hz, muted) over clip A1: must not be heard
// Checked: codec, rate, channels, length, silence between the clips, where
// each clip starts (sample-accurate A/V sync, with the source's offset),
// level (fader and mute applied as in playback) and channel assignment.
void testAudioExport(const QTemporaryDir& directory) {
    std::printf("== audio export\n");
    constexpr int Frames = 72; // 3 s at 24 fps
    constexpr double Amplitude = 0.5;
    const double toneRms = Amplitude / std::sqrt(2.0);

    fxtest::ToneFileSpec toneSpec;
    toneSpec.container = QStringLiteral("wav");
    toneSpec.audioCodec = QStringLiteral("pcm_s16le");
    toneSpec.seconds = 1.0;
    toneSpec.amplitude = Amplitude;
    const QString tonePath = directory.filePath(QStringLiteral("export-tone.wav"));

    fxtest::ToneFileSpec phoneSpec;
    phoneSpec.container = QStringLiteral("mp4");
    phoneSpec.audioCodec = QStringLiteral("aac");
    phoneSpec.seconds = 1.0;
    phoneSpec.leftHz = 550.0;
    phoneSpec.rightHz = 770.0;
    phoneSpec.amplitude = Amplitude;
    phoneSpec.audioStartSeconds = 0.25;
    phoneSpec.videoFrames = 30;
    const QString phonePath = directory.filePath(QStringLiteral("export-phone.mp4"));

    fxtest::ToneFileSpec noiseSpec;
    noiseSpec.container = QStringLiteral("m4a");
    noiseSpec.audioCodec = QStringLiteral("aac");
    noiseSpec.channels = 1;
    noiseSpec.leftHz = 1000.0;
    noiseSpec.amplitude = Amplitude;
    const QString noisePath = directory.filePath(QStringLiteral("export-noise.m4a"));

    QString error;
    require(fxtest::writeToneFile(tonePath, toneSpec, &error) &&
                fxtest::writeToneFile(phonePath, phoneSpec, &error) &&
                fxtest::writeToneFile(noisePath, noiseSpec, &error),
            QStringLiteral("Could not write the audio export sources: ") + error);

    const QString stillPath = QStringLiteral("audio-still.png");
    QImage still(160, 90, QImage::Format_RGBA8888);
    still.fill(QColor(40, 80, 120));
    const int a1 = fxtest::FirstAudioTrack;
    const int a2 = a1 + 1;
    const int a3 = a1 + 2;

    struct AudioCase {
        ExportCodec codec;
        int bits;
        const char* container;
        const char* expectedAudioCodec;
        SpeakerLayout layout = SpeakerLayout::Stereo; // of project and file
    };
    const AudioCase cases[] = {
        {ExportCodec::H264, 8, "mp4", "aac"},
        {ExportCodec::ProRes422HQ, 10, "mov", "pcm_s24le"},
        {ExportCodec::FFV1, 8, "mkv", "pcm_s24le"},
        // A surround project with all its channels: these clips are in front.
        {ExportCodec::H264, 8, "mp4", "aac", SpeakerLayout::Surround51},
        {ExportCodec::ProRes422HQ, 10, "mov", "pcm_s24le", SpeakerLayout::Surround91},
        {ExportCodec::ProRes422HQ, 10, "mxf", "pcm_s24le", SpeakerLayout::Surround712},
    };
    for (const AudioCase& audioCase : cases) {
        VideoExportRequest request;
        TimelineClip picture;
        picture.id = 1;
        picture.sourcePath = stillPath.toStdString();
        picture.trackId = fxtest::FirstVideoTrack;
        picture.durationFrames = Frames;
        TimelineClip tone;
        tone.id = 2;
        tone.sourcePath = tonePath.toStdString();
        tone.trackId = a1;
        tone.startFrame = 12;
        tone.durationFrames = 24;
        TimelineClip phone;
        phone.id = 3;
        phone.sourcePath = phonePath.toStdString();
        phone.trackId = a2;
        phone.startFrame = 48;
        phone.durationFrames = 24;
        phone.sourceRate = FrameRate(24, 1);
        phone.sourceFrameCount = 30;
        TimelineClip noise;
        noise.id = 4;
        noise.sourcePath = noisePath.toStdString();
        noise.trackId = a3;
        noise.startFrame = 12;
        noise.durationFrames = 24;
        request.timeline = TimelineModel::of({picture, tone, phone, noise});
        request.stillMedia.insert(stillPath, still);
        request.mediaTypes.insert(stillPath, QStringLiteral("image"));
        request.mediaTypes.insert(tonePath, QStringLiteral("audio"));
        request.mediaTypes.insert(phonePath, QStringLiteral("video"));
        request.mediaTypes.insert(noisePath, QStringLiteral("audio"));
        AudioTrackMix quieter;
        quieter.gain.edit(0, -6.0F);
        request.audioMix.setTrack(a2, quieter);
        AudioTrackMix muted;
        muted.mute = true;
        request.audioMix.setTrack(a3, muted);
        request.audioMix.setLayout(audioCase.layout);
        request.format.audio.layout = audioCase.layout;
        request.totalFrames = Frames;
        request.frameRate = FrameRate(24, 1);
        request.format.codec = audioCase.codec;
        request.format.bitDepth = audioCase.bits;
        request.format.container = QString::fromLatin1(audioCase.container);
        request.format.resolution = QSize(160, 90);
        request.format = request.format.normalized();
        // The audio path does not depend on the renderer: CPU keeps it quick.
        request.renderer = VideoExportRequest::Renderer::Cpu;
        const int channels = speakerCount(audioCase.layout);
        const QString label = QStringLiteral("audio .%1 (%2, %3 ch)")
                                  .arg(request.format.container,
                                       QString::fromLatin1(audioCase.expectedAudioCodec))
                                  .arg(channels);
        const QString path = directory.filePath(
            QStringLiteral("audio-export.%1").arg(request.format.container));
        const ExportRun run = runExport(request, path);
        check(run.succeeded, label + QStringLiteral(": export failed: ") + run.status);
        if (!run.succeeded) {
            continue;
        }

        const ExportedAudio audio = decodeExportedAudio(path);
        const int rate = audio.sampleRate;
        const qint64 frames =
            audio.channels > 0 ? static_cast<qint64>(audio.samples.size()) / audio.channels : 0;
        check(audio.codec == QString::fromLatin1(audioCase.expectedAudioCodec),
              label + QStringLiteral(": audio codec %1.").arg(audio.codec));
        check(rate == 48000 && audio.channels == channels,
              label + QStringLiteral(": %1 Hz / %2 channels.")
                          .arg(rate)
                          .arg(audio.channels));
        if (rate != 48000 || audio.channels != channels) {
            continue;
        }
        const double seconds = static_cast<double>(frames) / rate;
        // AAC ends on a whole 1024-sample frame.
        check(std::abs(seconds - 3.0) < 0.03,
              label + QStringLiteral(": %1 s of audio for a 3 s timeline.").arg(seconds));

        const auto at = [rate](double secondsValue) {
            return static_cast<qint64>(std::llround(secondsValue * rate));
        };
        const auto level = [&](int channel, double hz, double otherHz, double from, double to) {
            return fxtest::analyseChannel(audio.samples, channels, channel, rate, hz, otherHz, at(from),
                                          at(to) - at(from));
        };
        // Silence before the first clip and between the clips.
        const fxtest::ToneAnalysis lead = level(0, 440.0, 660.0, 0.0, 0.48);
        const fxtest::ToneAnalysis gap = level(0, 440.0, 660.0, 1.52, 2.23);
        check(lead.peak < 0.01 && gap.peak < 0.01,
              label + QStringLiteral(": audio where the timeline is silent (peak %1 / %2).")
                          .arg(lead.peak)
                          .arg(gap.peak));
        for (int channel = 2; channel < channels; ++channel) {
            check(level(channel, 440.0, 660.0, 0.0, 2.95).peak < 0.01,
                  label + QStringLiteral(": a stereo track sounds on channel %1.").arg(channel));
        }
        // Clip A1 starts exactly with timeline frame 12.
        const qint64 toneOnset = onsetAfter(audio.samples, channels, 0, 0.1);
        check(std::abs(toneOnset - at(0.5)) <= rate * 3 / 1000,
              label + QStringLiteral(": the first clip starts at %1 s instead of 0.5 s.")
                          .arg(static_cast<double>(toneOnset) / rate, 0, 'f', 4));
        // Clip A2 (from an MP4): frame 48 plus the file's 0.25 s audio offset.
        const qint64 phoneOnset = onsetAfter(audio.samples, channels, at(1.6), 0.05);
        check(std::abs(phoneOnset - at(2.25)) <= rate * 3 / 1000,
              label + QStringLiteral(": the MP4 audio starts at %1 s instead of 2.25 s "
                                     "(A/V offset of the source lost).")
                          .arg(static_cast<double>(phoneOnset) / rate, 0, 'f', 4));

        // Levels and channels: A1 at unity, the muted A3 inaudible, A2 at -6 dB.
        const double fader = AudioMix::decibelsToGain(-6.0F);
        const fxtest::ToneAnalysis toneLeft = level(0, 440.0, 1000.0, 0.6, 1.4);
        const fxtest::ToneAnalysis toneRight = level(1, 660.0, 440.0, 0.6, 1.4);
        const fxtest::ToneAnalysis phoneLeft = level(0, 550.0, 770.0, 2.35, 2.95);
        const fxtest::ToneAnalysis phoneRight = level(1, 770.0, 550.0, 2.35, 2.95);
        std::printf("%-26s %s | %.3f s, A1 at %.4f s rms %.3f/%.3f, muted share %.3f, "
                    "A2 at %.4f s rms %.3f/%.3f\n",
                    qPrintable(label), qPrintable(run.status), seconds,
                    static_cast<double>(toneOnset) / rate, toneLeft.rms, toneRight.rms,
                    toneLeft.otherToneRatio, static_cast<double>(phoneOnset) / rate,
                    phoneLeft.rms, phoneRight.rms);
        std::fflush(stdout);
        check(std::abs(toneLeft.rms - toneRms) < toneRms * 0.06 &&
                  std::abs(toneRight.rms - toneRms) < toneRms * 0.06,
              label + QStringLiteral(": clip level %1/%2 instead of %3.")
                          .arg(toneLeft.rms)
                          .arg(toneRight.rms)
                          .arg(toneRms));
        check(toneLeft.expectedToneRatio > 0.95 && toneRight.expectedToneRatio > 0.95,
              label + QStringLiteral(": left/right carry the wrong tones (swapped?)."));
        check(toneLeft.otherToneRatio < 0.005,
              label + QStringLiteral(": the muted track is audible in the export."));
        check(std::abs(phoneLeft.rms - toneRms * fader) < toneRms * fader * 0.08 &&
                  std::abs(phoneRight.rms - toneRms * fader) < toneRms * fader * 0.08,
              label + QStringLiteral(": the -6 dB fader was not applied (%1/%2, expected %3).")
                          .arg(phoneLeft.rms)
                          .arg(phoneRight.rms)
                          .arg(toneRms * fader));
        check(phoneLeft.expectedToneRatio > 0.95 && phoneRight.expectedToneRatio > 0.95,
              label + QStringLiteral(": the MP4 audio lost its channels."));
    }
}

} // namespace

// A clean plate from neighbouring frames in the export, GPU and CPU: the
// picture stands still, only its left part is covered in the first frame.
void testPlateExport(const QTemporaryDir& directory) {
    std::printf("== temporal clean plate\n");
    const QString source = directory.filePath(QStringLiteral("screen.mov"));
    constexpr int Frames = 6;
    {
        ExportFormat format;
        format.codec = ExportCodec::ProRes422HQ;
        format.resolution = QSize(320, 180);
        format = format.normalized();
        FFmpegVideoEncoder encoder;
        QString error;
        check(encoder.open(source, format, FrameRate(24, 1), false, &error), error);
        for (int i = 0; i < Frames; ++i) {
            QImage image(320, 180, QImage::Format_RGBA64);
            image.fill(QColor(20, 180, 30));
            if (i == 0) {
                for (int y = 0; y < 180; ++y) {
                    for (int x = 0; x < 240; ++x) {
                        image.setPixelColor(x, y, QColor(128, 128, 128));
                    }
                }
            } else {
                for (int y = 0; y < 180; ++y) { // a darker left part only neighbours know
                    for (int x = 0; x < 240; ++x) {
                        image.setPixelColor(x, y, QColor(14, 126, 21));
                    }
                }
            }
            check(encoder.encodeVideoFrame(image, i, &error), error);
        }
        check(encoder.finish(&error), error);
    }
    for (const bool cpu : {false, true}) {
        VideoExportRequest request;
        TimelineClip clip;
        clip.id = 1;
        clip.sourcePath = source.toStdString();
        clip.trackId = fxtest::FirstVideoTrack;
        clip.durationFrames = 2;
        clip.sourceRate = FrameRate(24, 1);
        clip.sourceFrameCount = Frames;
        clip.effects = std::make_shared<const EffectStack>([] {
            EffectStack stack;
            EffectInstance node = EffectStack::instanceOf(QStringLiteral("key.plate"));
            node.values[5] = 1.0F; // Neighboring frames
            node.values[6] = 4.0F;
            stack.append(std::move(node));
            return stack;
        }());
        request.timeline = TimelineModel::of({clip});
        request.mediaTypes.insert(source, QStringLiteral("video"));
        request.totalFrames = 2;
        request.frameRate = FrameRate(24, 1);
        request.format.codec = ExportCodec::ProRes4444;
        request.format.resolution = QSize(320, 180);
        request.format = request.format.normalized();
        request.renderer = cpu ? VideoExportRequest::Renderer::Cpu : VideoExportRequest::Renderer::Auto;
        const QString path = directory.filePath(cpu ? QStringLiteral("plate-cpu.mov") : QStringLiteral("plate-gpu.mov"));
        const ExportRun run = runExport(request, path);
        const DecodedExport decoded = decodeExport(path);
        std::printf("plate [%s]: %s | rgb %.3f %.3f %.3f\n", cpu ? "CPU" : "GPU", qPrintable(run.status),
                    decoded.first.redF(), decoded.first.greenF(), decoded.first.blueF());
        check(run.succeeded && decoded.frames == 2, QStringLiteral("The plate export failed: ") + run.status);
        check(std::abs(decoded.first.greenF() - 126.0 / 255.0) < 0.02 && std::abs(decoded.first.redF() - 14.0 / 255.0) < 0.02,
              QStringLiteral("The covered screen is not that of the neighbouring frames."));
    }
}

int main(int argc, char* argv[]) {
    QApplication application(argc, argv);
    testDependencies();
    QTemporaryDir directory;
    require(directory.isValid(), QStringLiteral("No temporary directory."));
    if (qEnvironmentVariableIsSet("FX_EXPORT_TEST_OUTPUT")) {
        directory.setAutoRemove(false);
        std::printf("files kept in %s\n", qPrintable(directory.path()));
    }
    testRenderPaths(directory);
    testTenBitSources(directory);
    testEffects(directory);
    testMatteExport(directory);
    testPlateExport(directory);
    testAudioExport(directory);
    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("export_render_path_tests passed\n");
    return 0;
}
