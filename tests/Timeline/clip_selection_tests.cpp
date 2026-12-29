// Several clips at once: the selection of the model and by mouse, moving,
// copying, pasting, attributes, the text form of the clipboard. Random edits
// are compared with a slow and simple picture of the timeline (one entry per
// frame). In the end what it costs with 10 000 clips.

#include "../Support/TestCheck.h"

#include "App/Timeline/ClipSet.h"
#include "App/Timeline/ClipboardData.h"
#include "App/Timeline/TimelineHistory.h"
#include "App/Timeline/TimelineWidget.h"
#include "backend/Effects/Catalog/ClipLook.h"
#include "backend/Effects/Grading/ColorGrade.h"
#include "backend/Effects/Stack/EffectStack.h"

#include <QApplication>
#include <QClipboard>
#include <QElapsedTimer>
#include <QImage>
#include <QTest>

#include <algorithm>
#include <cstdio>
#include <map>
#include <random>

using fxtest::check;
using fxtest::require;

namespace {

constexpr TimelineTrackType Video = TimelineTrackType::Video;
constexpr TimelineTrackType Audio = TimelineTrackType::Audio;

QString text(const char* value) { return QString::fromUtf8(value); }

int idAt(const TimelineModel& model, TimelineTrackType type, int number) { return model.trackAt(type, number - 1)->id; }

int add(TimelineModel& model, const char* path, int trackId, int start, int length, int source = 0) {
    const int id = model.addClip(path, trackId, start, length);
    require(id > 0, text("The fixture has no room."));
    model.setClipSourceStartFrame(id, source);
    return id;
}

bool lies(const TimelineModel& model, int id, int trackId, int start, int length) {
    const TimelineClip* clip = model.clipById(id);
    return clip && clip->trackId == trackId && clip->startFrame == start && clip->durationFrames == length;
}

// What each frame of each track shows: source path and source frame.
using Picture = std::map<std::pair<int, int>, std::pair<std::string, int>>;

Picture pictureOf(const TimelineModel& model) {
    Picture picture;
    for (const TimelineClip& clip : model.clips()) {
        for (int frame = 0; frame < clip.durationFrames; ++frame) {
            require(picture.try_emplace({clip.trackId, clip.startFrame + frame}, clip.sourcePath, clip.sourceStartFrame + frame).second,
                    text("Two clips on one place."));
        }
    }
    return picture;
}

void selection() {
    TimelineModel model;
    const int v1 = idAt(model, Video, 1);
    const int v2 = idAt(model, Video, 2);
    const int a = add(model, "a.mov", v1, 0, 10);
    const int b = add(model, "b.mov", v1, 20, 10);
    const int c = add(model, "c.mov", v2, 5, 30);
    require(model.selection() == std::vector<int>{c} && model.selectedClip()->id == c, text("A new clip is selected alone."));
    model.setSelection({c, a, a, 999}, a);
    require(model.selection() == std::vector<int>({a, c}) && model.selectedClip()->id == a && !model.isSelected(b), text("Sorted, known, once each."));
    model.toggleSelected(b);
    require(model.selection().size() == 3 && model.selectedClip()->id == b, text("The clip added is the primary."));
    model.toggleSelected(b);
    require(model.selection().size() == 2 && model.selectedClip(), text("Taken away, one of the others is the primary."));
    require(model.clipsWithin(9, 20, {v1, v2}) == std::vector<int>({a, c}) && model.clipsWithin(10, 20, {v1}).empty(),
            text("A range ends before its last frame."));
    require(model.removeSelection() && model.clips().size() == 1 && model.selection().empty() && !model.selectedClip(), text("All of them go."));
    model.selectClip(b);
    model.setTrackSwitch(v1, TrackSwitch::Locked, true);
    require(!model.removeSelection() && model.clips().size() == 1, text("Not from a locked track."));
}

void moving() {
    TimelineModel model;
    const int v1 = idAt(model, Video, 1);
    const int v2 = idAt(model, Video, 2);
    const int v3 = idAt(model, Video, 3);
    const int a1 = idAt(model, Audio, 1);
    const int a = add(model, "a.mov", v1, 0, 10);
    const int b = add(model, "b.mov", v1, 10, 10);
    const int c = add(model, "c.mov", v2, 5, 10);
    const int sound = add(model, "s.wav", a1, 0, 20);
    const int wall = add(model, "w.mov", v1, 40, 10);
    const std::vector<int> group{a, b, c, sound};
    require(model.moveClips(group, {7, Video, 0}) && lies(model, a, v1, 7, 10) && lies(model, b, v1, 17, 10) && lies(model, sound, a1, 7, 20),
            text("They may move into the room they leave themselves."));
    require(!model.canMoveClips(group, {20, Video, 0}) && !model.moveClips(group, {20, Video, 0}) && lies(model, a, v1, 7, 10),
            text("All of them or none."));
    require(model.moveClips(group, {20, Video, 1}) && lies(model, a, v2, 27, 10) && lies(model, c, v3, 32, 10) && lies(model, sound, a1, 27, 20),
            text("Tracks up; the sound stays on its track."));
    require(!model.moveClips(group, {-28, Video, 0}) && !model.moveClips(group, {0, Video, -2}), text("Not before the start, not off the tracks."));
    model.setTrackSwitch(a1, TrackSwitch::Locked, true);
    require(!model.moveClips(group, {1, Video, 0}) && lies(model, wall, v1, 40, 10), text("Not from a locked track."));

    TimelineModel linked;
    const int picture = add(linked, "m.mov", v1, 0, 30);
    const int tone = add(linked, "m.mov", a1, 0, 30);
    require(linked.linkClips(picture, tone), text("Linked"));
    linked.selectClip(picture);
    const int right = linked.splitSelectedAt(10);
    linked.selectClip(tone);
    const int toneRight = linked.splitSelectedAt(10);
    require(linked.withLinked({picture}) == std::vector<int>({picture, tone}) && linked.withLinked({right}) == std::vector<int>({right, toneRight}),
            text("Only the part that shows the same time comes along."));
}

void pasting() {
    TimelineModel model;
    const int v1 = idAt(model, Video, 1);
    const int v2 = idAt(model, Video, 2);
    const int a1 = idAt(model, Audio, 1);
    const int a = add(model, "a.mov", v1, 100, 10, 50);
    const int s = add(model, "a.mov", a1, 100, 10, 50);
    model.linkClips(a, s);
    const int b = add(model, "b.mov", v2, 105, 20);
    const int long1 = add(model, "long.mov", v1, 200, 100);
    model.setClipFades(long1, 5, 6);
    const ClipSet set = copyClips(model, {a, s, b});
    require(set.clips.size() == 3 && set.frames() == 25 && set.tracks.size() == 3, text("Three clips on three tracks."));
    const EditResult over = model.pasteClips(set, SourceEdit::Overwrite, 230);
    require(over.problem == EditProblem::None && over.endFrame == 255 && model.selection().size() == 3 && model.selectedClip()->sourcePath == "a.mov",
            text("The copies are selected, the first one is the primary."));
    const TimelineClip* middle = model.clipAtFrame(235, v1);
    const TimelineClip* tail = model.clipAtFrame(260, v1);
    const TimelineClip* head = model.clipAtFrame(210, v1);
    require(middle && middle->sourceStartFrame == 50 && head && head->id == long1 && head->durationFrames == 30 && head->fadeInFrames == 5 &&
                head->fadeOutFrames == 0 && tail && tail->startFrame == 240 && tail->sourceStartFrame == 40 && tail->fadeOutFrames == 6 &&
                tail->fadeInFrames == 0,
            text("The clip below keeps what is not covered, with the fade of its end."));
    const TimelineClip* sound = model.clipAtFrame(235, a1);
    require(sound && sound->linkGroupId == middle->linkGroupId && sound->linkGroupId != model.clipById(a)->linkGroupId, text("Linked with each other, not with the originals."));

    const int total = model.totalFrames();
    const EditResult insert = model.pasteClips(set, SourceEdit::Insert, 100);
    require(insert.shift.from == 100 && insert.shift.distance == 25 && model.totalFrames() == total + 25 && model.clipById(a)->startFrame == 125,
            text("Insert moves what follows."));
    model.setTrackSwitch(v2, TrackSwitch::Locked, true);
    const std::size_t count = model.clips().size();
    require(model.pasteClips(set, SourceEdit::Overwrite, 0).problem == EditProblem::TrackLocked && model.clips().size() == count, text("A locked track takes nothing."));

    TimelineModel other;
    TimelineTracks tracks(2);
    tracks[0].id = 1;
    tracks[1].id = 2;
    tracks[1].type = Audio;
    other.setTracks(tracks);
    other.setFrameRate(FrameRate(48, 1));
    require(other.pasteClips(set, SourceEdit::Overwrite, 10).problem == EditProblem::None && other.trackCount(Video) == 2, text("A missing track is made."));
    require(other.totalFrames() == 60 && other.clipAtFrame(10, other.trackAt(Video, 0)->id)->sourceStartFrame == 100, text("Counted in frames of the other rate."));

    // A transition comes along only with its other clip.
    TimelineModel cut;
    const int one = add(cut, "1.mov", v1, 0, 50, 20);
    const int two = add(cut, "2.mov", v1, 50, 50, 20);
    cut.setClipTransition(two, TransitionKind::CrossDissolve, 10);
    require(copyClips(cut, {one, two}).clips[1].transitionFrames == 10 && copyClips(cut, {two}).clips[0].transitionFrames == 0, text("Transitions of copies"));
    cut.pasteClips(copyClips(cut, {one}), SourceEdit::Overwrite, 0);
    require(cut.clipById(two)->transitionFrames == 0, text("A new neighbour: no transition to it."));
}

void attributes() {
    TimelineModel model;
    const int v1 = idAt(model, Video, 1);
    const int a1 = idAt(model, Audio, 1);
    const int from = add(model, "a.mov", v1, 0, 50);
    const int fromSound = add(model, "a.wav", a1, 0, 50);
    const int to = add(model, "b.mov", v1, 50, 20);
    const int toSound = add(model, "b.wav", a1, 50, 20);
    EffectInstance look = ClipLook::blank(true);
    look.values[ClipLook::Opacity] = 40.0F;
    EffectInstance volume = ClipLook::blank(false);
    volume.values[ClipLook::Volume] = -6.0F;
    ColorGrade grade;
    grade.enabled = false;
    model.setClipLook(from, std::make_shared<const EffectInstance>(look));
    model.setClipLook(fromSound, std::make_shared<const EffectInstance>(volume));
    model.setClipGrade(from, std::make_shared<const ColorGrade>(grade));
    model.setClipFades(from, 30, 5);
    const ClipSet copied = copyClips(model, {from, fromSound});
    ClipAttributes noLook;
    noLook.look = false;
    require(model.pasteAttributes({to}, copied, noLook) == 1 && !model.clipById(to)->look && *model.clipById(to)->grade == grade, text("Only what was asked for."));
    require(model.clipById(to)->fadeInFrames == 20 && model.clipById(to)->fadeOutFrames == 0, text("Fades no longer than the clip."));
    require(model.pasteAttributes({to, toSound}, copied, {}) == 2 && *model.clipById(to)->look == look && *model.clipById(toSound)->look == volume,
            text("Pictures take them from the picture, sounds from the sound."));
    require(model.pasteAttributes({toSound}, copyClips(model, {from}), {}) == 0, text("A picture has nothing for a sound."));
}

void clipboardText() {
    TimelineModel model;
    const int v1 = idAt(model, Video, 1);
    const int a = add(model, "C:/ä ö.mov", v1, 10, 40, 7);
    ColorGrade grade;
    grade.enabled = false;
    model.setClipGrade(a, std::make_shared<const ColorGrade>(grade));
    model.setClipMarkers(a, {{12, 3, ClipMarkerKind::Note, "note"}});
    ClipSet set = copyClips(model, {a});
    set.project = 5;
    ClipboardData own(set);
    require(ClipboardData::read(&own).project == 5 && ClipboardData::read(&own).clips[0].grade == set.clips[0].grade, text("Within the program nothing is copied."));
    QMimeData foreign;
    foreign.setData(QLatin1String(ClipboardData::MimeType), own.data(QLatin1String(ClipboardData::MimeType)));
    const ClipSet read = ClipboardData::read(&foreign);
    require(read.project == 0 && read.clips.size() == 1 && read.clips[0].sourcePath == "C:/ä ö.mov" && read.clips[0].sourceStartFrame == 7 &&
                *read.clips[0].grade == grade && read.clips[0].markers == set.clips[0].markers,
            text("The text form brings back the clip."));
    // What does not fit together is refused as a whole.
    for (const char* broken : {"", "{", "[]", R"({"rate":"24/1","tracks":[],"clips":[{"source":"a","trackId":0,"startFrame":0,"durationFrames":5}]})",
                               R"({"rate":"24/1","tracks":[{"video":true,"position":0},{"video":true,"position":0}],"clips":[{"source":"a","trackId":0,"startFrame":0,"durationFrames":5}]})",
                               R"({"rate":"24/1","tracks":[{"video":true,"position":0}],"clips":[{"source":"a","trackId":0,"startFrame":0,"durationFrames":5},{"source":"a","trackId":0,"startFrame":4,"durationFrames":5}]})",
                               R"({"rate":"24/1","tracks":[{"video":true,"position":0}],"clips":[{"source":"a","trackId":0,"startFrame":2147483647,"durationFrames":5}]})"}) {
        foreign.setData(QLatin1String(ClipboardData::MimeType), broken);
        check(ClipboardData::read(&foreign).empty(), text("Taken as clips: %1").arg(text(broken)));
    }
}

// Edits of whole groups against the picture frame by frame.
void randomEdits() {
    std::mt19937 random(20261225);
    const auto pick = [&random](int count) { return static_cast<int>(random() % static_cast<unsigned>(count)); };
    int moves = 0;
    int pastes = 0;
    for (int round = 0; round < 60; ++round) {
        TimelineModel model;
        TimelineHistory history;
        const auto mix = std::make_shared<const AudioMix>();
        for (int each = 0; each < 40; ++each) {
            const TimelineTrack& track = model.tracks()[static_cast<std::size_t>(pick(8))];
            if (const int id = model.addClip("s" + std::to_string(each), track.id, pick(300), 1 + pick(40)); id > 0) {
                model.setClipSourceStartFrame(id, pick(50));
            }
        }
        history.reset(model, mix);
        for (int step = 0; step < 25; ++step) {
            std::vector<int> ids;
            const int share = pick(2) == 0 ? 4 : 16;
            for (const TimelineClip& clip : model.clips()) {
                if (pick(share) == 0) {
                    ids.push_back(clip.id);
                }
            }
            std::sort(ids.begin(), ids.end());
            const Picture before = pictureOf(model);
            const TimelineModel old = model;
            Picture expected = before;
            if (pick(2) == 0) {
                const ClipsMove move{pick(61) - 30, pick(2) == 0 ? Video : Audio, pick(3) - 1};
                bool possible = !ids.empty();
                Picture moved = before;
                for (const int id : ids) {
                    const TimelineClip& clip = *model.clipById(id);
                    for (int frame = clip.startFrame; frame < clip.endFrame(); ++frame) {
                        moved.erase({clip.trackId, frame});
                    }
                }
                for (const int id : ids) {
                    const TimelineClip& clip = *model.clipById(id);
                    const TimelineTrack* track = model.trackById(clip.trackId);
                    track = track->type == move.type ? model.trackAt(track->type, model.trackPosition(track->id) + move.trackSteps) : track;
                    possible = possible && track && clip.startFrame + move.distance >= 0;
                    for (int frame = 0; possible && frame < clip.durationFrames; ++frame) {
                        possible = moved.try_emplace({track->id, clip.startFrame + move.distance + frame}, clip.sourcePath, clip.sourceStartFrame + frame).second;
                    }
                }
                require(model.moveClips(ids, move) == possible, text("Another answer whether the clips can move."));
                expected = possible ? moved : before;
                moves += possible ? 1 : 0;
            } else if (!ids.empty()) {
                const ClipSet set = copyClips(model, ids);
                const int at = pick(350);
                const bool insert = pick(2) == 0;
                const int length = set.frames();
                if (insert) {
                    expected.clear();
                    for (const auto& [place, shown] : before) {
                        expected[{place.first, place.second < at ? place.second : place.second + length}] = shown;
                    }
                }
                for (const TimelineClip& clip : set.clips) {
                    const ClipSet::Track& track = set.tracks[static_cast<std::size_t>(clip.trackId)];
                    for (int frame = 0; frame < clip.durationFrames; ++frame) {
                        expected[{model.trackAt(track.type, track.position)->id, at + clip.startFrame + frame}] = {clip.sourcePath, clip.sourceStartFrame + frame};
                    }
                }
                require(model.pasteClips(set, insert ? SourceEdit::Insert : SourceEdit::Overwrite, at).problem == EditProblem::None, text("Pasting failed."));
                ++pastes;
            }
            require(pictureOf(model) == expected, text("Another picture than frame by frame (round %1, step %2).").arg(round).arg(step));
            // Undo and redo of the whole group.
            if (history.record(model, mix, {text("Edit"), false, (round * 100 + step) * 5000LL, -1})) {
                const TimelineHistory::Command* undo = history.undo();
                model.apply(undo->timeline, false);
                require(pictureOf(model) == before && model.clips().size() == old.clips().size(), text("Undo leaves something behind."));
                model.apply(history.redo()->timeline, true);
                require(pictureOf(model) == expected, text("Redo makes something else."));
            }
        }
    }
    std::printf("random: %d group moves and %d pastes as frame by frame\n", moves, pastes);
}

// --- The widget -------------------------------------------------------------

struct App {
    TimelineWidget timeline;
    QWidget* canvas = nullptr;
    QString said;

    App() {
        QImage picture(16, 16, QImage::Format_RGB32);
        picture.fill(Qt::red);
        timeline.registerImageMedia(text("a.png"), picture);
        timeline.setStatusHandler([this](const QString& message) { said = message; });
        timeline.resize(1200, 700);
        timeline.show();
        timeline.setZoom(4.0);
        canvas = timeline.findChild<QWidget*>(text("timelineCanvas"));
        QApplication::processEvents();
    }
    const TimelineModel& model() const { return timeline.timeline(); }
    // Clips of 20 frames: track, start.
    void load(const std::vector<std::pair<int, int>>& places) {
        QJsonArray clips;
        for (const auto& [track, start] : places) {
            clips.append(QJsonObject{{text("source"), text("a.png")}, {text("trackId"), track}, {text("startFrame"), start}, {text("durationFrames"), 20}});
        }
        QString error;
        require(timeline.loadClips(clips, &error), error);
        QApplication::processEvents();
    }
    QPoint at(int trackId, double frame) const {
        const VisualRowMap& rows = timeline.rowMap();
        int row = 0;
        while (model().tracks()[static_cast<std::size_t>(rows.trackIndexOf(row))].id != trackId) {
            ++row;
        }
        return {142 + static_cast<int>(frame * timeline.zoom()), 36 + rows.topOf(row) + rows.heightOf(row) / 2};
    }
    void click(QPoint point, Qt::KeyboardModifiers keys = {}) {
        QTest::mouseClick(canvas, Qt::LeftButton, keys, point);
        QApplication::processEvents();
    }
    void drag(QPoint from, QPoint to, Qt::KeyboardModifiers keys = {}, bool release = true) {
        const auto send = [&](QEvent::Type type, QPoint point, Qt::MouseButton button, Qt::MouseButtons buttons) {
            QMouseEvent event(type, point, canvas->mapToGlobal(point), button, buttons, keys);
            QApplication::sendEvent(canvas, &event);
        };
        send(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
        for (int step = 1; step <= 5; ++step) {
            send(QEvent::MouseMove, from + (to - from) * step / 5, Qt::NoButton, Qt::LeftButton);
        }
        if (release) {
            send(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
        }
        QApplication::processEvents();
    }
    std::size_t selected() const { return model().selection().size(); }
    std::vector<int> starts() const {
        std::vector<int> result;
        for (const TimelineClip& clip : model().clips()) {
            result.push_back(clip.startFrame);
        }
        return result;
    }
};

void byMouse() {
    App app;
    app.load({{1, 10}, {1, 40}, {2, 40}, {1, 80}, {2, 120}});
    const auto id = [&app](std::size_t index) { return app.model().clips()[index].id; };
    app.click(app.at(1, 20));
    require(app.model().selection() == std::vector<int>{id(0)}, text("A click selects one clip."));
    app.click(app.at(1, 50), Qt::ControlModifier);
    require(app.selected() == 2 && app.model().selectedClip()->id == id(1), text("Ctrl adds one."));
    app.click(app.at(1, 50), Qt::ControlModifier);
    require(app.model().selection() == std::vector<int>{id(0)}, text("Ctrl again takes it away."));
    app.click(app.at(2, 50), Qt::ShiftModifier);
    require(app.model().selection() == std::vector<int>({id(0), id(1), id(2)}), text("Shift: everything between the two."));
    app.timeline.seekToFrame(130);
    require(app.selected() == 3, text("The playhead leaves several selected clips alone."));

    // One of them is dragged: all of them move, as one step of undo.
    app.timeline.clearHistory();
    app.drag(app.at(1, 50), app.at(1, 54), Qt::AltModifier);
    require(app.starts() == std::vector<int>({14, 44, 44, 80, 120}) && app.selected() == 3, text("The group moves together."));
    app.timeline.undo();
    require(app.starts() == std::vector<int>({10, 40, 40, 80, 120}) && app.timeline.history().size() == 0, text("One undo step."));
    app.drag(app.at(1, 50), app.at(1, 80), Qt::AltModifier);
    require(app.starts()[3] == 80 && app.starts()[1] - app.starts()[0] == 30, text("Nothing is run over."));
    app.load({{1, 10}, {1, 40}, {2, 40}, {1, 80}, {2, 120}});

    // A click without a drag leaves one.
    app.click(app.at(1, 20));
    app.click(app.at(1, 50), Qt::ControlModifier);
    app.click(app.at(1, 20));
    require(app.model().selection() == std::vector<int>{id(0)}, text("A plain click on one of them selects it alone."));

    // Beside the clips: a frame; the click puts the playhead there.
    app.drag(app.at(3, 5), app.at(1, 65));
    require(app.selected() == 0 || app.model().playheadFrame() == 5, text("The playhead goes to the press."));
    const std::vector<int> inBand = app.model().selection();
    require(inBand == std::vector<int>({id(0), id(1), id(2)}), text("The frame selects what it touches."));
    app.drag(app.at(3, 75), app.at(1, 90), Qt::ShiftModifier);
    require(app.selected() == 4 && app.model().playheadFrame() == 5, text("With Shift it adds and leaves the playhead."));
    app.drag(app.at(3, 115), app.at(2, 130), Qt::ShiftModifier, false);
    require(app.selected() == 5, text("Shown while it is drawn."));
    QTest::keyClick(app.canvas, Qt::Key_Escape);
    require(app.selected() == 4, text("Escape takes the frame back."));
    QTest::mouseRelease(app.canvas, Qt::LeftButton, Qt::NoModifier, app.at(3, 130));

    app.timeline.selectAllClips();
    require(app.selected() == 5, text("Select all"));
    app.timeline.selectClips({});
    app.timeline.seekToFrame(60);
    app.timeline.selectForward();
    require(app.model().selection() == std::vector<int>({id(3), id(4)}), text("From the playhead on"));
    app.timeline.removeSelection();
    require(app.model().clips().size() == 3, text("Both are gone."));
    app.timeline.undo();
    require(app.model().clips().size() == 5, text("And back with one undo."));
}

void byKeys() {
    App app;
    app.load({{1, 0}, {2, 10}});
    const auto id = [&app](std::size_t index) { return app.model().clips()[index].id; };
    QApplication::clipboard()->clear();
    require(!app.timeline.pasteClips(SourceEdit::Overwrite) && !app.said.isEmpty(), text("Nothing to paste is said."));
    app.timeline.selectAllClips();
    app.timeline.copySelection();
    app.timeline.seekToFrame(0);
    app.timeline.selectClips({});
    app.timeline.clearHistory();
    require(app.timeline.pasteClips(SourceEdit::Insert) && app.starts() == std::vector<int>({30, 40, 0, 10}) && app.selected() == 2 &&
                app.model().playheadFrame() == 30,
            text("Paste insert at the playhead, which goes on behind it."));
    app.timeline.undo();
    require(app.starts() == std::vector<int>({0, 10}) && app.model().playheadFrame() == 0, text("One step back"));
    app.timeline.seekToFrame(app.timeline.totalFrames());
    require(app.timeline.pasteClips(SourceEdit::Overwrite) && app.timeline.pasteClips(SourceEdit::Overwrite), text("Twice in a row"));
    require(app.model().clips().size() == 6 && app.starts()[4] == app.starts()[2] + 30, text("The second one lies behind the first."));

    app.load({{1, 0}, {2, 10}, {1, 25}});
    app.timeline.selectClips({id(0), id(1)});
    app.timeline.duplicateSelection();
    require(app.model().clips().size() == 6 && app.model().totalFrames() == 75, text("Duplicates make room, a clip across that place is cut."));
    app.load({{1, 0}, {1, 100}});
    app.timeline.selectClips({id(0)});
    app.timeline.duplicateSelection();
    require(app.starts() == std::vector<int>({0, 100, 20}), text("Where there is room nothing moves."));
    app.timeline.cutSelection();
    require(app.model().clips().size() == 2 && ClipboardData::read(QApplication::clipboard()->mimeData()).clips.size() == 1, text("Cut"));
}

// --- Cost -------------------------------------------------------------------

template <typename Work>
double milliseconds(int count, const Work& work) {
    QElapsedTimer clock;
    clock.start();
    for (int index = 0; index < count; ++index) {
        work(index);
    }
    return static_cast<double>(clock.nsecsElapsed()) / 1.0e6 / count;
}

void cost() {
    constexpr int Count = 10000;
    TimelineModel model;
    std::vector<TimelineClip> clips;
    for (int index = 0; index < Count; ++index) {
        TimelineClip clip;
        clip.id = index + 1;
        clip.sourcePath = "C:/media/clip" + std::to_string(index % 200) + ".mov";
        clip.trackId = 1 + index % 8;
        clip.startFrame = index / 8 * 50;
        clip.durationFrames = 40;
        clip.linkGroupId = 1 + index / 2;
        clips.push_back(clip);
    }
    model = TimelineModel::of(clips);
    (void)model.lanes();
    std::vector<int> all;
    for (const TimelineClip& clip : model.clips()) {
        all.push_back(clip.id);
    }
    const double check1 = milliseconds(20, [&](int) { require(model.canMoveClips(all, {5, Video, 0}), text("Room")); });
    const double move = milliseconds(20, [&](int index) { require(model.moveClips(all, {index % 2 == 0 ? 5 : -5, Video, 0}), text("Room")); });
    const double linked = milliseconds(20, [&](int) { (void)model.withLinked(all); });
    ClipSet set;
    const double copy = milliseconds(20, [&](int) { set = copyClips(model, all); });
    double paste = 0.0;
    for (int index = 0; index < 5; ++index) {
        TimelineModel target = model;
        (void)target.lanes();
        paste += milliseconds(1, [&](int) { target.pasteClips(set, SourceEdit::Overwrite, 25); }) / 5.0;
    }
    std::printf("10000 clips: check a move %.2f ms, move %.2f ms, linked ones %.2f ms, copy %.2f ms, paste over 10000 others %.2f ms, %zu KB per copy\n",
                check1, move, linked, copy, paste, set.clips.size() * sizeof(TimelineClip) / 1024);
    check(check1 < 10.0 && move < 16.0 && linked < 16.0 && copy < 30.0 && paste < 100.0, text("Edits of a large selection are slow."));

    // Dragging a frame and the group on the screen.
    App app;
    std::vector<std::pair<int, int>> places;
    for (int index = 0; index < Count; ++index) {
        places.emplace_back(1 + index % 4, index / 4 * 25);
    }
    app.load(places);
    app.timeline.zoomToFit();
    const auto steps = [&](QPoint from, QPoint to, int trackSpread) {
        std::vector<double> times;
        const auto send = [&](QEvent::Type type, QPoint point, Qt::MouseButton button, Qt::MouseButtons buttons) {
            QMouseEvent event(type, point, app.canvas->mapToGlobal(point), button, buttons, Qt::AltModifier);
            QApplication::sendEvent(app.canvas, &event);
        };
        send(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
        for (int step = 1; step <= 100; ++step) {
            const QPoint point = from + (to - from) * step / 100 + QPoint(0, trackSpread * (step % 2));
            times.push_back(milliseconds(1, [&](int) {
                send(QEvent::MouseMove, point, Qt::NoButton, Qt::LeftButton);
                app.canvas->repaint();
            }));
        }
        send(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
        std::sort(times.begin(), times.end());
        return std::pair(times[50], times[97]);
    };
    const int below = app.canvas->height() - 4;
    const auto [band, bandWorst] = steps(QPoint(150, below), QPoint(app.canvas->width() - 5, 60), 0);
    const std::size_t inBand = app.selected();
    require(inBand > 9000, text("Only %1 clips in the frame.").arg(inBand));
    app.timeline.selectAllClips();
    const int firstBefore = app.starts().front();
    app.timeline.setZoom(4.0);
    app.timeline.seekToFrame(0);
    const auto [group, groupWorst] = steps(app.at(1, 10), app.at(1, 210), 0);
    require(app.starts().front() == firstBefore + 200, text("The group moved by %1.").arg(app.starts().front() - firstBefore));
    std::printf("%zu clips by mouse: frame %.2f ms (97 %%: %.2f), drag of all %.2f ms (97 %%: %.2f) per mouse move with painting\n", inBand, band, bandWorst, group, groupWorst);
    check(band < 16.0 && group < 16.0, text("Dragging many clips is slower than the screen."));
}

} // namespace

int main(int argc, char* argv[]) {
    QApplication application(argc, argv);
    selection();
    moving();
    pasting();
    attributes();
    clipboardText();
    randomEdits();
    byMouse();
    byKeys();
    cost();
    return fxtest::finish("clip_selection_tests");
}
