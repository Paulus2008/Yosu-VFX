// Everyday edits: a transition or fade is selected and removed like a clip,
// selected clips are packed one behind the other, and the inspector changes
// all selected clips at once. Packing is compared with a slow and simple
// version of itself. In the end what it costs with 10 000 clips.

#include "../Support/TestCheck.h"

#include "App/MainWindow.h"
#include "App/Theme/AppTheme.h"
#include "App/Timeline/TimelineJson.h"
#include "App/Timeline/TimelineWidget.h"
#include "backend/Effects/Catalog/ClipLook.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QImage>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <algorithm>
#include <cstdio>
#include <random>

using fxtest::check;
using fxtest::require;

namespace {

QString text(const char* value) { return QString::fromUtf8(value); }

TimelineClip clipOf(int id, int track, int start, int length, int link = 0) {
    TimelineClip clip;
    clip.id = id;
    clip.trackId = track;
    clip.startFrame = start;
    clip.durationFrames = length;
    clip.linkGroupId = link;
    clip.sourcePath = "m" + std::to_string(link > 0 ? link : 1000 + id);
    clip.sourceStartFrame = 100;
    return clip;
}

int startOf(const TimelineModel& model, int id) { return model.clipById(id)->startFrame; }

void packing() {
    const TimelineModel fresh;
    const int v1 = fresh.trackAt(TimelineTrackType::Video, 0)->id;
    const int v2 = fresh.trackAt(TimelineTrackType::Video, 1)->id;
    const int a1 = fresh.trackAt(TimelineTrackType::Audio, 0)->id;
    TimelineModel model = TimelineModel::of({clipOf(1, v1, 10, 20, 1), clipOf(2, a1, 10, 20, 1), clipOf(3, v2, 50, 10), clipOf(4, v1, 100, 30, 2), clipOf(5, a1, 100, 30, 2)});
    require(model.packClips({1, 2, 3, 4, 5}), text("There is room."));
    check(startOf(model, 1) == 10 && startOf(model, 2) == 10 && startOf(model, 3) == 30 && startOf(model, 4) == 40 && startOf(model, 5) == 40,
          text("In the order of time, linked sound with its picture"));
    TimelineModel blocked = TimelineModel::of({clipOf(1, v1, 0, 10), clipOf(2, v1, 12, 5), clipOf(3, v1, 40, 10)});
    check(!blocked.packClips({1, 3}) && startOf(blocked, 3) == 40, text("A clip that is not selected is not run over."));
    blocked.setTrackSwitch(v1, TrackSwitch::Locked, true);
    check(!blocked.packClips({1, 2, 3}) && !blocked.packClips({}) && !blocked.packClips({99}), text("Locked, none, unknown"));

    std::mt19937 random(4);
    const auto any = [&random](int from, int to) { return std::uniform_int_distribution<int>(from, to)(random); };
    int packed = 0;
    for (int round = 0; round < 400; ++round) {
        std::vector<TimelineClip> clips;
        int id = 0;
        for (const int track : {v1, v2}) {
            for (int at = any(0, 30); id < (track == v1 ? 6 : 12); at += any(0, 25)) {
                clips.push_back(clipOf(++id, track, at, any(1, 30)));
                at = clips.back().endFrame();
            }
        }
        std::vector<int> chosen;
        for (const TimelineClip& clip : clips) {
            if (any(0, 2) > 0) {
                chosen.push_back(clip.id);
            }
        }
        std::vector<TimelineClip> expected = clips;
        std::vector<TimelineClip*> order;
        for (TimelineClip& clip : expected) {
            if (std::find(chosen.begin(), chosen.end(), clip.id) != chosen.end()) {
                order.push_back(&clip);
            }
        }
        std::sort(order.begin(), order.end(), [](const auto* a, const auto* b) { return std::pair(a->startFrame, a->id) < std::pair(b->startFrame, b->id); });
        int at = order.empty() ? 0 : order.front()->startFrame;
        for (TimelineClip* clip : order) {
            clip->startFrame = at;
            at = clip->endFrame();
        }
        bool room = !order.empty();
        for (const TimelineClip& a : expected) {
            for (const TimelineClip& b : expected) {
                room = room && (a.id == b.id || a.trackId != b.trackId || a.endFrame() <= b.startFrame || b.endFrame() <= a.startFrame);
            }
        }
        TimelineModel each = TimelineModel::of(clips);
        require(each.packClips(chosen) == room, text("Round %1: room %2").arg(round).arg(room));
        packed += room ? 1 : 0;
        for (const TimelineClip& clip : room ? expected : clips) {
            require(startOf(each, clip.id) == clip.startFrame, text("Round %1: clip %2 at %3").arg(round).arg(clip.id).arg(startOf(each, clip.id)));
        }
    }
    check(packed > 50 && packed < 350, text("Too few of either kind: %1").arg(packed));
}

struct Window {
    explicit Window(const QString& root) {
        window.resize(1600, 1000);
        window.show();
        QTest::qWait(200);
        QImage picture(64, 36, QImage::Format_RGB32);
        picture.fill(Qt::darkGreen);
        file = root + "/a.png";
        require(picture.save(file), text("Fixture"));
        window.importMediaPaths({file});
        timeline = dynamic_cast<TimelineWidget*>(window.findChild<QWidget*>(text("timelineWidget")));
        inspector = window.findChild<QWidget*>(text("clipInspector"));
        require(timeline && inspector, text("Timeline, inspector"));
    }
    void load(const std::vector<std::pair<int, int>>& places) { // track, start; 40 frames
        QJsonArray clips;
        for (const auto& [track, start] : places) {
            clips.append(QJsonObject{{text("source"), file}, {text("trackId"), track}, {text("startFrame"), start}, {text("durationFrames"), 40}});
        }
        QString error;
        require(timeline->loadClips(clips, &error), error);
        timeline->clearHistory();
        QApplication::processEvents();
    }
    const TimelineClip& clip(std::size_t index) const { return timeline->clips()[index]; }
    void select(const std::vector<std::size_t>& indices) {
        std::vector<int> ids;
        for (const std::size_t index : indices) {
            ids.push_back(clip(index).id);
        }
        timeline->selectClips(ids);
        QApplication::processEvents();
    }
    QDoubleSpinBox* box(const char* group, const char* parameter) {
        auto* editor = inspector->findChild<QWidget*>(text(group));
        auto* row = editor ? editor->findChild<QWidget*>(text("parameter_") + text(parameter)) : nullptr;
        require(row != nullptr, text("No row %1").arg(text(parameter)));
        return row->findChild<QDoubleSpinBox*>();
    }
    // As typed and confirmed with Return.
    void type(const char* group, const char* parameter, const char* value) {
        QDoubleSpinBox* field = box(group, parameter);
        field->setFocus();
        field->selectAll();
        QTest::keyClicks(field, text(value));
        QTest::keyClick(field, Qt::Key_Return);
        QApplication::processEvents();
    }
    QString shown(const char* group, const char* parameter) { return box(group, parameter)->text(); }
    void trigger(const char* action) {
        auto* found = window.findChild<QAction*>(text(action));
        require(found != nullptr, text("No action %1").arg(text(action)));
        found->trigger();
        QApplication::processEvents();
    }
    void key(Qt::Key key) {
        timeline->setFocus();
        QTest::keyClick(timeline, key);
        QApplication::processEvents();
    }
    float look(std::size_t index, int parameter) const {
        const TimelineClip& of = clip(index);
        const EffectInstance node = of.look ? *of.look : ClipLook::blank(true);
        return node.valuesAt(of.sourceStartFrame)[static_cast<std::size_t>(parameter)];
    }

    MainWindow window;
    QString file;
    TimelineWidget* timeline = nullptr;
    QWidget* inspector = nullptr;
};

void transitions(Window& app) {
    app.window.activateWindow();
    require(QTest::qWaitForWindowActive(&app.window), text("The window is not active."));
    for (const Qt::Key key : {Qt::Key_Backspace, Qt::Key_Delete}) {
        app.load({{1, 0}, {1, 40}, {1, 100}});
        TimelineEffect cross;
        cross.kind = TimelineEffect::Kind::Transition;
        cross.transition = TransitionKind::CrossDissolve;
        TimelineEffect fade;
        fade.kind = TimelineEffect::Kind::FadeIn;
        require(app.timeline->applyTimelineEffect(cross, app.clip(1).id, ClipEdge::Start).allowed() &&
                    app.timeline->applyTimelineEffect(fade, app.clip(2).id, ClipEdge::Start).allowed(),
                text("Fixture"));
        const QJsonArray with = TimelineJson::clips(app.timeline->timeline());
        app.timeline->clearHistory();
        app.timeline->selectEdgeEffect({app.clip(1).id, ClipEdge::Start, true});
        app.key(key);
        require(app.timeline->clips().size() == 3, text("A clip went with its transition."));
        check(app.clip(1).transitionFrames == 0 && app.clip(0).startFrame == 0 && app.clip(1).startFrame == 40 &&
                  app.clip(1).durationFrames == 40 && app.clip(2).fadeInFrames > 0 && !app.timeline->selectedEdgeEffect().valid(),
              text("Only the transition goes."));
        app.timeline->undo();
        check(TimelineJson::clips(app.timeline->timeline()) == with && app.timeline->history().size() == 0, text("One step of undo"));

        app.timeline->selectEdgeEffect({app.clip(2).id, ClipEdge::Start, false});
        app.key(key);
        check(app.timeline->clips().size() == 3 && app.clip(2).fadeInFrames == 0 && app.clip(1).transitionFrames > 0, text("Only the fade goes."));

        app.timeline->setTrackSwitch(app.clip(0).trackId, TrackSwitch::Locked, true);
        app.timeline->selectEdgeEffect({app.clip(1).id, ClipEdge::Start, true});
        app.key(key);
        check(app.timeline->clips().size() == 3 && app.clip(1).transitionFrames > 0, text("Not on a locked track"));
        app.timeline->setTrackSwitch(app.clip(0).trackId, TrackSwitch::Locked, false);

        app.timeline->selectEdgeEffect({});
        app.select({0});
        app.key(key);
        check(app.timeline->clips().size() == 2, text("A selected clip still goes."));
    }
}

void together(Window& app) {
    app.load({{1, 0}, {1, 60}, {2, 150}});
    app.select({0, 1, 2});
    app.trigger("packClipsAction");
    check(app.clip(1).startFrame == 40 && app.clip(2).startFrame == 80 && app.timeline->history().size() == 1, text("Packed from the menu, one step"));
    app.timeline->undo();

    app.select({0});
    app.type("clipLookEditor", "opacity", "50");
    app.select({0, 1, 2});
    check(app.shown("clipLookEditor", "opacity").contains(QChar(0x2014)) && !app.shown("clipLookEditor", "rotation").contains(QChar(0x2014)),
          text("Mixed shows as \"%1\"").arg(app.shown("clipLookEditor", "opacity")));
    app.timeline->clearHistory();
    app.type("clipLookEditor", "rotation", "15");
    check(app.look(0, ClipLook::Rotation) == 15.0F && app.look(1, ClipLook::Rotation) == 15.0F && app.look(2, ClipLook::Rotation) == 15.0F, text("Rotation for all"));
    check(app.look(0, ClipLook::Opacity) == 50.0F && app.look(1, ClipLook::Opacity) == 100.0F, text("What differs stays as it is."));
    app.timeline->undo();
    check(app.look(0, ClipLook::Rotation) == 0.0F && app.look(2, ClipLook::Rotation) == 0.0F && app.timeline->history().size() == 0, text("One step for all"));
    // The value one of them has already.
    app.type("clipLookEditor", "opacity", "100");
    check(app.look(0, ClipLook::Opacity) == 100.0F && app.look(1, ClipLook::Opacity) == 100.0F && !app.shown("clipLookEditor", "opacity").contains(QChar(0x2014)),
          text("The same value for all: %1").arg(app.look(0, ClipLook::Opacity)));

    auto* colour = app.inspector->findChild<QComboBox*>(text("clipColour"));
    colour->setCurrentIndex(3);
    QApplication::processEvents();
    check(app.clip(0).colour == 3 && app.clip(2).colour == 3, text("Color"));
    const QJsonArray saved = TimelineJson::clips(app.timeline->timeline());
    QString error;
    require(app.timeline->loadClips(saved, &error), error);
    check(app.clip(1).colour == 3 && TimelineJson::clips(app.timeline->timeline()) == saved, text("The colour is in the file."));

    const int a1 = app.timeline->timeline().trackAt(TimelineTrackType::Audio, 0)->id;
    const int a2 = app.timeline->timeline().trackAt(TimelineTrackType::Audio, 1)->id;
    app.load({{a1, 0}, {a2, 10}, {a2, 100}});
    app.select({0, 1, 2});
    app.type("clipFadeEditor", "clipFadeIn", "7");
    app.type("clipLookEditor", "volume", "-6");
    app.type("clipTrackEditor", "pan", "40");
    for (std::size_t index = 0; index < 3; ++index) {
        check(app.clip(index).fadeInFrames == 7 && app.clip(index).look && app.clip(index).look->values[ClipLook::Volume] == -6.0F, text("Fades and gain of sound %1").arg(index));
    }
    for (const std::size_t index : {0, 1}) { // two tracks
        app.select({index});
        check(app.box("clipTrackEditor", "pan")->value() == 40.0, text("Pan of sound %1: %2").arg(index).arg(app.shown("clipTrackEditor", "pan")));
    }
}

void cost(Window& app) {
    constexpr int Count = 10000;
    std::vector<TimelineClip> clips;
    std::vector<int> all;
    for (int index = 0; index < Count; ++index) {
        clips.push_back(clipOf(index + 1, 1 + index % 4, index * 45, 40));
        all.push_back(index + 1);
    }
    TimelineModel model = TimelineModel::of(clips);
    (void)model.lanes();
    QElapsedTimer clock;
    clock.start();
    require(model.packClips(all), text("Room"));
    const double pack = static_cast<double>(clock.nsecsElapsed()) / 1.0e6;
    std::vector<std::pair<int, int>> places;
    for (int index = 0; index < Count; ++index) {
        places.emplace_back(1 + index % 4, index / 4 * 45);
    }
    app.load(places);
    clock.restart();
    app.timeline->selectAllClips();
    QApplication::processEvents();
    const double select = static_cast<double>(clock.nsecsElapsed()) / 1.0e6;
    QDoubleSpinBox* rotation = app.box("clipLookEditor", "rotation");
    clock.restart();
    rotation->setValue(5.0);
    QApplication::processEvents();
    const double edit = static_cast<double>(clock.nsecsElapsed()) / 1.0e6;
    check(app.look(Count - 1, ClipLook::Rotation) == 5.0F, text("The last one too"));
    std::printf("10000 clips: pack %.2f ms, select all with inspector %.1f ms, one value for all %.1f ms\n", pack, select, edit);
    check(pack < 16.0 && select < 150.0 && edit < 150.0, text("Slow with many clips"));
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
    packing();
    {
        Window app(temporary.path());
        transitions(app);
        together(app);
        cost(app);
        QTimer::singleShot(100, &app.window, [] {
            if (auto* question = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                question->button(QMessageBox::Discard)->click();
            }
        });
        app.window.close();
    }
    return fxtest::finish("edit_polish_tests");
}
