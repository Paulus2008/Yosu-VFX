// Files that have moved: by name, size, folder, length and timecode, renamed
// ones, numbered sequences; those that moved with one located by hand; the
// project whose folder was moved; stopping. In the end 2000 missing files in a
// tree of 20 000.

#include "../Support/MediaFixtures.h"
#include "../Support/TestCheck.h"

#include "App/Media/MediaSearch.h"
#include "App/Project/ProjectDocument.h"
#include "backend/Concurrency/BackgroundTask.h"
#include "backend/Viewer/Decode/VideoProbe.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

using fxtest::check;
using fxtest::require;

namespace {

const std::atomic<bool> Goes{false}; // never cancelled

QString text(const char* value) { return QString::fromUtf8(value); }

void put(const QString& path, int bytes) {
    QDir().mkpath(QFileInfo(path).path());
    QFile file(path);
    require(file.open(QIODevice::WriteOnly) && file.write(QByteArray(bytes, 'x')) == bytes, text("The fixture cannot be written."));
}

MissingMedia image(const char* path, qint64 bytes = 0) {
    MissingMedia missing{text(path), text("image"), {}};
    missing.identity.bytes = bytes;
    return missing;
}

void byName(const QString& root) {
    put(root + "/new/day1/a.png", 10);
    put(root + "/new/day2/a.png", 10);
    put(root + "/new/day2/B.PNG", 33);
    put(root + "/new/c.png", 44);
    put(root + "/new/renamed.png", 55);
    put(root + "/new/renamed.txt", 66);
    const MediaSearch::Found found = MediaSearch::inFolder(
        {image("Z:/old/day2/a.png", 10), image("Z:/old/b.png"), image("Z:/old/c.png", 45), image("Z:/old/was.png", 55), image("Z:/old/other.png", 66)},
        root + "/new", Goes);
    check(found.names.value(text("Z:/old/day2/a.png")) == root + "/new/day2/a.png", text("Of two equal ones that in the folder of the same name."));
    check(found.names.value(text("Z:/old/b.png")) == root + "/new/day2/B.PNG", text("Capitals do not matter; without a known size the name is enough."));
    check(!found.names.contains(text("Z:/old/c.png")) && found.different == QStringList{text("Z:/old/c.png")}, text("Another size is another file, and is reported."));
    check(found.names.value(text("Z:/old/was.png")) == root + "/new/renamed.png", text("A renamed file by its size."));
    check(!found.names.contains(text("Z:/old/other.png")) && found.files == 6, text("Not one of another format."));
}

void sequences(const QString& root) {
    for (int number = 1001; number <= 1012; ++number) {
        put(root + QStringLiteral("/seq/v2/shot.%1.exr").arg(number), 5);
        put(root + QStringLiteral("/seq/v2/else.%1.exr").arg(number), 5);
    }
    const MissingMedia shot{text("Z:/old/shot.%04d.exr|missing=black|rate=24000-1001"), text("video"), {}};
    const MediaSearch::Found found = MediaSearch::inFolder({shot}, root + "/seq", Goes);
    check(found.names.value(shot.path) == root + "/seq/v2/shot.%04d.exr|missing=black|rate=24000-1001",
          text("A sequence with its options: %1").arg(found.names.value(shot.path)));
}

void byContent(const QString& root) {
    fxtest::ToneFileSpec spec;
    spec.container = text("mov");
    spec.seconds = 1.0;
    spec.timecode = text("10:20:30:05");
    QString error;
    QDir().mkpath(root + "/card1");
    QDir().mkpath(root + "/card2");
    QDir().mkpath(root + "/card3");
    const QString first = root + "/card1/A001.mov";
    require(fxtest::writeToneFile(first, spec, &error), error);
    spec.timecode = text("11:00:00:00");
    require(fxtest::writeToneFile(root + "/card2/A001.mov", spec, &error), error);
    VideoMetadata facts;
    require(VideoProbe::read(first, &facts) && facts.startTimecode == text("10:20:30:05"), text("Timecode of the file: %1").arg(facts.startTimecode));

    // The same shot in a new wrapping: another size, equal length and timecode.
    MissingMedia missing{text("Z:/x/A001.mov"), text("video"), {QFileInfo(first).size() + 100, facts.frameCount, facts.startTimecode, {}}};
    check(MediaSearch::inFolder({missing}, root, Goes).names.value(missing.path) == first, text("Two shots of one name are told apart by the timecode."));
    missing.identity.timecode = text("01:00:00:00");
    const MediaSearch::Found none = MediaSearch::inFolder({missing}, root, Goes);
    check(none.names.isEmpty() && none.different.size() == 1, text("A wrong shot is not taken."));
}

void together(const QString& root) {
    put(root + "/raid/show/day1/a.png", 7);
    put(root + "/raid/show/day2/b.png", 8);
    put(root + "/raid/show/day2/c.png", 9);
    const std::vector<MissingMedia> missing{image("D:/show/day1/a.png", 7), image("D:/show/day2/b.png", 8), image("D:/show/day2/c.png", 1),
                                            image("D:/show/day3/d.png", 1), image("X:/other/e.png", 1)};
    const MediaSearch::Found found = MediaSearch::movedAlike(missing, missing[0].path, root + "/raid/show/day1/a.png", Goes);
    check(found.names.size() == 2 && found.names.value(missing[1].path) == root + "/raid/show/day2/b.png", text("Those that moved with it follow."));
    check(found.different == QStringList{missing[2].path}, text("One with another size does not."));
    check(MediaSearch::movedAlike(missing, missing[0].path, root + "/raid/show/day2/b.png", Goes).names.size() == 1,
          text("A file chosen under another name says nothing about the others."));
}

void movedProject(const QString& root) {
    const QString before = root + "/before";
    put(before + "/media/a.png", 3);
    put(root + "/outside/b.png", 3);
    ProjectDocument document;
    document.media = {{before + "/media/a.png", text("image"), {}}, {root + "/outside/b.png", text("image"), {}}};
    document.current().clips.append(QJsonObject{{text("source"), before + "/media/a.png"}});
    QString error;
    require(document.save(before + "/p.yosuvfx", &error), error);
    require(QDir().rename(before, root + "/after"), text("Move"));
    ProjectDocument loaded;
    require(ProjectDocument::load(root + "/after/p.yosuvfx", &loaded, &error), error);
    check(loaded.media[0].filePath == root + "/after/media/a.png" && loaded.media[1].filePath == root + "/outside/b.png",
          text("Media below the project move with it, others stay."));
    check(loaded.moved.size() == 1 && loaded.moved.value(before + "/media/a.png") == root + "/after/media/a.png", text("The clips are told."));

    // As saved before the project knew the old place.
    QFile file(root + "/after/p.yosuvfx");
    require(file.open(QIODevice::ReadOnly), text("Read"));
    QByteArray old = file.readAll();
    file.close();
    const qsizetype source = old.indexOf("\"source\"", old.indexOf("\"media\""));
    require(source > 0, text("The place is saved."));
    old.remove(source, old.indexOf('\n', source) - source);
    require(file.open(QIODevice::WriteOnly) && file.write(old) == old.size(), text("Write"));
    file.close();
    ProjectDocument older;
    require(ProjectDocument::load(file.fileName(), &older, &error), error);
    check(older.moved.value(before + "/media/a.png") == root + "/after/media/a.png", text("Also from a project of an earlier version."));

    // Only the project file goes elsewhere.
    QDir().mkpath(root + "/elsewhere");
    require(QFile::copy(file.fileName(), root + "/elsewhere/p.yosuvfx"), text("Copy"));
    ProjectDocument saved = loaded;
    require(saved.save(root + "/after/q.yosuvfx", &error) && QFile::rename(root + "/after/q.yosuvfx", root + "/elsewhere/q.yosuvfx"), error);
    require(ProjectDocument::load(root + "/elsewhere/q.yosuvfx", &loaded, &error), error);
    check(loaded.media[0].filePath == root + "/after/media/a.png", text("The media are where they were."));
}

void many(const QString& root) {
    // 200 folders with 100 files; every tenth is missing in the project.
    std::vector<MissingMedia> missing;
    for (int folder = 0; folder < 200; ++folder) {
        const QString name = QStringLiteral("/big/r%1").arg(folder);
        QDir().mkpath(root + name);
        for (int index = 0; index < 100; ++index) {
            const QString file = QStringLiteral("%1/f%2_%3.png").arg(name).arg(folder).arg(index);
            QFile out(root + file);
            require(out.open(QIODevice::WriteOnly), text("Fixture"));
            if (index % 10 == 0) {
                missing.push_back(image(qPrintable(QStringLiteral("Q:") + file)));
            }
        }
    }
    QElapsedTimer clock;
    clock.start();
    const MediaSearch::Found found = MediaSearch::inFolder(missing, root + "/big", Goes);
    const double searched = static_cast<double>(clock.nsecsElapsed()) / 1.0e6;
    check(found.names.size() == 2000 && found.files == 20000, text("%1 of 2000 found in %2 files").arg(found.names.size()).arg(found.files));
    std::printf("2000 missing in 20000 files: %.0f ms\n", searched);

    // On its thread: the caller goes on, and can stop it.
    std::atomic<int> files{0};
    BackgroundTask<MediaSearch::Found> search;
    QObject receiver;
    int results = 0;
    clock.restart();
    const auto work = [&](const std::atomic<bool>& stop) { return MediaSearch::inFolder(missing, root + "/big", stop, &files); };
    search.start(work, &receiver, [&](const MediaSearch::Found& all) { results += static_cast<int>(all.names.size()); });
    const double started = static_cast<double>(clock.nsecsElapsed()) / 1.0e6;
    while (results == 0 && clock.elapsed() < 20000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    check(results == 2000 && files == 20000 && !search.isRunning(), text("The result comes on the thread of the receiver."));
    files = 0;
    search.start(work, &receiver, [&](const MediaSearch::Found&) { results = -1; });
    while (files == 0) {
    }
    clock.restart();
    search.cancel();
    const double stopped = static_cast<double>(clock.nsecsElapsed()) / 1.0e6;
    QCoreApplication::processEvents();
    check(results == 2000, text("A stopped search says nothing."));
    std::printf("start %.2f ms, stop %.2f ms on the caller\n", started, stopped);
    check(started < 10.0 && stopped < 50.0, text("The search holds up the interface."));
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication application(argc, argv);
    QTemporaryDir directory;
    const QString root = QDir::cleanPath(QFileInfo(directory.path()).canonicalFilePath());
    byName(root + "/name");
    sequences(root);
    byContent(root + "/content");
    together(root);
    movedProject(root);
    many(root);
    return fxtest::finish("media_search_tests");
}
