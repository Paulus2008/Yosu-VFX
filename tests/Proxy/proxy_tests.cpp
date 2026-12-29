// Proxies of the media bin.
//
// 1. ProxyTranscoder: every frame of the original at exactly its source time,
//    half size, colours and alpha kept, cancel leaves nothing behind.
// 2. ProxyMedia: background job, switch, outdated proxies, errors.

#include "App/Media/ProxyMedia.h"
#include "Support/CodedClip.h"
#include "backend/Export/Encode/FFmpegVideoEncoder.h"
#include "backend/ImageRendering/CpuVideoFrameRenderer.h"
#include "backend/Proxy/ProxyFile.h"
#include "backend/Viewer/Decode/VideoProbe.h"
#include "backend/Viewer/Decode/VideoStreamDecoder.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QTemporaryDir>

#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace fxtest;

namespace {

int failures = 0;

void check(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message);
        ++failures;
    }
}

template <typename Condition>
bool waitFor(Condition condition, int timeoutMs = 30000) {
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    return condition();
}

std::vector<DecodedFrame> allFrames(const QString& path) {
    std::vector<DecodedFrame> frames;
    VideoStreamDecoder decoder({nullptr, false});
    DecodedFrame frame;
    QString error;
    if (!decoder.open(path, &error) || !decoder.frameAt(0, &frame, &error)) {
        std::fprintf(stderr, "decode: %s\n", qPrintable(error));
        return frames;
    }
    do {
        frames.push_back(frame);
    } while (decoder.next(&frame));
    return frames;
}

void testSameFrames(const QTemporaryDir& directory, ProxyCodec codec, const char* expectedCodec) {
    const QString original = directory.filePath(QStringLiteral("clip-%1.mp4").arg(static_cast<int>(codec)));
    check(writeCodedClip(original, ExportCodec::H264, QSize(1280, 720)), "the original is written");
    QString error;
    double last = -1.0;
    bool rising = true;
    const bool written = ProxyTranscoder::run(original, codec, [&](double share) {
        rising = rising && share >= last && share <= 1.0;
        last = share;
        return true;
    }, &error);
    check(written && error.isEmpty() && rising, "the proxy is written with rising progress");
    check(ProxyFile::isCurrent(original), "the proxy is current");
    check(QFileInfo(ProxyFile::pathFor(original)).dir().dirName() == QStringLiteral(".proxies"),
          "proxies lie in .proxies");

    VideoMetadata before;
    VideoMetadata after;
    check(VideoProbe::read(original, &before) && VideoProbe::read(ProxyFile::pathFor(original), &after) &&
              after.frameCount == before.frameCount && after.size == QSize(640, 360) &&
              after.codec == QLatin1String(expectedCodec),
          "codec, size and length of the proxy");
    const std::vector<DecodedFrame> source = allFrames(original);
    const std::vector<DecodedFrame> proxy = allFrames(ProxyFile::pathFor(original));
    check(source.size() == CodedClipFrames && proxy.size() == source.size(), "as many frames as the original");
    bool sameTimes = proxy.size() == source.size();
    bool samePictures = sameTimes;
    for (std::size_t index = 0; index < proxy.size() && sameTimes; ++index) {
        sameTimes = proxy[index].picture.ptsUs == source[index].picture.ptsUs;
        samePictures = samePictures && codedIndex(proxy[index].picture) == static_cast<int>(index);
    }
    check(sameTimes, "every frame keeps its exact time");
    check(samePictures, "every frame shows the picture of the original");
    if (!proxy.empty() && !source.empty()) {
        VideoFrameDescriptor picture = proxy.front().picture;
        check(picture.pictureSize() == QSize(1280, 720) && picture.storedScale == 2 &&
                  picture.colorSpace == source.front().picture.colorSpace,
              "the picture counts as the original");
        picture.previewScale = 2;
        check(picture.outputSize() == QSize(640, 360), "half resolution shows the proxy as it is");
        picture.previewScale = 4;
        check(picture.outputSize() == QSize(320, 180), "quarter resolution halves the proxy");
    }
}

void testColorsAndAlpha(const QTemporaryDir& directory) {
    const QString original = directory.filePath(QStringLiteral("alpha.mov"));
    FFmpegVideoEncoder encoder;
    ExportFormat format;
    format.codec = ExportCodec::ProRes4444;
    format.alpha = true;
    format.resolution = QSize(320, 180);
    QString error;
    QImage image(320, 180, QImage::Format_RGBA8888);
    image.fill(QColor(200, 80, 40, 128));
    check(encoder.open(original, format, FrameRate(30000, 1001), false, &error) &&
              encoder.encodeVideoFrame(image, 0, &error) && encoder.encodeVideoFrame(image, 1, &error) &&
              encoder.finish(&error),
          "the alpha original is written");
    check(ProxyTranscoder::run(original, ProxyCodec::ProRes422Proxy, [](double) { return true; }, &error),
          "the alpha proxy is written");
    const std::vector<DecodedFrame> source = allFrames(original);
    const std::vector<DecodedFrame> proxy = allFrames(ProxyFile::pathFor(original));
    check(source.size() == 2 && proxy.size() == 2 && proxy[1].picture.ptsUs == source[1].picture.ptsUs,
          "29.97 fps times are kept");
    if (proxy.empty() || source.empty()) {
        return;
    }
    const QColor want = CpuVideoFrameRenderer::renderVideoFrame(source[0].picture).pixelColor(100, 60);
    const QColor got = CpuVideoFrameRenderer::renderVideoFrame(proxy[0].picture).pixelColor(50, 30);
    check(std::abs(want.red() - got.red()) <= 2 && std::abs(want.green() - got.green()) <= 2 &&
              std::abs(want.blue() - got.blue()) <= 2 && std::abs(want.alpha() - got.alpha()) <= 2,
          "colour and alpha are those of the original");
}

void testCancel(const QTemporaryDir& directory) {
    const QString original = directory.filePath(QStringLiteral("cancel.mp4"));
    check(writeCodedClip(original, ExportCodec::H264), "the original is written");
    QString error;
    int calls = 0;
    check(!ProxyTranscoder::run(original, ProxyCodec::DnxhrLb, [&](double) { return ++calls < 5; }, &error) &&
              error.isEmpty(),
          "cancelling is no error");
    const QString target = ProxyFile::pathFor(original);
    check(!QFile::exists(target) && !QFile::exists(target + QStringLiteral(".part")),
          "a cancelled proxy leaves nothing behind");
}

void testMedia(const QTemporaryDir& directory) {
    const QString first = directory.filePath(QStringLiteral("first.mp4"));
    const QString second = directory.filePath(QStringLiteral("second.mp4"));
    const QString missing = directory.filePath(QStringLiteral("missing.mp4"));
    check(writeCodedClip(first, ExportCodec::H264) && writeCodedClip(second, ExportCodec::H264), "media written");
    int changed = 0;
    int failed = 0;
    bool idle = false;
    ProxyMedia media({[&] { ++changed; },
                      [&](const QString& name, double, int) { idle = name.isEmpty(); },
                      [&](const QString&) { ++failed; }});
    media.setEnabled(true);
    for (const QString& path : {first, second, missing}) {
        media.add(path);
    }
    check(!media.inUse() && media.decodePath(first) == first, "without proxies the originals are decoded");
    media.generate({first, second, missing}, ProxyCodec::ProRes422Proxy);
    check(waitFor([&] { return idle; }), "the job ends");
    check(media.hasProxy(first) && media.hasProxy(second) && !media.hasProxy(missing) && failed == 1,
          "two proxies made, the missing file reported");
    check(changed == 2 && media.decodePath(first) == ProxyFile::pathFor(first), "finished proxies are used");
    media.setEnabled(false);
    check(changed == 3 && media.decodePath(first) == first && !media.inUse(), "the switch returns to the originals");

    // A newer original makes its proxy outdated.
    QFile file(first);
    check(file.open(QIODevice::ReadWrite) &&
              file.setFileTime(QDateTime::currentDateTime().addSecs(60), QFileDevice::FileModificationTime),
          "the original is touched");
    file.close();
    media.add(first);
    check(!media.hasProxy(first), "an outdated proxy is not used");
}

// Printed: how much faster than real time a UHD proxy is made.
void measure(const QTemporaryDir& directory) {
    const QString original = directory.filePath(QStringLiteral("uhd.mp4"));
    if (!writeCodedClip(original, ExportCodec::H264, QSize(3840, 2160))) {
        return;
    }
    for (const ProxyCodec codec : {ProxyCodec::ProRes422Proxy, ProxyCodec::DnxhrLb}) {
        QElapsedTimer timer;
        timer.start();
        QString error;
        check(ProxyTranscoder::run(original, codec, [](double) { return true; }, &error), "a UHD proxy is written");
        const double ms = static_cast<double>(timer.elapsed()) / CodedClipFrames;
        std::printf("UHD -> %s: %.1f ms/frame (%.1fx real time at 24 fps)\n",
                    codec == ProxyCodec::DnxhrLb ? "DNxHR LB" : "ProRes 422 Proxy", ms, 1000.0 / 24.0 / ms);
    }
}

} // namespace

int main(int argc, char* argv[]) {
    QGuiApplication application(argc, argv);
    QTemporaryDir directory;
    check(directory.isValid(), "temporary directory");
    testSameFrames(directory, ProxyCodec::ProRes422Proxy, "prores");
    testSameFrames(directory, ProxyCodec::DnxhrLb, "dnxhd");
    testColorsAndAlpha(directory);
    testCancel(directory);
    testMedia(directory);
    measure(directory);
    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("proxy_tests passed\n");
    return 0;
}
