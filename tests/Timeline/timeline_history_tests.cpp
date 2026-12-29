// Undo and redo (TimelineHistory): every kind of edit and long random runs of
// them come back exactly, in both directions; what is one step and what is
// not; the limits; what an edit costs with thousands of clips.

#include "App/Timeline/TimelineHistory.h"

#include "backend/Effects/Grading/ColorGrade.h"
#include "backend/Effects/Stack/EffectStack.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message);
        std::exit(1);
    }
}

using Mix = TimelineHistory::Mix;

// Everything undo has to bring back, compared field by field.
struct State {
    std::vector<TimelineClip> clips;
    std::vector<ClipMarker> markers;
    TimelineMarks marks;
    AudioMix mix;
};

bool same(const TimelineClip& a, const TimelineClip& b) {
    return a.id == b.id && a.sourcePath == b.sourcePath && a.trackId == b.trackId && a.startFrame == b.startFrame &&
           a.durationFrames == b.durationFrames && a.sourceStartFrame == b.sourceStartFrame &&
           a.linkGroupId == b.linkGroupId && a.sourceFrameCount == b.sourceFrameCount && a.effects == b.effects &&
           a.grade == b.grade && a.transition == b.transition && a.transitionFrames == b.transitionFrames &&
           a.fadeInFrames == b.fadeInFrames && a.fadeOutFrames == b.fadeOutFrames && a.markers == b.markers;
}

bool same(const State& a, const State& b) {
    return std::equal(a.clips.begin(), a.clips.end(), b.clips.begin(), b.clips.end(),
                      [](const TimelineClip& x, const TimelineClip& y) { return same(x, y); }) &&
           a.markers == b.markers && a.marks == b.marks && a.mix == b.mix;
}

// The timeline as the widget runs it: model, mix and history.
struct Session {
    TimelineModel model;
    Mix mix = std::make_shared<const AudioMix>();
    TimelineHistory history;
    std::int64_t now = 0;

    Session() { history.reset(model, mix); }

    State state() const { return {model.clips(), model.markers(), model.marks(), *mix}; }
    bool record(const char* label = "Edit", bool merges = false, int pause = 5000) {
        now += pause;
        return history.record(model, mix, {QString::fromLatin1(label), merges, now});
    }
    bool step(bool forward) {
        const TimelineHistory::Command* command = forward ? history.redo() : history.undo();
        if (command) {
            model.apply(command->timeline, forward);
            if (command->mixAfter) {
                mix = forward ? command->mixAfter : command->mixBefore;
            }
        }
        return command != nullptr;
    }
    void editStrip(int track, const std::function<void(AudioTrackMix&)>& change) {
        AudioMix next = *mix;
        AudioTrackMix strip = next.track(track);
        change(strip);
        next.setTrack(track, strip);
        mix = std::make_shared<const AudioMix>(next);
    }
};

int add(TimelineModel& model, const char* path, int track, int start, int duration, int sourceStart = 100) {
    const int id = model.addClip(path, track, start, duration);
    model.setClipSourceStartFrame(id, sourceStart);
    model.setClipSource(id, FrameRate(24, 1), 400);
    return id;
}

SourceRange source(int start, int duration, bool audio) {
    SourceRange range;
    range.path = "new.mov";
    range.rate = FrameRate(24, 1);
    range.frameCount = 300;
    range.start = start;
    range.duration = duration;
    range.playhead = start;
    range.audio = audio;
    return range;
}

// Every trim and three-point edit is one command with the exact way back,
// timeline markers and audio keys included.
void testEveryEdit() {
    const auto fresh = [] {
        auto session = std::make_unique<Session>();
        const int a = add(session->model, "a.mov", 1, 0, 50);
        const int b = add(session->model, "b.mov", 1, 50, 50);
        add(session->model, "c.mov", 1, 100, 50);
        add(session->model, "d.wav", 5, 100, 80);
        session->model.linkClips(a, b);
        session->model.setMarkers({{20, 1, ClipMarkerKind::Note, "early"}, {120, 5, ClipMarkerKind::Note, "late"}});
        session->editStrip(5, [](AudioTrackMix& strip) {
            strip.moveInRoom(70, {-1.0F, 1.0F, 0.0F, 0.1F}, true);
            strip.moveInRoom(130, {1.0F, 1.0F, 1.0F, 0.1F}, true);
        });
        session->history.reset(session->model, session->mix);
        return session;
    };
    for (const TrimTool tool : {TrimTool::Ripple, TrimTool::Roll, TrimTool::Slip, TrimTool::Slide}) {
        const auto session = fresh();
        const State before = session->state();
        auto trim = session->model.beginTrim(tool, before.clips[1].id, false, false);
        require(trim.has_value(), "the trim begins");
        for (int distance = 1; distance <= 12; ++distance) {
            session->model.applyTrim(*trim, distance); // the preview
        }
        for (const TrackShift& each : trim->shifts()) {
            session->editStrip(each.trackId, [&](AudioTrackMix& strip) { strip.shiftKeys(each.shift.from, each.shift.distance); });
        }
        require(session->history.size() == 0 && session->record() && session->history.size() == 1,
                "a whole drag is one command");
        const State after = session->state();
        require(!same(before, after), "the trim did something");
        if (tool == TrimTool::Ripple) {
            require(after.markers[0].sourceFrame == 20 && after.markers[1].sourceFrame == 132,
                    "Ripple takes the markers behind the cut along");
            require(after.mix.track(5).keyFrames(AudioTrackMix::Keys::Room) == std::vector<std::int64_t>{70, 142},
                    "Ripple takes the audio keys behind the cut along");
        }
        require(session->step(false) && same(session->state(), before), "undo of a trim");
        require(session->step(true) && same(session->state(), after), "redo of a trim");
        require(!session->step(true), "nothing more to redo");
    }
    for (const SourceEdit edit : {SourceEdit::Insert, SourceEdit::Overwrite, SourceEdit::Replace}) {
        const auto session = fresh();
        const State before = session->state();
        const EditResult result = session->model.placeSource(edit, source(40, 30, true), {0, 0}, 75);
        require(result.problem == EditProblem::None, "the edit is possible");
        if (result.shift.distance != 0) {
            session->editStrip(5, [&](AudioTrackMix& strip) { strip.shiftKeys(result.shift.from, result.shift.distance); });
        }
        session->record();
        const State after = session->state();
        if (edit == SourceEdit::Insert) {
            require(after.markers[1].sourceFrame == 150 &&
                        after.mix.track(5).keyFrames(AudioTrackMix::Keys::Room) == std::vector<std::int64_t>{70, 160},
                    "Insert takes markers and keys along");
        }
        require(session->step(false) && same(session->state(), before), "undo of a source edit");
        require(session->step(true) && same(session->state(), after), "redo of a source edit");
    }

    // A drag that is given up leaves nothing.
    const auto session = fresh();
    const State before = session->state();
    session->model.moveClip(before.clips[2].id, 2, 300);
    session->model.trimLeft(before.clips[0].id, 10);
    session->model.apply(session->history.pending(session->model), false);
    require(same(session->state(), before) && !session->record(), "a cancelled drag leaves no trace");
}

// Hundreds of edits of all kinds; every state on the way comes back, whichever
// way and as often as one goes.
void testRandomEdits() {
    std::mt19937 random(11);
    const auto pick = [&](int below) { return static_cast<int>(random() % static_cast<unsigned>(below)); };
    auto effects = std::make_shared<EffectStack>();
    effects->append(QStringLiteral("blur.gaussian"));
    for (int run = 0; run < 40; ++run) {
        Session session;
        std::vector<State> states{session.state()};
        std::size_t at = 0;
        for (int step = 0; step < 120; ++step) {
            TimelineModel& model = session.model;
            const int id = model.clips().empty() ? -1
                : model.clips()[static_cast<std::size_t>(pick(static_cast<int>(model.clips().size())))].id;
            const int kind = pick(12);
            if (kind < 4 || id < 0) {
                const EditResult result = model.placeSource(static_cast<SourceEdit>(pick(3)), source(pick(200), 1 + pick(60), pick(2) == 0),
                                                            {pick(4), pick(4)}, pick(model.totalFrames() + 1));
                for (int track = 5; track <= 8 && result.shift.distance != 0; ++track) {
                    session.editStrip(track, [&](AudioTrackMix& strip) { strip.shiftKeys(result.shift.from, result.shift.distance); });
                }
            } else if (kind < 7) {
                if (auto trim = model.beginTrim(static_cast<TrimTool>(pick(4)), id, pick(2) == 0, pick(2) == 0)) {
                    model.applyTrim(*trim, pick(200) - 100);
                    model.applyTrim(*trim, pick(200) - 100);
                    for (const TrackShift& each : trim->shifts()) {
                        session.editStrip(each.trackId, [&](AudioTrackMix& strip) { strip.shiftKeys(each.shift.from, each.shift.distance); });
                    }
                }
            } else if (kind == 7) {
                model.moveClip(id, model.clipById(id)->trackId, pick(500));
            } else if (kind == 8) {
                model.selectClip(id);
                pick(2) == 0 ? model.removeSelection() : model.splitSelectedAt(model.clipById(id)->startFrame + 1) >= 0;
            } else if (kind == 9) {
                model.setClipEffects(id, pick(2) == 0 ? effects : nullptr);
                model.setClipFades(id, pick(9), pick(9));
                model.setClipMarkers(id, {{pick(300), 1 + pick(5), ClipMarkerKind::Note, "in the clip"}});
            } else if (kind == 10) {
                std::vector<ClipMarker> markers = model.markers();
                markers.push_back({pick(400), 1, ClipMarkerKind::Note, "timeline"});
                model.setMarkers(std::move(markers));
                model.setInPointFrame(pick(50));
            } else {
                session.editStrip(5 + pick(4), [&](AudioTrackMix& strip) {
                    strip.moveInRoom(pick(400), {static_cast<float>(pick(100)) / 100.0F, 0.0F, 0.0F, 0.0F}, true);
                    strip.gain.toggleKey(pick(400));
                });
            }
            const State now = session.state();
            const bool recorded = session.record();
            require(recorded == !same(now, states[at]), "an edit is recorded exactly when something changed");
            if (recorded) {
                states.resize(++at);
                states.push_back(now);
            }
            if (pick(6) == 0) {
                for (int back = pick(12); back > 0 && session.step(false); --back) {
                    require(same(session.state(), states[--at]), "undo brings back what was there");
                }
                for (int ahead = pick(12); ahead > 0 && session.step(true); --ahead) {
                    require(same(session.state(), states[++at]), "redo does the same again");
                }
            }
        }
        while (session.step(false)) {
            require(same(session.state(), states[--at]), "undo to the start");
        }
        require(at == 0, "every edit was taken back");
        while (session.step(true)) {
            require(same(session.state(), states[++at]), "redo to the end");
        }
        require(at + 1 == states.size(), "every edit was done again");
    }
}

void testSteps() {
    Session session;
    const int clip = add(session.model, "a.mov", 1, 0, 50);
    session.record("Add");
    const auto grade = [&](float value, int pause) {
        auto next = std::make_shared<EffectStack>();
        next->append(QStringLiteral("blur.gaussian"));
        next->setValues(0, {value});
        session.model.setClipEffects(clip, next);
        session.record("Blur", true, pause);
    };
    // A slider is one step, a pause begins the next one.
    for (int index = 1; index <= 20; ++index) {
        grade(static_cast<float>(index), 16);
    }
    require(session.history.size() == 2, "dragging a slider is one step");
    grade(40.0F, 2000);
    require(session.history.size() == 3 && *session.history.undoLabel() == QStringLiteral("Blur"), "a pause begins a new step");
    session.step(false);
    session.step(false);
    require(!session.model.clipById(clip)->effects && *session.history.redoLabel() == QStringLiteral("Blur"),
            "the whole drag is taken back");
    // After undo nothing merges into an old command, and a new edit ends redo.
    grade(7.0F, 1);
    require(session.history.size() == 2 && !session.history.redoLabel(), "a new edit ends the redo branch");

    // The sound: dragging through the room is one step; another strip is not.
    for (int index = 0; index < 30; ++index) {
        const AudioMix before = *session.mix;
        session.editStrip(5, [&](AudioTrackMix& strip) { strip.moveInRoom(10, {static_cast<float>(index) / 30.0F, 0.0F, 0.0F, 0.0F}, true); });
        session.now += 16;
        session.history.recordMix(session.mix, {TimelineHistory::describe(before, *session.mix, session.model), true, session.now});
    }
    require(session.history.size() == 3 && *session.history.undoLabel() == QStringLiteral("Move in Room ") + QString::fromStdString(session.model.trackById(5)->name), "a drag in the room is one step");
    session.step(false);
    require(session.mix->track(5).mode == AudioTrackMode::Stereo && session.mix->track(5).spatial.keyFrames().empty(),
            "undo takes the track out of the room again");

    // Limits.
    for (int index = 0; index < 500; ++index) {
        session.model.setInPointFrame(index % 2);
        session.record("Mark");
    }
    require(session.history.size() <= TimelineHistory::MaximumCommands && session.history.bytes() <= TimelineHistory::MaximumBytes,
            "the history is bounded");
}

void measure() {
    Session session;
    for (int index = 0; index < 5000; ++index) {
        add(session.model, "C:/footage/day 1/camera a/scene 12 take 3.mov", 1 + index % 8, index / 8 * 40, 40);
    }
    session.history.reset(session.model, session.mix);
    using Clock = std::chrono::steady_clock;
    const auto milliseconds = [](Clock::duration time) { return std::chrono::duration<double, std::milli>(time).count(); };
    std::vector<double> records;
    std::vector<double> undos;
    const int first = session.model.clips()[8].id;
    for (int index = 0; index < 60; ++index) {
        // The worst case: everything behind the first cut moves.
        auto trim = session.model.beginTrim(TrimTool::Ripple, first, false, true);
        session.model.applyTrim(*trim, index % 2 == 0 ? 7 : -7);
        const auto begin = Clock::now();
        session.record("Ripple");
        const auto recorded = Clock::now();
        session.step(false);
        const auto undone = Clock::now();
        session.step(true);
        records.push_back(milliseconds(recorded - begin));
        undos.push_back(milliseconds(undone - recorded));
    }
    std::sort(records.begin(), records.end());
    std::sort(undos.begin(), undos.end());
    const double perCommand = static_cast<double>(session.history.bytes()) / static_cast<double>(session.history.size());
    std::printf("5000 clips, all moved: record %.2f ms, undo %.2f ms (median), %.0f KB per command, %zu commands, %.1f MB\n",
                records[30], undos[30], perCommand / 1024.0, session.history.size(),
                static_cast<double>(session.history.bytes()) / 1048576.0);
    require(records[30] < 8.0 && undos[30] < 8.0, "an edit costs less than half a frame");
    // A single clip costs its own size, not that of the timeline.
    session.history.reset(session.model, session.mix);
    session.model.setClipFades(first, 5, 5);
    session.record("Fade");
    require(session.history.bytes() < 2048, "an edit of one clip keeps one clip");
}

} // namespace

int main() {
    testEveryEdit();
    testRandomEdits();
    testSteps();
    measure();
    std::printf("timeline_history_tests passed\n");
    return 0;
}
