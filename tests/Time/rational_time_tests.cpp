#include "App/Timeline/TimelineModel.h"
#include "backend/Time/RationalTime.h"
#include "backend/Time/TimeText.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message);
        std::exit(1);
    }
}

void testExactArithmetic() {
    const FrameRate ntsc(24000, 1001);
    // Frame 24000 of 23.976 fps starts at exactly 1001 s: no drift.
    require(ntsc.timeOfFrame(24000) == RationalTime(1001, 1), "24000/1001 drifts");
    require(ntsc.timeOfFrame(24000).roundScaled(48000) == 48048000,
            "23.976 fps frame -> 48 kHz sample is not exact");
    // A million frames still map back to themselves.
    for (std::int64_t frame : {0LL, 1LL, 1000LL, 86399LL, 1000000LL, 123456789LL}) {
        for (const FrameRate& rate : FrameRate::timelinePresets()) {
            require(rate.frameAt(rate.timeOfFrame(frame)) == frame, "frameAt(timeOfFrame) != id");
            require(rate.nearestFrame(rate.timeOfFrame(frame)) == frame,
                    "nearestFrame(timeOfFrame) != id");
            // Microsecond round trip used by the playback clock (round up).
            const RationalTime time = rate.timeOfFrame(frame);
            std::int64_t us = time.floorScaled(1000000);
            if (RationalTime::fromMicroseconds(us) < time) {
                ++us;
            }
            require(rate.frameAt(RationalTime::fromMicroseconds(us)) == frame,
                    "microsecond round trip loses a frame");
        }
    }
    require(RationalTime(3, 6) == RationalTime(1, 2), "fraction not reduced");
    require(RationalTime(1, 3) + RationalTime(1, 6) == RationalTime(1, 2), "add");
    require(RationalTime(-1, 3).floorScaled(1) == -1, "floor of negative");
    require(FrameRate(30000, 1001).nominalFramesPerSecond() == 30, "nominal 29.97");
    require(FrameRate(25, 1).nominalFramesPerSecond() == 25, "nominal 25");
}

void testParsing() {
    require(FrameRate::fromId("24000/1001", {}) == FrameRate(24000, 1001), "parse ntsc");
    require(FrameRate::fromId("50", {}) == FrameRate(50, 1), "parse integer");
    require(FrameRate::fromId("48000/2000", {}) == FrameRate(24, 1), "parse reduces");
    require(FrameRate::fromId("abc", FrameRate(25, 1)) == FrameRate(25, 1), "parse fallback");
    require(FrameRate::fromId("0/1", FrameRate(25, 1)) == FrameRate(25, 1), "parse zero");
    require(FrameRate::fromId("24/1x", FrameRate(25, 1)) == FrameRate(25, 1), "parse junk");
    require(FrameRate::fromDouble(23.976) == FrameRate(24000, 1001), "snap 23.976");
    require(FrameRate::fromDouble(29.97002997) == FrameRate(30000, 1001), "snap 29.97");
    require(FrameRate::fromDouble(119.88) == FrameRate(120000, 1001), "snap 119.88");
    require(FrameRate(60000, 1001).id() == "60000/1001", "id");
    require(frameRateConversionFromId(frameRateConversionId(FrameRateConversion::Blend)) ==
                FrameRateConversion::Blend,
            "conversion id round trip");
}

SourceFrameMapping mapTimelineFrame(std::int64_t frame, const FrameRate& timeline,
                                    const FrameRate& source, FrameRateConversion conversion,
                                    std::int64_t count = 0) {
    return mapToSourceFrame(timeline.timeOfFrame(frame), source, conversion, count);
}

void testFrameMapping() {
    const FrameRate t24(24, 1);
    // Same rate: identity, no blend.
    for (int frame = 0; frame < 100; ++frame) {
        const SourceFrameMapping m =
            mapTimelineFrame(frame, t24, t24, FrameRateConversion::Blend);
        require(m.frame == frame && !m.needsBlend(), "same rate is not identity");
    }
    // 25 fps source on a 24 fps timeline, hold: one source frame per second
    // is dropped (24 shown out of 25), never repeated.
    int drops = 0;
    for (int frame = 1; frame < 24; ++frame) {
        const std::int64_t step =
            mapTimelineFrame(frame, t24, FrameRate(25, 1), FrameRateConversion::Hold).frame -
            mapTimelineFrame(frame - 1, t24, FrameRate(25, 1), FrameRateConversion::Hold).frame;
        require(step == 1 || step == 2, "25 -> 24 must step 1 or 2 frames");
        drops += step == 2 ? 1 : 0;
    }
    require(drops == 0, "25 -> 24 hold dropped inside the first second");
    require(mapTimelineFrame(24, t24, FrameRate(25, 1), FrameRateConversion::Hold).frame == 25,
            "25 -> 24: second 1 does not start at source frame 25");
    // 24 fps source on a 48 fps timeline: every frame shown twice.
    for (int frame = 0; frame < 48; ++frame) {
        require(mapTimelineFrame(frame, FrameRate(48, 1), t24, FrameRateConversion::Hold).frame ==
                    frame / 2,
                "24 -> 48 does not repeat each frame");
    }
    // 60 fps source on 24: hold takes floor(2.5 n).
    require(mapTimelineFrame(1, t24, FrameRate(60, 1), FrameRateConversion::Hold).frame == 2,
            "60 -> 24 hold");
    require(mapTimelineFrame(3, t24, FrameRate(60, 1), FrameRateConversion::Hold).frame == 7,
            "60 -> 24 hold frame 3");
    // Nearest rounds 7.5 up to 8.
    require(mapTimelineFrame(3, t24, FrameRate(60, 1), FrameRateConversion::Nearest).frame == 8,
            "60 -> 24 nearest");
    // Blend: 24 fps source on 60 fps timeline, frame 1 = 0.4 source frames.
    const SourceFrameMapping blend =
        mapTimelineFrame(1, FrameRate(60, 1), t24, FrameRateConversion::Blend);
    require(blend.frame == 0 && blend.nextFrame == 1 && blend.needsBlend(), "blend pair");
    require(blend.blend > 0.3999 && blend.blend < 0.4001, "blend weight");
    // 23.976 source on 24 timeline: exact source time, no ms rounding.
    const SourceFrameMapping ntsc = mapTimelineFrame(
        1000, t24, FrameRate(24000, 1001), FrameRateConversion::Hold);
    require(ntsc.frame == 999, "24000/1001 on 24: frame 1000 maps to 999");
    require(ntsc.frameTime == FrameRate(24000, 1001).timeOfFrame(999), "exact frame time");
    // Clamp to the source length; the last frame never blends past the end.
    const SourceFrameMapping end =
        mapTimelineFrame(500, t24, t24, FrameRateConversion::Blend, 100);
    require(end.frame == 99 && !end.needsBlend(), "source length clamp");
}

void testTimelineModel() {
    TimelineModel model;
    require(model.frameRate() == FrameRate(24, 1), "default timeline rate");
    require(model.defaultClipDuration() == 120, "5 s at 24 fps");
    const int a = model.addClip("a.mov", 1, 24, 24);
    const int b = model.addClip("b.mov", 1, 48, 48);
    model.setClipSourceStartFrame(b, 12);
    model.setClipSource(b, FrameRate(25, 1), 250);
    model.setPlayheadFrame(60);
    model.setFrameRate(FrameRate(48, 1));
    require(model.clipById(a)->startFrame == 48 && model.clipById(a)->durationFrames == 48,
            "24 -> 48 rescale of clip a");
    require(model.clipById(b)->startFrame == 96 && model.clipById(b)->durationFrames == 96,
            "24 -> 48 rescale of clip b");
    require(model.clipById(a)->endFrame() == model.clipById(b)->startFrame,
            "shared boundary lost on rescale");
    require(model.clipById(b)->sourceStartFrame == 24, "in-point rescale");
    require(model.clipById(b)->sourceRate == FrameRate(25, 1), "source rate kept");
    require(model.playheadFrame() == 120, "playhead rescale");
    // The source time at a given position does not change with the rate.
    require(model.clipById(b)->sourceTimeAt(96, model.frameRate()) == RationalTime(1, 2),
            "source time changed by rescale");

    model.setFrameRate(FrameRate(30000, 1001));
    require(model.framesForDuration(RationalTime(10, 1)) == 300, "10 s at 29.97 = 300 frames");
    require(model.defaultClipDuration() == 150, "5 s at 29.97 = 150 frames (ceil)");
}

} // namespace

void testTimecode() {
    const FrameRate df30(30000, 1001);
    const FrameRate df60(60000, 1001);
    const FrameRate pal(25, 1);
    require(usesDropFrame(df30) && usesDropFrame(df60) && !usesDropFrame(pal) && !usesDropFrame(FrameRate(24000, 1001)),
            "drop-frame rates");
    require(frameTimecode(1799, df30) == "00:00:59;29" && frameTimecode(1800, df30) == "00:01:00;02",
            "29.97 skips two numbers per minute");
    require(frameTimecode(17982, df30) == "00:10:00;00", "29.97 skips none in the tenth minute");
    require(frameTimecode(107892, df30) == "01:00:00;00", "29.97: an hour is an hour");
    require(frameTimecode(3599, df60) == "00:00:59;59" && frameTimecode(3600, df60) == "00:01:00;04",
            "59.94 skips four numbers per minute");
    require(frameTimecode(215784, df60) == "01:00:00;00", "59.94: an hour is an hour");
    require(frameTimecode(1500, pal) == "00:01:00:00", "25 fps counts every number");
    require(frameDeltaTimecode(12, pal) == "+00:00:00:12" && frameDeltaTimecode(-25, pal) == "-00:00:01:00", "distances");

    // Every frame of two hours: the number read back is the frame.
    for (const FrameRate& rate : {df30, df60, pal}) {
        for (std::int64_t frame = 0; frame < 7200 * rate.nominalFramesPerSecond(); frame += frame < 20000 ? 1 : 37) {
            const auto input = parseTimecode(frameTimecode(frame, rate), rate);
            require(input && !input->relative && input->frames == frame, "timecode round trip");
        }
    }
    const TimecodeCount count = TimecodeCount::of(df30, true, {});
    require(count.frameOfSecond(60) == 1800 && count.frameOfSecond(600) == 17982, "first frame of a second");
    require(count.secondAt(1799) == 59 && count.secondAt(1800) == 60 && count.secondAt(17982) == 600, "second of a frame");
    // Broadcast programmes begin at one hour; non-drop falls behind the clock.
    const TimecodeCount drop = TimecodeCount::of(df30, true, "01:00:00;00");
    const TimecodeCount full = TimecodeCount::of(df30, false, "01:00:00:00");
    require(drop.at(0) == "01:00:00;00" && drop.at(1800) == "01:01:00;02" && drop.start == 107892, "a start of one hour, drop-frame");
    require(full.at(0) == "01:00:00:00" && full.at(1800) == "01:01:00:00" && full.start == 108000, "a start of one hour, non-drop");
    require(drop.at(-1) == "00:59:59;29" && TimecodeCount::of(pal, true, "23:59:59:24").at(1) == "00:00:00:00", "timecode wraps after a day");
    require(!TimecodeCount::of(pal, true, {}).dropFrame && TimecodeCount::of(pal, true, "nonsense").start == 0, "25 fps never drops");
    require(drop.parse("01:01:00;02")->frames == 1800 && drop.parse("1500")->frames == 15 * 30 && drop.parse("+10")->frames == 10,
            "typed positions count from the start");
    require(parseTimecode("01021500", pal)->frames == ((62 * 60) + 15) * 25, "digits fill from the right");
    require(parseTimecode("1500", pal)->frames == 15 * 25 && parseTimecode("12", pal)->frames == 12, "short input");
    require(parseTimecode("1:00:00", pal)->frames == 60 * 25 && parseTimecode("1:", pal)->frames == 25, "separators");
    require(parseTimecode("00010000", df30)->frames == 1800, "a skipped number means the next one");
    require(parseTimecode("+120", pal)->relative && parseTimecode("+120", pal)->frames == 120 &&
                parseTimecode("-24", pal)->frames == -24 && parseTimecode("+1:00", pal)->frames == 25,
            "distances");
    for (const char* text : {"", "+", "abc", "123456789", "1:2:3:4:5", "1:x"}) {
        require(!parseTimecode(text, pal), "invalid timecode accepted");
    }
}

int main() {
    testTimecode();
    testExactArithmetic();
    testParsing();
    testFrameMapping();
    testTimelineModel();
    std::puts("rational_time_tests passed");
    return 0;
}
