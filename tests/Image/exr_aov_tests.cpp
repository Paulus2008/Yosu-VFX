// EXR sequences and AOVs: names and gaps of sequences, layers of single and
// multi-part files, the sequence as a video of the viewer (prefetch, cache,
// scratch drive), stills.

#include "Support/GpuCheck.h"
#include "Support/GraphBuild.h"
#include "Support/StartingTracks.h"

#include "App/Effects/ChannelPanel.h"
#include "App/Effects/RoutingMatrix.h"
#include "App/Effects/EffectsPanel.h"
#include "App/Export/VideoExportDialog.h"
#include "App/MainWindow.h"
#include "App/Timeline/TimelineWidget.h"
#include "App/Viewer/ImageViewer.h"
#include "App/Viewer/ViewerOverlay.h"
#include "backend/Effects/Channels/ChannelRouting.h"
#include "backend/Effects/Defocus/DefocusParameters.h"
#include "backend/ImageIO/ExrFile.h"
#include "backend/ImageIO/ImageSequence.h"
#include "backend/ImageIO/StillImageReader.h"
#include "backend/ImageRendering/CpuVideoFrameRenderer.h"
#include "backend/Memory/MemoryTierManager.h"
#include "backend/RenderCore/Device/VulkanContext.h"
#include "backend/RenderCore/Frames/VulkanHostFramePool.h"
#include "backend/RenderCore/Upload/VulkanFrameUploader.h"
#include "backend/Viewer/Decode/FFmpegVideoDecoder.h"
#include "backend/Viewer/Decode/SequenceStream.h"
#include "backend/Viewer/Decode/VideoProbe.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#endif

using fxtest::check;
using fxtest::require;

namespace {

std::string utf8(const QString& path) { return path.toUtf8().toStdString(); }

void touch(const QString& path) {
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "touch " + path);
}

// The value of a channel of frame `frame` at a pixel: every one is different.
float valueOf(int frame, int layer, int channel, int x, int y) {
    return static_cast<float>(frame) * 10.0F + static_cast<float>(layer) + 0.1F * static_cast<float>(channel) +
           static_cast<float>(x) * 0.001F + static_cast<float>(y) * 0.00001F;
}

// Interleaved RGBA as R G B A.
ExrPart partOf(const float* rgba, int width, bool half) {
    ExrPart part;
    for (const char* leaf : {"R", "G", "B", "A"}) {
        part.planes.push_back({leaf, rgba + part.planes.size(), 4, static_cast<std::size_t>(width) * 4, half});
    }
    return part;
}

ExrWriteOptions optionsFor(const QSize& size) {
    ExrWriteOptions options;
    options.data = {0, 0, size.width(), size.height()};
    options.compression = ExrCompression::None;
    return options;
}

// A frame with the beauty, "depth.Z" and "normal.X/Y/Z", all 32-bit float.
void writeFrame(const QString& path, int frame, const QSize& size, bool multiPart = false) {
    const auto width = static_cast<std::size_t>(size.width());
    std::vector<float> pixels(width * static_cast<std::size_t>(size.height()) * 8);
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x) {
            float* pixel = pixels.data() + (static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x)) * 8;
            for (int c = 0; c < 3; ++c) {
                pixel[c] = valueOf(frame, 0, c, x, y);
                pixel[4 + c] = valueOf(frame, 2, c, x, y);
            }
            pixel[3] = 1.0F;
            pixel[7] = valueOf(frame, 1, 0, x, y);
        }
    }
    const auto plane = [&](const char* name, std::size_t at) { return ExrPlane{name, pixels.data() + at, 8, width * 8, false}; };
    std::vector<ExrPart> parts{{"rgba", {plane("R", 0), plane("G", 1), plane("B", 2), plane("A", 3)}}};
    const ExrPart depth{"depth", {plane(multiPart ? "Z" : "depth.Z", 7)}};
    const ExrPart normal{"normal", {plane("normal.X", 4), plane("normal.Y", 5), plane("normal.Z", 6)}};
    if (multiPart) {
        parts.push_back(depth);
        parts.push_back(normal);
    } else {
        for (const ExrPart* more : {&depth, &normal}) {
            parts[0].planes.insert(parts[0].planes.end(), more->planes.begin(), more->planes.end());
        }
    }
    std::string error;
    require(ExrFile::write(utf8(path), parts, optionsFor(size), &error), QString::fromStdString("write: " + error));
}

const float* pixelOf(const VideoFrameDescriptor& frame, int x, int y) {
    return reinterpret_cast<const float*>(frame.externalPlanes[0] + static_cast<std::ptrdiff_t>(y) * frame.yStride) + x * 4;
}

void testNames() {
    check(ImageSequence::toWrite(QStringLiteral("C:/x/shot.exr")).fileOf(1001) == QLatin1String("C:/x/shot.1001.exr") &&
              ImageSequence::toWrite(QStringLiteral("C:/x/a_###.exr")).fileOf(7) == QLatin1String("C:/x/a_007.exr") &&
              ImageSequence::toWrite(QStringLiteral("C:/x/a.0040.exr")).pattern() == QLatin1String("C:/x/a.%04d.exr") &&
              ImageSequence::toWrite(QStringLiteral("C:/x/take2.exr")).pattern() == QLatin1String("C:/x/take2.%04d.exr"),
          "names of files to write");
    QTemporaryDir directory;
    const QDir dir(directory.path());
    for (const int number : {8, 9, 10, 12, 100}) {
        touch(dir.filePath(QStringLiteral("shot_010.%1.exr").arg(number, 4, 10, QLatin1Char('0'))));
    }
    for (int number = 1; number <= 3; ++number) {
        touch(dir.filePath(QStringLiteral("frame_%1.dpx").arg(number, 5, 10, QLatin1Char('0'))));
    }
    for (const int tile : {1001, 1002, 1011}) {
        touch(dir.filePath(QStringLiteral("skin.%1.tif").arg(tile)));
    }
    touch(dir.filePath(QStringLiteral("shot_010.0009.exr.tmp")));
    touch(dir.filePath(QStringLiteral("IMG_2041.png")));

    const ImageSequence printf = ImageSequence::find(dir.filePath(QStringLiteral("shot_010.%04d.exr")));
    check(printf.numbers() == std::vector<int>{8, 9, 10, 12, 100}, "%04d finds the numbers in order");
    check(printf.gaps() == 88 && printf.held(11) == 10 && printf.held(1) == 8 && printf.held(500) == 100 && !printf.contains(11),
          "gaps and the held picture");
    check(printf.fileOf(12) == dir.filePath(QStringLiteral("shot_010.0012.exr")), "name of a number");
    check(ImageSequence::find(dir.filePath(QStringLiteral("shot_010.0012.exr"))).pattern() == printf.pattern(),
          "one file of a shot leads to its pattern");
    const ImageSequence hashes = ImageSequence::find(dir.filePath(QStringLiteral("frame_#####.dpx")));
    check(hashes.numbers().size() == 3 && hashes.pattern().endsWith(QLatin1String("frame_%05d.dpx")), "#### is the same pattern");
    const ImageSequence tiles = ImageSequence::find(dir.filePath(QStringLiteral("skin.<UDIM>.tif")));
    check(tiles.numbers() == std::vector<int>{1001, 1002, 1011} && tiles.pattern().contains(QLatin1String("<UDIM>")), "<UDIM> tiles");
    check(ImageSequence::find(dir.filePath(QStringLiteral("IMG_2041.png"))).isEmpty(), "a lone picture with a number is a still");

    const QStringList imported = ImageSequence::grouped(
        {dir.filePath(QStringLiteral("IMG_2041.png")), dir.filePath(QStringLiteral("shot_010.0008.exr")),
         dir.filePath(QStringLiteral("shot_010.0009.exr")), dir.filePath(QStringLiteral("clip.mov")),
         dir.filePath(QStringLiteral("frame_00002.dpx"))});
    check(imported == QStringList{dir.filePath(QStringLiteral("IMG_2041.png")), printf.pattern(),
                                  dir.filePath(QStringLiteral("clip.mov")), hashes.pattern()},
          "an import turns the files of a shot into one entry");

    MediaAddress address;
    address.path = printf.pattern();
    address.layer = QStringLiteral("depth");
    address.missing = MediaAddress::Missing::Checkerboard;
    address.rate = FrameRate(24000, 1001);
    address.first = 1001;
    address.last = 1100;
    const MediaAddress back = MediaAddress::parse(address.toString());
    check(back.path == address.path && back.layer == address.layer && back.missing == address.missing &&
              back.rate == address.rate && back.first == 1001 && back.last == 1100,
          "an address survives its text");
    check(MediaAddress::parse(QStringLiteral("C:/a.mov")).toString() == QLatin1String("C:/a.mov"), "a path is its own address");
    check(!MediaAddress::sourceOf(address.toString()).contains(QLatin1String("layer")), "the source of a layer");
}

void testLayers(const QDir& dir) {
    const QSize size(64, 48);
    for (const bool multiPart : {false, true}) {
        const QString path = dir.filePath(multiPart ? QStringLiteral("multi.exr") : QStringLiteral("single.exr"));
        writeFrame(path, 3, size, multiPart);
        ExrInfo info;
        std::string error;
        require(ExrFile::info(utf8(path), &info, &error), QString::fromStdString("info: " + error));
        const QString kind = multiPart ? QStringLiteral("multi-part: ") : QStringLiteral("single part: ");
        require(info.layers.size() == 3 && info.layers[0].name.empty() && info.find("depth") && info.find("normal"),
                kind + "the layers and their names");
        check(info.find("depth")->isData && info.find("normal")->isData && !info.layers[0].isData, kind + "data layers");
        check(info.find("normal")->letters() == "XYZ" && info.find("depth")->letters() == "Z", kind + "letters");
        std::vector<float> normal(64 * 48 * 4, -1.0F);
        require(ExrFile::read(utf8(path), "normal", normal.data(), 64 * 4, &error), QString::fromStdString(error));
        const float* pixel = normal.data() + (10 * 64 + 7) * 4;
        check(pixel[0] == valueOf(3, 2, 0, 7, 10) && pixel[2] == valueOf(3, 2, 2, 7, 10) && pixel[3] == 1.0F,
              kind + "X, Y, Z as red, green, blue, bit for bit");
        std::vector<float> depth(64 * 48 * 4);
        require(ExrFile::read(utf8(path), "depth", depth.data(), 64 * 4, &error), QString::fromStdString(error));
        check(depth[0] == valueOf(3, 1, 0, 0, 0) && depth[1] == depth[0] && depth[2] == depth[0], kind + "a single channel is grey");
        check(!ExrFile::read(utf8(path), "missing", depth.data(), 64 * 4, &error) && !error.empty(), kind + "an unknown layer is an error");
    }

    // Half, colour space, rate, windows: overscan around the format, and a
    // data window inside of it.
    std::vector<float> rgba(40 * 30 * 4, 0.5F);
    ExrWriteOptions options;
    options.data = {-4, -3, 40, 30};
    options.display = {0, 0, 32, 24};
    options.colorSpace = "ACEScg";
    options.rateNumerator = 24000;
    options.rateDenominator = 1001;
    std::string error;
    const QString over = dir.filePath(QStringLiteral("overscan.exr"));
    require(ExrFile::write(utf8(over), {partOf(rgba.data(), 40, true)}, options, &error), QString::fromStdString(error));
    ExrInfo info;
    require(ExrFile::info(utf8(over), &info, &error), QString::fromStdString(error));
    check(info.raster() == ExrWindow{-4, -3, 40, 30} && info.display == ExrWindow{0, 0, 32, 24}, "overscan is part of the raster");
    check(info.colorSpace == "ACEScg" && info.rateNumerator == 24000 && info.rateDenominator == 1001, "colour space and rate");
    options.data = {8, 6, 10, 5};
    const QString inner = dir.filePath(QStringLiteral("inner.exr"));
    require(ExrFile::write(utf8(inner), {partOf(rgba.data(), 10, false)}, options, &error), QString::fromStdString(error));
    std::vector<float> read(32 * 24 * 4, 9.0F);
    require(ExrFile::read(utf8(inner), "", read.data(), 32 * 4, &error), QString::fromStdString(error));
    check(read[0] == 0.0F && read[3] == 0.0F && read[(6 * 32 + 8) * 4] == 0.5F && read[(6 * 32 + 18) * 4 + 3] == 0.0F,
          "nothing around a small data window, also in used memory");
    // The same raster for a file whose window has grown meanwhile.
    require(ExrFile::info(utf8(inner), &info, &error), QString::fromStdString(error));
    require(ExrFile::read(utf8(over), info, info.layers[0], read.data(), 32 * 4, &error), QString::fromStdString("clip: " + error));
    check(read[0] == 0.5F && read[(23 * 32 + 31) * 4 + 3] == 0.5F, "a larger data window is cut to the raster");
}

void testStills(const QDir& root) {
    const QString folder = root.filePath(QStringLiteral("Prüfung äöü ß 東京"));
    require(QDir().mkpath(folder), "Unicode folder");
    const QString path = QDir(folder).filePath(QStringLiteral("Bild Ü.exr"));
    const float premultiplied[3 * 2 * 4] = {4.0F, 2.0F, 1.0F, 1.0F, 1.0F, 0.5F, 0.25F, 0.5F, 0.0F, 0.0F, 0.0F, 0.0F,
                                            0.1F, 0.2F, 0.3F, 1.0F, 0.0F, 0.0F, 0.0F,  1.0F, 9.0F, 9.0F, 9.0F, 1.0F};
    std::string error;
    require(ExrFile::write(utf8(path), {partOf(premultiplied, 3, false)}, optionsFor({3, 2}), &error),
            QString::fromStdString("write into the Unicode folder: " + error));
    check(StillImageReader::extensions().contains(QStringLiteral("exr")), "the import dialog offers EXR");
    QString format;
    check(StillImageReader::probe(path, &format) == QSize(3, 2) && format == QStringLiteral("EXR"), "probe reads the header");
    const StillImageReader::Picture picture = StillImageReader::read(path);
    require(picture.ok(), "read: " + picture.error);
    const auto* row0 = reinterpret_cast<const float*>(picture.image.constScanLine(0));
    const auto* row1 = reinterpret_cast<const float*>(picture.image.constScanLine(1));
    check(row0[0] == 4.0F && row1[8] == 9.0F, "HDR values are kept");
    check(row0[4] == 2.0F && row0[5] == 1.0F && row0[7] == 0.5F && row0[11] == 0.0F, "premultiplied alpha becomes straight");
    check(!StillImageReader::read(QDir(folder).filePath(QStringLiteral("fehlt.exr"))).ok(), "a missing file reports an error");
}

// 50 layers: one costs a fraction of all of them, in time and in memory.
void testLazyLayers(const QDir& dir) {
    constexpr int Layers = 50;
    const QSize size(960, 540);
    const std::size_t count = 960 * 540;
    std::vector<float> plane(count);
    for (std::size_t i = 0; i < count; ++i) plane[i] = static_cast<float>(i % 977) * 0.01F;
    std::vector<ExrPart> parts;
    for (int layer = 0; layer < Layers; ++layer) {
        ExrPart part;
        part.name = layer == 0 ? "rgba" : "aov" + std::to_string(layer);
        for (const char* channel : {"R", "G", "B"}) {
            part.planes.push_back({layer == 0 ? channel : part.name + "." + channel, plane.data(), 1, 960, true});
        }
        parts.push_back(std::move(part));
    }
    ExrWriteOptions options = optionsFor(size);
    options.compression = ExrCompression::Zip;
    std::string error;
    const QString path = dir.filePath(QStringLiteral("fifty.0001.exr"));
    require(ExrFile::write(utf8(path), parts, options, &error), QString::fromStdString(error));
    ExrInfo info;
    require(ExrFile::info(utf8(path), &info, &error), QString::fromStdString(error));
    require(info.layers.size() == Layers, "50 layers are listed");
    std::vector<float> rgba(count * 4);
    const auto timeOf = [&](int layers) {
        QElapsedTimer timer;
        timer.start();
        for (int layer = 0; layer < layers; ++layer) {
            require(ExrFile::read(utf8(path), info, info.layers[static_cast<std::size_t>(layer)], rgba.data(), 960 * 4, &error),
                    QString::fromStdString(error));
        }
        return static_cast<double>(timer.nsecsElapsed()) / 1e6;
    };
    timeOf(2); // caches of the system
    const double one = timeOf(1);
    const double all = timeOf(Layers);
    check(std::abs(rgba[4 * 500] - 5.0F) < 0.01F, "the wanted layer is read");
    std::printf("50 layers 960x540 half: one %.2f ms, all %.1f ms\n", one, all);
    check(one < all / 8.0, "one layer costs only itself");
}

void testStream(const QDir& dir) {
    const QSize size(64, 48);
    for (const int number : {1001, 1002, 1004, 1005}) {
        writeFrame(dir.filePath(QStringLiteral("gap.%1.exr").arg(number)), number - 1000, size);
    }
    MediaAddress address;
    address.path = dir.filePath(QStringLiteral("gap.%04d.exr"));
    address.rate = FrameRate(25, 1);
    VideoMetadata facts;
    require(VideoProbe::read(address.toString(), &facts), "probe a sequence");
    check(facts.valid() && facts.frameCount == 5 && facts.missingFrames == 1 && facts.firstNumber == 1001 &&
              facts.frameRate == FrameRate(25, 1) && facts.size == size && facts.layers.size() == 3,
          "facts of a sequence");
    const auto frameOf = [&](MediaAddress::Missing missing, const QString& layer, int index, QString* error) {
        MediaAddress wanted = address;
        wanted.missing = missing;
        wanted.layer = layer;
        VideoStreamDecoder decoder({});
        DecodedFrame frame;
        if (!decoder.open(wanted.toString(), error) || !decoder.frameAt(index * 40000, &frame, error)) {
            return DecodedFrame();
        }
        return frame;
    };
    QString error;
    using Missing = MediaAddress::Missing;
    const DecodedFrame second = frameOf(Missing::Hold, {}, 1, &error);
    require(second.isValid(), "decode: " + error);
    check(pixelOf(second.picture, 5, 6)[1] == valueOf(2, 0, 1, 5, 6) && second.picture.ptsUs == 40000 && second.durationUs == 40000,
          "frame 2 at its time");
    check(second.picture.colorState == VideoFrameDescriptor::ColorState::Working, "EXR is scene-linear");
    check(pixelOf(frameOf(Missing::Hold, {}, 2, &error).picture, 0, 0)[0] == valueOf(2, 0, 0, 0, 0), "Hold shows the picture before");
    check(CpuVideoFrameRenderer::renderVideoFrame(frameOf(Missing::Black, {}, 2, &error).picture).pixelColor(40, 0) == QColor(0, 0, 0),
          "Black");
    const QImage checker = CpuVideoFrameRenderer::renderVideoFrame(frameOf(Missing::Checkerboard, {}, 2, &error).picture);
    check(checker.pixel(0, 0) != checker.pixel(40, 0) && checker.pixel(0, 0) == checker.pixel(40, 40), "Checkerboard");
    check(!frameOf(Missing::Error, {}, 2, &error).isValid() && error.contains(QLatin1String("1003")), "Error names the file");
    check(frameOf(Missing::Error, {}, 3, &error).isValid(), "and only where one is missing");
    const DecodedFrame depth = frameOf(Missing::Hold, QStringLiteral("depth"), 4, &error);
    require(depth.isValid(), "depth: " + error);
    check(pixelOf(depth.picture, 9, 9)[0] == valueOf(5, 1, 0, 9, 9), "a layer as a stream of its own");
    MediaAddress trimmed = address;
    trimmed.first = 1002;
    trimmed.last = 1008;
    require(VideoProbe::read(trimmed.toString(), &facts), "probe a range");
    check(facts.frameCount == 7 && facts.missingFrames == 4, "first and last picture by hand");

    // Other formats: packed as they are, no detour over YUV.
    for (int number = 1; number <= 3; ++number) {
        QImage image(33, 21, QImage::Format_RGBA64);
        image.fill(QColor::fromRgbF(0.25F * static_cast<float>(number), 0.5F, 0.125F, 0.5F));
        require(image.save(dir.filePath(QStringLiteral("deep_%1.png").arg(number, 3, 10, QLatin1Char('0')))), "write PNG");
    }
    VideoStreamDecoder png({});
    DecodedFrame frame;
    require(png.open(dir.filePath(QStringLiteral("deep_###.png")), &error) && png.frameAt(41667, &frame, &error), "PNG: " + error);
    const QColor shown = CpuVideoFrameRenderer::renderVideoFrame(frame.picture, true).pixelColor(32, 20);
    check(frame.picture.sampleBits == 16 && std::abs(shown.redF() - 0.5F) < 1e-4F && std::abs(shown.blueF() - 0.125F) < 1e-4F &&
              std::abs(shown.alphaF() - 0.5F) < 1e-4F,
          "16-bit PNG sequence, exact with its alpha");
}

template <typename Condition>
bool waitFor(Condition condition, int milliseconds) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > milliseconds) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 2);
    }
    return true;
}

// Budget and scratch drive: a sequence several times as large as the RAM the
// Settings allow, scrubbed there and back.
void testSpill(const QDir& dir) {
    constexpr int Frames = 72; // three seconds
    const QSize size(1920, 1080);
    const std::size_t bytes = 1920 * 1080 * 16;
    for (int number = 1; number <= Frames; ++number) {
        writeFrame(dir.filePath(QStringLiteral("long.%1.exr").arg(number, 4, 10, QLatin1Char('0'))), number, QSize(1920, 1080), true);
    }
    MemoryTierManager::Settings settings;
    settings.hostBytes = 16 * bytes; // of 72 per layer
    settings.scratchDirectory = dir.path();
    settings.scratchBytes = std::uint64_t(8) << 30;
    MemoryTierManager::configureShared(settings);
    const std::shared_ptr<VulkanFrameUploader> uploader = VulkanFrameUploader::shared(nullptr);
    const std::shared_ptr<MemoryTierManager> memory = MemoryTierManager::shared();
    if (!memory->canSpill() || !uploader) {
        std::printf("spill: skipped, no scratch file or no Vulkan\n");
        return;
    }
    const auto pool = uploader->hostFramePool();
    MediaAddress address;
    address.path = dir.filePath(QStringLiteral("long.%04d.exr"));
    for (const QString& layer : {QString(), QStringLiteral("normal")}) {
        address.layer = layer;
        const int layerIndex = layer.isEmpty() ? 0 : 2;
        const MemoryTierManager::Statistics before = memory->statistics();
        FFmpegVideoDecoder decoder;
        decoder.setFrameAllocator(pool);
        VideoFrameDescriptor last;
        int delivered = 0;
        QObject::connect(&decoder, &FFmpegVideoDecoder::frameDecoded, &decoder, [&](const QString&, quint64, const VideoFrameDescriptor& frame) {
            last = frame;
            ++delivered;
        });
        decoder.startProcessing();
        double slowestCall = 0.0;
        const auto show = [&](int index) {
            const int known = delivered;
            QElapsedTimer call;
            call.start();
            decoder.enqueueFrame(address.toString(), FrameRate(24, 1).timeOfFrame(index).toMicroseconds(), 1, 0.0);
            slowestCall = std::max(slowestCall, static_cast<double>(call.nsecsElapsed()) / 1e6);
            require(waitFor([&] { return delivered > known; }, 10000), "a frame arrives");
        };
        show(0);
        check(waitFor([&] { return decoder.statistics().idle; }, 60000), "the window is filled while nobody asks");
        const FFmpegVideoDecoder::Statistics filled = decoder.statistics();
        const MemoryTierManager::Statistics after = memory->statistics();
        check(filled.cachedFrames >= 48, QStringLiteral("frames beyond the RAM are kept (%1)").arg(filled.cachedFrames));
        check(after.spilled > before.spilled && waitFor([&] { return memory->statistics().residentBytes <= settings.hostBytes; }, 10000),
              "they lie on the drive and the budget holds");
        bool same = true;
        bool zeroCopy = true;
        double slowest = 0.0;
        for (const int index : {40, 39, 38, 12, 13, 14, 2, 1, 0, 45, 30, 5}) {
            QElapsedTimer timer;
            timer.start();
            show(index);
            slowest = std::max(slowest, static_cast<double>(timer.nsecsElapsed()) / 1e6);
            zeroCopy = zeroCopy && last.planeBlock && pool->bufferFor(last.planeBlock.get()) != VK_NULL_HANDLE;
            for (const auto& [x, y] : {std::pair{0, 0}, std::pair{1919, 1079}, std::pair{960, 540}, std::pair{7, 1000}}) {
                same = same && pixelOf(last, x, y)[1] == valueOf(index + 1, layerIndex, 1, x, y);
            }
        }
        const FFmpegVideoDecoder::Statistics scrubbed = decoder.statistics();
        check(same, "every pixel comes back unchanged");
        check(zeroCopy, "in memory the GPU reads");
        check(scrubbed.decodedOnRequest == filled.decodedOnRequest, "without decoding again");
        check(memory->statistics().loaded > before.loaded, "from the drive");
        check(slowestCall < 5.0, "asking never waits");
        std::printf("spill %s: %d frames of %zu MB in %llu MB of RAM, slowest scrub %.1f ms, slowest request call %.3f ms\n",
                    layer.isEmpty() ? "beauty" : qPrintable(layer), filled.cachedFrames, bytes >> 20,
                    static_cast<unsigned long long>(settings.hostBytes >> 20), slowest, slowestCall);
    }
}

// --- Shuffle and Channel Copy --------------------------------------------------------

constexpr QSize GraphSize(97, 53);

// The picture of a layer of a file: other values in every layer and channel,
// some above 1 and below 0.
QImage layerPicture(const QString& layer) {
    QImage image(GraphSize, QImage::Format_RGBA32FPx4);
    const auto seed = static_cast<float>(qHash(layer, 0) % 89U) / 89.0F;
    for (int y = 0; y < image.height(); ++y) {
        auto* p = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x, p += 4) {
            for (int c = 0; c < 4; ++c) {
                p[c] = seed * 3.0F - 1.0F + 0.4F * static_cast<float>(c) + 0.01F * static_cast<float>(x) + 0.003F * static_cast<float>(y);
            }
            p[3] = 0.25F + 0.5F * seed + 0.002F * static_cast<float>(x); // an alpha within 0 .. 1
        }
    }
    return image;
}

const float* at(const QImage& image, int x, int y) { return reinterpret_cast<const float*>(image.constScanLine(y)) + x * 4; }

int addRouting(EffectStack& stack, const char* id, const QString& text) {
    EffectInstance node = EffectStack::instanceOf(QString::fromLatin1(id));
    node.text = text;
    return stack.instances()[static_cast<std::size_t>(stack.addUnconnected(std::move(node)))].nodeId;
}

EffectContext shotContext() {
    EffectContext context = fxtest::contextOf(GraphSize);
    context.clip = QStringLiteral("C:/shots/a.%04d.exr");
    context.sourceFrame = 7;
    return context;
}

// The layers a chain asks the host for, and their pictures.
QStringList layersOf(const EffectChain& chain) {
    QStringList names;
    for (const EffectMediaRequest& request : chain.media()) {
        names.append(MediaAddress::parse(request.media).layer);
    }
    return names;
}

std::vector<QImage> picturesOf(const EffectChain& chain) {
    std::vector<QImage> pictures;
    for (const QString& layer : layersOf(chain)) {
        pictures.push_back(layerPicture(layer));
    }
    return pictures;
}

struct Compared {
    const char* name;
    EffectChain chain;
};

void testShuffle(std::vector<Compared>* forGpu) {
    using ChannelRouting::Shuffle;
    const QImage beauty = layerPicture({});
    const QImage normal = layerPicture(QStringLiteral("normal"));
    const auto chainFor = [](const Shuffle& routing) {
        EffectStack stack;
        const int shuffle = addRouting(stack, "composite.shuffle", routing.toString());
        fxtest::wire(stack, EffectStack::MediaIn, shuffle);
        fxtest::wire(stack, shuffle, EffectStack::MediaOut);
        return stack.chain(shotContext());
    };
    // Every output channel from every source, in both outputs.
    bool right = true;
    for (int output = 0; output < Shuffle::Outputs; ++output) {
        for (int source = 0; source < Shuffle::Routes; ++source) {
            Shuffle routing;
            routing.in[1] = QStringLiteral("normal");
            routing.out[1] = QStringLiteral("made");
            routing.route[static_cast<std::size_t>(output)] = source;
            check(Shuffle::parse(routing.toString()) == routing, "the routing as text");
            EffectStack stack;
            const int shuffle = addRouting(stack, "composite.shuffle", routing.toString());
            fxtest::wire(stack, EffectStack::MediaIn, shuffle);
            int last = shuffle;
            if (output >= 4) {
                Shuffle reader;
                reader.in[0] = routing.out[1];
                last = addRouting(stack, "composite.shuffle", reader.toString());
                fxtest::wire(stack, shuffle, last);
            }
            fxtest::wire(stack, last, EffectStack::MediaOut);
            const EffectChain chain = stack.chain(shotContext());
            const QImage result = chain.applyReference(beauty, picturesOf(chain));
            for (const auto& [x, y] : {std::pair{0, 0}, std::pair{96, 52}, std::pair{40, 20}}) {
                for (int c = 0; c < 4; ++c) {
                    const int from = routing.route[static_cast<std::size_t>((output / 4) * 4 + c)];
                    const float expected = from == Shuffle::Zero ? 0.0F
                                         : from == Shuffle::One  ? 1.0F
                                                                 : at(from < 4 ? beauty : normal, x, y)[from % 4];
                    right = right && std::abs(at(result, x, y)[c] - expected) < 1e-6F;
                }
            }
            // Only what is read is asked for.
            const auto* first = routing.route.data() + (output / 4) * 4;
            const bool readsNormal = std::any_of(first, first + 4, [](int from) { return from >= 4 && from < 8; });
            right = right && layersOf(chain) == (readsNormal ? QStringList{QStringLiteral("normal")} : QStringList());
        }
    }
    check(right, "8 outputs from 8 inputs, 0 and 1, and no layer more than they read");
    Shuffle mixed;
    mixed.in = {QStringLiteral("depth"), QStringLiteral("normal")};
    mixed.route = {6, 0, 9, 3, 4, 5, 6, 7};
    forGpu->push_back({"shuffle of two layers", chainFor(mixed)});
}

void testChannelCopy(std::vector<Compared>* forGpu) {
    using ChannelRouting::Copy;
    check(Copy::Pick::parse(QStringLiteral("depth.Z")) == Copy::Pick{QStringLiteral("depth"), 2} &&
              Copy::Pick::parse(QStringLiteral("mask.a")) == Copy::Pick{QStringLiteral("mask"), 3} &&
              Copy::Pick::parse(QStringLiteral("a.b.G")) == Copy::Pick{QStringLiteral("a.b"), 1},
          "names of channels");
    // mask.a of a second file into the alpha, depth.Z into the blue.
    EffectInstance media = EffectStack::instanceOf(QStringLiteral("composite.media"));
    media.media = QStringLiteral("C:/shots/b.%04d.exr");
    EffectStack stack;
    const int other = stack.instances()[static_cast<std::size_t>(stack.addUnconnected(std::move(media)))].nodeId;
    const int copy = addRouting(stack, "composite.channelcopy", QStringLiteral(";;depth.Z;mask.a"));
    fxtest::wire(stack, EffectStack::MediaIn, copy);
    fxtest::wire(stack, other, copy, EffectPorts::Second);
    ChannelRouting::Shuffle reader;
    reader.in = {QStringLiteral("normal"), QStringLiteral("normal")};
    const int after = addRouting(stack, "composite.shuffle", reader.toString());
    fxtest::wire(stack, copy, EffectStack::MediaOut);
    const EffectChain chain = stack.chain(shotContext());
    check(layersOf(chain) == QStringList{QStringLiteral("depth"), QStringLiteral("mask")}, "two layers of B, nothing else");
    check(MediaAddress::parse(chain.media().front().media).path.endsWith(QLatin1String("b.%04d.exr")), "from the file of B");
    const QImage beauty = layerPicture({});
    const QImage result = chain.applyReference(beauty, picturesOf(chain));
    const float* pixel = at(result, 30, 10);
    check(pixel[0] == at(beauty, 30, 10)[0] && pixel[1] == at(beauty, 30, 10)[1] &&
              pixel[2] == at(layerPicture(QStringLiteral("depth")), 30, 10)[2] && pixel[3] == at(layerPicture(QStringLiteral("mask")), 30, 10)[3],
          "single channels into A, the others stay");
    forGpu->push_back({"channel copy", chain});
    // A keeps its layers behind the copy.
    fxtest::wire(stack, copy, after);
    fxtest::wire(stack, after, EffectStack::MediaOut);
    const EffectChain behind = stack.chain(shotContext());
    const QImage normal = behind.applyReference(beauty, picturesOf(behind));
    check(layersOf(behind) == QStringList{QStringLiteral("normal")} && MediaAddress::parse(behind.media().front().media).path.endsWith(QLatin1String("a.%04d.exr")) &&
              at(normal, 30, 10)[1] == at(layerPicture(QStringLiteral("normal")), 30, 10)[1],
          "the other layers of A pass");
}

void testRoutingOnGpu(const std::vector<Compared>& chains) {
    QString error;
    if (!VulkanContext::shared(&error)) {
        std::printf("routing on the GPU: skipped, %s\n", qPrintable(error));
        return;
    }
    fxtest::GpuCheck gpu(layerPicture({}));
    for (const Compared& entry : chains) {
        FrameComposition composition;
        composition.primary.effects = entry.chain;
        gpu.compare(entry.name, composition, GraphSize, picturesOf(entry.chain));
    }
}

void testRoutingPanel() {
    ChannelPanel panel;
    QString text;
    int changes = 0;
    panel.setChangedHandler([&](const QString& routing) {
        text = routing;
        ++changes;
    });
    panel.setNode(ChannelRole::Shuffle, ChannelRouting::Shuffle().toString(), {QStringLiteral("depth"), QStringLiteral("normal")});
    panel.resize(panel.sizeHint());
    panel.show();
    auto* matrix = dynamic_cast<RoutingMatrix*>(panel.findChild<QWidget*>(QStringLiteral("routingMatrix")));
    require(matrix && matrix->isVisible(), "the matrix of a Shuffle");
    for (int output = 0; output < 8; ++output) {
        for (int source = 0; source < 10; ++source) {
            check(matrix->rect().contains(matrix->cellRect(output, source)), "every crossing lies inside");
            QTest::mouseClick(matrix, Qt::LeftButton, Qt::NoModifier, matrix->cellRect(output, source).center());
            check(ChannelRouting::Shuffle::parse(text).route[static_cast<std::size_t>(output)] == source, "a click connects");
        }
    }
    auto* layer = panel.findChild<QComboBox*>(QStringLiteral("shuffleIn2"));
    require(layer != nullptr, "the list of layers");
    layer->setCurrentIndex(layer->findText(QStringLiteral("normal")));
    emit layer->activated(layer->currentIndex());
    check(ChannelRouting::Shuffle::parse(text).in[1] == QLatin1String("normal"), "a layer for In 2");
    const int before = changes;
    panel.setNode(ChannelRole::Copy, QStringLiteral(";;;mask.A"), {QStringLiteral("depth")});
    auto* pick = panel.findChild<QComboBox*>(QStringLiteral("copyLayer3"));
    require(pick != nullptr, "the lists of a Channel Copy");
    check(changes == before && pick->isVisible() && !matrix->isVisible() && pick->currentText() == QLatin1String("mask"),
          "showing changes nothing; a layer the file does not have stays named");
}

// --- Export ----------------------------------------------------------------------------

struct Exported {
    bool succeeded = false;
    QString status;
    double milliseconds = 0.0;
};

Exported exportTo(VideoExportRequest request, const QString& path) {
    QElapsedTimer timer;
    timer.start();
    VideoExportDialog dialog(std::move(request), path);
    dialog.show();
    auto* button = dialog.findChild<QPushButton*>(QStringLiteral("exportClose"));
    const bool ended = QTest::qWaitFor([&] { return button->text() == QStringLiteral("Close"); }, 60000);
    return {ended && dialog.succeeded(), dialog.findChild<QLabel*>(QStringLiteral("exportStatus"))->text(),
            static_cast<double>(timer.nsecsElapsed()) / 1e6};
}

VideoExportRequest requestFor(const QString& source, int frames, const QSize& size, int bits, std::shared_ptr<const EffectStack> effects = {}) {
    TimelineClip clip;
    clip.id = 1;
    clip.sourcePath = source.toStdString();
    clip.trackId = fxtest::FirstVideoTrack;
    clip.durationFrames = frames;
    clip.sourceRate = FrameRate(24, 1);
    clip.sourceFrameCount = frames;
    clip.effects = std::move(effects);
    VideoExportRequest request;
    request.mediaTypes.insert(source, QStringLiteral("video"));
    request.timeline = TimelineModel::of({clip});
    request.totalFrames = frames;
    request.format.codec = ExportCodec::OpenExr;
    request.format.bitDepth = bits;
    request.format.resolution = size;
    request.format = request.format.normalized();
    return request;
}

std::vector<float> pixelsOf(const QString& path, ExrInfo* info) {
    std::string error;
    require(ExrFile::info(utf8(path), info, &error), QString::fromStdString(error));
    const auto width = static_cast<std::size_t>(info->raster().width);
    std::vector<float> pixels(width * static_cast<std::size_t>(info->raster().height) * 4);
    require(ExrFile::read(utf8(path), std::string(), pixels.data(), width * 4, &error), QString::fromStdString(error));
    return pixels;
}

// A sequence in, two nodes that take its depth and its normals, a sequence out:
// the floats of the file are those of the source.
void testExport(const QDir& root) {
    const QSize size(128, 72);
    constexpr int Frames = 6;
    require(root.mkpath(QStringLiteral("export")), "a directory");
    const QDir dir(root.filePath(QStringLiteral("export")));
    for (int number = 1; number <= Frames; ++number) {
        writeFrame(dir.filePath(QStringLiteral("in.%1.exr").arg(number, 4, 10, QLatin1Char('0'))), number, size, number % 2 == 0);
    }
    const QString source = dir.filePath(QStringLiteral("in.%04d.exr"));
    auto stack = std::make_shared<EffectStack>();
    ChannelRouting::Shuffle routing;
    routing.in = {QStringLiteral("depth"), QStringLiteral("normal")};
    routing.route = {0, 5, 6, 9, 4, 5, 6, 7}; // depth, normal.Y, normal.Z, 1
    const int shuffle = addRouting(*stack, "composite.shuffle", routing.toString());
    fxtest::wire(*stack, EffectStack::MediaIn, shuffle);
    fxtest::wire(*stack, shuffle, EffectStack::MediaOut);

    for (const bool gpu : {true, false}) {
        for (const int bits : {32, 16}) {
            const QString name = QStringLiteral("%1_%2").arg(gpu ? QStringLiteral("gpu") : QStringLiteral("cpu")).arg(bits);
            VideoExportRequest request = requestFor(source, Frames, size, bits, stack);
            request.renderer = gpu ? VideoExportRequest::Renderer::Auto : VideoExportRequest::Renderer::Cpu;
            const Exported run = exportTo(std::move(request), dir.filePath(name + QStringLiteral(".exr")));
            require(run.succeeded, name + QStringLiteral(": ") + run.status);
            const ImageSequence files = ImageSequence::find(dir.filePath(name + QStringLiteral(".%04d.exr")));
            check(files.first() == 1001 && files.last() == 1000 + Frames && files.gaps() == 0, name + ": a file for every frame from 1001");
            float worst = 0.0F;
            for (int frame = 0; frame < Frames; ++frame) {
                ExrInfo info;
                const std::vector<float> pixels = pixelsOf(files.fileOf(1001 + frame), &info);
                check(info.rateNumerator == 24 && !info.colorSpace.empty() && info.layers.size() == 1 && info.layers[0].letters() == "RGB",
                      name + ": rate, colour space and channels are noted");
                for (int y = 0; y < size.height(); y += 7) {
                    for (int x = 0; x < size.width(); x += 5) {
                        const float* pixel = pixels.data() + static_cast<std::size_t>(y * size.width() + x) * 4;
                        const float expected[3] = {valueOf(frame + 1, 1, 0, x, y), valueOf(frame + 1, 2, 1, x, y), valueOf(frame + 1, 2, 2, x, y)};
                        for (int c = 0; c < 3; ++c) {
                            worst = std::max(worst, std::abs(pixel[c] - expected[c]) / expected[c]);
                        }
                    }
                }
            }
            std::printf("EXR export %-6s: off by %.2g at most, %.0f ms for %d frames\n", qPrintable(name), static_cast<double>(worst),
                        run.milliseconds, Frames);
            check(worst < (bits == 32 ? 1e-6F : 6e-4F), QStringLiteral("%1: the floats of the source (%2)").arg(name).arg(worst));
        }
    }

    // Alpha: straight in the program, colours times alpha in the file.
    QImage half(size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < size.height(); ++y) {
        auto* p = reinterpret_cast<float*>(half.scanLine(y));
        for (int x = 0; x < size.width(); ++x, p += 4) {
            p[0] = 3.0F;
            p[1] = 0.5F;
            p[2] = -0.25F;
            p[3] = 0.5F;
        }
    }
    for (const bool gpu : {true, false}) {
        VideoExportRequest request = requestFor(QStringLiteral("still"), 1, size, 32);
        request.mediaTypes = {{QStringLiteral("still"), QStringLiteral("image")}};
        request.stillMedia = {{QStringLiteral("still"), half}};
        request.format.alpha = true;
        request.renderer = gpu ? VideoExportRequest::Renderer::Auto : VideoExportRequest::Renderer::Cpu;
        const Exported run = exportTo(std::move(request), dir.filePath(QStringLiteral("alpha_####.exr")));
        require(run.succeeded, "alpha: " + run.status);
        ExrInfo info;
        const std::vector<float> pixels = pixelsOf(dir.filePath(QStringLiteral("alpha_1001.exr")), &info);
        const float* pixel = pixels.data() + 4000;
        check(info.layers[0].letters() == "RGBA" && std::abs(pixel[0] - 1.5F) < 1e-5F && std::abs(pixel[1] - 0.25F) < 1e-5F &&
                  std::abs(pixel[2] + 0.125F) < 1e-5F && pixel[3] == 0.5F,
              QStringLiteral("%1: 3.0 at half alpha is 1.5 in the file (%2)").arg(gpu ? "GPU" : "CPU").arg(pixel[0]));
    }

    // A failure on the way leaves no files.
    require(QFile::remove(dir.filePath(QStringLiteral("in.0005.exr"))), "a gap");
    const Exported failed = exportTo(requestFor(source + QStringLiteral("|missing=error"), Frames, size, 32), dir.filePath(QStringLiteral("broken.exr")));
    check(!failed.succeeded && failed.status.contains(QLatin1String("0005")) && ImageSequence::find(dir.filePath(QStringLiteral("broken.%04d.exr"))).isEmpty(),
          "a missing picture ends the export, and what was written goes: " + failed.status);

    // What a frame costs at UHD.
    const QSize uhd(3840, 2160);
    QImage large(uhd, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < uhd.height(); ++y) {
        auto* p = reinterpret_cast<float*>(large.scanLine(y));
        for (int x = 0; x < uhd.width() * 4; ++x) {
            p[x] = static_cast<float>((x * 7 + y * 13) % 1021) / 511.0F;
        }
    }
    for (const int bits : {32, 16}) {
        VideoExportRequest request = requestFor(QStringLiteral("large"), 12, uhd, bits);
        request.mediaTypes = {{QStringLiteral("large"), QStringLiteral("image")}};
        request.stillMedia = {{QStringLiteral("large"), large}};
        const Exported run = exportTo(std::move(request), dir.filePath(QStringLiteral("uhd.exr")));
        check(run.succeeded, run.status);
        std::printf("EXR export UHD %d bit: %.0f ms a frame\n", bits, run.milliseconds / 12.0);
    }
}

// A source with the layers of a renderer: colours with alpha, one distance,
// vectors, and ids whose alpha is 0 where the numbers matter.
constexpr const char* SourceChannels[] = {"R", "G", "B", "A", "depth.Z", "normal.X", "normal.Y", "normal.Z",
                                          "position.X", "position.Y", "position.Z", "crypto00.R", "crypto00.G", "crypto00.B", "crypto00.A",
                                          "diffuse.R", "diffuse.G", "diffuse.B"};
constexpr std::size_t SourceCount = std::size(SourceChannels);

float sourceValue(int frame, std::size_t channel, int x, int y) {
    if (channel == 3) {
        return 1.0F;
    }
    const float value = valueOf(frame, static_cast<int>(channel), 0, x, y);
    return channel == 14 ? (x % 3 ? 0.0F : 0.25F) : channel >= 5 && channel <= 10 ? -value * 1.234567F : value;
}

void writeLayered(const QString& path, int frame, const QSize& size, ExrCompression compression = ExrCompression::None) {
    const auto width = static_cast<std::size_t>(size.width());
    std::vector<float> pixels(width * static_cast<std::size_t>(size.height()) * SourceCount);
    ExrPart part;
    for (std::size_t c = 0; c < SourceCount; ++c) {
        part.planes.push_back({SourceChannels[c], pixels.data() + c, SourceCount, width * SourceCount, false});
    }
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x) {
            for (std::size_t c = 0; c < SourceCount; ++c) {
                pixels[(static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x)) * SourceCount + c] = sourceValue(frame, c, x, y);
            }
        }
    }
    ExrWriteOptions options = optionsFor(size);
    options.compression = compression;
    std::string error;
    require(ExrFile::write(utf8(path), {part}, options, &error), QString::fromStdString("write: " + error));
}

// The worst difference of a layer of `file` to that of the source; data to the bit.
float differenceOf(const QString& file, const std::string& layer, std::size_t first, int channels, int frame, const QSize& size) {
    const auto width = static_cast<std::size_t>(size.width());
    std::vector<float> pixels(width * static_cast<std::size_t>(size.height()) * 4);
    std::string error;
    require(ExrFile::read(utf8(file), layer, pixels.data(), width * 4, &error), QString::fromStdString(layer + ": " + error));
    float worst = 0.0F;
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x) {
            const float* pixel = pixels.data() + (static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x)) * 4;
            for (int c = 0; c < channels; ++c) {
                const float expected = sourceValue(frame, first + static_cast<std::size_t>(c), x, y);
                worst = std::max(worst, std::abs(pixel[c] - expected) / std::max(1.0F, std::abs(expected)));
            }
        }
    }
    return worst;
}

// All layers of the graph into one file and back.
void testLayerExport(const QDir& root) {
    using Layers = ExportExr::Layers;
    const QSize size(96, 54);
    constexpr int Frames = 3;
    require(root.mkpath(QStringLiteral("layers")), "a directory");
    const QDir dir(root.filePath(QStringLiteral("layers")));
    for (int number = 1; number <= Frames; ++number) {
        writeLayered(dir.filePath(QStringLiteral("in.%1.exr").arg(number, 4, 10, QLatin1Char('0'))), number, size);
    }
    const QString source = dir.filePath(QStringLiteral("in.%04d.exr"));
    // A layer made in the graph, and a node that only changes the picture.
    auto stack = std::make_shared<EffectStack>();
    ChannelRouting::Shuffle routing;
    routing.in = {QStringLiteral("rgba"), QStringLiteral("position")};
    routing.out = {QStringLiteral("rgba"), QStringLiteral("height")};
    routing.route = {0, 1, 2, 3, 5, 5, 5, ChannelRouting::Shuffle::One};
    const int shuffle = addRouting(*stack, "composite.shuffle", routing.toString());
    const int blur = fxtest::add(*stack, "blur.gaussian");
    fxtest::wire(*stack, EffectStack::MediaIn, shuffle);
    fxtest::wire(*stack, shuffle, blur);
    fxtest::wire(*stack, blur, EffectStack::MediaOut);

    struct Case {
        const char* name;
        Layers layers;
        ExrCompression compression;
        int bits;
        bool gpu;
        std::shared_ptr<const EffectStack> graph;
    };
    for (const Case& entry : {Case{"parts", Layers::Parts, ExrCompression::Zip, 32, true, {}},
                              Case{"parts_cpu", Layers::Parts, ExrCompression::Piz, 32, false, {}},
                              Case{"one", Layers::OnePart, ExrCompression::Piz, 16, true, {}},
                              Case{"one_cpu", Layers::OnePart, ExrCompression::None, 32, false, {}},
                              Case{"dwaa_parts", Layers::Parts, ExrCompression::Dwaa, 16, true, {}},
                              Case{"dwaa_one", Layers::OnePart, ExrCompression::Dwaa, 16, true, {}},
                              Case{"graph", Layers::Parts, ExrCompression::Zip, 32, true, stack}}) {
        const QString name = QLatin1String(entry.name);
        VideoExportRequest request = requestFor(source, Frames, size, entry.bits, entry.graph);
        request.format.exr = {entry.layers, entry.compression};
        request.renderer = entry.gpu ? VideoExportRequest::Renderer::Auto : VideoExportRequest::Renderer::Cpu;
        // The colours go to another space, the numbers do not.
        if (entry.graph) {
            request.color.workingColorSpace = QStringLiteral("ACEScg");
            request.color.outputColorSpace = QStringLiteral("ACES2065-1");
        }
        const Exported run = exportTo(std::move(request), dir.filePath(name + QStringLiteral(".exr")));
        require(run.succeeded, name + QStringLiteral(": ") + run.status);
        const ImageSequence files = ImageSequence::find(dir.filePath(name + QStringLiteral(".%04d.exr")));
        check(static_cast<int>(files.numbers().size()) == Frames, name + ": a file for every frame");
        float numbers = 0.0F;
        float colours = 0.0F;
        for (int frame = 1; frame <= Frames; ++frame) {
            const QString file = files.fileOf(1000 + frame);
            ExrInfo info;
            std::string error;
            require(ExrFile::info(utf8(file), &info, &error), QString::fromStdString(error));
            const auto letters = [&info](const char* layer) {
                const auto found = std::find_if(info.layers.begin(), info.layers.end(), [layer](const ExrLayer& other) { return other.name == layer; });
                return found == info.layers.end() ? std::string("-") : found->letters();
            };
            check(info.layers.size() == (entry.graph ? 7U : 6U) && letters("") == "RGB" && letters("depth") == "Z" && letters("normal") == "XYZ" &&
                      letters("position") == "XYZ" && letters("crypto00") == "RGBA" && letters("diffuse") == "RGB",
                  name + ": the picture and every layer under its name");
            check((info.layers.back().part > 0) == (entry.layers == Layers::Parts), name + ": in parts, or in one");
            numbers = std::max({numbers, differenceOf(file, "depth", 4, 1, frame, size), differenceOf(file, "normal", 5, 3, frame, size),
                                differenceOf(file, "position", 8, 3, frame, size), differenceOf(file, "crypto00", 11, 4, frame, size)});
            if (!entry.graph) {
                colours = std::max({colours, differenceOf(file, "", 0, 3, frame, size), differenceOf(file, "diffuse", 15, 3, frame, size)});
                continue;
            }
            std::vector<float> made(static_cast<std::size_t>(size.width() * size.height()) * 4);
            require(ExrFile::read(utf8(file), "height", made.data(), static_cast<std::size_t>(size.width()) * 4, &error), "the made layer");
            const float turned = differenceOf(file, "diffuse", 15, 3, frame, size);
            check(letters("height") == "RGB" && turned > 1e-3F, // no alpha wanted
                  QStringLiteral("a layer of a Shuffle (%1); colours go through the output transform (%2)").arg(QString::fromStdString(letters("height"))).arg(turned));
        }
        std::printf("layers, %-10s: numbers off by %.2g, colours by %.2g, %.0f ms for %d frames\n", entry.name, static_cast<double>(numbers),
                    static_cast<double>(colours), run.milliseconds, Frames);
        check(numbers == 0.0F, name + ": numbers to the bit, also under an alpha of 0");
        check(colours < (entry.compression == ExrCompression::Dwaa ? 0.03F : entry.bits == 32 ? 1e-6F : 6e-4F), name + ": the colours");
    }

    // Two clips, only the first has layers: the files stay alike.
    VideoExportRequest request = requestFor(source, 2, size, 32);
    std::vector<TimelineClip> clips = request.timeline.clips();
    clips.push_back(clips.front());
    clips[1].id = 2;
    clips[1].startFrame = 2;
    clips[1].sourcePath = "still";
    QImage plain(size, QImage::Format_RGBA32FPx4);
    plain.fill(QColor(100, 120, 140));
    request.stillMedia = {{QStringLiteral("still"), plain}};
    request.mediaTypes.insert(QStringLiteral("still"), QStringLiteral("image"));
    request.timeline = TimelineModel::of(std::move(clips));
    request.totalFrames = 5; // the last one is a gap
    request.format.exr.layers = Layers::Parts;
    const Exported mixed = exportTo(std::move(request), dir.filePath(QStringLiteral("mixed.exr")));
    require(mixed.succeeded, "two clips: " + mixed.status);
    for (const int number : {1001, 1003, 1005}) {
        ExrInfo info;
        const QString file = dir.filePath(QStringLiteral("mixed.%1.exr").arg(number));
        std::string error;
        require(ExrFile::info(utf8(file), &info, &error), QString::fromStdString(error));
        std::vector<float> depth(static_cast<std::size_t>(size.width() * size.height()) * 4);
        require(ExrFile::read(utf8(file), "depth", depth.data(), static_cast<std::size_t>(size.width()) * 4, &error), QString::fromStdString(error));
        check(info.layers.size() == 6 && (depth[0] == 0.0F) == (number != 1001), QStringLiteral("frame %1: the same layers, empty where there is nothing").arg(number));
    }

    // A disk that says no on the way: no files are left, no thread hangs.
    require(QFile::remove(dir.filePath(QStringLiteral("in.0002.exr"))), "a gap");
    VideoExportRequest broken = requestFor(source + QStringLiteral("|missing=error"), Frames, size, 32);
    broken.format.exr.layers = Layers::OnePart;
    const Exported failed = exportTo(std::move(broken), dir.filePath(QStringLiteral("broken.exr")));
    check(!failed.succeeded && ImageSequence::find(dir.filePath(QStringLiteral("broken.%04d.exr"))).isEmpty(), "a missing picture ends it cleanly: " + failed.status);
}

// Render 3D and the file it was written to are the same to every node: layers
// or samples out, and back in through ZDefocus and Deep Merge.
void testSceneExport(const QDir& root) {
    QString reason;
    if (!VulkanContext::shared(&reason)) {
        std::printf("3D layers in a file: skipped, %s\n", qPrintable(reason));
        return;
    }
    const QSize size(96, 54);
    require(root.mkpath(QStringLiteral("scene")), "a directory");
    const QDir dir(root.filePath(QStringLiteral("scene")));
    writeLayered(dir.filePath(QStringLiteral("in.0001.exr")), 1, size);
    const QString source = dir.filePath(QStringLiteral("in.%04d.exr"));

    const auto valuesOf = [](EffectStack& stack, int node) -> std::vector<float>& {
        return const_cast<EffectInstance&>(stack.instances()[static_cast<std::size_t>(stack.indexOfNode(node))]).values;
    };
    // A see-through card before (or a cube at) `z`.
    const auto renderOf = [&](EffectStack& stack, float x, float z) {
        const int mesh = fxtest::add(stack, "scene3d.mesh");
        const int render = fxtest::add(stack, "scene3d.render");
        valuesOf(stack, mesh)[SceneValues::TranslateX] = x;
        valuesOf(stack, mesh)[SceneValues::TranslateZ] = z;
        valuesOf(stack, render)[SceneValues::RenderPrecision] = 2.0F;
        fxtest::wire(stack, mesh, render);
        return render;
    };
    const auto exported = [&](const char* name, const QString& clip, const EffectStack& graph, ExportExr::Layers layers) {
        VideoExportRequest request = requestFor(clip, 1, size, 32, std::make_shared<const EffectStack>(graph));
        request.format.exr = {layers, ExrCompression::Zip};
        const Exported run = exportTo(std::move(request), dir.filePath(QLatin1String(name) + QStringLiteral(".exr")));
        require(run.succeeded, QLatin1String(name) + QStringLiteral(": ") + run.status);
        return dir.filePath(QLatin1String(name) + QStringLiteral(".1001.exr"));
    };
    const auto read = [&](const QString& file, const char* layer) {
        std::vector<float> pixels(static_cast<std::size_t>(size.width() * size.height()) * 4);
        std::string error;
        require(ExrFile::read(utf8(file), layer, pixels.data(), static_cast<std::size_t>(size.width()) * 4, &error),
                QString::fromStdString(std::string(layer) + ": " + error));
        return pixels;
    };
    const auto worst = [](const std::vector<float>& a, const std::vector<float>& b) {
        float most = 0.0F;
        for (std::size_t i = 0; i < a.size(); ++i) {
            most = std::max(most, std::abs(a[i] - b[i]) / std::max(1.0F, std::abs(b[i])));
        }
        return most;
    };
    const auto middle = static_cast<std::size_t>((size.height() / 2) * size.width() + size.width() / 2) * 4;

    // Every layer of a cube at the origin, 5 m before the camera.
    EffectStack cube;
    fxtest::wire(cube, renderOf(cube, 0.0F, 0.0F), EffectStack::MediaOut);
    const QString file = exported("cube", source, cube, ExportExr::Layers::Parts);
    ExrInfo info;
    std::string error;
    require(ExrFile::info(utf8(file), &info, &error), QString::fromStdString(error));
    const std::pair<const char*, const char*> expected[] = {
        {"depth", "Z"}, {"normal", "XYZ"}, {"normalView", "XYZ"}, {"position", "XYZ"}, {"velocity", "XY"}};
    for (const auto& [name, letters] : expected) {
        const ExrLayer* layer = info.find(name);
        check(layer && layer->letters() == letters, QStringLiteral("layer %1 of a Render 3D").arg(QLatin1String(name)));
    }
    check(std::abs(read(file, "depth")[middle] - 4.5F) < 1e-4F && std::abs(read(file, "position")[middle + 2] - 0.5F) < 1e-4F &&
              std::abs(read(file, "normal")[middle + 2] - 1.0F) < 1e-5F && std::abs(read(file, "velocity")[middle]) < 1e-5F,
          QStringLiteral("the numbers of the front of the cube: %1, %2, %3, %4").arg(read(file, "depth")[middle])
              .arg(read(file, "position")[middle + 2]).arg(read(file, "normal")[middle + 2]).arg(read(file, "velocity")[middle]));
    // The same nodes on the render and on its file.
    const QString again = dir.filePath(QStringLiteral("cube.%04d.exr"));
    const auto compared = [&](const char* name, const QString& stage, const auto& prepare, const auto& build) {
        EffectStack live;
        const int from = renderOf(live, 0.0F, 0.0F);
        prepare(live, live.sourceOf(from));
        fxtest::wire(live, build(live, from), EffectStack::MediaOut);
        EffectStack stored;
        fxtest::wire(stored, build(stored, EffectStack::MediaIn), EffectStack::MediaOut);
        const std::string label(name);
        const std::vector<float> a = read(exported((label + "_live").c_str(), source, live, ExportExr::Layers::Picture), "");
        const std::vector<float> b = read(exported((label + "_file").c_str(), stage, stored, ExportExr::Layers::Picture), "");
        const float off = worst(a, b);
        std::printf("%-10s on a render and on its file: %.2g apart\n", name, static_cast<double>(off));
        check(off < 2e-3F, QStringLiteral("%1: a Render 3D and its EXR give the same (%2)").arg(QLatin1String(name)).arg(off));
        check(a[middle] > 0.05F, QStringLiteral("%1 shows something").arg(QLatin1String(name)));
        return a;
    };
    const auto solid = [](EffectStack&, int) {};
    compared("zdefocus", again, solid, [&](EffectStack& stack, int from) {
        const int blur = fxtest::add(stack, "blur.zdefocus");
        fxtest::wire(stack, from, blur);
        return blur;
    });
    // The samples of a render in a file, and back through the clip: another cube that
    // goes through the first, joined by distance, as one scene.
    const auto glass = [&](EffectStack& stack, int mesh) {
        valuesOf(stack, mesh)[SceneValues::MeshSurface + SceneValues::SurfaceAlphaMode] = static_cast<float>(SurfaceAlpha::Blend);
        valuesOf(stack, mesh)[SceneValues::MeshSurface + SceneValues::SurfaceOpacity] = 0.4F;
        valuesOf(stack, mesh)[SceneValues::MeshSurface + SceneValues::SurfaceCulling] = static_cast<float>(CullingMode::DoubleSided);
    };
    const auto merged = [&](EffectStack& stack, int from) {
        const int merge = fxtest::add(stack, "deep.merge");
        if (from == EffectStack::MediaIn) {
            from = fxtest::add(stack, "deep.read"); // no file: the clip
        }
        fxtest::wire(stack, from, merge);
        fxtest::wire(stack, renderOf(stack, 0.6F, -0.3F), merge, EffectPorts::Second);
        return merge;
    };
    const auto deepFile = [&](const char* name, const auto& prepare) {
        EffectStack stack;
        const int render = renderOf(stack, 0.0F, 0.0F);
        prepare(stack, stack.sourceOf(render));
        fxtest::wire(stack, render, EffectStack::MediaOut);
        const QString path = exported(name, source, stack, ExportExr::Layers::Deep);
        require(ExrFile::info(utf8(path), &info, &error), QString::fromStdString(error));
        DeepImage image;
        require(info.hasDeep() && ExrFile::readDeep(utf8(path), info, &image, &error), QString::fromStdString(error));
        check(image.width == size.width() && image.height == size.height() && image.isValid(), "a deep file of the size of the picture");
        return image;
    };
    const std::size_t centre = middle / 4;
    const DeepImage opaque = deepFile("solid", solid);
    check(opaque.offsets[centre + 1] - opaque.offsets[centre] == 1 && std::abs(opaque.samples[opaque.offsets[centre]].front - 4.5F) < 1e-4F,
          "an opaque cube is one sample a pixel, at its front");
    const DeepImage clear = deepFile("pane", glass);
    check(clear.offsets[centre + 1] - clear.offsets[centre] >= 2, "a see-through one also has its back");
    compared("deepglass", dir.filePath(QStringLiteral("pane.%04d.exr")), glass, merged);
    const std::vector<float> joined = compared("deepmerge", dir.filePath(QStringLiteral("solid.%04d.exr")), solid, merged);
    {
        VideoExportRequest request = requestFor(source, 1, size, 32);
        request.format.exr = {ExportExr::Layers::Deep, ExrCompression::Zip};
        const Exported none = exportTo(std::move(request), dir.filePath(QStringLiteral("none.exr")));
        check(!none.succeeded && ImageSequence::find(dir.filePath(QStringLiteral("none.%04d.exr"))).isEmpty(),
              "a clip without samples: a reason instead of a file: " + none.status);
    }
    EffectStack one;
    const int left = fxtest::add(one, "scene3d.mesh");
    const int both = fxtest::add(one, "scene3d.merge");
    const int render = renderOf(one, 0.6F, -0.3F);
    const int right = one.sourceOf(render);
    fxtest::wire(one, left, both);
    fxtest::wire(one, right, both, EffectPorts::Second);
    fxtest::wire(one, both, render);
    fxtest::wire(one, render, EffectStack::MediaOut);
    const std::vector<float> whole = read(exported("whole", source, one, ExportExr::Layers::Picture), "");
    // Deep samples have no antialiasing: only pixels that a surface fills.
    std::size_t differing = 0;
    std::size_t filled = 0;
    for (std::size_t i = 0; i < whole.size(); i += 4) {
        filled += whole[i] > 0.0F ? 1 : 0;
        differing += std::abs(whole[i] - joined[i]) > 0.02F ? 1 : 0;
    }
    check(filled > 300 && differing < filled / 5, QStringLiteral("two renders joined look like one scene (%1 of %2 pixels off, the edges)").arg(differing).arg(filled));
}

std::size_t committedBytes() {
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters));
    return counters.PrivateUsage;
#else
    return 0;
#endif
}

// 8192 x 4320 with five layers: does the memory stay where it is, and does the
// GUI thread keep turning?
void testLayers8K(const QDir& root) {
    const QSize size(8192, 4320);
    constexpr int Frames = 2;
    require(root.mkpath(QStringLiteral("dci")), "a directory");
    const QDir dir(root.filePath(QStringLiteral("dci")));
    {
        // Smooth in rows, so writing and reading it takes no minutes. "few"
        // has one layer, "in" four.
        std::vector<float> row(8192 * 4);
        for (std::size_t i = 0; i < row.size(); ++i) {
            row[i] = 0.5F + static_cast<float>(i / 64);
        }
        ExrPart part;
        const std::pair<const char*, std::size_t> channels[] = {{"R", 0}, {"G", 1}, {"B", 2}, {"depth.Z", 3}, {"normal.X", 0}, {"normal.Y", 1}, {"normal.Z", 2},
                                                               {"position.X", 1}, {"position.Y", 2}, {"position.Z", 3}, {"diffuse.R", 2}, {"diffuse.G", 1}, {"diffuse.B", 0}};
        for (const auto& [name, at] : channels) {
            part.planes.push_back({name, row.data() + at, 4, 0, false}); // every row the same memory
        }
        ExrWriteOptions options = optionsFor(size);
        options.compression = ExrCompression::Zip;
        ExrPart small = part;
        small.planes.resize(4);
        for (const auto& [name, file] : {std::pair("in", &part), std::pair("few", &small)}) {
            const QString path = dir.filePath(QLatin1String(name) + QStringLiteral(".%1.exr"));
            std::string error;
            require(ExrFile::write(utf8(path.arg(QStringLiteral("0001"))), {*file}, options, &error), QString::fromStdString(error));
            require(QFile::copy(path.arg(QStringLiteral("0001")), path.arg(QStringLiteral("0002"))), "a second frame");
        }
    }
    const auto measured = [&](ExportExr::Layers layers, const QString& name, const QString& source) {
        VideoExportRequest request = requestFor(dir.filePath(source + QStringLiteral(".%04d.exr")), Frames, size, 16);
        request.format.exr.layers = layers;
        const std::size_t before = committedBytes();
        std::size_t peak = before;
        double longest = 0.0;
        QElapsedTimer turn;
        turn.start();
        QTimer timer;
        QObject::connect(&timer, &QTimer::timeout, [&] {
            longest = std::max(longest, static_cast<double>(turn.nsecsElapsed()) / 1e6);
            turn.restart();
            peak = std::max(peak, committedBytes());
        });
        timer.start(5);
        const Exported run = exportTo(std::move(request), dir.filePath(name + QStringLiteral(".exr")));
        require(run.succeeded, name + QStringLiteral(": ") + run.status);
        std::printf("8192 x 4320, %-7s: %.0f ms a frame, %.1f GB more memory at most, longest GUI turn %.0f ms, %s\n", qPrintable(name), run.milliseconds / Frames,
                    static_cast<double>(peak - before) / (1024.0 * 1024.0 * 1024.0), longest, qPrintable(run.status));
        return peak - before;
    };
    measured(ExportExr::Layers::Picture, QStringLiteral("picture"), QStringLiteral("in"));
    const std::size_t few = measured(ExportExr::Layers::Parts, QStringLiteral("two"), QStringLiteral("few"));
    const std::size_t all = measured(ExportExr::Layers::Parts, QStringLiteral("parts"), QStringLiteral("in"));
    constexpr double Picture = 8192.0 * 4320.0 * 16.0;
    // Up to four layers are on their way at a time, whatever their number is.
    check(static_cast<double>(all) < static_cast<double>(few) + 3.0 * Picture,
          QStringLiteral("the memory does not grow with the layers (%1 pictures with five, %2 with two)").arg(static_cast<double>(all) / Picture, 0, 'f', 1).arg(static_cast<double>(few) / Picture, 0, 'f', 1));
    ExrInfo info;
    std::vector<float> back(std::size_t{8192} * 4320 * 4);
    std::string error;
    const std::string file = utf8(dir.filePath(QStringLiteral("parts.1002.exr")));
    require(ExrFile::info(file, &info, &error) && ExrFile::read(file, "position", back.data(), 8192 * 4, &error), QString::fromStdString(error));
    bool same = info.layers.size() == 5;
    for (std::size_t y = 0; same && y < 4320; y += 431) {
        for (std::size_t x = 0; x < 8192; ++x) {
            const float* pixel = back.data() + (y * 8192 + x) * 4;
            same = same && pixel[0] == 0.5F + static_cast<float>((x * 4 + 1) / 64) && pixel[2] == 0.5F + static_cast<float>((x * 4 + 3) / 64);
        }
    }
    check(same, "and come back to the bit");
}

// The whole way in the main window: a sequence with depth, a ZDefocus, the tool
// over the viewer, a click: the distance at that pixel is the focal plane.
void testFocusClick(const QDir& root) {
    const QSize size(160, 90);
    constexpr int Frames = 4;
    require(root.mkpath(QStringLiteral("focus")), "a directory");
    const QDir dir(root.filePath(QStringLiteral("focus")));
    for (int number = 1; number <= Frames; ++number) {
        writeFrame(dir.filePath(QStringLiteral("shot.%1.exr").arg(number, 4, 10, QLatin1Char('0'))), number, size);
    }
    // The files state no rate: this is the address the import makes of them.
    MediaAddress address = MediaAddress::parse(dir.filePath(QStringLiteral("shot.%04d.exr")));
    address.rate = FrameRate(24, 1);
    const QString source = address.toString();
    MainWindow window;
    window.resize(1400, 900);
    window.show();
    const auto part = [&window](auto* kind) {
        using Widget = std::remove_pointer_t<decltype(kind)>;
        for (QWidget* widget : window.findChildren<QWidget*>()) {
            if (auto* match = dynamic_cast<Widget*>(widget)) {
                return match;
            }
        }
        require(false, "a part of the main window is missing");
        return kind;
    };
    auto* timeline = part(static_cast<TimelineWidget*>(nullptr));
    auto* effects = part(static_cast<EffectsPanel*>(nullptr));
    window.importMediaPaths({source});
    QString error;
    EffectStack graph;
    graph.append(QStringLiteral("blur.zdefocus"));
    require(timeline->loadClips(QJsonArray{QJsonObject{{QStringLiteral("source"), source},
                                                       {QStringLiteral("trackId"), fxtest::FirstVideoTrack},
                                                       {QStringLiteral("startFrame"), 0},
                                                       {QStringLiteral("durationFrames"), Frames},
                                                       {QStringLiteral("sourceStartFrame"), 0},
                                                       {QStringLiteral("sourceRate"), QStringLiteral("24")},
                                                       {QStringLiteral("sourceFrameCount"), Frames},
                                                       {QStringLiteral("effects"), graph.toJson()}}},
                                &error),
            error);
    window.findChild<QAbstractButton*>(QStringLiteral("page_effects"))->click();
    timeline->seekToFrame(2);
    QTest::qWait(200);
    constexpr int node = 0;
    effects->selectNode(node);
    QCoreApplication::processEvents();
    auto* tool = window.findChild<QAction*>(QStringLiteral("viewerToolFocus"));
    require(tool != nullptr, "the focus tool over the viewer");
    tool->trigger();
    QCoreApplication::processEvents();
    std::shared_ptr<ViewerOverlay> overlay;
    for (QWidget* widget : window.findChildren<QWidget*>()) {
        if (auto* viewer = dynamic_cast<ImageViewer*>(widget); viewer && viewer->overlay()) {
            overlay = viewer->overlay();
        }
    }
    require(overlay != nullptr, "the crosshair over the picture");
    const ViewerMapping mapping(ViewerTransform{}, size, size * 5);
    const auto focus = [&] { return effects->stack().instances()[static_cast<std::size_t>(node)].valuesAt(effects->time())[DefocusValues::FocalPlane]; };
    for (const auto& [x, y] : {std::pair(40, 20), std::pair(131, 77)}) {
        const float before = focus();
        const QPointF point((x + 0.5) * 5.0, (y + 0.5) * 5.0);
        require(overlay->press(point, mapping, Qt::NoModifier), "a click");
        overlay->release(point, mapping);
        require(QTest::qWaitFor([&] { return focus() != before; }, 15000), QStringLiteral("the click sets the focal plane: ") + window.statusBar()->currentMessage());
        const float expected = valueOf(3, 1, 0, x, y); // the third picture
        check(std::abs(focus() - expected) <= 1e-6F * expected, QStringLiteral("the depth of that pixel: %1, not %2").arg(focus(), 0, 'g', 9).arg(expected, 0, 'g', 9));
    }
}

} // namespace

int main(int argc, char** argv) {
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    // Settings of the test never touch those of the user.
    QTemporaryDir settings;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    testNames();
    std::vector<Compared> chains;
    testShuffle(&chains);
    testChannelCopy(&chains);
    testRoutingOnGpu(chains);
    testRoutingPanel();
    require(ExrFile::available(), "EXR support is built in");
    QTemporaryDir directory;
    require(directory.isValid(), "temporary directory");
    const QDir dir(directory.path());
    testLayers(dir);
    testStills(dir);
    testLazyLayers(dir);
    testStream(dir);
    testExport(dir);
    testLayerExport(dir);
    testSceneExport(dir);
    testLayers8K(dir);
    testFocusClick(dir);
    testSpill(dir);
    return fxtest::finish("exr_aov_tests");
}
