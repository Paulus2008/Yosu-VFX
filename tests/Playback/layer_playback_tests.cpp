// Playback of several layers: a title that moves over videos, seen in the
// pictures the viewer really shows. The video below must never be missing: not
// where the title begins or ends, not at a cut below it, not at 23.976 or 24
// frames per second, whose frames are no whole microseconds.

#include "../Support/MediaFixtures.h"
#include "../Support/TestCheck.h"

#include "App/MainWindow.h"
#include "App/Theme/AppTheme.h"
#include "App/Timeline/TimelineWidget.h"
#include "App/Viewer/ImageViewer.h"
#include "backend/Effects/Templates/StackTemplates.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <cstdio>

using fxtest::check;
using fxtest::require;

namespace {

QString text(const char* value) { return QString::fromUtf8(value); }

// The grey of the upper edge, where no title is: 0 without the video.
int groundOf(const QImage& picture) {
    if (picture.isNull()) {
        return -1;
    }
    const QColor colour = picture.pixelColor(picture.width() / 2, picture.height() / 20);
    return qGray(colour.rgb()) * colour.alpha() / 255;
}

void titleOverVideos(const QString& root) {
    QStringList files;
    for (const char* name : {"/below.mov", "/next.mov"}) {
        fxtest::ToneFileSpec spec;
        spec.container = text("mov");
        spec.audioCodec = text("pcm_s16le");
        spec.seconds = 5.0;
        files.append(root + text(name));
        QString error;
        require(fxtest::writeToneFile(files.back(), spec, &error), error);
    }
    MainWindow window;
    window.resize(1400, 900);
    window.show();
    QTest::qWait(300);
    auto* timeline = dynamic_cast<TimelineWidget*>(window.findChild<QWidget*>(text("timelineWidget")));
    auto* viewer = dynamic_cast<ImageViewer*>(window.findChild<QWidget*>(text("mainViewer")));
    require(timeline && viewer, text("Timeline, viewer"));
    window.importMediaPaths(files);
    QTest::qWait(300);

    const TimelineModel& model = timeline->timeline();
    const int upper = model.trackAt(TimelineTrackType::Video, 0)->id;
    const int lower = model.trackAt(TimelineTrackType::Video, 1)->id;
    QJsonArray clips;
    int at = 0;
    for (const QString& file : files) {
        clips.append(QJsonObject{{text("source"), file}, {text("trackId"), lower}, {text("startFrame"), at}, {text("durationFrames"), 110}});
        at += 110;
    }
    QString error;
    require(timeline->loadClips(clips, &error), error);
    QString moving;
    for (const StackTemplates::Entry& entry : StackTemplates::all()) {
        if (StackTemplates::isTitle(entry.group) && StackTemplates::stack(entry.id, QSize(1920, 1080), timeline->frameRate()).isAnimated()) {
            moving = entry.id;
            break;
        }
    }
    require(!moving.isEmpty(), text("An animated title"));
    require(timeline->addCompositionClip(upper, 36, moving) > 0, text("Title"));
    timeline->seekToFrame(0);
    QElapsedTimer clock;
    clock.start();
    while (groundOf(viewer->snapshot(64)) <= 0 && clock.elapsed() < 5000) {
        QTest::qWait(10);
    }
    const int ground = groundOf(viewer->snapshot(64));
    require(ground > 20, text("The video shows: %1").arg(ground));

    timeline->togglePlayback();
    int seen = 0;
    int dark = 0;
    QStringList where;
    clock.restart();
    while (clock.elapsed() < 8500) {
        QTest::qWait(3);
        const int shown = groundOf(viewer->snapshot(64));
        if (!timeline->isPlaying() || shown < 0) {
            continue;
        }
        ++seen;
        if (shown < ground / 2) {
            ++dark;
            where.append(QString::number(timeline->playheadFrame()));
        }
    }
    timeline->pausePlayback();
    where.removeDuplicates();
    std::printf("title \"%s\": %d pictures looked at, %d without the video\n", qPrintable(moving), seen, dark);
    check(seen > 200, text("Too few pictures: %1").arg(seen));
    check(dark == 0, text("The video below was missing at frames %1").arg(where.join(QLatin1Char(' '))));
}

} // namespace

int main(int argc, char* argv[]) {
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    AppTheme::apply(application);
    QTemporaryDir directory;
    require(directory.isValid(), text("Folder"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    titleOverVideos(directory.path());
    return fxtest::finish("layer_playback_tests");
}
