// Auto resolution of the viewer (AdaptiveResolution): several layers of 8K and
// a full MemoryTierManager bring it down at once, only a low load over a while
// brings it up again, a pause or a magnified picture is full; with the real
// decoder, that a change never makes the caller wait and small pictures keep
// what is decoded ahead.

#include "../Support/CodedClip.h"
#include "../Support/TestCheck.h"

#include "backend/Memory/MemoryTierManager.h"
#include "backend/Viewer/Decode/DecodeResolution.h"
#include "backend/Viewer/Decode/FFmpegVideoDecoder.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

using fxtest::check;
using fxtest::codedTimeUs;
using fxtest::require;
using fxtest::writeCodedClip;

namespace {

const QSize Picture8K(8192, 4320);
const QSize Picture4K(3840, 2160);
constexpr DecodeResolutionPolicy Automatic = DecodeResolution::Auto | DecodeResolution::HoldFullOnPause;

QString text(const char* message) { return QString::fromUtf8(message); }

DecodeLoad loadOf(const std::vector<QSize>& layers, double memory = 0.0, double frameTime = 1.0) {
    DecodeLoad load;
    for (const QSize& layer : layers) {
        load.add(layer);
    }
    load.memory = memory;
    load.frameTime = frameTime;
    load.playing = true;
    return load;
}

AdaptiveResolution automatic() {
    AdaptiveResolution resolution;
    resolution.setPolicy(Automatic);
    return resolution;
}

// Frames until the answer changes, at most `limit`.
int framesUntilChange(AdaptiveResolution& resolution, const DecodeLoad& load, int limit = 2000) {
    const DecodeResolutionPolicy before = resolution.next(load);
    for (int frame = 1; frame < limit; ++frame) {
        if (resolution.next(load) != before) {
            return frame + 1;
        }
    }
    return limit;
}

void testPolicies() {
    AdaptiveResolution resolution;
    const DecodeLoad heavy = loadOf(std::vector<QSize>(6, Picture8K), 0.99, 9.0);
    check(resolution.next(heavy) == DecodeResolution::ForceFull, text("Without a policy it is full."));
    for (const int scale : {1, 2, 4}) {
        resolution.setPolicy(forcedResolution(scale));
        check(decodeScale(resolution.next(heavy)) == scale && decodeScale(resolution.next(loadOf({}))) == scale,
              text("A chosen size does not follow the load."));
        DecodeLoad paused = heavy;
        paused.playing = false;
        check(decodeScale(resolution.next(paused)) == scale, text("It stays when paused."));
        resolution.setPolicy(forcedResolution(scale) | DecodeResolution::HoldFullOnPause);
        check(decodeScale(resolution.next(paused)) == 1 && decodeScale(resolution.next(heavy)) == scale,
              text("HoldFullOnPause makes the paused picture complete."));
    }
}

void testDown() {
    const auto first = [](const DecodeLoad& load) {
        AdaptiveResolution resolution = automatic();
        return decodeScale(resolution.next(load));
    };
    check(first(loadOf({Picture8K, Picture8K})) == 1, text("Two 8K streams play in full."));
    check(first(loadOf({Picture8K, Picture8K, Picture8K})) == 2, text("Three are halved with the first frame."));
    check(first(loadOf(std::vector<QSize>(4, Picture8K))) == 4, text("Four go to a quarter."));
    check(first(loadOf(std::vector<QSize>(4, Picture4K))) == 1, text("Four 4K streams play in full."));
    check(first(loadOf(std::vector<QSize>(5, Picture4K))) == 2, text("Five are halved."));
    check(first(loadOf(std::vector<QSize>(12, QSize(1920, 1080)))) == 1, text("Twelve HD streams play in full."));
    check(first(loadOf({Picture4K}, 0.69)) == 1 && first(loadOf({Picture4K}, 0.71)) == 2 &&
              first(loadOf({Picture4K}, 0.86)) == 4,
          text("Memory: half above 70 %, a quarter above 85 %."));
    AdaptiveResolution late = automatic();
    check(decodeScale(late.next(loadOf({Picture4K}, 0.1, 1.05))) == 1, text("Jitter of the pictures is no delay."));
    check(decodeScale(late.next(loadOf({Picture4K}, 0.1, 1.3))) == 2 &&
              decodeScale(late.next(loadOf({Picture4K}, 0.1, 1.3))) == 4 &&
              decodeScale(late.next(loadOf({Picture4K}, 0.1, 1.3))) == 4,
          text("Late pictures: one step after the other."));
}

void testUp() {
    AdaptiveResolution resolution = automatic();
    const DecodeLoad light = loadOf({Picture8K});
    require(decodeScale(resolution.next(loadOf(std::vector<QSize>(4, Picture8K)))) == 4, text("A quarter"));
    check(framesUntilChange(resolution, light) == AdaptiveResolution::CalmFrames && decodeScale(resolution.next(light)) == 2,
          text("15 calm frames to the next larger size."));

    // The decoders start again at the new size: no picture yet is not calm.
    resolution = automatic();
    require(decodeScale(resolution.next(loadOf({Picture8K}, 0.1, 1.5))) == 2, text("Late: half."));
    for (int frame = 0; frame < 200; ++frame) {
        require(decodeScale(resolution.next(loadOf({Picture8K}, 0.1, 0.0))) == 2, text("Up without having seen a picture."));
    }
    check(framesUntilChange(resolution, light) == AdaptiveResolution::CalmFrames, text("15 frames from the first known time."));

    // One frame that is not calm starts the count again.
    resolution = automatic();
    resolution.next(loadOf(std::vector<QSize>(3, Picture8K)));
    for (int round = 0; round < 10; ++round) {
        for (int frame = 0; frame < AdaptiveResolution::CalmFrames - 1; ++frame) {
            require(decodeScale(resolution.next(light)) == 2, text("Not calm for long enough."));
        }
        require(decodeScale(resolution.next(loadOf({Picture8K, Picture8K}))) == 2, text("Between the limits it stays."));
    }

    // A step up that does not last: the next one waits longer each time, so
    // the queue of decoded frames is not thrown away every 15 frames.
    resolution = automatic();
    const DecodeLoad behind = loadOf({Picture4K}, 0.1, 1.4);
    const DecodeLoad inTime = loadOf({Picture4K}, 0.1, 1.0);
    int changes = 0;
    int last = 1;
    for (int frame = 0; frame < 1500; ++frame) { // a minute in which only Half keeps up
        const int scale = decodeScale(resolution.next(last == 1 ? behind : inTime));
        changes += scale != last ? 1 : 0;
        last = scale;
    }
    check(changes <= 15, QStringLiteral("%1 changes in a minute.").arg(changes));
    std::printf("only Half keeps up: %d changes in 1500 frames\n", changes);
}

void testPause() {
    AdaptiveResolution resolution = automatic();
    DecodeLoad load = loadOf(std::vector<QSize>(4, Picture8K), 0.95, 2.0);
    require(decodeScale(resolution.next(load)) == 4, text("A quarter"));
    load.playing = false;
    check(resolution.next(load) == DecodeResolution::ForceFull, text("A pause is full with the first frame."));
    load.playing = true;
    check(decodeScale(resolution.next(load)) == 4, text("The load counts again when it plays."));
    load.magnified = true;
    check(resolution.next(load) == DecodeResolution::ForceFull, text("A magnified picture is full at once."));
}

void testPace() {
    constexpr std::int64_t FrameNs = 40'000'000;
    FramePace pace;
    std::int64_t now = 0;
    for (int frame = 0; frame < FramePace::Frames; ++frame) {
        pace.shown(now += FrameNs, FrameNs);
        check(pace.share() == 0.0, text("Too few pictures say nothing."));
    }
    pace.shown(now += FrameNs, FrameNs);
    check(std::abs(pace.share() - 1.0) < 1e-9, text("Every picture in time."));
    for (int frame = 0; frame < 100; ++frame) {
        pace.shown(now += FrameNs + (frame % 2 == 0 ? 15'000'000 : -15'000'000), FrameNs);
        check(pace.share() < AdaptiveResolution::HalfAboveFrameTime, text("Jitter of a third of a frame is no delay."));
    }
    pace.shown(now += 20 * FrameNs, FrameNs);
    for (int frame = 0; frame < 20; ++frame) {
        check(pace.share() < AdaptiveResolution::HalfAboveFrameTime, text("A long stop and its echo are not a load."));
        pace.shown(now += (frame == 4 ? 6 : 1) * FrameNs, FrameNs);
    }
    for (int frame = 0; frame < FramePace::Frames; ++frame) {
        pace.shown(now += 2 * FrameNs, FrameNs);
    }
    check(std::abs(pace.share() - 2.0) < 1e-9, text("Every second picture is missing."));
    pace.shown(now += FrameNs, FrameNs / 2);
    check(pace.share() == 0.0, text("Another frame rate starts again."));
}

struct HeapBlock final : FrameBufferBlock {
    explicit HeapBlock(std::size_t bytes) : storage(bytes) {
        data = storage.data();
        size = bytes;
    }
    std::vector<std::uint8_t> storage;
};

// The real manager under pressure: blocks as the caches hold them.
void testMemoryPressure() {
    MemoryTierManager::Settings settings;
    settings.hostBytes = 100U << 20U;
    settings.spill = false;
    const std::shared_ptr<MemoryTierManager> manager = MemoryTierManager::create(settings);
    std::vector<TierBlock> blocks;
    AdaptiveResolution resolution = automatic();
    const auto scaleNow = [&] { return decodeScale(resolution.next(loadOf({Picture4K}, manager->hostLoad()))); };
    const auto fillTo = [&](std::size_t megabytes) {
        while (blocks.size() > megabytes) {
            blocks.pop_back();
        }
        while (blocks.size() < megabytes) {
            blocks.push_back(manager->put(std::make_shared<HeapBlock>(1U << 20U), 1U << 20U, nullptr));
        }
        require(QTest::qWaitFor([&] { return std::abs(manager->hostLoad() - static_cast<double>(megabytes) / 100.0) < 0.02; },
                                3000),
                QStringLiteral("The manager reports %1 of %2 MB.").arg(manager->hostLoad() * 100.0).arg(megabytes));
    };
    fillTo(60);
    check(scaleNow() == 1, text("60 % of the memory: full."));
    fillTo(75);
    check(scaleNow() == 2, text("75 %: half."));
    fillTo(90);
    check(scaleNow() == 4, text("90 %: a quarter."));
    fillTo(60);
    for (int frame = 0; frame < 100; ++frame) {
        require(scaleNow() == 4, text("60 % is not low enough to go up."));
    }
    fillTo(30);
    int frames = 0;
    while (scaleNow() != 1 && frames < 1000) {
        ++frames;
    }
    check(frames >= 2 * AdaptiveResolution::CalmFrames - 1, QStringLiteral("Full after %1 frames.").arg(frames));
}

// Changing it while a decoder works: the caller never waits, and pictures the
// hardware does not scale keep their queue.
void testDecoder(const QTemporaryDir& directory) {
    const QString path = directory.filePath(QStringLiteral("small.mp4"));
    require(writeCodedClip(path, ExportCodec::H264, QSize(640, 360), 60), text("Could not write the clip."));
    FFmpegVideoDecoder decoder;
    int frames = 0;
    QObject::connect(&decoder, &FFmpegVideoDecoder::frameDecoded, &decoder, [&] { ++frames; });
    decoder.startProcessing();
    decoder.enqueueFrame(path, 0, 1, 1.0);
    require(QTest::qWaitFor([&] { return frames == 1 && decoder.statistics().readyFrames > 0; }, 10000),
            text("Nothing is decoded ahead."));
    const int opened = decoder.statistics().sessionsOpened;
    double longest = 0.0;
    QElapsedTimer timer;
    for (int change = 0; change < 40; ++change) {
        timer.start();
        decoder.setResolution(forcedResolution(1 << (change % 3)));
        decoder.enqueueFrame(path, codedTimeUs(1 + change), static_cast<quint64>(2 + change), 1.0);
        longest = std::max(longest, static_cast<double>(timer.nsecsElapsed()) / 1e6);
        require(QTest::qWaitFor([&] { return frames == 2 + change; }, 10000), text("A frame is missing."));
    }
    check(decoder.statistics().sessionsOpened == opened && decoder.statistics().prefetchHits > 20,
          text("A small video is opened again for another resolution."));
    check(longest < 5.0, QStringLiteral("Changing the resolution took %1 ms.").arg(longest));
    std::printf("change of the resolution: at most %.3f ms for the caller\n", longest);
}

void testCost() {
    AdaptiveResolution resolution = automatic();
    const DecodeLoad load = loadOf(std::vector<QSize>(3, Picture8K), 0.6, 1.0);
    QElapsedTimer timer;
    timer.start();
    int sum = 0;
    for (int frame = 0; frame < 1'000'000; ++frame) {
        sum += decodeScale(resolution.next(load));
    }
    const double nanoseconds = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    check(sum == 2'000'000 && nanoseconds < 1000.0, QStringLiteral("A decision takes %1 ns.").arg(nanoseconds));
    std::printf("decision: %.1f ns\n", nanoseconds);
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    QTemporaryDir directory;
    require(directory.isValid(), text("No temporary directory."));
    testPolicies();
    testDown();
    testUp();
    testPause();
    testPace();
    testMemoryPressure();
    testDecoder(directory);
    testCost();
    return fxtest::finish("adaptive_resolution_tests");
}
