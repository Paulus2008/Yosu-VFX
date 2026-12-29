// Edits that touch several clips: insert, overwrite, replace, ripple, roll,
// slip and slide. Each rule on a small timeline, then random edits against
// the invariants of the model, then the cost with many clips.

#include "App/Timeline/TimelineModel.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <tuple>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message);
        std::exit(1);
    }
}

using Place = std::tuple<int, int, int>; // start, duration, source start

Place placeOf(const TimelineModel& model, int id) {
    const TimelineClip* clip = model.clipById(id);
    return clip ? Place{clip->startFrame, clip->durationFrames, clip->sourceStartFrame} : Place{-1, -1, -1};
}

// A clip out of the middle of a source of 400 frames.
int add(TimelineModel& model, const char* path, int track, int start, int duration, int sourceStart = 100) {
    const int id = model.addClip(path, track, start, duration);
    model.setClipSourceStartFrame(id, sourceStart);
    model.setClipSource(id, FrameRate(24, 1), 400);
    return id;
}

SourceRange source(int start, int duration, bool audio = false) {
    SourceRange range;
    range.path = "new.mov";
    range.rate = FrameRate(24, 1);
    range.frameCount = 300;
    range.start = start;
    range.duration = duration;
    range.audio = audio;
    return range;
}

// Clips of one track never overlap; positions, lengths and source ranges
// are valid.
bool consistent(const TimelineModel& model) {
    for (const TimelineClip& clip : model.clips()) {
        if (clip.startFrame < 0 || clip.durationFrames < 1 || clip.sourceStartFrame < 0 ||
            clip.sourceStartFrame + clip.durationFrames > 400) {
            return false;
        }
        for (const TimelineClip& other : model.clips()) {
            if (other.id != clip.id && other.trackId == clip.trackId && other.startFrame < clip.endFrame() &&
                other.endFrame() > clip.startFrame) {
                return false;
            }
        }
    }
    return true;
}

void testInsert() {
    TimelineModel model;
    const int first = add(model, "a.mov", 1, 0, 100);
    const int later = add(model, "b.mov", 1, 100, 50);
    const int sound = add(model, "c.wav", 6, 20, 100);
    const int locked = add(model, "d.mov", 3, 30, 100);
    model.setTrackSwitch(3, TrackSwitch::Locked, true);
    const EditResult result = model.placeSource(SourceEdit::Insert, source(10, 24, true), {0, 0}, 60);
    require(result.problem == EditProblem::None && result.endFrame == 84, "insert");
    require(placeOf(model, first) == Place(0, 60, 100), "the clip under the playhead is cut");
    require(placeOf(model, result.clipId) == Place(60, 24, 10), "the source sits at the playhead");
    require(model.clipAtFrame(84, 1) && placeOf(model, model.clipAtFrame(84, 1)->id) == Place(84, 40, 160),
            "its right half follows");
    require(placeOf(model, later) == Place(124, 50, 100), "later clips move right");
    require(placeOf(model, sound) == Place(20, 40, 100) && model.clipAtFrame(84, 6), "on all unlocked tracks");
    require(placeOf(model, locked) == Place(30, 100, 100), "locked tracks stay");
    const TimelineClip* audio = model.clipAtFrame(60, 5);
    require(audio && audio->linkGroupId > 0 && audio->linkGroupId == model.clipById(result.clipId)->linkGroupId,
            "picture and sound are linked");
    require(model.placeSource(SourceEdit::Insert, source(0, 5), {2, 0}, 0).problem == EditProblem::TrackLocked,
            "not into a locked track");
    require(consistent(model), "insert keeps the timeline valid");
}

void testOverwrite() {
    TimelineModel model;
    const int first = add(model, "a.mov", 1, 0, 50);
    const int inside = add(model, "b.mov", 1, 50, 20);
    const int last = add(model, "c.mov", 1, 70, 50);
    const int other = add(model, "d.mov", 2, 0, 120);
    const int length = model.totalFrames();
    const EditResult result = model.placeSource(SourceEdit::Overwrite, source(0, 60), {0, 0}, 30);
    require(placeOf(model, first) == Place(0, 30, 100) && !model.clipById(inside) &&
                placeOf(model, last) == Place(90, 30, 120) && placeOf(model, result.clipId) == Place(30, 60, 0),
            "overwrite trims and removes what is there");
    require(placeOf(model, other) == Place(0, 120, 100) && model.totalFrames() == length, "nothing moves");
    // In the middle of one clip: both ends stay.
    model.placeSource(SourceEdit::Overwrite, source(0, 10), {1, 0}, 50);
    require(placeOf(model, other) == Place(0, 50, 100) && placeOf(model, model.clipAtFrame(60, 2)->id) == Place(60, 60, 160),
            "overwrite inside a clip");
    require(consistent(model), "overwrite keeps the timeline valid");
}

void testReplace() {
    TimelineModel model;
    const int video = add(model, "a.mov", 1, 20, 50);
    const int audio = add(model, "a.mov", 5, 20, 50);
    require(model.linkClips(video, audio), "link");
    model.setClipFades(video, 5, 5);
    SourceRange range = source(0, 10, true);
    range.playhead = 80;
    require(model.placeSource(SourceEdit::Replace, range, {0, 0}, 40).problem == EditProblem::None, "replace");
    require(placeOf(model, video) == Place(20, 50, 60) && placeOf(model, audio) == Place(20, 50, 60),
            "the source's playhead lands on the timeline's");
    require(model.clipById(video)->sourcePath == "new.mov" && model.clipById(video)->fadeInFrames == 5,
            "other pictures, same clip");
    range.playhead = 10;
    require(model.placeSource(SourceEdit::Replace, range, {0, 0}, 40).problem == EditProblem::SourceTooShort,
            "not enough material before");
    range.playhead = 295;
    require(model.placeSource(SourceEdit::Replace, range, {0, 0}, 40).problem == EditProblem::SourceTooShort,
            "not enough material after");
    require(model.placeSource(SourceEdit::Replace, range, {0, 0}, 100).problem == EditProblem::NoClip, "nothing there");
    require(placeOf(model, video) == Place(20, 50, 60), "a refused edit changes nothing");
}

void testTrims() {
    TimelineModel model;
    const int a = add(model, "a.mov", 1, 0, 50);
    const int b = add(model, "b.mov", 1, 50, 50);
    const int c = add(model, "c.mov", 1, 100, 50);
    const int titles = add(model, "t.mov", 2, 40, 30);
    const int over = add(model, "o.mov", 2, 104, 20);
    const auto reset = [&](TrimSession& session) {
        model.applyTrim(session, 0);
        require(placeOf(model, a) == Place(0, 50, 100) && placeOf(model, b) == Place(50, 50, 100) &&
                    placeOf(model, c) == Place(100, 50, 100) && placeOf(model, over) == Place(104, 20, 100),
                "distance 0 restores everything");
    };

    auto ripple = model.beginTrim(TrimTool::Ripple, b, false, true);
    require(ripple && ripple->outgoing == b && ripple->incoming == c, "ripple the end of B");
    require(model.applyTrim(*ripple, 12) == 12 && placeOf(model, b) == Place(50, 62, 100) &&
                placeOf(model, c) == Place(112, 50, 100) && placeOf(model, over) == Place(116, 20, 100) &&
                placeOf(model, titles) == Place(40, 30, 100),
            "later clips on all tracks follow");
    require(model.applyTrim(*ripple, -1000) == -34 && placeOf(model, over) == Place(70, 20, 100),
            "closing stops at a clip that stays");
    reset(*ripple);

    auto start = model.beginTrim(TrimTool::Ripple, b, true, true);
    require(start && start->outgoing == a && start->incoming == b, "ripple the start of B");
    require(model.applyTrim(*start, 10) == 10 && placeOf(model, b) == Place(50, 40, 110) &&
                placeOf(model, c) == Place(90, 50, 100),
            "the start keeps its place, the rest closes up");
    require(model.applyTrim(*start, -1000) == -100 && placeOf(model, b) == Place(50, 150, 0), "source start is the end");
    reset(*start);

    auto roll = model.beginTrim(TrimTool::Roll, b, true, true);
    require(model.applyTrim(*roll, -7) == -7 && placeOf(model, a) == Place(0, 43, 100) &&
                placeOf(model, b) == Place(43, 57, 93) && placeOf(model, c) == Place(100, 50, 100),
            "roll moves only the cut");
    reset(*roll);
    require(!model.beginTrim(TrimTool::Roll, a, true, true) && !model.beginTrim(TrimTool::Roll, over, false, true),
            "no roll without a neighbour");

    auto slip = model.beginTrim(TrimTool::Slip, b, false, true);
    require(slip && slip->outgoing == b && slip->incoming == b, "slip shows the clip itself");
    require(model.applyTrim(*slip, 20) == 20 && placeOf(model, b) == Place(50, 50, 80), "slip changes only the source");
    require(model.applyTrim(*slip, 1000) == 100 && model.applyTrim(*slip, -1000) == -250, "slip ends with the source");
    reset(*slip);

    auto slide = model.beginTrim(TrimTool::Slide, b, false, true);
    require(slide && slide->outgoing == a && slide->incoming == c, "slide between A and C");
    require(model.applyTrim(*slide, 9) == 9 && placeOf(model, a) == Place(0, 59, 100) &&
                placeOf(model, b) == Place(59, 50, 100) && placeOf(model, c) == Place(109, 41, 109),
            "the neighbours give and take");
    reset(*slide);
    auto free = model.beginTrim(TrimTool::Slide, over, false, true);
    require(model.applyTrim(*free, -1000) == -34, "slide through a gap ends at the next clip");
    model.applyTrim(*free, 0);

    // Linked sound is trimmed with the picture, or left alone.
    TimelineModel linked;
    const int video = add(linked, "a.mov", 1, 0, 50);
    const int audio = add(linked, "a.mov", 5, 0, 50);
    linked.linkClips(video, audio);
    const int video2 = add(linked, "b.mov", 1, 50, 50);
    const int audio2 = add(linked, "b.mov", 5, 50, 50);
    linked.linkClips(video2, audio2);
    auto both = linked.beginTrim(TrimTool::Roll, video2, true, true);
    linked.applyTrim(*both, 5);
    require(placeOf(linked, audio) == Place(0, 55, 100) && placeOf(linked, audio2) == Place(55, 45, 105), "linked roll");
    linked.applyTrim(*both, 0);
    auto alone = linked.beginTrim(TrimTool::Roll, video2, true, false);
    linked.applyTrim(*alone, 5);
    require(placeOf(linked, audio) == Place(0, 50, 100), "unlinked roll");
    linked.applyTrim(*alone, 0);
    linked.setTrackSwitch(1, TrackSwitch::Locked, true);
    require(!linked.beginTrim(TrimTool::Slip, video, false, true), "locked track");
}

void testRandomEdits() {
    std::mt19937 random(7);
    const auto pick = [&](int below) { return static_cast<int>(random() % static_cast<unsigned>(below)); };
    for (int run = 0; run < 60; ++run) {
        TimelineModel model;
        for (int step = 0; step < 60; ++step) {
            if (step > 5 && pick(2) == 0 && !model.clips().empty()) {
                const TimelineClip& clip = model.clips()[static_cast<std::size_t>(pick(static_cast<int>(model.clips().size())))];
                const auto before = model.clips();
                auto session = model.beginTrim(static_cast<TrimTool>(pick(4)), clip.id, pick(2) == 0, pick(2) == 0);
                if (!session) {
                    continue;
                }
                for (int move = 0; move < 4; ++move) {
                    model.applyTrim(*session, pick(400) - 200);
                    require(consistent(model), "a trim broke the timeline");
                }
                if (pick(3) == 0) {
                    model.applyTrim(*session, 0);
                    for (std::size_t index = 0; index < before.size(); ++index) {
                        require(placeOf(model, before[index].id) == Place(before[index].startFrame, before[index].durationFrames,
                                                                          before[index].sourceStartFrame),
                                "a cancelled trim left traces");
                    }
                }
            } else {
                SourceRange range = source(pick(200), 1 + pick(80), pick(2) == 0);
                range.playhead = range.start;
                const int length = model.totalFrames();
                const auto edit = static_cast<SourceEdit>(pick(3));
                const int frame = pick(length + 1);
                const EditResult result = model.placeSource(edit, range, {pick(4), pick(4)}, frame);
                require(consistent(model), "an edit broke the timeline");
                if (edit == SourceEdit::Insert) {
                    require(result.problem == EditProblem::None && model.totalFrames() == length + range.duration,
                            "an insert makes the timeline longer by its length");
                } else {
                    require(model.totalFrames() == std::max(length, edit == SourceEdit::Overwrite ? frame + range.duration : 0),
                            "overwrite and replace keep the length");
                }
            }
        }
    }
}

void measure() {
    TimelineModel model;
    for (int index = 0; index < 4000; ++index) {
        add(model, "a.mov", 1 + index % 8, index / 8 * 40, 40);
    }
    using Clock = std::chrono::steady_clock;
    const auto microseconds = [](Clock::duration time) { return std::chrono::duration<double, std::micro>(time).count(); };
    const auto begin = Clock::now();
    auto session = model.beginTrim(TrimTool::Ripple, model.clips()[8].id, false, true);
    const auto begun = Clock::now();
    for (int move = 0; move < 1000; ++move) {
        model.applyTrim(*session, move % 80);
    }
    const auto end = Clock::now();
    const double perMove = microseconds(end - begun) / 1000.0;
    std::printf("4000 clips: ripple begins in %.0f us, %.1f us per mouse move\n", microseconds(begun - begin), perMove);
    require(perMove < 1000.0, "a trim step takes too long");
}

// Speed and direction: the frames a clip shows and its length.
void testRetime() {
    TimelineModel model;
    const FrameRate rate = model.frameRate();
    const int id = add(model, "a.mov", 1, 0, 100, 40);
    require(model.setClipSource(id, rate, 400), "the source of the clip");
    const auto shown = [&](int frame) {
        const TimelineClip& clip = *model.clipById(id);
        return mapToSourceFrame(clip.sourceTimeAt(frame, rate), rate, FrameRateConversion::Hold, clip.sourceFrameCount).frame;
    };
    const auto length = [&] { return model.clipById(id)->durationFrames; };
    require(shown(0) == 40 && shown(99) == 139, "at its own speed");
    ClipRetime fast;
    fast.speedPermille = 2000;
    require(model.setClipRetime(id, fast) && length() == 50 && shown(0) == 40 && shown(1) == 42 && shown(49) == 138,
            "twice as fast: half as long, every second frame");
    ClipRetime slow;
    slow.speedPermille = 500;
    require(model.setClipRetime(id, slow) && length() == 200 && shown(0) == 40 && shown(1) == 40 && shown(2) == 41 && shown(199) == 139,
            "half as fast: twice as long, every frame twice");
    require(model.setClipRetime(id, {}) && length() == 100 && shown(0) == 40 && shown(99) == 139, "and back");
    ClipRetime back;
    back.reverse = true;
    require(model.setClipRetime(id, back) && length() == 100 && shown(0) == 139 && shown(99) == 40, "backwards: the same frames");
    // A clip behind it is never run over.
    const int next = add(model, "b.mov", 1, 120, 10);
    require(model.setClipRetime(id, slow) && length() <= 120 && placeOf(model, next) == Place{120, 10, std::get<2>(placeOf(model, next))},
            "a slower clip ends at the next one");
}

} // namespace

int main() {
    testInsert();
    testOverwrite();
    testReplace();
    testTrims();
    testRandomEdits();
    testRetime();
    measure();
    std::printf("timeline_edit_tests passed\n");
    return 0;
}
