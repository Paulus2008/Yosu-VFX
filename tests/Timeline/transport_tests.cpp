// Transport and navigation of the timeline: J-K-L with speeds and direction,
// K held (single frames, jog by wheel and drag), typed timecode, sound while
// scrubbing, markers and what a project keeps of them.

#include "App/MainWindow.h"
#include "App/Timeline/MarkerDialog.h"
#include "App/Timeline/TimelineWidget.h"
#include "App/Transport/TransportControl.h"

#include <QApplication>
#include <QDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QWheelEvent>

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

const FrameRate Rate(24, 1);

class ManualClock final : public PlaybackClock {
public:
    void prepare(const std::vector<TimelineClip>&) override {}
    void start(qint64 positionUs, double playbackSpeed) override {
        ++starts;
        nowUs = positionUs;
        speed = playbackSpeed;
    }
    void stop() override { speed = 0.0; }
    void scrub(qint64 positionUs) override { scrubbed.push_back(usToFrame(positionUs, Rate)); }
    qint64 positionUs() override { return nowUs; }
    bool isAudioMaster() const override { return false; }
    void moveTo(int frame) {
        nowUs = frameToUs(frame, Rate);
        QTest::qWait(40);
    }

    int starts = 0;
    qint64 nowUs = 0;
    double speed = 0.0;
    std::vector<qint64> scrubbed;
};

QJsonArray stillClip(const QString& path) {
    return {QJsonObject{{"source", path}, {"trackId", 1}, {"startFrame", 0}, {"durationFrames", 48000}}};
}

QString still(const QTemporaryDir& directory) {
    const QString path = directory.filePath(QStringLiteral("still.png"));
    QImage image(64, 36, QImage::Format_RGB32);
    image.fill(Qt::gray);
    require(image.save(path), "fixture");
    return path;
}

void testShuttle(const QString& path) {
    ManualClock clock;
    TimelineWidget timeline;
    timeline.setPlaybackClock(&clock);
    require(timeline.loadClips(stillClip(path)), "clip");
    timeline.shuttle(-1);
    require(!timeline.isPlaying(), "backward at the start does nothing");
    timeline.seekToFrame(1000);
    for (const double speed : {1.0, 2.0, 4.0, 8.0, 16.0, 16.0}) {
        timeline.shuttle(1);
        require(clock.speed == speed && timeline.playbackSpeed() == speed, "L doubles the speed up to 16x");
    }
    clock.moveTo(1200);
    require(timeline.playheadFrame() == 1200, "the playhead follows the shuttle");
    // Another direction starts at 1x where the clock is, not where the
    // picture was sampled last.
    clock.nowUs = PlaybackClock::frameToUs(1210, Rate);
    timeline.shuttle(-1);
    require(clock.speed == -1.0 && clock.nowUs == PlaybackClock::frameToUs(1210, Rate), "J turns around in place");
    timeline.shuttle(-1);
    require(clock.speed == -2.0, "J doubles the speed");
    clock.moveTo(1100);
    require(timeline.playheadFrame() == 1100, "the playhead follows backward");
    timeline.pausePlayback();
    require(!timeline.isPlaying() && timeline.playheadFrame() == 1100, "K stops in place");
    timeline.shuttle(-1);
    clock.moveTo(0);
    QTest::qWait(30);
    require(!timeline.isPlaying() && timeline.playheadFrame() == 0, "backward ends at the first frame");
    timeline.togglePlayback();
    require(clock.speed == 1.0, "Space plays at normal speed");
    timeline.pausePlayback();

    // Sound of the frames the playhead is moved to.
    clock.scrubbed.clear();
    timeline.stepFrames(5);
    require(clock.scrubbed == std::vector<qint64>{5}, "a step is heard");
    timeline.setAudioScrubbing(false);
    timeline.stepFrames(5);
    require(clock.scrubbed.size() == 1, "scrubbing off is silent");
    timeline.setPlaybackClock(nullptr);
}

struct Calls {
    int shuttles = 0;
    int pauses = 0;
    int frames = 0;
    QString shown;
    QString entered;
    bool moved = false;
};

void sendKey(QWidget* widget, QEvent::Type type, int key, bool repeat = false) {
    if (type == QEvent::KeyPress) {
        QKeyEvent override(QEvent::ShortcutOverride, key, Qt::NoModifier, QString(), repeat);
        QApplication::sendEvent(widget, &override);
    }
    QKeyEvent event(type, key, Qt::NoModifier, QString(), repeat);
    QApplication::sendEvent(widget, &event);
}

void testTransportControl() {
    Calls calls;
    const TransportControl::Target target{
        [&](int direction) { calls.shuttles += direction; }, [&] { ++calls.pauses; },
        [&](int frames) { calls.frames += frames; }, [] {}, [] {}, [] {}, [&](const QString& text) { calls.shown = text; },
        [&](const QString& text, bool move) {
            calls.entered = text;
            calls.moved = move;
        }};
    TransportControl transport([&]() -> const TransportControl::Target& { return target; });
    QWidget surface;
    surface.setFocusPolicy(Qt::StrongFocus);
    surface.show();
    QApplication::setActiveWindow(&surface);
    surface.setFocus();

    const auto press = [&](int key, bool repeat = false) {
        sendKey(&surface, QEvent::KeyPress, key, repeat);
        key == Qt::Key_K ? transport.pause() : transport.shuttle(key == Qt::Key_L ? 1 : -1);
    };
    press(Qt::Key_L);
    press(Qt::Key_L, true);
    require(calls.shuttles == 1, "holding L does not ramp the speed up");
    press(Qt::Key_K);
    press(Qt::Key_K, true);
    require(calls.pauses == 1 && transport.isPauseHeld(), "K stops once and is held");
    press(Qt::Key_L);
    press(Qt::Key_L, true);
    press(Qt::Key_J);
    require(calls.frames == 1 && calls.shuttles == 1, "K+L / K+J step, held keys repeat");

    calls.frames = 0;
    const auto wheel = [&](int delta) {
        QWheelEvent event(QPointF(5, 5), QPointF(5, 5), QPoint(), QPoint(0, delta), Qt::NoButton, Qt::NoModifier,
                          Qt::NoScrollPhase, false);
        QApplication::sendEvent(&surface, &event);
    };
    wheel(120);
    wheel(60);
    require(calls.frames == 1, "one notch is one frame");
    wheel(60);
    require(calls.frames == 2, "fine wheels add up");
    calls.frames = 0;
    const auto mouse = [&](QEvent::Type type, double x) {
        QMouseEvent event(type, QPointF(x, 5), QPointF(x, 5), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&surface, &event);
    };
    mouse(QEvent::MouseButtonPress, 100);
    for (int x = 99; x >= 100 - 5 * TransportControl::JogPixelsPerFrame; --x) {
        mouse(QEvent::MouseMove, x);
    }
    require(calls.frames == -5, "K + drag jogs");
    sendKey(&surface, QEvent::KeyRelease, Qt::Key_K);
    wheel(120);
    require(!transport.isPauseHeld() && calls.frames == -5, "releasing K ends the jog");

    // Timecode on the number pad.
    const auto type = [&](int key, Qt::KeyboardModifiers modifiers) { QTest::keyClick(&surface, static_cast<Qt::Key>(key), modifiers); };
    type(Qt::Key_1, Qt::NoModifier);
    require(calls.shown.isEmpty(), "the digit row starts no entry");
    type(Qt::Key_Plus, Qt::KeypadModifier);
    for (const int key : {Qt::Key_1, Qt::Key_2, Qt::Key_9}) {
        type(key, Qt::KeypadModifier);
    }
    type(Qt::Key_Backspace, Qt::NoModifier);
    type(Qt::Key_0, Qt::KeypadModifier);
    require(calls.shown == "+120", "the entry is shown");
    type(Qt::Key_Enter, Qt::KeypadModifier);
    require(calls.entered == "+120" && !calls.moved && calls.shown.isNull(), "Enter goes there");
    type(Qt::Key_1, Qt::KeypadModifier);
    type(Qt::Key_Period, Qt::KeypadModifier);
    type(Qt::Key_5, Qt::KeypadModifier);
    type(Qt::Key_Enter, Qt::KeypadModifier | Qt::ShiftModifier);
    require(calls.entered == "1:5" && calls.moved, "Shift+Enter moves the selection");
    type(Qt::Key_7, Qt::KeypadModifier);
    type(Qt::Key_Escape, Qt::NoModifier);
    require(calls.shown.isNull() && calls.entered == "1:5", "Escape drops the entry");

    QSpinBox field(&surface);
    field.show();
    field.setFocus();
    QTest::keyClick(&field, Qt::Key_5, Qt::KeypadModifier);
    require(calls.shown.isNull(), "text fields keep their digits");
}

void testTimecodeEntry(const QString& path) {
    TimelineWidget timeline;
    require(timeline.loadClips(stillClip(path)), "clip");
    timeline.enterTimecode("1500", false);
    require(timeline.playheadFrame() == 15 * 24, "absolute");
    timeline.enterTimecode("+120", false);
    require(timeline.playheadFrame() == 15 * 24 + 120, "relative");
    timeline.enterTimecode("-24", false);
    require(timeline.playheadFrame() == 15 * 24 + 96, "backward");
    timeline.enterTimecode("rubbish", false);
    require(timeline.playheadFrame() == 15 * 24 + 96, "no timecode, no jump");
    timeline.enterTimecode("+48", true);
    require(timeline.clips().front().startFrame == 48, "moves the selected clip");
    timeline.setTrackSwitch(1, TrackSwitch::Locked, true);
    timeline.enterTimecode("+48", true);
    require(timeline.clips().front().startFrame == 48, "not on a locked track");
}

void testMarkers(const QString& path) {
    TimelineWidget timeline;
    int changes = 0;
    timeline.setProjectChangedHandler([&changes] { ++changes; });
    require(timeline.loadClips(stillClip(path)), "clip");
    for (const int frame : {100, 300}) {
        timeline.seekToFrame(frame);
        timeline.addMarker(false);
        timeline.addMarker(false); // no second one
    }
    timeline.seekToFrame(200);
    timeline.addMarker(true);
    require(timeline.markers().size() == 2 && timeline.clips().front().markers.size() == 1 && changes == 3, "markers");
    timeline.seekToFrame(0);
    for (const int frame : {100, 200, 300, 300}) {
        timeline.jumpToMarker(1);
        require(timeline.playheadFrame() == frame, "next marker");
    }
    timeline.jumpToMarker(-1);
    require(timeline.playheadFrame() == 200, "previous marker");

    // The dialog edits the clip's marker first, then the timeline's.
    const auto edit = [](const QString& note, int frames) {
        QTimer::singleShot(0, [note, frames] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            require(dialog, "no marker dialog");
            if (note.isNull()) {
                QTest::mouseClick(dialog->findChild<QWidget*>("markerDelete"), Qt::LeftButton);
                return;
            }
            dialog->findChild<QPlainTextEdit*>("markerNote")->setPlainText(note);
            dialog->findChild<QSpinBox*>("markerFrames")->setValue(frames);
            dialog->accept();
        });
    };
    edit("Look here", 24);
    timeline.editMarker();
    const ClipMarker& onClip = timeline.clips().front().markers.front();
    require(onClip.label == "Look here" && onClip.frames == 24 && onClip.sourceFrame == 200, "clip marker edited");
    timeline.seekToFrame(300);
    edit("Beat", 48);
    timeline.editMarker();
    timeline.seekToFrame(347);
    require(timeline.markers().back().frames == 48, "span marker");
    timeline.setTrackSwitch(3, TrackSwitch::Locked, true);
    timeline.setTargetTrack(2);
    timeline.setTargetTrack(6);

    // A project keeps all of it.
    TimelineWidget loaded;
    require(loaded.loadClips(TimelineJson::clips(timeline.timeline()), nullptr, timeline.frameRate(), TimelineJson::editing(timeline.timeline(), timeline.targets())), "reload");
    require(loaded.markers() == timeline.markers() && loaded.clips().front().markers == timeline.clips().front().markers,
            "markers are saved");
    require(loaded.targetTrack(TimelineTrackType::Video) == 2 && loaded.targetTrack(TimelineTrackType::Audio) == 6 &&
                TimelineJson::editing(loaded.timeline(), loaded.targets()) == TimelineJson::editing(timeline.timeline(), timeline.targets()),
            "targets and locks are saved");

    edit(QString(), 0);
    timeline.editMarker(); // inside the span
    require(timeline.markers().size() == 1, "marker deleted");
}

// The keys of the real window reach the timeline.
void testMainWindow(const QString& path) {
    MainWindow window;
    window.show();
    QApplication::setActiveWindow(&window); // shortcuts belong to the active window
    window.importMediaPaths({path});
    auto* timeline = static_cast<TimelineWidget*>(window.findChild<QWidget*>("timelineWidget"));
    require(timeline && timeline->loadClips(stillClip(path)), "clip");
    auto* canvas = timeline->findChild<QWidget*>("timelineCanvas");
    canvas->setFocus();
    timeline->seekToFrame(500);
    QTest::keyPress(canvas, Qt::Key_L);
    require(timeline->playbackSpeed() == 1.0, "L plays");
    QTest::keyRelease(canvas, Qt::Key_L);
    QTest::keyClick(canvas, Qt::Key_L);
    require(timeline->playbackSpeed() == 2.0, "L again: 2x");
    QTest::keyClick(canvas, Qt::Key_J);
    require(timeline->playbackSpeed() == -1.0, "J: backward");
    QTest::keyPress(canvas, Qt::Key_K);
    const int stopped = timeline->playheadFrame();
    require(!timeline->isPlaying(), "K stops");
    QTest::keyClick(canvas, Qt::Key_L);
    require(timeline->playheadFrame() == stopped + 1 && !timeline->isPlaying(), "K+L: one frame");
    QTest::keyClick(canvas, Qt::Key_J);
    QTest::keyClick(canvas, Qt::Key_J);
    require(timeline->playheadFrame() == stopped - 1, "K+J: one frame back");
    QTest::keyRelease(canvas, Qt::Key_K);
    QTest::keyClick(canvas, Qt::Key_M);
    require(timeline->markers().size() == 1, "M marks");
    QTest::keyClick(canvas, Qt::Key_Plus, Qt::KeypadModifier);
    QTest::keyClick(canvas, Qt::Key_9, Qt::KeypadModifier);
    QTest::keyClick(canvas, Qt::Key_Enter, Qt::KeypadModifier);
    require(timeline->playheadFrame() == stopped + 8, "typed timecode");
    QTest::keyClick(canvas, Qt::Key_Left, Qt::ControlModifier);
    require(timeline->playheadFrame() == stopped - 1, "Ctrl+Left: previous marker");
}

} // namespace

int main(int argc, char* argv[]) {
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("YosuVFXTests"));
    QApplication::setApplicationName(QStringLiteral("transport_tests"));
    QTemporaryDir directory;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    const QString path = still(directory);
    testShuttle(path);
    testTransportControl();
    testTimecodeEntry(path);
    testMarkers(path);
    testMainWindow(path);
    std::printf("transport_tests passed\n");
    return 0;
}
