// Snapping (TimelineSnapEngine): what is a target, how far it reaches at each
// zoom, which edge wins, and what a mouse move costs with many clips.

#include "App/Timeline/Tools/TimelineSnapEngine.h"

#include <algorithm>
#include <chrono>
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

using View = TimelineSnapEngine::View;

bool has(const TimelineSnapEngine& engine, int frame) {
    return std::binary_search(engine.targets().begin(), engine.targets().end(), frame);
}

void testTargets() {
    TimelineModel model;
    const int first = model.addClip("a.mov", 1, 100, 50);
    const int second = model.addClip("b.mov", 1, 150, 60);
    const int sound = model.addClip("c.wav", 5, 300, 40);
    model.setClipMarkers(second, {{20, 5, ClipMarkerKind::Note, "beat"}});
    model.setMarkers({{400, 1, ClipMarkerKind::Note, "early"}, {500, 1, ClipMarkerKind::Note, "late"}});
    model.setInPointFrame(11);
    model.setOutPointFrame(222);
    model.setPlayheadFrame(77);
    (void)sound;

    TimelineSnapEngine engine;
    engine.collect(model, std::nullopt, {});
    require(engine.targets() == std::vector<int>{0, 11, 77, 100, 150, 170, 210, 222, 300, 340, 400, 500},
            "cuts, playhead, In, Out and markers of clips and timeline are targets");
    // Only what is shown.
    engine.collect(model, TimelineTrackType::Audio, {});
    require(has(engine, 300) && !has(engine, 100) && has(engine, 77), "hidden tracks are no targets");
    // Nothing snaps to what moves with it.
    TimelineSnapEngine::Moving moving;
    moving.starts = {first};
    moving.ends = {first};
    moving.markersFrom = 450;
    moving.playhead = true;
    engine.collect(model, std::nullopt, moving);
    require(!has(engine, 100) && has(engine, 150) && !has(engine, 77) && has(engine, 400) && !has(engine, 500),
            "moving edges, markers and playhead are left out");
    // The cut stays a target through the neighbour that does not move.
    moving = {};
    moving.ends = {first};
    engine.collect(model, std::nullopt, moving);
    require(has(engine, 100) && has(engine, 150), "the neighbour's edge stays");
}

void testReach() {
    TimelineModel model;
    model.addClip("a.mov", 1, 100, 100);
    TimelineSnapEngine engine;
    engine.collect(model, std::nullopt, {});
    const auto offset = [&](int edge, View view = {}) { return engine.snap({edge}, view).offset; };
    // Nine pixels, whatever they are in frames.
    require(offset(109) == -9 && offset(110) == 0 && offset(91) == 9 && offset(90) == 0, "9 frames at 1 px per frame");
    require(offset(103, {3}) == -3 && offset(104, {3}) == 0, "3 frames at 3 px per frame");
    require(offset(101, {9}) == -1 && offset(101, {10}) == 0, "one frame at 9 px, none at 10 px per frame");
    require(engine.snap({100}, {24}).frame == 100, "an edge on the target has its guide at every zoom");
    require(engine.snap({150}, {}).frame == -1, "nothing in reach");
    // The nearer edge of a moved clip wins.
    const auto both = engine.snap({95, 203}, {});
    require(both.offset == -3 && both.frame == 200, "the nearest edge decides");
    // What is off screen does not pull.
    require(engine.snap({104}, {1, 101, 500}).frame == -1 && engine.snap({196}, {1, 0, 199}).frame == -1,
            "targets out of sight are ignored");
    engine.setEnabled(false);
    require(engine.snap({101}, {}).frame == -1 && offset(101) == 0, "switched off");
}

void measure() {
    TimelineModel model;
    for (int index = 0; index < 5000; ++index) {
        model.addClip("a.mov", 1 + index % 8, index / 8 * 40, 40);
    }
    using Clock = std::chrono::steady_clock;
    const auto microseconds = [](Clock::duration time) { return std::chrono::duration<double, std::micro>(time).count(); };
    TimelineSnapEngine engine;
    engine.collect(model, std::nullopt, {});
    const auto begin = Clock::now();
    for (int index = 0; index < 20; ++index) {
        engine.collect(model, std::nullopt, {});
    }
    const auto collected = Clock::now();
    int sum = 0;
    for (int index = 0; index < 100000; ++index) {
        sum += engine.snap({index % 25000, index % 25000 + 100}, {}).offset;
    }
    const auto end = Clock::now();
    const double collect = microseconds(collected - begin) / 20.0;
    const double snap = microseconds(end - collected) / 100000.0;
    std::printf("5000 clips: collect %.0f us per drag, snap %.3f us per mouse move (%d)\n", collect, snap, sum);
    require(collect < 5000.0 && snap < 20.0, "snapping is too slow");
}

} // namespace

int main() {
    testTargets();
    testReach();
    measure();
    std::printf("timeline_snap_tests passed\n");
    return 0;
}
