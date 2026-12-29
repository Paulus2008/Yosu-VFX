// The editing surface of the real main window: source monitor (own playhead,
// In/Out, J-K-L, F9/F10/F11 into the target tracks) and the trim tools with
// their two-picture viewer.

#include "App/MainWindow.h"
#include "App/SourceMonitor/SourceMonitor.h"
#include "App/Timeline/TimelineWidget.h"
#include "App/Viewer/ImageViewer.h"
#include "Support/CodedClip.h"
#include "backend/Audio/Playback/AudioMixer.h"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QListWidget>
#include <QPushButton>
#include <QMouseEvent>
#include <QScreen>
#include <QSettings>
#include <QSlider>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message);
        std::exit(1);
    }
}

// Not a Q_OBJECT: found by name.
template <typename Widget>
Widget* named(QWidget& window, const char* name) {
    auto* widget = static_cast<Widget*>(window.findChild<QWidget*>(QString::fromLatin1(name)));
    require(widget != nullptr, name);
    return widget;
}

struct Fixture {
    MainWindow window;
    TimelineWidget* timeline = nullptr;
    SourceMonitor* source = nullptr;
    QWidget* canvas = nullptr;
    ImageViewer* viewer = nullptr;
    QString first;
    QString second;

    explicit Fixture(const QTemporaryDir& directory)
        : first(directory.filePath(QStringLiteral("first.mp4"))), second(directory.filePath(QStringLiteral("second.mp4"))) {
        window.resize(1400, 900);
        window.show();
        QApplication::setActiveWindow(&window);
        window.importMediaPaths({first, second});
        timeline = named<TimelineWidget>(window, "timelineWidget");
        source = named<SourceMonitor>(window, "sourceMonitor");
        canvas = named<QWidget>(window, "timelineCanvas");
        viewer = named<ImageViewer>(window, "mainViewer");
        require(timeline->frameRate() == FrameRate(24, 1), "24 fps timeline");
    }

    // Double-click in the media bin.
    void open(const QString& path) {
        for (auto* list : window.findChildren<QListWidget*>()) {
            for (int row = 0; row < list->count(); ++row) {
                if (list->item(row)->data(Qt::UserRole).toString() == path) {
                    emit list->itemActivated(list->item(row));
                    return;
                }
            }
        }
        require(false, "media bin item");
    }

    std::vector<TimelineClip> onTrack(int trackId) const {
        std::vector<TimelineClip> clips;
        for (const TimelineClip& clip : timeline->clips()) {
            if (clip.trackId == trackId) {
                clips.push_back(clip);
            }
        }
        std::sort(clips.begin(), clips.end(),
                  [](const TimelineClip& a, const TimelineClip& b) { return a.startFrame < b.startFrame; });
        return clips;
    }

    // A marker of the timeline.
    void mark(int frame) {
        timeline->seekToFrame(frame);
        timeline->addMarker(false);
        require(timeline->markers().size() == 1 && timeline->markers().front().sourceFrame == frame, "marked");
    }

    // Two clips that meet at frame 40, with material left on both sides.
    void loadCut() {
        const auto clip = [](const QString& path, int start) {
            return QJsonObject{{"source", path}, {"trackId", 1}, {"startFrame", start}, {"durationFrames", 40}, {"sourceStartFrame", 20}};
        };
        require(timeline->loadClips({clip(first, 0), clip(second, 40)}), "clips");
        QApplication::processEvents();
    }
};

// FX_UI_GRAB=<path>: pictures of the window for a look at the layout
// (natively, QT_QPA_PLATFORM=windows, with the Vulkan viewers).
void grab(QWidget& window, const char* name) {
    if (qEnvironmentVariableIsSet("FX_UI_GRAB")) {
        QTest::qWait(700);
        window.screen()->grabWindow(window.winId()).save(qEnvironmentVariable("FX_UI_GRAB") + QString::fromLatin1(name));
    }
}

bool is(const TimelineClip& clip, int start, int duration, int sourceStart) {
    return clip.startFrame == start && clip.durationFrames == duration && clip.sourceStartFrame == sourceStart;
}

void testSourceMonitor(const QTemporaryDir& directory) {
    Fixture app(directory);
    SourceMonitor& source = *app.source;
    require(!source.isVisible(), "hidden without a source");
    QTest::keyClick(app.canvas, Qt::Key_F9);
    require(app.timeline->clips().empty(), "nothing to insert");

    app.open(app.first);
    require(source.isVisible() && source.path() == app.first, "a media bin item opens in the source monitor");
    require(source.inFrame() == 0 && source.outFrame() == fxtest::CodedClipFrames - 1, "the whole source is selected");
    source.setFocus();

    // Keys act on the monitor with the focus, not on the timeline.
    QTest::keyClick(&source, Qt::Key_Right);
    QTest::keyClick(&source, Qt::Key_Right);
    require(source.playheadFrame() == 2 && app.timeline->playheadFrame() == 0, "arrows step the source");
    source.seek(10);
    QTest::keyClick(&source, Qt::Key_I);
    source.seek(29);
    QTest::keyClick(&source, Qt::Key_O);
    require(source.inFrame() == 10 && source.outFrame() == 29, "I and O mark the source");
    QTest::keyClick(&source, Qt::Key_L);
    QTest::keyClick(&source, Qt::Key_L);
    require(source.playbackSpeed() == 2.0 && !app.timeline->isPlaying(), "L shuttles the source");
    require(QTest::qWaitFor([&] { return source.playheadFrame() > 40; }, 8000), "the source plays");
    QTest::keyPress(&source, Qt::Key_K);
    QTest::keyRelease(&source, Qt::Key_K);
    require(source.playbackSpeed() == 0.0, "K stops the source");

    grab(app.window, "-source.png");

    // F9 twice: the second one continues behind the first.
    QTest::keyClick(&source, Qt::Key_F9);
    QTest::keyClick(&source, Qt::Key_F9);
    std::vector<TimelineClip> clips = app.onTrack(1);
    require(clips.size() == 2 && is(clips[0], 0, 20, 10) && is(clips[1], 20, 20, 10), "Insert appends at the end");
    app.timeline->seekToFrame(10);
    QTest::keyClick(&source, Qt::Key_F9);
    clips = app.onTrack(1);
    require(clips.size() == 4 && is(clips[0], 0, 10, 10) && is(clips[1], 10, 20, 10) && is(clips[2], 30, 10, 20) &&
                is(clips[3], 40, 20, 10),
            "Insert splits the clip and moves the rest");
    require(app.timeline->playheadFrame() == 30, "the playhead stands behind the new clip");

    // F10: the length stays.
    app.open(app.second);
    source.seek(15);
    QTest::keyClick(&source, Qt::Key_O);
    app.timeline->seekToFrame(12);
    const int length = app.timeline->totalFrames();
    QTest::keyClick(&source, Qt::Key_F10);
    clips = app.onTrack(1);
    require(app.timeline->totalFrames() == length && clips.size() == 6 && is(clips[1], 10, 2, 10) && is(clips[2], 12, 16, 0) &&
                QString::fromStdString(clips[2].sourcePath) == app.second && is(clips[3], 28, 2, 28),
            "Overwrite keeps the length");

    // F11: length of the clip, aligned at both playheads.
    app.timeline->seekToFrame(45);
    source.seek(30);
    QTest::keyClick(&source, Qt::Key_F11);
    clips = app.onTrack(1);
    require(is(clips.back(), 40, 20, 25) && QString::fromStdString(clips.back().sourcePath) == app.second,
            "Replace aligns the playheads");

    // Target track and lock.
    app.timeline->setTargetTrack(2);
    app.timeline->seekToFrame(0);
    QTest::keyClick(&source, Qt::Key_F10);
    require(app.onTrack(2).size() == 1, "the target track receives the clip");
    app.timeline->setTrackSwitch(2, TrackSwitch::Locked, true);
    const std::size_t count = app.timeline->clips().size();
    QTest::keyClick(&source, Qt::Key_F10);
    require(app.timeline->clips().size() == count, "a locked track stays as it is");

    named<QWidget>(app.window, "sourceClose")->setFocus();
    QTest::mouseClick(named<QWidget>(app.window, "sourceClose"), Qt::LeftButton);
    require(!source.isVisible() && source.path().isEmpty(), "closed");
}

void testTrimTools(const QTemporaryDir& directory) {
    Fixture app(directory);
    app.loadCut();
    app.canvas->setFocus();

    constexpr int HeaderAndRuler = 36;
    constexpr int TrackHeight = 48;
    constexpr int Origin = 142;
    const int zoom = static_cast<int>(app.timeline->zoom());
    int row = -1;
    const auto xOf = [&](double frame) { return Origin + static_cast<int>(frame * zoom); };
    const auto at = [&](double frame) { return QPoint(xOf(frame), HeaderAndRuler + row * TrackHeight + 24); };
    // Row of track 1: the one where a click selects the first clip.
    for (int candidate = 0; candidate < 8 && row < 0; ++candidate) {
        row = candidate;
        QTest::mouseClick(app.canvas, Qt::LeftButton, Qt::NoModifier, at(20));
        if (app.timeline->selectedClipId() != app.onTrack(1).front().id) {
            row = -1;
        }
    }
    require(row >= 0, "track 1 is on screen");

    const auto drag = [&](double from, int frames, bool escape = false) {
        QTest::mousePress(app.canvas, Qt::LeftButton, Qt::NoModifier, at(from));
        for (int step = 1; step <= 4; ++step) {
            QMouseEvent move(QEvent::MouseMove, at(from + frames * step / 4.0), app.canvas->mapToGlobal(at(from + frames * step / 4.0)),
                             Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(app.canvas, &move);
        }
        require(app.viewer->showsSplitView(), "both pictures of the edit are shown while dragging");
        grab(app.window, "-trim.png");
        if (escape) {
            QTest::keyClick(app.canvas, Qt::Key_Escape);
        }
        QTest::mouseRelease(app.canvas, Qt::LeftButton, Qt::NoModifier, at(from + frames));
        require(!app.viewer->showsSplitView(), "the program picture is back");
    };
    const auto clips = [&] { return app.onTrack(1); };

    QTest::keyClick(app.canvas, Qt::Key_T);
    require(app.timeline->trimTool() == TrimTool::Ripple, "T: Ripple");
    drag(38, -8); // end of the first clip
    require(is(clips()[0], 0, 32, 20) && is(clips()[1], 32, 40, 20), "Ripple closes the gap");
    app.loadCut();
    QTest::keyClick(app.canvas, Qt::Key_T);
    drag(38, 8);
    require(is(clips()[0], 0, 48, 20) && is(clips()[1], 48, 32, 28), "Roll moves the cut");
    app.loadCut();
    QTest::keyClick(app.canvas, Qt::Key_T);
    drag(50, 8);
    require(clips()[1].startFrame == 40 && clips()[1].durationFrames == 40 && clips()[1].sourceStartFrame != 20,
            "Slip changes only the source");
    app.loadCut();
    drag(50, 8, true);
    require(is(clips()[0], 0, 40, 20) && is(clips()[1], 40, 40, 20), "Escape undoes the drag");
    QTest::keyClick(app.canvas, Qt::Key_T);
    require(app.timeline->trimTool() == TrimTool::Slide, "T: Slide");
    drag(50, 8);
    require(is(clips()[0], 0, 48, 20) && clips()[1].startFrame == 48 && clips()[1].sourceStartFrame == 20, "Slide moves the clip");

    // What one mouse move costs the interface (decoding runs elsewhere).
    app.loadCut();
    app.timeline->setTrimTool(TrimTool::Roll);
    std::vector<double> times;
    QTest::mousePress(app.canvas, Qt::LeftButton, Qt::NoModifier, at(38));
    for (int step = 0; step < 200; ++step) {
        const QPoint point = at(38 + (step % 20) - 10);
        QMouseEvent move(QEvent::MouseMove, point, app.canvas->mapToGlobal(point), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QElapsedTimer timer;
        timer.start();
        QApplication::sendEvent(app.canvas, &move);
        times.push_back(static_cast<double>(timer.nsecsElapsed()) / 1.0e6);
        QTest::qWait(2);
    }
    QTest::mouseRelease(app.canvas, Qt::LeftButton, Qt::NoModifier, at(38));
    std::sort(times.begin(), times.end());
    std::printf("trim drag: median %.2f ms, 95 %% %.2f ms, max %.2f ms per mouse move\n", times[100], times[190], times.back());
}

// Mouse work on the canvas as a user does it: frames and rows to pixels.
struct Mouse {
    Fixture& app;
    int zoom = static_cast<int>(app.timeline->zoom());

    // Row of a track: the one where a click selects its first clip.
    int rowOf(int trackId) const {
        const TimelineClip clip = app.onTrack(trackId).front();
        for (int row = 0; row < 8; ++row) {
            QTest::mouseClick(app.canvas, Qt::LeftButton, Qt::NoModifier, at(row, clip.startFrame + clip.durationFrames / 2.0));
            if (app.timeline->selectedClipId() == clip.id) {
                return row;
            }
        }
        require(false, "the track is on screen");
        return -1;
    }
    QPoint at(int row, double frame, int y = 24) const {
        return {142 + static_cast<int>(frame * zoom), 36 + row * 48 + y};
    }
    void press(QPoint point) const { QTest::mousePress(app.canvas, Qt::LeftButton, Qt::NoModifier, point); }
    void move(QPoint point, Qt::KeyboardModifiers modifiers = Qt::NoModifier) const {
        QMouseEvent event(QEvent::MouseMove, point, app.canvas->mapToGlobal(point), Qt::NoButton, Qt::LeftButton, modifiers);
        QApplication::sendEvent(app.canvas, &event);
    }
    void release(QPoint point) const { QTest::mouseRelease(app.canvas, Qt::LeftButton, Qt::NoModifier, point); }
    // The guide line at this frame, seen in the picture between two tracks.
    bool guideAt(int frame) const {
        const QImage picture = app.canvas->grab().toImage();
        const double scale = picture.devicePixelRatio();
        const QColor colour = picture.pixelColor(static_cast<int>((142 + frame * zoom) * scale), static_cast<int>((36 + 48 * 7 + 2) * scale));
        return colour.red() > 200 && colour.green() > 180 && colour.blue() < 120;
    }
};

// Ctrl+Z and Ctrl+Y after every trim, every source edit and a drag; Escape.
void testUndo(const QTemporaryDir& directory) {
    Fixture app(directory);
    app.loadCut();
    app.mark(60);
    app.timeline->clearHistory();
    app.canvas->setFocus();
    const Mouse mouse{app};
    const int row = mouse.rowOf(1);
    const auto places = [&] {
        std::vector<int> all;
        for (const TimelineClip& clip : app.timeline->clips()) {
            all.insert(all.end(), {clip.id, clip.trackId, clip.startFrame, clip.durationFrames, clip.sourceStartFrame});
        }
        all.push_back(static_cast<int>(app.timeline->markers().front().sourceFrame));
        return all;
    };
    const auto key = [&](Qt::Key which) { QTest::keyClick(app.canvas, which, Qt::ControlModifier); };
    const std::vector<int> before = places();
    const auto check = [&](const char* what) {
        const std::vector<int> after = places();
        require(after != before && app.timeline->history().size() == 1, what);
        key(Qt::Key_Z);
        require(places() == before, what);
        key(Qt::Key_Y);
        require(places() == after, what);
        key(Qt::Key_Z);
        require(places() == before && app.timeline->history().size() == 0, what);
    };
    const auto drag = [&](double from, int frames, bool escape = false) {
        mouse.press(mouse.at(row, from));
        for (int step = 1; step <= 4; ++step) {
            mouse.move(mouse.at(row, from + frames * step / 4.0));
        }
        require(app.timeline->history().size() == 0, "nothing is recorded while dragging");
        if (escape) {
            QTest::keyClick(app.canvas, Qt::Key_Escape);
        }
        mouse.release(mouse.at(row, from + frames));
    };
    struct Trim {
        TrimTool tool;
        double from;
        const char* name;
    };
    for (const Trim& trim : {Trim{TrimTool::Ripple, 38, "Ripple"}, Trim{TrimTool::Roll, 38, "Roll"},
                             Trim{TrimTool::Slip, 50, "Slip"}, Trim{TrimTool::Slide, 50, "Slide"}}) {
        app.timeline->setTrimTool(trim.tool);
        drag(trim.from, 8);
        check(trim.name);
    }
    app.timeline->setTrimTool(TrimTool::Ripple);
    drag(38, 8);
    require(app.timeline->markers().front().sourceFrame == 68, "Ripple moves the marker along");
    key(Qt::Key_Z);
    app.timeline->setTrimTool(std::nullopt);

    app.open(app.first);
    app.source->seek(9);
    app.source->markOut();
    app.source->seek(30); // what Replace aligns
    for (const Qt::Key edit : {Qt::Key_F9, Qt::Key_F10, Qt::Key_F11}) {
        app.timeline->seekToFrame(20);
        QTest::keyClick(app.canvas, edit);
        check("source edit");
        require(app.timeline->playheadFrame() == 20, "the playhead goes back with the edit");
    }
    // Moving a clip, and giving a move up.
    drag(20, 100);
    check("Move");
    drag(20, 100, true);
    require(places() == before && app.timeline->history().size() == 0, "Escape gives a move up");
}

void testSnapping(const QTemporaryDir& directory) {
    Fixture app(directory);
    app.loadCut();
    app.timeline->clearHistory();
    app.canvas->setFocus();
    // Few pixels per frame: snapping reaches several frames.
    app.timeline->setZoom(3.0);
    QApplication::processEvents();
    const Mouse mouse{app};
    const int row = mouse.rowOf(1);
    app.timeline->seekToFrame(70);

    // A clip dragged close to the playhead ends up on it, with the guide.
    const auto move = [&](Qt::KeyboardModifiers modifiers) {
        mouse.press(mouse.at(row, 60));
        mouse.move(mouse.at(row, 80), modifiers);
        mouse.move(mouse.at(row, 92), modifiers); // starts at 72 without snapping
        const bool guide = mouse.guideAt(70);
        mouse.release(mouse.at(row, 92));
        require(!mouse.guideAt(70), "the guide goes with the drag");
        const int start = app.onTrack(1).back().startFrame;
        QTest::keyClick(app.canvas, Qt::Key_Z, Qt::ControlModifier);
        return std::pair(start, guide);
    };
    const auto snapped = move(Qt::NoModifier);
    require(snapped.first == 70 && snapped.second, "a clip snaps to the playhead");
    grab(app.window, "-snap.png");
    require(move(Qt::AltModifier).first == 72 && move(Qt::ControlModifier).first == 72, "Alt and Ctrl move freely");
    QTest::keyClick(app.canvas, Qt::Key_N);
    require(move(Qt::NoModifier).first == 72, "N switches snapping off");
    QTest::keyClick(app.canvas, Qt::Key_N);

    // A trim snaps to a marker.
    app.mark(30);
    app.timeline->setTrimTool(TrimTool::Roll);
    mouse.press(mouse.at(row, 39));
    mouse.move(mouse.at(row, 34));
    mouse.move(mouse.at(row, 31));
    require(mouse.guideAt(30), "the guide stands at the marker");
    mouse.release(mouse.at(row, 31));
    require(app.onTrack(1).front().endFrame() == 30, "a trim snaps to a marker");
    app.timeline->setTrimTool(std::nullopt);
    // The playhead snaps to a cut when it is dragged; a click goes where it is.
    const auto ruler = [&](double frame) { return QPoint(142 + static_cast<int>(frame * 3), 10); };
    QTest::mouseClick(app.canvas, Qt::LeftButton, Qt::NoModifier, ruler(32.2));
    require(app.timeline->playheadFrame() == 32, "a click does not snap");
    mouse.press(ruler(60));
    mouse.move(ruler(45));
    mouse.move(ruler(32.2));
    mouse.release(ruler(32.2));
    require(app.timeline->playheadFrame() == 30, "the dragged playhead snaps to the cut");
}

// The keys of a sound as diamonds on its track: aligned with a cut by hand.
void testAudioKeys(const QTemporaryDir& directory) {
    Fixture app(directory);
    app.loadCut();
    QJsonArray clips = TimelineJson::clips(app.timeline->timeline());
    clips.append(QJsonObject{{"source", app.second}, {"trackId", 5}, {"startFrame", 40}, {"durationFrames", 40}, {"sourceStartFrame", 0}});
    require(app.timeline->loadClips(clips), "a sound under the second clip");
    app.timeline->setZoom(3.0);
    QApplication::processEvents();
    AudioMixer* mixer = nullptr;
    for (QObject* object : app.window.findChildren<QObject*>()) {
        mixer = mixer ? mixer : dynamic_cast<AudioMixer*>(object);
    }
    const auto strip = [&] { return mixer->mix().track(5); };
    QComboBox* mode = named<QWidget>(app.window, "mixerStrip_5")->findChild<QComboBox*>(QStringLiteral("mixerMode"));
    mode->setCurrentIndex(1);
    app.timeline->seekToFrame(52);
    named<QAbstractButton>(app.window, "spatialKey")->click();
    named<QWidget>(app.window, "mixerStrip_5")->findChild<QAbstractButton*>(QStringLiteral("mixerGainKey"))->click();
    require(strip().spatial.hasKey(52) && strip().gain.hasKey(52), "both keys are set");
    app.timeline->seekToFrame(100);

    const Mouse mouse{app};
    // Audio 1 is the last row; the room is the lowest line of keys.
    constexpr int RoomRow = 48 - 12;
    const std::size_t recorded = app.timeline->history().size();
    mouse.press(mouse.at(7, 52, RoomRow));
    mouse.move(mouse.at(7, 45, RoomRow));
    mouse.move(mouse.at(7, 41, RoomRow));
    require(mouse.guideAt(40), "a key snaps to the cut of the picture");
    grab(app.window, "-keys.png");
    mouse.release(mouse.at(7, 41, RoomRow));
    require(strip().spatial.keyFrames() == std::vector<std::int64_t>{40} && strip().gain.hasKey(52) &&
                app.timeline->history().size() == recorded + 1,
            "the key of the room is on the cut, that of the volume stays");
    QTest::keyClick(app.canvas, Qt::Key_Z, Qt::ControlModifier);
    require(strip().spatial.keyFrames() == std::vector<std::int64_t>{52}, "undo moves the key back");
    // A click on it goes there; hidden they take no click.
    QTest::mouseClick(app.canvas, Qt::LeftButton, Qt::NoModifier, mouse.at(7, 52, RoomRow) + QPoint(2, 0));
    require(app.timeline->playheadFrame() == 52, "a click goes to the key");
    // Ripple takes them along.
    app.timeline->setTrimTool(TrimTool::Ripple);
    const int row = mouse.rowOf(1);
    mouse.press(mouse.at(row, 39));
    mouse.move(mouse.at(row, 25));
    mouse.release(mouse.at(row, 25));
    const int shift = app.onTrack(1).front().endFrame() - 40;
    require(shift < 0 && app.onTrack(5).front().startFrame == 40 + shift &&
                strip().spatial.keyFrames() == std::vector<std::int64_t>{52 + shift} && strip().gain.hasKey(52 + shift),
            "Ripple takes the keys along with their sound");
}

} // namespace

int main(int argc, char* argv[]) {
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("YosuVFXTests"));
    QApplication::setApplicationName(QStringLiteral("edit_tools_tests"));
    QTemporaryDir directory;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    for (const char* name : {"first.mp4", "second.mp4"}) {
        require(fxtest::writeCodedClip(directory.filePath(QString::fromLatin1(name)), ExportCodec::H264), "media written");
    }
    testSourceMonitor(directory);
    testTrimTools(directory);
    testUndo(directory);
    testSnapping(directory);
    testAudioKeys(directory);
    std::printf("edit_tools_tests passed\n");
    return 0;
}
