// The export as a pipeline (decode, GPU, encode at the same time).
//
// 1. Order: every output frame shows the source frame that belongs to it,
//    over cuts, a dissolve inside one file and a gap.
// 2. Pictures: every codec from the GPU and from the CPU shows the same.
// 3. A fade over the track below.
// 4. Cancelling and missing sources: a clean end, no file left.
// 5. Throughput: UHD and 8K DCI through the real dialog, in frames per
//    second. FX_EXPORT_BENCH=1 runs all formats, else one of each size.

#include "App/Export/TimelineFrameProducer.h"
#include "App/Export/VideoExport.h"
#include "App/Export/VideoExportDialog.h"
#include "Support/ExportedClip.h"
#include "Support/StartingTracks.h"
#include "Support/TestCheck.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Export/Encode/FFmpegVideoEncoder.h"
#include "backend/Export/Encode/PartedVideoEncoder.h"
#include "backend/ImageRendering/CpuVideoFrameRenderer.h"
#include "backend/Viewer/Decode/DecodeResolution.h"
#include "backend/Viewer/Decode/VideoStreamDecoder.h"

extern "C" {
#include <libavformat/avformat.h>
}

#include <QtEndian>
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <string_view>
#include <vector>

using fxtest::check;
using fxtest::indicesOf;
using fxtest::requestFor;
using fxtest::require;
using fxtest::videoClip;

namespace {

struct Run {
    bool succeeded = false;
    QString status;
    double seconds = 0.0;
};

Run runExport(VideoExportRequest request, const QString& path) {
    QElapsedTimer timer;
    timer.start();
    VideoExportDialog dialog(std::move(request), path);
    dialog.show();
    auto* button = dialog.findChild<QPushButton*>(QStringLiteral("exportClose"));
    auto* status = dialog.findChild<QLabel*>(QStringLiteral("exportStatus"));
    const bool finished =
        QTest::qWaitFor([&] { return button->text() == QStringLiteral("Close"); }, 300000);
    Run run;
    run.seconds = static_cast<double>(timer.nsecsElapsed()) / 1e9;
    run.succeeded = finished && dialog.succeeded();
    run.status = status->text();
    dialog.close();
    return run;
}

void testOrder(const QTemporaryDir& directory) {
    std::printf("== order\n");
    const QString source = directory.filePath(QStringLiteral("coded.mp4"));
    require(fxtest::writeCodedClip(source, ExportCodec::H264), QStringLiteral("No coded clip."));
    // 0-29: frames 40-69; 30-49: frames 5-24; gap of 5; 55-74: frames 70-89.
    std::vector<TimelineClip> clips{videoClip(1, source, 0, 30, 40, fxtest::CodedClipFrames),
                                    videoClip(2, source, 30, 20, 5, fxtest::CodedClipFrames),
                                    videoClip(3, source, 55, 20, 70, fxtest::CodedClipFrames)};
    clips[1].transitionFrames = 4; // two places of one file at a time
    const QString path = directory.filePath(QStringLiteral("order.mov"));
    const Run run = runExport(requestFor(clips, 75, ExportCodec::ProRes422HQ, 10, QSize(640, 360)), path);
    check(run.succeeded, QStringLiteral("Order export: ") + run.status);
    const std::vector<int> shown = indicesOf(path, 75);
    require(shown.size() == 75, QStringLiteral("%1 of 75 frames.").arg(shown.size()));
    for (int frame = 0; frame < 75; ++frame) {
        const bool mixed = frame >= 28 && frame < 32;
        const bool gap = frame >= 50 && frame < 55;
        if (mixed || gap) {
            continue;
        }
        const int expected = frame < 30 ? 40 + frame : frame < 50 ? frame - 25 : frame + 15;
        check(shown[static_cast<std::size_t>(frame)] == expected,
              QStringLiteral("Output frame %1 shows %2 instead of %3.")
                  .arg(frame).arg(shown[static_cast<std::size_t>(frame)]).arg(expected));
    }
}

constexpr QSize ChartSize(640, 360);

// Eight colours over a ramp, with edges that show chroma in the wrong place.
QImage chart() {
    QImage image(ChartSize, QImage::Format_RGB32);
    const QColor colors[8] = {QColor(235, 235, 235), QColor(210, 200, 40), QColor(40, 200, 210), QColor(40, 190, 50),
                              QColor(200, 50, 190),  QColor(200, 40, 40),  QColor(40, 50, 200),  QColor(30, 30, 30)};
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const int grey = x * 255 / (image.width() - 1);
            image.setPixelColor(x, y, y < image.height() * 2 / 3 ? colors[x * 8 / image.width()] : QColor(grey, grey, grey));
        }
    }
    return image;
}

TimelineClip stillClip(int id, const QString& path, int track, int start, int frames) {
    TimelineClip clip = videoClip(id, path, start, frames, 0, 0);
    clip.trackId = track;
    return clip;
}

QImage firstPicture(const QString& path, int frame = 0) {
    VideoStreamDecoder decoder(VideoStreamDecoder::Options{});
    DecodedFrame decoded;
    QString error;
    if (!check(decoder.open(path, &error) && decoder.frameAt(fxtest::codedTimeUs(frame), &decoded, &error), error)) {
        return {};
    }
    return CpuVideoFrameRenderer::renderVideoFrame(decoded.picture).convertToFormat(QImage::Format_RGB32);
}

struct Difference {
    double mean = 255.0;
    int largest = 255;
};
Difference compare(const QImage& a, const QImage& b) {
    if (a.isNull() || a.size() != b.size()) {
        return {};
    }
    Difference result{0.0, 0};
    for (int y = 0; y < a.height(); ++y) {
        const uchar* first = a.constScanLine(y);
        const uchar* second = b.constScanLine(y);
        for (int x = 0; x < a.width() * 4; ++x) {
            if (x % 4 != 3) {
                const int distance = std::abs(first[x] - second[x]);
                result.mean += distance;
                result.largest = std::max(result.largest, distance);
            }
        }
    }
    result.mean /= 3.0 * a.width() * a.height();
    return result;
}

// Every layout an encoder takes (4:2:0 with 8 and 10 bits, 4:2:2, 4:4:4,
// RGB): packed on the GPU or converted by swscale, the file shows the same.
void testPictures(const QTemporaryDir& directory) {
    std::printf("== pictures\n");
    const QImage source = chart();
    const std::pair<ExportCodec, int> formats[] = {
        {ExportCodec::H264, 8},          {ExportCodec::HEVC, 8},        {ExportCodec::HEVC, 10}, {ExportCodec::AV1, 10},
        {ExportCodec::ProRes422HQ, 10},  {ExportCodec::ProRes4444, 12}, {ExportCodec::DNxHRHQX, 10},
        {ExportCodec::FFV1, 8},          {ExportCodec::FFV1, 16}};
    for (const auto& [codec, bits] : formats) {
        QImage shown[2];
        const QString name = QStringLiteral("%1, %2 bit").arg(exportCodecSpec(codec).label).arg(bits);
        bool available = true;
        for (const bool gpu : {true, false}) {
            VideoExportRequest request =
                requestFor({stillClip(1, QStringLiteral("chart"), fxtest::FirstVideoTrack, 0, 6)}, 6, codec, bits,
                           ChartSize);
            available = FFmpegVideoEncoder::selectEncoder(request.format).available();
            if (!available) {
                break;
            }
            request.mediaTypes = {{QStringLiteral("chart"), QStringLiteral("image")}};
            request.stillMedia = {{QStringLiteral("chart"), source}};
            request.renderer = gpu ? VideoExportRequest::Renderer::Auto : VideoExportRequest::Renderer::Cpu;
            const QString path = directory.filePath(QStringLiteral("picture.") + exportCodecSpec(codec).containers.first());
            QFile::remove(path);
            const Run run = runExport(std::move(request), path);
            check(run.succeeded, name + QStringLiteral(": ") + run.status);
            shown[gpu ? 0 : 1] = firstPicture(path);
        }
        if (!available) {
            std::printf("%-28s skipped, no encoder\n", qPrintable(name));
            continue;
        }
        const Difference paths = compare(shown[0], shown[1]);
        const Difference original = compare(shown[0], source);
        std::printf("%-28s GPU - CPU mean %.2f, max %d; GPU - source mean %.2f\n", qPrintable(name), paths.mean,
                    paths.largest, original.mean);
        check(paths.mean < 1.0, name + QStringLiteral(": GPU and CPU differ."));
        check(original.mean < 3.0, name + QStringLiteral(": the file does not show the picture."));
    }
}

// Stripes one pixel wide in a video the viewer decodes smaller: whatever the
// viewer is set to, the file shows every one of them.
void testFullSize(const QTemporaryDir& directory) {
    std::printf("== full size\n");
    const QSize size(5120, 2880);
    QImage stripes(size, QImage::Format_RGB32);
    for (int y = 0; y < size.height(); ++y) {
        auto* line = reinterpret_cast<QRgb*>(stripes.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            line[x] = x % 2 == 0 ? qRgb(220, 220, 220) : qRgb(30, 30, 30);
        }
    }
    VideoExportRequest still = requestFor({stillClip(1, QStringLiteral("stripes"), fxtest::FirstVideoTrack, 0, 6)}, 6,
                                          ExportCodec::HEVC, 8, size);
    if (!FFmpegVideoEncoder::selectEncoder(still.format).available()) {
        std::printf("skipped, no HEVC encoder\n");
        return;
    }
    still.mediaTypes = {{QStringLiteral("stripes"), QStringLiteral("image")}};
    still.stillMedia = {{QStringLiteral("stripes"), stripes}};
    const QString source = directory.filePath(QStringLiteral("stripes.mov"));
    Run run = runExport(std::move(still), source);
    require(run.succeeded, QStringLiteral("Stripes: ") + run.status);

    QSettings settings;
    const QVariant before = settings.value(QStringLiteral("viewer/resolution"));
    settings.setValue(QStringLiteral("viewer/resolution"), forcedResolution(4).toInt());
    const QString path = directory.filePath(QStringLiteral("full.mov"));
    run = runExport(requestFor({videoClip(1, source, 0, 6, 0, 6)}, 6, ExportCodec::ProRes422HQ, 10, size), path);
    before.isValid() ? settings.setValue(QStringLiteral("viewer/resolution"), before)
                     : settings.remove(QStringLiteral("viewer/resolution"));
    require(run.succeeded, QStringLiteral("Full size: ") + run.status);
    const QImage shown = firstPicture(path, 2);
    require(shown.size() == size, QStringLiteral("The file has another size."));
    double contrast = 0.0;
    for (int x = 1000; x < 3000; x += 2) {
        contrast += (qGray(shown.pixel(x, 1440)) - qGray(shown.pixel(x + 1, 1440))) / 1000.0;
    }
    std::printf("contrast of the stripes %.0f of 190\n", contrast);
    check(contrast > 120.0, QStringLiteral("The export lost the stripes (contrast %1).").arg(contrast));

    // The same file in a viewer at a quarter, where the hardware can.
    VideoStreamDecoder::Options options;
    options.scale = 4;
    VideoStreamDecoder viewer(std::move(options));
    DecodedFrame decoded;
    QString error;
    require(viewer.open(source, &error) && viewer.frameAt(0, &decoded, &error), error);
    std::printf("in a viewer at a quarter: decoded at 1/%d\n", decoded.picture.storedScale);
}

// A white clip on the upper track fades in over a dark one below it.
void testFadeOverTrack(const QTemporaryDir& directory) {
    std::printf("== fade over the track below\n");
    const int upper = fxtest::FirstVideoTrack;
    std::vector<TimelineClip> clips{stillClip(1, QStringLiteral("white"), upper, 0, 24),
                                    stillClip(2, QStringLiteral("dark"), upper + 1, 0, 24)};
    clips[0].fadeInFrames = 12;
    clips[0].fadeIn = TransitionStyle{TransitionKind::CrossDissolve};
    VideoExportRequest request = requestFor(clips, 24, ExportCodec::ProRes422HQ, 10, ChartSize);
    QImage white(ChartSize, QImage::Format_RGB32);
    white.fill(QColor(200, 200, 200));
    QImage dark(ChartSize, QImage::Format_RGB32);
    dark.fill(QColor(200, 20, 20));
    request.mediaTypes = {{QStringLiteral("white"), QStringLiteral("image")}, {QStringLiteral("dark"), QStringLiteral("image")}};
    request.stillMedia = {{QStringLiteral("white"), white}, {QStringLiteral("dark"), dark}};
    const QString path = directory.filePath(QStringLiteral("fade.mov"));
    const Run run = runExport(std::move(request), path);
    check(run.succeeded, QStringLiteral("Fade: ") + run.status);
    int previous = 0;
    for (const int frame : {0, 3, 6, 9, 15}) {
        const QImage picture = firstPicture(path, frame);
        const QColor color = picture.isNull() ? QColor() : picture.pixelColor(ChartSize.width() / 2, ChartSize.height() / 2);
        std::printf("frame %2d: %d %d %d\n", frame, color.red(), color.green(), color.blue());
        check(std::abs(color.red() - 200) <= 6, QStringLiteral("Red is in both layers and never dips."));
        check(color.green() > previous && (frame < 15 || color.green() >= 194),
              QStringLiteral("The upper clip fades in over the lower one."));
        previous = color.green();
    }
}

struct Ended {
    ExportPipeline::Result result;
    double cancelMs = 0.0;
};

Ended runPipeline(VideoExportRequest request, const QString& path, bool cancel) {
    ExportPipelineSettings settings;
    settings.path = path;
    settings.format = request.format;
    settings.frameRate = request.frameRate;
    settings.totalFrames = request.totalFrames;
    settings.color = request.color;
    std::atomic<bool> finished{false};
    ExportPipeline::Events events;
    events.status = [](const QString&) {};
    events.finished = [&] { finished = true; };
    ExportPipeline pipeline(settings, std::make_unique<TimelineFrameProducer>(std::move(request), events.status), events);
    pipeline.start();
    Ended ended;
    if (cancel) {
        check(QTest::qWaitFor([&] { return pipeline.encodedFrames() > 3; }, 20000), QStringLiteral("Nothing is encoded."));
        QElapsedTimer timer;
        timer.start();
        pipeline.cancel();
        const double returned = static_cast<double>(timer.nsecsElapsed()) / 1e6;
        check(returned < 5.0, QStringLiteral("cancel() took %1 ms.").arg(returned));
        QTest::qWaitFor([&] { return finished.load(); }, 20000);
        ended.cancelMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    }
    require(QTest::qWaitFor([&] { return finished.load(); }, 30000), QStringLiteral("The export does not end."));
    ended.result = pipeline.result();
    return ended;
}

void testEnds(const QTemporaryDir& directory) {
    std::printf("== cancel, missing source\n");
    const QString source = directory.filePath(QStringLiteral("ends.mp4"));
    require(fxtest::writeCodedClip(source, ExportCodec::H264), QStringLiteral("No coded clip."));
    const QString path = directory.filePath(QStringLiteral("ends.mov"));
    std::vector<TimelineClip> clips;
    for (int i = 0; i < 50; ++i) {
        clips.push_back(videoClip(i + 1, source, i * 96, 96, 0, fxtest::CodedClipFrames));
    }
    const Ended cancelled =
        runPipeline(requestFor(clips, 4800, ExportCodec::ProRes422HQ, 10, QSize(1920, 1080)), path, true);
    std::printf("cancelled after %.0f ms\n", cancelled.cancelMs);
    check(cancelled.result.cancelled && !cancelled.result.succeeded, QStringLiteral("A cancelled export says so."));
    check(!QFile::exists(path), QStringLiteral("A cancelled export leaves a file."));
    check(cancelled.cancelMs < 2000.0, QStringLiteral("Cancelling takes too long."));

    const QString missing = directory.filePath(QStringLiteral("missing.mp4"));
    const Ended failed =
        runPipeline(requestFor({videoClip(1, missing, 0, 24, 0, 24)}, 24, ExportCodec::ProRes422HQ, 10, ChartSize), path, false);
    check(!failed.result.succeeded && !failed.result.cancelled && !failed.result.error.isEmpty(),
          QStringLiteral("A missing source is an error."));
    check(!QFile::exists(path), QStringLiteral("A failed export leaves a file."));
}

// A tone on both channels, 16 bit at 48 kHz.
void writeTone(const QString& path, int samples) {
    QByteArray data(samples * 4, Qt::Uninitialized);
    auto* to = reinterpret_cast<std::int16_t*>(data.data());
    for (int i = 0; i < samples; ++i) {
        to[2 * i] = to[2 * i + 1] = static_cast<std::int16_t>(8000.0 * std::sin(i * 2.0 * 3.14159265358979 * 440.0 / 48000.0));
    }
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), QStringLiteral("No tone."));
    const auto number = [&file](quint32 value, int bytes) { file.write(reinterpret_cast<const char*>(&value), bytes); };
    file.write("RIFF");
    number(static_cast<quint32>(36 + data.size()), 4);
    file.write("WAVEfmt ");
    number(16, 4);
    number(1, 2);
    number(2, 2);
    number(48000, 4);
    number(192000, 4);
    number(4, 2);
    number(16, 2);
    file.write("data");
    number(static_cast<quint32>(data.size()), 4);
    file.write(data);
}

// Sizes of the streams of a file: pictures, and seconds of sound (0: none).
std::pair<int, double> lengthsOf(const QString& path) {
    AVFormatContext* format = nullptr;
    std::pair<int, double> lengths{0, 0.0};
    if (avformat_open_input(&format, path.toUtf8().constData(), nullptr, nullptr) < 0 || avformat_find_stream_info(format, nullptr) < 0) {
        return lengths;
    }
    AVPacket* packet = av_packet_alloc();
    while (av_read_frame(format, packet) >= 0) {
        const AVStream* stream = format->streams[packet->stream_index];
        if (stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            ++lengths.first;
        } else if (stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            lengths.second = std::max(lengths.second, static_cast<double>(packet->pts + packet->duration) * av_q2d(stream->time_base));
        }
        av_packet_unref(packet);
    }
    av_packet_free(&packet);
    avformat_close_input(&format);
    return lengths;
}

// In parts: an export that is stopped goes on after its last finished part and makes the same
// film, in every container; parts of another project are not used.
// Whether the box "moov" of an MP4 or MOV file comes before "mdat".
bool indexInFront(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    while (file.pos() < file.size()) {
        const qint64 start = file.pos();
        const QByteArray head = file.read(16);
        if (head.size() < 8) {
            return false;
        }
        const QByteArray type = head.mid(4, 4);
        if (type == "moov" || type == "mdat") {
            return type == "moov";
        }
        quint64 size = qFromBigEndian<quint32>(head.constData());
        if (size == 1 && head.size() == 16) {
            size = qFromBigEndian<quint64>(head.constData() + 8);
        }
        if (size < 8 || !file.seek(start + static_cast<qint64>(size))) {
            return false;
        }
    }
    return false;
}

void testParts(const QTemporaryDir& directory) {
    std::printf("== parts\n");
    const QString source = directory.filePath(QStringLiteral("parts source.mp4"));
    require(fxtest::writeCodedClip(source, ExportCodec::H264), QStringLiteral("No coded clip."));
    const QString tone = directory.filePath(QStringLiteral("tone.wav"));
    writeTone(tone, 48000 * 5);
    constexpr int Frames = 96;
    const auto requestOf = [&](ExportCodec codec, int bits, const QString& container, bool sound) {
        std::vector<TimelineClip> clips{videoClip(1, source, 0, Frames, 0, fxtest::CodedClipFrames)};
        if (sound) {
            TimelineClip clip = videoClip(2, tone, 0, Frames, 0, 120);
            clip.trackId = fxtest::FirstAudioTrack;
            clips.push_back(clip);
        }
        VideoExportRequest request = requestFor(clips, Frames, codec, bits, QSize(1280, 720));
        if (sound) {
            request.mediaTypes.insert(tone, QStringLiteral("audio"));
        }
        request.format.container = container;
        request.identity = "a project";
        request.parts = 12;
        return request;
    };
    struct Ran {
        ExportPipeline::Result result;
        qint64 resumed = 0;
    };
    const auto run = [](VideoExportRequest request, const QString& path, qint64 stopAt) {
        std::atomic<bool> finished{false};
        const auto pipeline = makeVideoExport(std::move(request), path, {[](const QString&) {}, [&finished] { finished = true; }});
        pipeline->start();
        if (stopAt > 0) {
            QTest::qWaitFor([&] { return pipeline->encodedFrames() >= stopAt || finished.load(); }, 60000);
            pipeline->cancel();
        }
        require(QTest::qWaitFor([&] { return finished.load(); }, 120000), QStringLiteral("The export does not end."));
        return Ran{pipeline->result(), pipeline->resumedFrames()};
    };
    const struct {
        ExportCodec codec;
        int bits;
        const char* container;
        bool sound;
    } forms[] = {{ExportCodec::ProRes422HQ, 10, "mov", true},  {ExportCodec::H264, 8, "mp4", true},   {ExportCodec::H264, 8, "mkv", true},
                 {ExportCodec::HEVC, 10, "mp4", false},       {ExportCodec::AV1Lossless, 10, "mp4", true}, {ExportCodec::AV1Lossless, 10, "mkv", false},
                 {ExportCodec::FFV1, 10, "mkv", true},        {ExportCodec::DNxHRHQX, 10, "mxf", true}};
    for (const auto& form : forms) {
        const QString container = QString::fromLatin1(form.container);
        const VideoExportRequest request = requestOf(form.codec, form.bits, container, form.sound);
        const QString name = QStringLiteral("%1 %2").arg(exportCodecSpec(form.codec).id, container);
        if (!FFmpegVideoEncoder::selectEncoder(request.format).available()) {
            std::printf("%s: no encoder here\n", qPrintable(name));
            continue;
        }
        const QString path = directory.filePath(name + QLatin1Char('.') + container);
        const QString parts = PartedVideoEncoder::directoryOf(path);
        const Ran stopped = run(request, path, 40);
        check(stopped.result.cancelled && !QFile::exists(path) && QDir(parts).exists(), name + QStringLiteral(": what a stopped export finished stays: ") + stopped.result.error);
        const Ran whole = run(request, path, 0);
        const auto [pictures, seconds] = lengthsOf(path);
        std::printf("%s: went on after %lld frames, %d pictures, %.3f s of sound\n", qPrintable(name), static_cast<long long>(whole.resumed), pictures, seconds);
        check(whole.result.succeeded && whole.resumed >= 24 && whole.resumed % 8 == 0, name + QStringLiteral(": it goes on after the last part: ") + whole.result.error);
        check(pictures == Frames && (!form.sound || std::abs(seconds - 4.0) < 0.06), name + QStringLiteral(": the lengths are those of the film."));
        const std::vector<int> shown = indicesOf(path, Frames);
        bool inOrder = shown.size() == static_cast<std::size_t>(Frames);
        for (std::size_t i = 0; inOrder && i < shown.size(); ++i) {
            inOrder = shown[i] == static_cast<int>(i);
        }
        check(inOrder, name + QStringLiteral(": every frame is there, in order."));
        check(!QDir(parts).exists(), name + QStringLiteral(": nothing is left beside the file."));
        check(form.container == std::string_view("mkv") || form.container == std::string_view("mxf") || indexInFront(path),
              name + QStringLiteral(": the index stands before the pictures, as video platforms want it."));
    }

    // Changed, damaged, and stopped by the power: with half a part and one whose sound is missing.
    const QString path = directory.filePath(QStringLiteral("changed.mov"));
    const QString parts = PartedVideoEncoder::directoryOf(path);
    VideoExportRequest request = requestOf(ExportCodec::ProRes422HQ, 10, QStringLiteral("mov"), true);
    run(request, path, 40);
    request.identity = "another project";
    check(run(request, path, 40).resumed == 0, QStringLiteral("Parts of another project are not used."));
    QStringList left = QDir(parts).entryList({QStringLiteral("*.mov")}, QDir::Files, QDir::Name);
    require(left.size() >= 3, QStringLiteral("Too few parts."));
    QFile::remove(parts + QLatin1Char('/') + left[2] + QStringLiteral(".pcm"));
    QFile half(parts + QStringLiteral("/unfinished.mov"));
    check(half.open(QIODevice::WriteOnly) && half.write("half") == 4, QStringLiteral("No half part."));
    half.close();
    const Ran after = run(request, path, 0);
    check(after.result.succeeded && after.resumed == 16 && indicesOf(path, Frames).size() == static_cast<std::size_t>(Frames),
          QStringLiteral("It goes on before the first part that is not whole, at %1: %2").arg(after.resumed).arg(after.result.error));
}

// An export that fails half way goes on by itself: a source is away for a while, and a
// finished part is damaged.
void testRecovery(const QTemporaryDir& directory) {
    std::printf("== recovery\n");
    const QString first = directory.filePath(QStringLiteral("stays.mp4"));
    const QString second = directory.filePath(QStringLiteral("goes.mp4"));
    const QString away = directory.filePath(QStringLiteral("away.mp4"));
    require(fxtest::writeCodedClip(first, ExportCodec::H264) && QFile::copy(first, second), QStringLiteral("No coded clips."));
    constexpr int Frames = 5 * fxtest::CodedClipFrames;
    std::vector<TimelineClip> clips;
    for (int i = 0; i < 5; ++i) {
        clips.push_back(videoClip(i + 1, i < 4 ? first : second, i * fxtest::CodedClipFrames, fxtest::CodedClipFrames, 0, fxtest::CodedClipFrames));
    }
    VideoExportRequest request = requestFor(clips, Frames, ExportCodec::ProRes422HQ, 10, QSize(1920, 1080));
    request.identity = "recovery";
    request.parts = 20;
    const auto isWhole = [&](const QString& path) {
        const std::vector<int> shown = indicesOf(path, Frames);
        bool same = shown.size() == static_cast<std::size_t>(Frames);
        for (std::size_t i = 0; same && i < shown.size(); ++i) {
            same = shown[i] == static_cast<int>(i) % fxtest::CodedClipFrames;
        }
        return same;
    };
    struct Ran {
        ExportPipeline::Result result;
        qint64 resumed = 0;
        int restarts = 0;
        bool stopped = false; // it said so
    };
    // `during`: with the frames so far. `comesBack`: the source, once the export says it stopped.
    const auto run = [&](const QString& path, const std::function<bool(VideoExport&)>& during, bool comesBack) {
        std::atomic<bool> finished{false};
        std::atomic<bool> stopped{false};
        const auto pipeline = makeVideoExport(request, path, {[&](const QString& text) {
            std::printf("  %s\n", qPrintable(text));
            if (text.contains(QStringLiteral("the export stopped")) && !stopped.exchange(true) && comesBack) {
                QFile::rename(away, second);
            }
        }, [&finished] { finished = true; }});
        pipeline->start();
        bool did = false;
        require(QTest::qWaitFor([&] { did = did || during(*pipeline); return finished.load(); }, 120000), QStringLiteral("The export does not end."));
        return Ran{pipeline->result(), pipeline->resumedFrames(), pipeline->restarts(), stopped.load()};
    };

    const QString path = directory.filePath(QStringLiteral("recovered.mov"));
    bool taken = false;
    const Ran recovered = run(path, [&](VideoExport& pipeline) { return pipeline.encodedFrames() > 0 && (taken = QFile::rename(second, away)); }, true);
    check(taken && recovered.stopped, QStringLiteral("The source was away while the export ran."));
    check(recovered.result.succeeded && recovered.restarts == 1 && recovered.resumed > 0 && isWhole(path),
          QStringLiteral("It went on by itself after frame %1: %2").arg(recovered.resumed).arg(recovered.result.error));
    check(!QDir(PartedVideoEncoder::directoryOf(path)).exists(), QStringLiteral("Nothing is left beside the file."));

    // Its source stays away: it gives up some time, says why and keeps the parts.
    const QString lost = directory.filePath(QStringLiteral("lost.mov"));
    const QString parts = PartedVideoEncoder::directoryOf(lost);
    const Ran given = run(lost, [&](VideoExport& pipeline) { return pipeline.encodedFrames() > 0 && QFile::rename(second, away); }, false);
    const QStringList kept = QDir(parts).entryList({QStringLiteral("*.mov")}, QDir::Files, QDir::Name);
    check(!given.result.succeeded && !given.result.error.isEmpty() && !QFile::exists(lost) && kept.size() > 4, QStringLiteral("What is really gone ends it: ") + given.result.error);
    require(QFile::rename(away, second) && kept.size() > 4, QStringLiteral("No parts."));

    // Cut off, as a drive that lies about what it wrote leaves it: only found at the end.
    QFile damaged(parts + QLatin1Char('/') + kept[3]);
    check(damaged.resize(damaged.size() / 3), QStringLiteral("Not damaged."));
    const Ran repaired = run(lost, [](VideoExport&) { return true; }, false);
    check(repaired.result.succeeded && repaired.restarts >= 1 && isWhole(lost), QStringLiteral("A damaged part is made again: ") + repaired.result.error);
}

struct Throughput {
    const char* name;
    QSize size;
    ExportCodec source;
    ExportCodec output;
    int bits;
    int frames;
    bool always;
};

void testThroughput(const QTemporaryDir& directory) {
    std::printf("== throughput\n");
    const QSize uhd(3840, 2160);
    const QSize dci8k(8192, 4320);
    const bool all = qEnvironmentVariableIsSet("FX_EXPORT_BENCH");
    const Throughput cases[] = {
        {"UHD HEVC -> HEVC 10", uhd, ExportCodec::HEVC, ExportCodec::HEVC, 10, 72, true},
        {"UHD HEVC -> ProRes 422 HQ", uhd, ExportCodec::HEVC, ExportCodec::ProRes422HQ, 10, 48, false},
        {"UHD ProRes -> H.264", uhd, ExportCodec::ProRes422HQ, ExportCodec::H264, 8, 48, false},
        {"8K HEVC -> HEVC 10", dci8k, ExportCodec::HEVC, ExportCodec::HEVC, 10, 24, true},
        {"8K HEVC -> ProRes 422 HQ", dci8k, ExportCodec::HEVC, ExportCodec::ProRes422HQ, 10, 24, false},
    };
    ExportFormat probe;
    probe.codec = ExportCodec::HEVC;
    probe.bitDepth = 10;
    if (!FFmpegVideoEncoder::selectEncoder(probe).available()) {
        std::printf("skipped: no HEVC encoder\n");
        return;
    }
    for (const Throughput& entry : cases) {
        if (!entry.always && !all) {
            continue;
        }
        const QString source = directory.filePath(
            QStringLiteral("source-%1-%2.mov").arg(entry.size.width()).arg(static_cast<int>(entry.source)));
        if (!QFile::exists(source)) {
            require(fxtest::writeCodedClip(source, entry.source, entry.size, 72, 10),
                    QStringLiteral("Could not write the source."));
        }
        TimelineClip clip = videoClip(1, source, 0, entry.frames, 0, 72);
        EffectStack effects;
        effects.append(EffectStack::instanceOf(QStringLiteral("blur.gaussian")));
        clip.effects = std::make_shared<const EffectStack>(effects);
        const QString path = directory.filePath(QStringLiteral("throughput.mov"));
        const Run run = runExport(requestFor({clip}, entry.frames, entry.output, entry.bits, entry.size), path);
        std::printf("%-28s %6.1f fps (%.2f s, %d frames) | %s\n", entry.name, entry.frames / run.seconds,
                    run.seconds, entry.frames, qPrintable(run.status));
        std::fflush(stdout);
        check(run.succeeded, QString::fromLatin1(entry.name) + QStringLiteral(": ") + run.status);
    }
}

} // namespace

int main(int argc, char* argv[]) {
    QApplication application(argc, argv);
    QTemporaryDir directory;
    require(directory.isValid(), QStringLiteral("No temporary directory."));
    testOrder(directory);
    testPictures(directory);
    testFullSize(directory);
    testFadeOverTrack(directory);
    testEnds(directory);
    testParts(directory);
    testRecovery(directory);
    testThroughput(directory);
    return fxtest::finish("export_pipeline_tests");
}
