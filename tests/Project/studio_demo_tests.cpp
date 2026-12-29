// The studio demo and the welcome: the project is whole (scenes, sounds, a sound that flies
// round the room, project file), it plays with nothing around the picture, a key or a click
// brings the window back as it was with the demo open for editing, and the welcome holds
// nothing up.
//
//   studio_demo_tests show            on the screen: plays it all, FX_UI_GRAB=<directory> saves pictures
//   studio_demo_tests export <file>   the demo made and written in UHD

#include "../Support/TestCheck.h"

#include "App/Export/VideoExportDialog.h"
#include "App/MainWindow.h"
#include "App/Theme/AppTheme.h"
#include "App/Timeline/TimelineWidget.h"
#include "App/Viewer/ImageViewer.h"
#include "App/Welcome/StudioDemo.h"
#include "App/Welcome/WelcomeDialog.h"
#include "backend/Effects/Stack/SubnetGraph.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QLabel>
#include <QMenuBar>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <cstring>
#include <set>

using fxtest::check;
using fxtest::require;

namespace {

QString text(const char* value) { return QString::fromUtf8(value); }

template<typename T>
T* widgetOf(QWidget& window) {
    for (QWidget* widget : window.findChildren<QWidget*>()) {
        if (auto* found = dynamic_cast<T*>(widget)) {
            return found;
        }
    }
    require(false, text("a part of the window is missing"));
    return nullptr;
}

WelcomeDialog* welcomeOf(MainWindow& window) { return static_cast<WelcomeDialog*>(window.findChild<QDialog*>(text("welcomeDialog"))); }

void testProject() {
    std::printf("== the project\n");
    const ProjectSnapshot demo = StudioDemo::project();
    require(demo.timelines.size() == 1, text("one timeline"));
    const TimelineRecord& record = *demo.timelines.front().record;
    int scenes = 0;
    int transitions = 0;
    int end = 0;
    std::set<int> audioTracks;
    for (const TimelineClip& clip : record.model.clips()) {
        end = std::max(end, clip.endFrame());
        for (const TimelineClip& other : record.model.clips()) {
            check(clip.id == other.id || clip.trackId != other.trackId || clip.endFrame() <= other.startFrame || other.endFrame() <= clip.startFrame, text("two clips lie on each other"));
        }
        if (record.model.isVideoClip(clip)) {
            ++scenes;
            transitions += record.model.transitionWindow(clip).frames > 0 ? 1 : 0;
            require(clip.effects && clip.effects->isConnected(), text("a scene without a graph"));
        } else {
            audioTracks.insert(clip.trackId);
            check(clip.sourceStartFrame + clip.durationFrames <= record.model.availableFrames(clip), QString::fromStdString(clip.sourcePath) + text(": longer than the sound"));
        }
    }
    const std::size_t soundTracks = soundLibraryInstalled() ? 4 : 0;
    check(scenes == 3 && transitions == 2 && audioTracks.size() == soundTracks && end == record.model.totalFrames(), text("three scenes with two transitions over four tracks of sound"));
    for (const ProjectMediaEntry& media : demo.media) {
        check(QFileInfo::exists(media.filePath), media.filePath + text(" is missing"));
    }

    const AudioMix& mix = record.processing.audioMix;
    int flying = 0;
    for (const int id : audioTracks) {
        const AudioTrackMix& track = mix.track(id);
        if (track.mode != AudioTrackMode::Surround) {
            continue;
        }
        ++flying;
        float left = 0.0F;
        float right = 0.0F;
        float behind = 0.0F;
        float above = 0.0F;
        for (int frame = 0; frame < 100; ++frame) {
            const SpatialPosition at = track.spatial.at(frame);
            left = std::min(left, at.x);
            right = std::max(right, at.x);
            behind = std::min(behind, at.y);
            above = std::max(above, at.z);
        }
        check(left < -0.9F && right > 0.9F && behind < -0.9F && above > 0.9F, text("the sound flies round the listener and over the head"));
    }
    check(flying == (soundTracks > 0 ? 1 : 0) && mix.layout() == SpeakerLayout::Surround712, text("7.1.2 with one sound in flight"));

    const ProjectSnapshot silent = StudioDemo::project(QSize(1920, 1080), false);
    const TimelineModel& pictures = silent.timelines.front().record->model;
    check(silent.media.isEmpty() && pictures.clips().size() == 3 && pictures.totalFrames() == record.model.totalFrames(),
          text("without the sound library the same scenes, silent"));

    check(!demo.scene3d.showOverlays, text("the 3D helpers would lie in the pictures"));

    QString error;
    const std::optional<ProjectSnapshot> again = ProjectSnapshot::read(demo.toDocument(text("Demo")), &error);
    require(again.has_value(), error);
    check(again->timelines.front().record->model.clips().size() == record.model.clips().size() && again->timelines.front().record->processing == record.processing,
          text("the demo does not survive the project file"));
}

void testWindow() {
    std::printf("== in the window\n");
    QElapsedTimer start;
    start.start();
    MainWindow window;
    check((window.findChild<QWidget*>(text("soundSearch")) != nullptr) == soundLibraryInstalled(), text("the page Sounds is there with the sound library only"));
    std::printf("   made after %lld ms\n", static_cast<long long>(start.elapsed()));
    check(start.elapsed() < 2000, text("the window waits for the driver's compiler"));
    window.resize(1600, 1000);
    window.show();
    require(QTest::qWaitForWindowExposed(&window), text("no window"));
    auto* const timeline = widgetOf<TimelineWidget>(window);
    const auto shown = [&window] {
        QStringList names;
        for (const QDockWidget* dock : window.findChildren<QDockWidget*>()) {
            if (dock->isVisible()) {
                names.append(dock->objectName());
            }
        }
        names.sort();
        return names;
    };
    const QStringList before = shown();
    auto* const play = window.findChild<QAction*>(text("studioDemoAction"));
    require(play != nullptr && !before.isEmpty(), text("Help has no studio demo"));
    for (const bool byKey : {true, false}) {
        QElapsedTimer timer;
        timer.start();
        play->trigger();
        std::printf("   open after %lld ms\n", static_cast<long long>(timer.elapsed()));
        check(QTest::qWaitFor([&] { return timeline->isPlaybackActive(); }, 20000) && timeline->clips().size() > 10, text("the demo does not play"));
        check(shown().isEmpty() && !window.menuBar()->isVisible(), text("something is left around the picture: ") + shown().join(QLatin1Char(' ')));
        QTest::qWait(200);
        auto* const viewer = window.findChild<QWidget*>(text("mainViewer"));
        check(viewer && viewer->isVisible() && viewer->width() > window.width() * 9 / 10 && viewer->height() > window.height() * 9 / 10, text("the picture does not fill the window"));
        if (byKey) {
            QTest::keyClick(&window, Qt::Key_Space);
        } else {
            QTest::mouseClick(viewer, Qt::LeftButton);
        }
        check(!timeline->isPlaybackActive(), text("skipped, but it goes on"));
        check(shown() == before && window.menuBar()->isVisible(), text("the window is not as it was"));
        check(timeline->clips().size() > 10 && !window.windowTitle().endsWith(QLatin1Char('*')), text("the demo is not open for editing"));
    }
    // By itself when it is over.
    play->trigger();
    check(QTest::qWaitFor([&] { return timeline->isPlaybackActive(); }, 20000), text("the demo does not play again"));
    timeline->seekToFrame(timeline->totalFrames() - 1);
    check(QTest::qWaitFor([&] { return window.menuBar()->isVisible(); }, 3000), text("the end does not bring the window back"));

    std::printf("== welcome\n");
    QElapsedTimer timer;
    timer.start();
    window.welcome();
    std::printf("   there after %lld ms\n", static_cast<long long>(timer.elapsed()));
    check(timer.elapsed() < 200, text("the welcome holds the start up"));
    auto* dialog = welcomeOf(window);
    require(dialog && dialog->isVisible(), text("no welcome"));
    check(dialog->focusWidget() == dialog->findChild<QPushButton*>(text("welcomeStart")), text("the space bar must not play the demo"));
    QTest::keyClick(dialog->focusWidget(), Qt::Key_Space);
    check(!dialog->isVisible() && !window.menuBar()->isHidden(), text("a key does not close the welcome"));
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    window.welcome();
    dialog = welcomeOf(window);
    require(dialog != nullptr, text("no welcome"));
    dialog->findChild<QCheckBox*>(text("welcomeAtStart"))->click();
    dialog->findChild<QPushButton*>(text("welcomePlay"))->click();
    check(!window.menuBar()->isVisible(), text("the button does not play the demo"));
    QTest::keyClick(&window, Qt::Key_Escape);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    window.welcome();
    check(welcomeOf(window) == nullptr, text("the user did not want the welcome any more"));
}

// To look at: how many pictures reach the screen, and what they show.
void show() {
    MainWindow window;
    window.resize(1600, 1000);
    window.show();
    require(QTest::qWaitForWindowExposed(&window), text("no window"));
    const QString shots = qEnvironmentVariable("FX_UI_GRAB");
    if (!shots.isEmpty()) {
        window.welcome();
        QTest::qWait(300);
        if (auto* dialog = welcomeOf(window)) {
            dialog->grab().save(QDir(shots).filePath(text("welcome.png")));
            dialog->reject();
        }
    }
    auto* const timeline = widgetOf<TimelineWidget>(window);
    auto* const viewer = dynamic_cast<ImageViewer*>(window.findChild<QWidget*>(text("mainViewer")));
    // Without pictures twice: the second time everything is compiled.
    for (int round = shots.isEmpty() ? 0 : 1; round < 2; ++round) {
        require(window.playStudioDemo() && viewer, text("the demo does not play"));
        QElapsedTimer timer;
        timer.start();
        QTest::qWaitFor([&] { return timeline->isPlaying(); }, 30000);
        std::printf("   plays after %lld ms\n", static_cast<long long>(timer.restart()));
        qint64 before = 0;
        qint64 longest = 0;
        int pictures = 0;
        int second = 0;
        const void* last = nullptr;
        while (!window.menuBar()->isVisible() && timer.elapsed() < 40000) {
            QTest::qWait(4);
            longest = std::max(longest, timer.elapsed() - before);
            before = timer.elapsed();
            const void* now = window.shownVideoFrame();
            pictures += now != last ? 1 : 0;
            last = now;
            if (timer.elapsed() >= 1000 * (second + 1)) {
                second = static_cast<int>(timer.elapsed() / 1000);
                std::printf("   %2d s: frame %3d, %2d pictures, longest wait %lld ms\n", second, timeline->playheadFrame(), std::exchange(pictures, 0), static_cast<long long>(std::exchange(longest, 0)));
                if (!shots.isEmpty()) {
                    viewer->snapshot(960).save(QDir(shots).filePath(QStringLiteral("demo-%1.png").arg(second, 2, 10, QLatin1Char('0'))));
                }
            }
        }
        check(window.menuBar()->isVisible(), text("it does not end"));
    }
}

void exportTo(const QString& path) {
    require(!QFileInfo::exists(path), path + text(" exists"));
    QTemporaryDir directory;
    const QString project = directory.filePath(text("Yosu VFX Demo.") + ProjectDocument::fileExtension());
    QString error;
    require(StudioDemo::project(QSize(3840, 2160)).toDocument({}).save(project, &error), error);
    MainWindow window;
    require(window.openProjectPath(project), text("the project does not open"));
    VideoExportRequest request = window.exportRequest();
    request.format.resolution = request.timelineSize;
    request.format.audio.codec = ExportAudioCodec::Aac;
    request.format.audio.layout = SpeakerLayout::Stereo;
    VideoExportDialog dialog(std::move(request), path);
    dialog.show();
    auto* const button = dialog.findChild<QPushButton*>(text("exportClose"));
    const bool finished = QTest::qWaitFor([&] { return button->text() == text("Close"); }, 1800000);
    const QString status = dialog.findChild<QLabel*>(text("exportStatus"))->text();
    std::printf("   %s\n", qPrintable(status));
    check(finished && dialog.succeeded(), status);
}

} // namespace

int main(int argc, char* argv[]) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    AppTheme::apply(application);
    QTemporaryDir directory;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    if (argc > 1 && std::strcmp(argv[1], "show") == 0) {
        show();
    } else if (argc > 2 && std::strcmp(argv[1], "export") == 0) {
        exportTo(QString::fromLocal8Bit(argv[2]));
    } else {
        testProject();
        testWindow();
    }
    return fxtest::finish("studio_demo_tests");
}
