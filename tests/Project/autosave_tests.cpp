// The autosave: versions of a project and how many are kept, a program that is
// killed (this one starts itself for it) and what can be recovered then, a
// second program running at the same time, saves that overtake each other, and
// the way through the window. In the end what it costs the interface.

#include "../Support/TestCheck.h"

#include "App/About/CrashReportsDialog.h"
#include "App/MainWindow.h"
#include "App/Project/Autosave.h"
#include "App/Theme/AppTheme.h"
#include "App/Timeline/TimelineWidget.h"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <algorithm>
#include <cstdlib>

using fxtest::check;
using fxtest::require;

namespace {

QString text(const char* value) { return QString::fromUtf8(value); }

ProjectSnapshot projectOf(int clips) {
    auto record = std::make_shared<TimelineRecord>();
    std::vector<TimelineClip> all;
    for (int index = 0; index < clips; ++index) {
        TimelineClip clip;
        clip.id = index + 1;
        clip.sourcePath = "C:/media/clip" + std::to_string(index % 100) + ".mov";
        clip.trackId = 1 + index % 4;
        clip.startFrame = index / 4 * 50;
        clip.durationFrames = 40;
        all.push_back(clip);
    }
    record->model = TimelineModel::of(std::move(all));
    ProjectSnapshot project;
    project.timelines.push_back({text("Timeline 1"), std::move(record)});
    return project;
}

int clipsIn(const QString& path) {
    ProjectDocument document;
    QString error;
    require(ProjectDocument::load(path, &document, &error), error);
    return static_cast<int>(document.current().clips.size());
}

// Runs in the child: edits, an autosave, and the end nobody planned.
int killed(const QString& root, const QString& project) {
    AutosaveStore store(root);
    QString error;
    store.write(projectOf(2).toDocument({}), project, &error);
    store.write(projectOf(3).toDocument({}), project, &error);
    std::_Exit(9);
}

void kill(const QString& root, const QString& project) {
    QProcess child;
    child.start(QCoreApplication::applicationFilePath(), {text("--killed"), root, project});
    require(child.waitForFinished(20000) && child.exitCode() == 9, text("The child did not run: %1").arg(child.errorString()));
}

void store(const QString& root) {
    const QString project = root + "/film/My Film.yosuvfx";
    QString error;
    {
        AutosaveStore store(root);
        for (int count = 1; count <= AutosaveStore::KeptVersions + 5; ++count) {
            require(store.write(projectOf(count).toDocument(text("My Film")), project, &error), error);
            QTest::qSleep(2); // the names are times
        }
        const std::vector<AutosaveStore::Version> versions = AutosaveStore::versions(root, project);
        require(static_cast<int>(versions.size()) == AutosaveStore::KeptVersions, text("%1 versions are kept.").arg(versions.size()));
        check(clipsIn(versions.front().path) == AutosaveStore::KeptVersions + 5 && clipsIn(versions.back().path) == 6 && versions.front().time.isValid(),
              text("Newest first, the oldest are gone."));
        check(AutosaveStore::versions(root, root + "/other/My Film.yosuvfx").empty(), text("A project of the same name elsewhere is another one."));
        check(AutosaveStore::recoverable(root).empty(), text("A running program is not a crashed one."));
        store.settle();
    }
    check(AutosaveStore::recoverable(root).empty() && !AutosaveStore::versions(root, project).empty(), text("Saved: nothing to recover, the versions stay."));

    kill(root, project);
    std::vector<AutosaveStore::Recoverable> left = AutosaveStore::recoverable(root);
    require(left.size() == 1 && left[0].project == project && clipsIn(left[0].version.path) == 3, text("The last state of the killed program."));
    kill(root, {});
    left = AutosaveStore::recoverable(root);
    require(left.size() == 2 && left[0].project.isEmpty() && left[0].version.time >= left[1].version.time, text("Also of a project never saved, newest first."));
    AutosaveStore::forget(left[0]);
    AutosaveStore::forget(left[1]);
    check(AutosaveStore::recoverable(root).empty() && !QFile::exists(left[0].version.path) && QFile::exists(left[1].version.path),
          text("Forgotten; the versions of a saved project stay."));

    // Killed without edits there is only its lock, and that goes, too.
    const QDir sessions(root + "/sessions");
    kill(root, project);
    for (const QString& file : sessions.entryList({text("*.json")})) {
        require(QFile::remove(sessions.filePath(file)), text("Session"));
    }
    require(!sessions.entryList({text("*.lock")}).isEmpty(), text("A killed program leaves its lock."));
    check(AutosaveStore::recoverable(root).empty() && sessions.entryList({text("*.lock")}).isEmpty(),
          text("%1 locks stay for ever.").arg(sessions.entryList({text("*.lock")}).size()));

    // A file in the place of the folder: said, not ignored.
    QFile inTheWay(root + "/blocked");
    require(inTheWay.open(QIODevice::WriteOnly), text("Fixture"));
    AutosaveStore blocked(root + "/blocked");
    check(!blocked.write(projectOf(1).toDocument({}), project, &error) && !error.isEmpty(), text("A folder that cannot be written."));
}

void thread(const QString& root) {
    int snapshots = 0;
    bool busy = true;
    QString failure;
    const QString project = root + "/thread.yosuvfx";
    Autosave::Host host;
    host.snapshot = [&snapshots] { return projectOf(++snapshots); };
    host.project = [project] { return project; };
    host.busy = [&busy] { return busy; };
    host.failed = [&failure](const QString& error) { failure = error; };
    {
        Autosave autosave(root, host);
        autosave.setIntervalMs(30);
        QTest::qWait(100);
        check(snapshots == 0, text("Nothing changed, nothing saved."));
        autosave.changed();
        autosave.changed();
        QTest::qWait(150);
        check(snapshots == 0, text("Not in the middle of a drag."));
        busy = false;
        QTest::qWait(1100);
        autosave.finish();
        check(snapshots == 1 && AutosaveStore::versions(root, project).size() == 1, text("Once for several edits: %1").arg(snapshots));

        // Faster than the drive: what is written last is the last state.
        for (int index = 0; index < 200; ++index) {
            autosave.saveNow();
        }
        autosave.finish();
        const std::vector<AutosaveStore::Version> versions = AutosaveStore::versions(root, project);
        check(clipsIn(versions.front().path) == snapshots && versions.size() < 200, text("The newest state wins."));
        std::printf("200 saves at once: %zu written\n", versions.size());

        // Saved by the user while one waits: nothing may be left to recover.
        autosave.saveNow();
        autosave.settled();
        autosave.finish();
        check(QDir(root + "/sessions").entryList({text("*.json")}).isEmpty(), text("An autosave outlives the save."));
        autosave.changed();
        autosave.setIntervalMs(0);
        const int before = snapshots;
        QTest::qWait(100);
        check(snapshots == before, text("Off is off."));
        autosave.saveNow();
        autosave.finish();
    }
    check(QDir(root + "/sessions").entryList({text("*.json")}).isEmpty() && failure.isEmpty(), text("A normal end leaves no session."));
}

void inWindow(const QString& root) {
    const QString project = root + "/shot.yosuvfx";
    QString error;
    ProjectSnapshot saved = projectOf(1);
    QImage picture(16, 16, QImage::Format_RGB32);
    picture.fill(Qt::red);
    const QString path = root + "/a.png";
    require(picture.save(path), text("Fixture"));
    saved.media = {{path, text("image"), {}}};
    require(saved.toDocument(text("shot")).save(project, &error), error);
    kill(root + "/auto", project);
    const QString crashes = root + "/crashes";
    QDir().mkpath(crashes);

    MainWindow window;
    window.resize(1400, 900);
    window.startAutosave(root + "/auto");
    window.show();
    QString asked;
    QTimer::singleShot(200, &window, [&asked] {
        auto* question = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        require(question != nullptr, text("Nothing is offered after a crash."));
        asked = question->text();
        question->defaultButton()->click();
    });
    window.offerRecovery(crashes);
    auto* timeline = dynamic_cast<TimelineWidget*>(window.findChild<QWidget*>(text("timelineWidget")));
    check(asked.contains(text("\"shot\"")) && timeline->clips().size() == 3 && window.windowTitle().contains(text("shot *")),
          text("Recovered as the project it was, not saved yet: %1").arg(window.windowTitle()));
    check(clipsIn(project) == 1, text("The user's own file is not touched."));
    check(AutosaveStore::recoverable(root + "/auto").empty() && !QDir(root + "/auto/sessions").entryList({text("*.json")}).isEmpty(),
          text("The old session is over, this one has the edits."));

    // Saved, and an older version from the menu.
    window.findChild<QAction*>(text("saveProjectAction"))->trigger();
    check(clipsIn(project) == 3 && !window.windowTitle().contains('*'), text("Saved"));
    auto* menu = window.findChild<QMenu*>(text("restoreVersionMenu"));
    emit menu->aboutToShow();
    require(menu->actions().size() == 3, text("%1 versions in the menu").arg(menu->actions().size()));
    menu->actions().constLast()->trigger();
    check(timeline->clips().size() == 2 && window.windowTitle().contains(text("shot *")), text("The first of them is back."));
    window.offerRecovery(crashes); // nothing to say: no dialog, or this would hang

    // The list of crash reports.
    QFile report(crashes + "/crash-2026-01-02_03-04-05-006.txt");
    CrashReportsDialog reports(crashes);
    check(reports.findChild<QListWidget*>(text("crashReportList"))->count() == 0 && !CrashReportsDialog::hasNew(crashes), text("No reports"));

    QTimer::singleShot(200, &window, [] {
        if (auto* question = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
            question->button(QMessageBox::Discard)->click();
        }
    });
    window.close();
}

void cost(const QString& root) {
    const QString project = root + "/big.yosuvfx";
    QString error;
    require(projectOf(10000).toDocument(text("big")).save(project, &error), error);
    ProjectSnapshot big = projectOf(10000);
    QElapsedTimer clock;
    clock.start();
    const ProjectDocument document = big.toDocument({});
    const double json = static_cast<double>(clock.nsecsElapsed()) / 1.0e6;
    clock.restart();
    require(document.save(root + "/again.yosuvfx", &error), error);
    const double written = static_cast<double>(clock.nsecsElapsed()) / 1.0e6;

    // Only the copy is the interface's: the open timeline, the parked are shared.
    std::vector<double> copies;
    Autosave::Host host;
    host.snapshot = [&] {
        QElapsedTimer copying;
        copying.start();
        ProjectSnapshot copy = big;
        copy.timelines[0].record = std::make_shared<const TimelineRecord>(*big.timelines[0].record);
        copies.push_back(static_cast<double>(copying.nsecsElapsed()) / 1.0e6);
        return copy;
    };
    host.project = [project] { return project; };
    host.busy = [] { return false; };
    host.failed = [](const QString& message) { check(false, message); };
    Autosave autosave(root, host);
    std::vector<double> calls;
    for (int index = 0; index < 30; ++index) {
        clock.restart();
        autosave.saveNow();
        calls.push_back(static_cast<double>(clock.nsecsElapsed()) / 1.0e6);
        QTest::qWait(20);
    }
    autosave.finish();
    std::sort(calls.begin(), calls.end());
    std::sort(copies.begin(), copies.end());
    std::printf("10000 clips: interface %.2f ms per autosave (longest %.2f ms, copy %.2f ms); worker %.0f ms JSON + %.0f ms file, %lld KB\n", calls[15],
                calls.back(), copies[15], json, written, static_cast<long long>(QFileInfo(project).size() / 1024));
    check(calls[15] < 8.0, text("The autosave holds up the interface."));
    autosave.settled();
}

} // namespace

int main(int argc, char* argv[]) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    if (application.arguments().value(1) == text("--killed")) {
        return killed(application.arguments().value(2), application.arguments().value(3));
    }
    AppTheme::apply(application);
    QTemporaryDir temporary;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary.path());
    const QString root = QDir::cleanPath(QFileInfo(temporary.path()).canonicalFilePath());
    store(root + "/store");
    thread(root + "/thread");
    QDir().mkpath(root + "/window");
    inWindow(root + "/window");
    QDir().mkpath(root + "/cost");
    cost(root + "/cost");
    return fxtest::finish("autosave_tests");
}
