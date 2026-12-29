// The Auto resolution with real 8K playback: the main window with its Vulkan
// viewer plays 8192 x 4320 HEVC with film grain. Needs a GPU, a screen and
// some minutes the first time, so it only runs on request:
//   FX_8K_CLIPS=<directory>   the clips are made there once and kept.

#include "App/MainWindow.h"
#include "App/Timeline/TimelineWidget.h"
#include "App/Viewer/ImageViewer.h"
#include "Support/TestCheck.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Export/Encode/FFmpegVideoEncoder.h"
#include "backend/Memory/MemoryTierManager.h"
#include "backend/Viewer/Decode/FFmpegVideoDecoder.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTest>

#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <random>
#include <vector>

using fxtest::check;
using fxtest::require;

namespace {

const QSize Size8K(8192, 4320);

void makeClip(const QString& path, int rate, int frames) {
    if (QFile::exists(path)) {
        return;
    }
    // Grain over a ramp; every frame is another part of it.
    constexpr int Travel = 256;
    QImage grain(Size8K + QSize(Travel, Travel), QImage::Format_RGB32);
    std::minstd_rand random(7);
    for (int y = 0; y < grain.height(); ++y) {
        auto* line = reinterpret_cast<QRgb*>(grain.scanLine(y));
        for (int x = 0; x < grain.width(); ++x) {
            const int level = 40 + x * 150 / grain.width() + static_cast<int>(random() % 40U);
            line[x] = qRgb(level, level * 7 / 8, level * 3 / 4);
        }
    }
    ExportFormat format;
    format.codec = ExportCodec::HEVC;
    format.resolution = Size8K;
    format.bitDepth = 8;
    format = format.normalized();
    FFmpegVideoEncoder encoder;
    QString error;
    const QString part = path + QStringLiteral(".part.mp4");
    require(encoder.open(part, format, FrameRate(rate, 1), false, &error), error);
    for (int frame = 0; frame < frames; ++frame) {
        const QPoint at(frame * 37 % Travel, frame * 53 % Travel);
        require(encoder.encodeVideoFrame(grain.copy(QRect(at, Size8K)), frame, &error), error);
    }
    require(encoder.finish(&error) && QFile::rename(part, path), error);
    std::printf("made %s: %d frames at %d fps, %.0f MB\n", qPrintable(path), frames, rate,
                static_cast<double>(QFile(path).size()) / 1e6);
}

struct Fixture {
    MainWindow window;
    TimelineWidget* timeline = nullptr;
    ImageViewer* viewer = nullptr;
    QComboBox* box = nullptr;
    std::map<int, int> decoded; // frames by 1 / size since the last play()
    struct Change {
        qint64 ms;
        int frame;
        QString text;
    };
    std::vector<Change> changes;
    double worstMemory = 0.0;
    QElapsedTimer sincePicture; // of the clip itself
    qint64 longestGap = 0;
    QString gaps;
    bool layersCount = false; // the layers are clips of their own

    explicit Fixture(const QStringList& clips) {
        window.resize(1400, 900);
        window.show();
        window.importMediaPaths(clips);
        timeline = static_cast<TimelineWidget*>(window.findChild<QWidget*>(QStringLiteral("timelineWidget")));
        viewer = static_cast<ImageViewer*>(window.findChild<QWidget*>(QStringLiteral("mainViewer")));
        for (QComboBox* candidate : window.findChildren<QComboBox*>()) {
            if (!box && candidate->objectName().endsWith(QStringLiteral("Resolution")) && candidate->count() == 4) {
                box = candidate;
            }
        }
        require(timeline && viewer && box && box->currentIndex() == 0, QStringLiteral("The window starts with Auto."));
        for (FFmpegVideoDecoder* decoder : window.findChildren<FFmpegVideoDecoder*>()) {
            QObject::connect(decoder, &FFmpegVideoDecoder::frameDecoded, &window,
                             [this](const QString& path, quint64, const VideoFrameDescriptor& frame) {
                if (path.contains(QStringLiteral("layer")) && !layersCount) {
                    return;
                }
                ++decoded[frame.storedScale];
                const qint64 gap = sincePicture.isValid() ? sincePicture.restart() : 0;
                longestGap = std::max(longestGap, gap);
                if (gap >= 80) {
                    gaps += QStringLiteral(" %1 ms before frame %2,").arg(gap).arg(timeline->playheadFrame());
                }
            });
        }
    }
    void load(const QJsonArray& clips, int rate) {
        timeline->stopAndReset();
        QString error;
        require(timeline->loadClips(clips, &error, FrameRate(rate, 1)), error);
        timeline->seekToFrame(0);
        QTest::qWait(1500);
    }
    // Plays for `ms`, writing down every change of what the box shows.
    void play(const char* title, int ms) {
        decoded.clear();
        changes = {{0, timeline->playheadFrame(), box->currentText()}};
        worstMemory = 0.0;
        QElapsedTimer timer;
        const int first = timeline->playheadFrame();
        timeline->togglePlayback();
        timer.start();
        sincePicture.start();
        longestGap = 0;
        gaps.clear();
        while (timer.elapsed() < ms && timeline->isPlaying()) {
            QTest::qWait(2);
            worstMemory = std::max(worstMemory, MemoryTierManager::shared()->hostLoad());
            if (box->currentText() != changes.back().text) {
                changes.push_back({timer.elapsed(), timeline->playheadFrame(), box->currentText()});
            }
        }
        std::printf("== %s: %d timeline frames in %lld ms, memory up to %.0f %%\n", title,
                    timeline->playheadFrame() - first, static_cast<long long>(timer.elapsed()), worstMemory * 100.0);
        for (const Change& change : changes) {
            std::printf("   %5lld ms, frame %3d: %s\n", static_cast<long long>(change.ms), change.frame, qPrintable(change.text));
        }
        for (const auto& [scale, count] : decoded) {
            std::printf("   delivered at 1/%d: %d pictures\n", scale, count);
        }
        std::printf("   longest gap %lld ms;%s\n", static_cast<long long>(longestGap), qPrintable(gaps));
        std::fflush(stdout);
    }
    // Time until the box shows Full again after a pause.
    void pause() {
        decoded.clear();
        QElapsedTimer timer;
        timer.start();
        timeline->pausePlayback();
        const bool full = QTest::qWaitFor([&] { return box->currentText() == QStringLiteral("Auto"); }, 3000);
        const qint64 shown = timer.elapsed();
        const bool picture = QTest::qWaitFor([&] { return decoded.count(1) > 0; }, 5000);
        std::printf("   pause: Full after %lld ms, the full picture after %lld ms\n", static_cast<long long>(shown),
                    static_cast<long long>(timer.elapsed()));
        check(full, QStringLiteral("A pause is not Full."));
        check(picture || changes.back().text == QStringLiteral("Auto"), QStringLiteral("No full picture after the pause."));
        std::fflush(stdout);
    }
};

QJsonObject clip(const QString& path, int start, int frames, int sourceStart = 0) {
    return {{QStringLiteral("source"), path}, {QStringLiteral("trackId"), 1}, {QStringLiteral("startFrame"), start},
            {QStringLiteral("durationFrames"), frames}, {QStringLiteral("sourceStartFrame"), sourceStart}};
}

// The media laid over the clip, one merge each.
std::shared_ptr<const EffectStack> withMedia(const QStringList& media) {
    auto stack = std::make_shared<EffectStack>();
    for (const QString& path : media) {
        EffectInstance node = EffectStack::instanceOf(QStringLiteral("composite.media"));
        node.media = path;
        const int index = stack->addUnconnected(node);
        const int source = stack->instances()[static_cast<std::size_t>(index)].nodeId;
        stack->append(EffectStack::instanceOf(QStringLiteral("composite.merge")));
        require(stack->connect(source, stack->instances().back().nodeId, EffectPorts::Second),
                QStringLiteral("Media does not connect."));
    }
    return stack;
}

} // namespace

int main(int argc, char** argv) {
    const QString directory = qEnvironmentVariable("FX_8K_CLIPS");
    if (directory.isEmpty()) {
        std::printf("skipped: set FX_8K_CLIPS to a directory\n");
        return 0;
    }
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("FXTests"));
    QApplication::setApplicationName(QStringLiteral("playback_8k_bench"));
    const QDir clips(directory);
    const QString slow = clips.filePath(QStringLiteral("a_24.mp4"));
    const QString fast = clips.filePath(QStringLiteral("a_60.mp4"));
    makeClip(slow, 24, 240);
    makeClip(fast, 60, 300);
    QStringList layers;
    for (int index = 0; index < 3; ++index) { // files of their own
        layers.append(clips.filePath(QStringLiteral("layer%1.mp4").arg(index)));
        if (!QFile::exists(layers.back())) {
            require(QFile::copy(slow, layers.back()), QStringLiteral("Could not copy a clip."));
        }
    }

    Fixture app(QStringList{slow, fast} + layers);
    app.load({clip(slow, 0, 240)}, 24);
    app.play("one 8K stream, 24 fps", 6000);
    app.pause();

    app.load({clip(fast, 0, 300)}, 60);
    app.play("one 8K stream, 60 fps", 4800);
    app.pause();

    check(app.changes.size() == 1, QStringLiteral("One stream does not stay in full size."));

    // Two streams are within the limits: only late pictures can lower it.
    const QString second = clips.filePath(QStringLiteral("layer_60.mp4"));
    require(QFile::exists(second) || QFile::copy(fast, second), QStringLiteral("Could not copy a clip."));
    app.window.importMediaPaths({second});
    app.load({clip(fast, 0, 300)}, 60);
    require(app.timeline->setClipEffects(app.timeline->clips()[0].id, withMedia({second})), QStringLiteral("No effects."));
    app.play("two 8K streams, 60 fps", 4800);
    check(app.changes.size() <= 4, QStringLiteral("The resolution swings."));
    app.pause();

    // Cuts alone: into the same file and into another one, late in a GOP.
    app.load({clip(slow, 0, 48), clip(slow, 48, 48, 140), clip(layers[0], 96, 48, 90), clip(slow, 144, 48, 45)}, 24);
    app.layersCount = true;
    app.play("three cuts, one 8K stream, 24 fps", 7800);
    app.layersCount = false;
    check(app.longestGap < 200, QStringLiteral("A cut stops the picture for %1 ms.").arg(app.longestGap));

    for (const int media : {2, 3}) {
        // One stream, then the layers, then one stream again.
        app.load({clip(slow, 0, 48), clip(slow, 48, 72, 110), clip(slow, 120, 120, 20)}, 24);
        require(app.timeline->setClipEffects(app.timeline->clips()[1].id, withMedia(layers.mid(0, media))),
                QStringLiteral("No effects."));
        app.play(media == 2 ? "one, three, one 8K streams, 24 fps" : "one, four, one 8K streams, 24 fps", 9500);
        const auto reached = [&](const char* text) {
            return std::any_of(app.changes.begin(), app.changes.end(),
                               [&](const Fixture::Change& change) { return change.text == QString::fromLatin1(text); });
        };
        check(app.changes.size() <= 5, QStringLiteral("The resolution swings."));
        check(reached(media == 2 ? "Auto (Half)" : "Auto (Quarter)"), QStringLiteral("The layers did not lower the resolution."));
        app.load({clip(slow, 0, 120)}, 24);
        require(app.timeline->setClipEffects(app.timeline->clips()[0].id, withMedia(layers.mid(0, media))),
                QStringLiteral("No effects."));
        app.play("only the layers", 3500);
        app.pause();
    }
    return fxtest::finish("playback_8k_bench");
}
