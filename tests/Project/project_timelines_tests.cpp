// Several timelines in one project: their names and order, the file format
// (version 1 with one, 2 with several), changing between them in the window
// with clips, settings, mix and undo of each, media that go or get another
// name, the memory of parked histories, and what a change costs.

#include "../Support/TestCheck.h"

#include "App/MainWindow.h"
#include "App/Media/RelinkDialog.h"
#include "App/Project/ProjectSnapshot.h"
#include "App/Project/TimelineBook.h"
#include "App/Theme/AppTheme.h"
#include "App/Timeline/TimelineWidget.h"

#include <QAction>
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>

using fxtest::check;
using fxtest::require;

namespace {

QString text(const char* value) { return QString::fromUtf8(value); }

std::shared_ptr<const TimelineRecord> recordOf(const char* source, int clips = 1) {
    auto record = std::make_shared<TimelineRecord>();
    std::vector<TimelineClip> all;
    for (int index = 0; index < clips; ++index) {
        TimelineClip clip;
        clip.id = index + 1;
        clip.sourcePath = source;
        clip.trackId = 1;
        clip.startFrame = index * 50;
        clip.durationFrames = 40;
        all.push_back(clip);
    }
    record->model = TimelineModel::of(std::move(all));
    return record;
}

void book() {
    TimelineBook book;
    require(book.count() == 1 && book.open() == 0 && book.name(0) == text("Timeline 1"), text("One to begin with"));
    check(book.freeName(text("Timeline 1")) == text("Timeline 2") && book.freeName(text("Reel")) == text("Reel"), text("Free names"));
    book.insert(0, text("Timeline 1"), recordOf("a.mov"));
    book.insert(1, text("Reel"), recordOf("b.mov"));
    book.insert(1, text("Reel"), recordOf("b.mov"));
    check(book.names() == QStringList({text("Timeline 1"), text("Timeline 2"), text("Reel 2"), text("Reel")}), book.names().join(','));
    book.rename(3, text(" Cut & Sound "));
    book.rename(2, text("  "));
    check(book.name(3) == text("Cut & Sound") && book.name(2) == text("Reel 2"), text("Renamed, not to nothing"));
    book.move(0, 2);
    check(book.open() == 2 && book.name(2) == text("Timeline 1"), text("The open one stays open where it goes."));
    book.move(3, 0);
    check(book.open() == 3 && !book.remove(3) && book.remove(0) && book.open() == 2 && book.count() == 3, text("The open one is not removed."));

    // A record handed out before stays as it was.
    const std::shared_ptr<const TimelineRecord> before = book.record(0);
    check(book.replaceMedia({{text("a.mov"), text("c.mov")}}) && before->model.clips()[0].sourcePath == "a.mov" && book.shows(text("c.mov")) &&
              !book.shows(text("a.mov")),
          text("Another name for all timelines, not for a snapshot in work"));
    check(!book.replaceMedia({{text("x"), text("y")}}), text("Nothing to rename"));
    book.removeMedia(text("b.mov"));
    check(!book.shows(text("b.mov")) && book.shows(text("c.mov")), text("Removed media"));

    // Histories: bounded together, the one unused for longest goes first.
    TimelineBook many;
    for (int index = 0; index < 4; ++index) {
        many.insert(index, text("T"), recordOf("a.mov"));
    }
    const auto history = [] {
        TimelineHistory steps;
        const auto mix = std::make_shared<const AudioMix>();
        TimelineModel empty;
        const TimelineModel full = recordOf("a.mov", 6000)->model;
        steps.reset(empty, mix);
        for (int step = 0; step < 8; ++step) {
            steps.record(step % 2 == 0 ? full : empty, mix, {text("Edit"), false, step * 5000LL, -1});
        }
        return steps;
    };
    std::size_t one = 0;
    for (int index = 1; index <= 4; ++index) {
        (void)many.take(index);
        TimelineHistory steps = history();
        one = steps.bytes();
        many.open(index, {recordOf("a.mov"), std::move(steps), 1.0, {}});
        require(many.historyBytes() <= TimelineBook::MaximumHistoryBytes, text("Parked histories take too much."));
    }
    check(one * 4 > TimelineBook::MaximumHistoryBytes && many.take(3).history && !many.take(0).history, text("The oldest is dropped, the newest kept."));
}

void format(const QString& root) {
    ProjectSnapshot project;
    project.timelines.push_back({text("Main"), recordOf("Z:/a.mov", 3)});
    QString error;
    const QString path = root + "/one.yosuvfx";
    const auto version = [&path] {
        QFile file(path);
        require(file.open(QIODevice::ReadOnly), text("Read"));
        return QJsonDocument::fromJson(file.readAll()).object().value(text("version")).toInt();
    };
    require(project.toDocument(text("p")).save(path, &error), error);
    ProjectDocument loaded;
    require(ProjectDocument::load(path, &loaded, &error), error);
    check(version() == 1 && loaded.timelines.size() == 1 && loaded.current().name == text("Main") && loaded.current().clips.size() == 3,
          text("One timeline: a file earlier programs open."));
    auto second = std::make_shared<TimelineRecord>(*recordOf("Z:/b.mov", 2));
    second->settings.frameRate = FrameRate(25, 1);
    second->settings.resolution = QSize(3840, 2160);
    second->model.setFrameRate(FrameRate(25, 1));
    project.timelines.push_back({text("Second"), second});
    project.open = 1;
    require(project.toDocument(text("p")).save(path, &error) && ProjectDocument::load(path, &loaded, &error), error);
    const std::optional<ProjectSnapshot> read = ProjectSnapshot::read(loaded, &error);
    require(read.has_value(), error);
    check(version() == 1 && read->open == 1 && read->timelines[1].name == text("Second") && read->timelines[1].record->settings == second->settings &&
              read->timelines[1].record->model.frameRate() == FrameRate(25, 1) && read->timelines[0].record->model.clips().size() == 3,
          text("Each with its own format."));
    {
        // An earlier program reads the open timeline at the top; nothing is there twice.
        QFile file(path);
        require(file.open(QIODevice::ReadOnly), text("Read"));
        QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        const QJsonArray list = root.value(text("timelines")).toArray();
        check(root.value(text("clips")).toArray().size() == 2 && root.value(text("timelineName")).toString() == text("Second") &&
                  list.size() == 2 && !list[1].toObject().contains(text("clips")),
              text("The open timeline at the top"));
        // As version 2 had it.
        QJsonObject second = root;
        QJsonObject open{{text("name"), text("Second")}};
        for (const char* key : {"clips", "editing", "timeline", "processing"}) {
            open.insert(text(key), second.take(text(key)));
        }
        second.insert(text("timelines"), QJsonArray{list[0], open});
        second.insert(text("version"), 2);
        require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), text("Write"));
        file.write(QJsonDocument(second).toJson());
        file.close();
        ProjectDocument former;
        require(ProjectDocument::load(path, &former, &error), error);
        check(former.open == 1 && former.current().clips == loaded.current().clips && former.timelines[0].clips == loaded.timelines[0].clips,
              text("Version 2 is still read."));
    }
    ProjectDocument broken = loaded;
    broken.timelines[0].clips.append(5);
    check(!ProjectSnapshot::read(broken, &error) && !error.isEmpty(), text("A damaged parked timeline is refused like an open one."));
}

struct Window {
    explicit Window(const QString& directory) : root(directory) {
        window.resize(1400, 900);
        window.show();
        QTest::qWait(300);
        timeline = dynamic_cast<TimelineWidget*>(window.findChild<QWidget*>(text("timelineWidget")));
        tabs = window.findChild<QTabBar*>(text("timelineTabBar"));
        bin = window.findChild<QListWidget*>(text("projectMediaBin"));
        require(timeline && tabs && bin, text("Timeline, tabs, bin"));
    }
    QString picture(const char* name, QRgb colour) const {
        QImage image(32, 32, QImage::Format_RGB32);
        image.fill(colour);
        const QString path = root + '/' + text(name);
        require(image.save(path), text("Fixture"));
        return path;
    }
    void put(const QString& path, int frame, int trackId = 1) {
        QJsonArray clips = TimelineJson::clips(timeline->timeline());
        clips.append(QJsonObject{{text("source"), path}, {text("trackId"), trackId}, {text("startFrame"), frame}, {text("durationFrames"), 24}});
        QString error;
        require(timeline->loadClips(clips, &error), error);
    }
    void add() { window.findChild<QToolButton*>(text("timelineAdd"))->click(); }

    // Answers the next dialog.
    template <typename Answer>
    void answer(Answer work) {
        QTimer::singleShot(100, &window, [work] {
            QWidget* dialog = QApplication::activeModalWidget();
            require(dialog != nullptr, text("No dialog came."));
            work(dialog);
        });
    }
    void discard() {
        QTimer::singleShot(100, &window, [] {
            if (auto* question = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                question->button(QMessageBox::Discard)->click();
            }
        });
    }

    QString root;
    MainWindow window;
    TimelineWidget* timeline = nullptr;
    QTabBar* tabs = nullptr;
    QListWidget* bin = nullptr;
};

void inWindow(const QString& root) {
    Window app(root);
    const QString red = app.picture("red.png", qRgb(255, 0, 0));
    const QString blue = app.picture("blue.png", qRgb(0, 0, 255));
    app.window.importMediaPaths({red, blue});
    app.put(red, 0);
    app.timeline->clearHistory();
    app.timeline->seekToFrame(3);
    app.timeline->addTrack(TimelineTrackType::Video);
    app.timeline->setZoom(app.timeline->zoom() * 1.5);
    const double zoom = app.timeline->zoom();

    app.add();
    require(app.tabs->count() == 2 && app.tabs->currentIndex() == 1 && app.timeline->clips().empty(), text("A new, empty one is open."));
    check(app.timeline->history().size() == 0, text("with its own undo"));
    app.put(blue, 5);
    app.timeline->clearHistory();
    app.tabs->setCurrentIndex(0);
    check(app.timeline->clips().size() == 1 && app.timeline->clips()[0].sourcePath == red.toStdString() && app.timeline->timeline().trackCount(TimelineTrackType::Video) == 5,
          text("The first is as it was: %1 tracks").arg(app.timeline->timeline().trackCount(TimelineTrackType::Video)));
    check(app.timeline->playheadFrame() == 3 && std::abs(app.timeline->zoom() - zoom) < 0.01,
          text("looked at in the same place: frame %1, zoom %2, was %3").arg(app.timeline->playheadFrame()).arg(app.timeline->zoom()).arg(zoom));
    app.timeline->undo();
    check(app.timeline->timeline().trackCount(TimelineTrackType::Video) == 4, text("Undo goes on where it was."));
    app.timeline->redo();

    // Names, order, a copy.
    app.answer([](QWidget* dialog) {
        dialog->findChild<QLineEdit*>()->setText(text("Trailer"));
        static_cast<QDialog*>(dialog)->accept();
    });
    QTest::mouseDClick(app.tabs, Qt::LeftButton, Qt::NoModifier, app.tabs->tabRect(1).center());
    QTest::qWait(150);
    check(app.tabs->tabText(1) == text("Trailer"), text("Renamed: %1").arg(app.tabs->tabText(1)));
    app.tabs->setCurrentIndex(1);

    // Saved and opened with both; the open one is open again.
    const QString path = root + "/two.yosuvfx";
    QSettings settings;
    require(QFile::exists(red), text("Fixture"));
    ProjectDocument empty;
    QString error;
    require(empty.save(path, &error), error);
    {
        // The window saves to where it was opened from: a project of its own first.
        app.discard();
        require(app.window.openProjectPath(path), text("Open"));
        QTest::qWait(150);
        app.window.importMediaPaths({red, blue});
        app.put(red, 0);
        app.add();
        app.put(blue, 7);
        app.window.findChild<QAction*>(text("saveProjectAction"))->trigger();
    }
    ProjectDocument saved;
    require(ProjectDocument::load(path, &saved, &error), error);
    check(saved.timelines.size() == 2 && saved.open == 1 && saved.timelines[0].clips.size() == 1 && saved.timelines[1].clips.size() == 1 &&
              saved.media[0].identity.bytes == QFileInfo(red).size(),
          text("Both are in the file."));
    require(app.window.openProjectPath(path), text("Open again"));
    check(app.tabs->count() == 2 && app.tabs->currentIndex() == 1 && app.timeline->clips()[0].sourcePath == blue.toStdString(), text("Opened as it was left"));

    // Media that go are gone from the parked one, too.
    app.bin->setCurrentRow(0);
    app.bin->setFocus();
    app.window.activateWindow();
    QTest::keyClick(app.bin, Qt::Key_Delete);
    const bool removed = app.bin->count() == 1;
    app.tabs->setCurrentIndex(0);
    check(!removed || app.timeline->clips().empty(), text("A removed file is still on the other timeline."));

    // The files move: the project finds them and both timelines know.
    require(QDir(root).mkpath(text("moved/deep")) && QFile::rename(red, root + "/moved/deep/red.png") && QFile::rename(blue, root + "/moved/deep/blue.png"),
            text("Move"));
    app.answer([root](QWidget* dialog) {
        auto* relink = dynamic_cast<RelinkDialog*>(dialog);
        if (!relink) { // the question about unsaved changes comes first
            static_cast<QMessageBox*>(dialog)->button(QMessageBox::Discard)->click();
            return;
        }
        relink->searchFolder(root + "/moved");
    });
    QTimer closer;
    QObject::connect(&closer, &QTimer::timeout, &closer, [root] {
        if (auto* relink = dynamic_cast<RelinkDialog*>(QApplication::activeModalWidget())) {
            if (relink->names().size() == 2) {
                relink->accept();
            } else if (relink->names().isEmpty() && relink->findChild<QPushButton*>(text("relinkSearch"))->text() != text("Stop")) {
                relink->searchFolder(root + "/moved");
            }
        }
    });
    closer.start(50);
    require(app.window.openProjectPath(path), text("Open with missing media"));
    closer.stop();
    check(app.timeline->clips()[0].sourcePath == (root + "/moved/deep/blue.png").toStdString(), text("The open timeline is not relinked."));
    app.tabs->setCurrentIndex(0);
    check(app.timeline->clips()[0].sourcePath == (root + "/moved/deep/red.png").toStdString(), text("The parked timeline is not relinked."));
    check(app.bin->item(0)->data(Qt::ForegroundRole).isNull() && app.bin->item(0)->data(Qt::UserRole).toString().contains(text("moved")), text("The bin still marks it as missing."));

    app.discard();
    app.window.close();
}

void cost(const QString& root) {
    Window app(root);
    const QString red = app.picture("cost.png", qRgb(255, 0, 0));
    ProjectSnapshot project;
    project.media = {{red, text("image"), {}}};
    project.timelines.push_back({text("A"), recordOf(red.toUtf8().constData(), 5000)});
    project.timelines.push_back({text("B"), recordOf(red.toUtf8().constData(), 5000)});
    QString error;
    require(project.toDocument(text("p")).save(root + "/big.yosuvfx", &error), error);
    QElapsedTimer clock;
    clock.start();
    require(app.window.openProjectPath(root + "/big.yosuvfx"), text("Open"));
    const double opened = static_cast<double>(clock.nsecsElapsed()) / 1.0e6;
    std::vector<double> times;
    for (int index = 0; index < 20; ++index) {
        clock.restart();
        app.tabs->setCurrentIndex(1 - app.tabs->currentIndex());
        times.push_back(static_cast<double>(clock.nsecsElapsed()) / 1.0e6);
        QApplication::processEvents();
    }
    std::sort(times.begin(), times.end());
    std::printf("two timelines of 5000 clips: open %.0f ms, change %.1f ms (longest %.1f ms)\n", opened, times[10], times.back());
    check(times[10] < 50.0, text("Changing the timeline takes too long."));
    app.discard();
    app.window.close();
}

} // namespace

int main(int argc, char* argv[]) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    AppTheme::apply(application);
    QTemporaryDir temporary;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary.path());
    const QString root = QDir::cleanPath(QFileInfo(temporary.path()).canonicalFilePath());
    book();
    format(root);
    inWindow(root);
    cost(root);
    return fxtest::finish("project_timelines_tests");
}
