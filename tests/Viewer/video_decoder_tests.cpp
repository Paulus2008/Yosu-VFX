// Video decoding of viewer and export.
//
// 1. DecodedFrameQueue and GopCache alone: bounds, matching, eviction.
// 2. FFmpegVideoDecoder with ProRes clips: decode-ahead during playback,
//    prepared cuts, reused sessions.
// 3. With long-GOP clips (H.264, HEVC, AV1; hardware and software): every seek
//    delivers exactly the requested picture, scrubbing inside a cached GOP
//    takes < 1 ms, reverse playback shows every frame, shuttle stays cheap.

#include "backend/Export/Format/ExportFormat.h"
#include "backend/Export/Encode/FFmpegVideoEncoder.h"
#include "backend/ImageRendering/CpuVideoFrameRenderer.h"
#include "backend/Viewer/Decode/DecodedFrameQueue.h"
#include "backend/RenderCore/Frames/VulkanHostFramePool.h"
#include "backend/RenderCore/Upload/VulkanFrameUploader.h"
#include "backend/Viewer/Decode/GopCache.h"
#include "backend/Viewer/Decode/FFmpegVideoDecoder.h"
#include "App/Viewer/PartnerFrameSource.h"
#include "Support/CodedClip.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QGuiApplication>
#include <QImage>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <QColor>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>

using namespace fxtest;

namespace {

int failures = 0;

void check(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message);
        ++failures;
    }
}

void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message);
        std::exit(1);
    }
}

constexpr qint64 FrameUs = 41667; // 24 fps

VideoFrameDescriptor fakeFrame(qint64 ptsUs, int bytes) {
    VideoFrameDescriptor frame;
    frame.ptsUs = ptsUs;
    frame.size = QSize(16, 16);
    frame.planeData = QByteArray(bytes, '\0');
    return frame;
}

void testQueue() {
    DecodedFrameQueue queue(4, 1000);
    const QString a = QStringLiteral("a.mov");
    const QString b = QStringLiteral("b.mov");
    check(queue.insert(a, FrameUs, fakeFrame(0, 100)), "insert into an empty queue");
    check(!queue.insert(a, FrameUs, fakeFrame(10, 100)), "the same frame (within half a frame) is stored once");
    check(queue.insert(a, FrameUs, fakeFrame(FrameUs, 100)), "second frame");
    // Nearest frame within half a frame duration.
    check(queue.find(a, FrameUs - 20000) && queue.find(a, FrameUs - 20000)->ptsUs == FrameUs,
          "a request inside half a frame finds the frame");
    check(queue.find(a, FrameUs / 2 + 2000) && queue.find(a, FrameUs / 2 + 2000)->ptsUs == FrameUs,
          "the nearer frame wins at the boundary");
    check(!queue.find(b, 0), "frames are per source");
    // Count bound.
    check(queue.insert(a, FrameUs, fakeFrame(2 * FrameUs, 100)), "third frame");
    check(queue.insert(b, FrameUs, fakeFrame(0, 100)), "fourth frame");
    check(queue.full() && !queue.insert(a, FrameUs, fakeFrame(3 * FrameUs, 100)),
          "the frame bound refuses a fifth frame");
    // Consumed frames go, the prepared first frame of the cut stays.
    queue.retainWindow(a, 2 * FrameUs, 8 * FrameUs, b, 0);
    check(queue.size() == 2 && queue.find(a, 2 * FrameUs) && queue.find(b, 0),
          "retainWindow removes only what playback has passed");
    queue.retainWindow(a, 20 * FrameUs, 8 * FrameUs, b, 0);
    check(queue.size() == 1 && queue.find(b, 0), "after a jump only the prepared cut stays");
    // The first frame after a cut has a place of its own: nothing goes for it.
    DecodedFrameQueue cut(2, 1000);
    cut.insert(a, FrameUs, fakeFrame(0, 100));
    cut.insert(a, FrameUs, fakeFrame(FrameUs, 100));
    check(!cut.insert(b, FrameUs, fakeFrame(0, 100)) && cut.insert(b, FrameUs, fakeFrame(0, 100), true) &&
              cut.find(a, 0) && cut.find(a, FrameUs) && cut.find(b, 0) && cut.full(),
          "the frame of the cut goes in beyond the bounds");
    check(!cut.insert(b, FrameUs, fakeFrame(0, 100), true), "once");
    // Byte bound.
    DecodedFrameQueue small(8, 250);
    check(small.insert(a, FrameUs, fakeFrame(0, 200)), "first frame always fits");
    check(!small.insert(a, FrameUs, fakeFrame(FrameUs, 100)), "the byte bound refuses");
    check(small.bytes() == 200, "bytes are counted");
}

// A clip whose frame n has the grey level 40 + 8 n (decodable identity).
void writeClip(const QString& path, int frames) {
    FFmpegVideoEncoder encoder;
    ExportFormat format;
    format.codec = ExportCodec::ProRes422HQ;
    format.resolution = QSize(320, 180);
    QString error;
    require(encoder.open(path, format, FrameRate(24, 1), false, &error),
            "Could not open the ProRes test encoder.");
    for (int index = 0; index < frames; ++index) {
        QImage image(320, 180, QImage::Format_RGB32);
        const int grey = 40 + 8 * index;
        image.fill(QColor(grey, grey, grey));
        require(encoder.encodeVideoFrame(image, index, &error), "Could not encode a test frame.");
    }
    require(encoder.finish(&error), "Could not finish the ProRes test clip.");
}

struct Delivery {
    QString path;
    qint64 ptsUs = -1;
    VideoFrameDescriptor frame;
};

class DecoderHarness {
public:
    explicit DecoderHarness(const FFmpegVideoDecoder::Options& options = FFmpegVideoDecoder::Options())
        : decoder(options, nullptr) {
        QObject::connect(&decoder, &FFmpegVideoDecoder::frameDecoded, &decoder,
                         [this](const QString& path, quint64, const VideoFrameDescriptor& frame) {
                             last = {path, frame.ptsUs, frame};
                             ++deliveries;
                         });
        QObject::connect(&decoder, &FFmpegVideoDecoder::decodeFailed, &decoder,
                         [](const QString&, quint64, const QString& message) {
                             std::fprintf(stderr, "notice: %s\n", qPrintable(message));
                         });
        decoder.startProcessing();
    }

    // Requests a frame and waits for its delivery.
    Delivery request(const QString& path, qint64 positionUs, double speed) {
        const int before = deliveries;
        decoder.enqueueFrame(path, positionUs, 1, speed);
        waitFor([&] { return deliveries > before; }, 5000);
        return last;
    }

    template <typename Condition>
    static bool waitFor(Condition condition, int timeoutMs) {
        QElapsedTimer timer;
        timer.start();
        while (!condition() && timer.elapsed() < timeoutMs) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        }
        return condition();
    }

    FFmpegVideoDecoder decoder;
    Delivery last;
    int deliveries = 0;
};

void testDecoder(const QTemporaryDir& directory) {
    const QString a = directory.filePath(QStringLiteral("a.mov"));
    const QString b = directory.filePath(QStringLiteral("b.mov"));
    writeClip(a, 24);
    writeClip(b, 24);
    DecoderHarness harness;
    FFmpegVideoDecoder& decoder = harness.decoder;

    // Scrubbing (not playing): no decode-ahead.
    Delivery frame = harness.request(a, 5 * FrameUs, 0.0);
    check(frame.path == a && std::llabs(frame.ptsUs - 5 * FrameUs) <= 10, "scrub request delivers frame 5");
    QThread::msleep(150);
    QCoreApplication::processEvents();
    check(decoder.statistics().prefetched == 0, "no prefetch while scrubbing");

    // Playback: the thread fills the queue up to its bound while idle.
    harness.request(a, 0, 1.0);
    DecoderHarness::waitFor(
        [&] { return decoder.statistics().readyFrames >= FFmpegVideoDecoder::MaximumPrefetchFrames; },
        10000);
    FFmpegVideoDecoder::Statistics stats = decoder.statistics();
    std::printf("after fill: %d ready (%lld bytes), %d prefetched, %d sessions\n",
                stats.readyFrames, static_cast<long long>(stats.readyBytes), stats.prefetched,
                stats.sessionsOpened);
    check(stats.readyFrames == FFmpegVideoDecoder::MaximumPrefetchFrames,
          "playback prefetch fills the queue");
    QThread::msleep(100);
    check(decoder.statistics().readyFrames <= FFmpegVideoDecoder::MaximumPrefetchFrames &&
              decoder.statistics().readyBytes <= FFmpegVideoDecoder::MaximumPrefetchBytes,
          "the queue stays within its bounds");

    // The next frames come from the queue, in order, with the right pts.
    const int hitsBefore = decoder.statistics().prefetchHits;
    bool ordered = true;
    for (int index = 1; index <= 6; ++index) {
        frame = harness.request(a, index * FrameUs, 1.0);
        ordered = ordered && frame.path == a && std::llabs(frame.ptsUs - index * FrameUs) <= 10;
    }
    stats = decoder.statistics();
    std::printf("playback: %d hits of 6 requests\n", stats.prefetchHits - hitsBefore);
    check(ordered, "prefetched frames are delivered with the requested pts");
    check(stats.prefetchHits - hitsBefore == 6, "playback requests are served from the queue");

    // Upcoming cut to B: prepared while A plays; the cut is a queue hit.
    // Waits until B's first frame is stored (not merely B opened).
    decoder.prepareSource(b, 0);
    check(DecoderHarness::waitFor([&] { return decoder.statistics().prepared >= 1; }, 10000),
          "the upcoming cut is prepared");
    std::printf("before cut: %d ready, %d sessions, %d prefetched\n", decoder.statistics().readyFrames,
                decoder.statistics().sessionsOpened, decoder.statistics().prefetched);
    const int hitsBeforeCut = decoder.statistics().prefetchHits;
    frame = harness.request(b, 0, 1.0);
    stats = decoder.statistics();
    check(frame.path == b && frame.ptsUs == 0, "the cut delivers B's first frame");
    check(stats.prefetchHits == hitsBeforeCut + 1, "the first frame after the cut was prepared");
    check(stats.sessionsOpened == 2, "B was opened once, before the cut");

    // Cut back to A: the cached session is reused (no reopen).
    frame = harness.request(a, 12 * FrameUs, 1.0);
    check(frame.path == a && std::llabs(frame.ptsUs - 12 * FrameUs) <= 10, "cut back delivers A frame 12");
    check(decoder.statistics().sessionsOpened == 2, "a cut back reuses the cached session");
    std::printf("sessions opened %d, hits %d, decoded on request %d, prefetched %d\n",
                decoder.statistics().sessionsOpened, decoder.statistics().prefetchHits,
                decoder.statistics().decodedOnRequest, decoder.statistics().prefetched);

    // End of the clip: prefetch stops at the last frame instead of looping.
    // Waits for the end-of-stream signal, not for time (parallel load).
    const int stopsBefore = decoder.statistics().prefetchStops;
    harness.request(a, 20 * FrameUs, 1.0);
    check(DecoderHarness::waitFor([&] { return decoder.statistics().prefetchStops > stopsBefore; }, 10000),
          "decode-ahead reaches the end of the clip");
    // Left: frames 20 .. 23 at most (20 itself stays when decode-ahead had
    // reached it before the request), nothing past the last frame.
    check(decoder.statistics().readyFrames <= 4, "prefetch stops at the end of the clip");
}

// The viewer's second decoder for transitions (video partner clip): answers
// with the last frame of that source and reports new ones.
void testPartnerFrames(const QTemporaryDir& directory) {
    const QString path = directory.filePath(QStringLiteral("partner.mov"));
    writeClip(path, 16);
    PartnerFrameSource source;
    int ready = 0;
    source.setReadyHandler([&ready] { ++ready; });
    check(!source.frame(path, 5 * FrameUs), "no partner frame before the first delivery");
    require(DecoderHarness::waitFor([&] { return ready > 0; }, 5000),
            "The partner decoder delivered no frame.");
    auto frame = source.frame(path, 5 * FrameUs);
    check(frame && std::llabs(frame->ptsUs - 5 * FrameUs) < FrameUs / 2,
          "the partner frame is the requested one");
    // A new position: the old frame stands in until the new one arrives.
    auto waiting = source.frame(path, 12 * FrameUs);
    check(waiting && waiting->ptsUs == frame->ptsUs, "the last partner frame bridges the wait");
    require(DecoderHarness::waitFor([&] { return ready > 1; }, 5000),
            "The partner decoder did not follow the new position.");
    frame = source.frame(path, 12 * FrameUs);
    check(frame && std::llabs(frame->ptsUs - 12 * FrameUs) < FrameUs / 2,
          "the partner follows the transition");
    check(!source.frame(directory.filePath(QStringLiteral("other.mov")), 0),
          "frames of another source are never returned");
    std::printf("partner frames: ok\n");
}

DecodedFrame cachedFrame(int index, int bytes) {
    DecodedFrame frame;
    frame.picture = fakeFrame(index * FrameUs, bytes);
    frame.durationUs = FrameUs;
    return frame;
}

void testGopCache() {
    GopCache cache(400);
    const QString path = QStringLiteral("a.mp4");
    cache.reset(path);
    cache.setPlayhead(2 * FrameUs, false);
    for (const int index : {3, 1, 2, 0}) {
        check(cache.insert(cachedFrame(index, 100)), "frames are cached in any order");
    }
    check(cache.size() == 4 && cache.firstUs() == 0 && cache.lastUs() == 3 * FrameUs, "the cache is sorted");
    check(cache.find(path, 2 * FrameUs + 100) && cache.find(path, 2 * FrameUs + 100)->picture.ptsUs == 2 * FrameUs,
          "a time inside a frame finds it");
    check(!cache.find(path, 9 * FrameUs) && !cache.find(QStringLiteral("b.mp4"), 0), "nothing else is found");
    cache.setPlayhead(3 * FrameUs, false);
    check(cache.insert(cachedFrame(4, 100)) && cache.bytes() <= 400 && cache.firstUs() == FrameUs,
          "a full cache gives up the farthest frame");
    cache.setPlayhead(2 * FrameUs, true);
    check(cache.insert(cachedFrame(0, 100)) && cache.lastUs() == 3 * FrameUs,
          "reverse gives up the frames after the playhead");
}

void testLongGop(const QTemporaryDir& directory, ExportCodec codec) {
    ExportFormat format;
    format.codec = codec;
    const ExportEncoderChoice encoder = FFmpegVideoEncoder::selectEncoder(format);
    if (!encoder.available()) {
        std::printf("%s: skipped, no encoder\n", qPrintable(exportCodecSpec(codec).label));
        return;
    }
    const QString path = directory.filePath(QStringLiteral("long-%1.mp4").arg(static_cast<int>(codec)));
    require(writeCodedClip(path, codec), "Could not write the coded clip.");
    for (const bool hardware : {true, false}) {
        FFmpegVideoDecoder::Options options;
        options.hardware = hardware;
        DecoderHarness harness(options);
        const auto exact = [&](int frame, double speed) {
            const Delivery delivery = harness.request(path, codedTimeUs(frame), speed);
            const int shown = codedIndex(delivery.frame);
            if (shown != frame) {
                std::fprintf(stderr, "asked for frame %d, got %d (pts %lld)\n", frame, shown,
                             static_cast<long long>(delivery.ptsUs));
            }
            return shown == frame;
        };
        // Random access, first and last frame included.
        bool seeks = true;
        for (const int frame : {0, 37, 5, 95, 50, 49, 51, 1, 94}) {
            seeks = exact(frame, 0.0) && seeks;
        }
        check(seeks, "a long-GOP seek delivers exactly the requested frame");

        // Scrubbing back and forth once the GOP is cached: lookups only.
        exact(40, 0.0);
        DecoderHarness::waitFor([&] { return harness.decoder.statistics().idle; }, 10000);
        const int decodedBefore = harness.decoder.statistics().decodedOnRequest;
        std::vector<double> milliseconds;
        bool scrubbed = true;
        for (const int frame : {38, 41, 36, 44, 30, 43, 25, 42, 33, 39}) {
            QElapsedTimer timer;
            timer.start();
            const Delivery delivery = harness.request(path, codedTimeUs(frame), 0.0);
            milliseconds.push_back(static_cast<double>(timer.nsecsElapsed()) / 1e6);
            scrubbed = codedIndex(delivery.frame) == frame && scrubbed;
        }
        std::sort(milliseconds.begin(), milliseconds.end());
        const FFmpegVideoDecoder::Statistics scrub = harness.decoder.statistics();
        std::printf("%s (%s, %s): scrub in GOP median %.3f ms, max %.3f ms, %d frames cached\n",
                    qPrintable(exportCodecSpec(codec).label), qPrintable(encoder.encoderName),
                    scrub.hardware ? "hardware" : "software", milliseconds[milliseconds.size() / 2],
                    milliseconds.back(), scrub.cachedFrames);
        check(scrubbed, "scrubbing inside the GOP shows the exact frames");
        check(scrub.decodedOnRequest == decodedBefore, "scrubbing inside the GOP decodes nothing");
        check(milliseconds[milliseconds.size() / 2] < 1.0, "scrubbing inside the GOP takes less than 1 ms");

        // Playback and reverse: every frame, in order.
        bool forward = true;
        for (int frame = 10; frame < 70; ++frame) {
            forward = exact(frame, 1.0) && forward;
        }
        check(forward, "playback shows every frame");
        bool reverse = true;
        for (int frame = 70; frame >= 10; --frame) {
            reverse = exact(frame, -1.0) && reverse;
        }
        check(reverse, "reverse playback shows every frame");
        // Shuttle: a picture at or before the asked one.
        for (const int frame : {80, 64, 48, 32, 16, 0}) {
            const Delivery delivery = harness.request(path, codedTimeUs(frame), -16.0);
            check(delivery.ptsUs >= 0 && delivery.ptsUs <= codedTimeUs(frame) + 1, "shuttle answers from the past");
        }
        check(harness.decoder.statistics().cachedBytes <= FFmpegVideoDecoder::DefaultGopCacheBytes,
              "the GOP cache stays within its bound");
    }
}

// A cut inside one file (a clip split and trimmed): the prepared frame shows
// at the cut and the running clip is not disturbed.
void testSameFileCut(const QTemporaryDir& directory) {
    const QString path = directory.filePath(QStringLiteral("same.mp4"));
    require(writeCodedClip(path, ExportCodec::H264), "Could not write the coded clip.");
    DecoderHarness harness;
    harness.request(path, codedTimeUs(10), 1.0);
    harness.decoder.prepareSource(path, codedTimeUs(70));
    check(DecoderHarness::waitFor([&] { return harness.decoder.statistics().prepared == 1; }, 10000),
          "a cut inside the same file is prepared");
    bool exact = true;
    for (int frame = 11; frame < 20; ++frame) {
        exact = codedIndex(harness.request(path, codedTimeUs(frame), 1.0).frame) == frame && exact;
    }
    const int hits = harness.decoder.statistics().prefetchHits;
    exact = codedIndex(harness.request(path, codedTimeUs(70), 1.0).frame) == 70 && exact;
    check(exact, "playback across a cut in the same file is exact");
    check(harness.decoder.statistics().prefetchHits == hits + 1, "the cut in the same file was prepared");
}

// 8K: the running clip gives every frame in its time while the cut is
// prepared, and the cut itself does not wait, also when it comes too early.
void testCutWhilePlaying(const QTemporaryDir& directory) {
    ExportFormat format;
    format.codec = ExportCodec::HEVC;
    if (!FFmpegVideoEncoder::selectEncoder(format).available()) {
        return;
    }
    const QString path = directory.filePath(QStringLiteral("8k_cut.mp4"));
    require(writeCodedClip(path, ExportCodec::HEVC, QSize(7680, 4320), 96), "Could not write the 8K clip.");
    const std::shared_ptr<VulkanFrameUploader> uploader = VulkanFrameUploader::shared(nullptr);
    for (const int lead : {24, 2}) { // frames between the announcement and the cut
        DecoderHarness harness;
        if (uploader) {
            harness.decoder.setFrameAllocator(uploader->hostFramePool());
        }
        bool exact = codedIndex(harness.request(path, 0, 1.0).frame) == 0;
        DecoderHarness::waitFor([&] { return harness.decoder.statistics().idle; }, 5000);
        double before = 0.0;
        double after = 0.0;
        const int cutAt = 6 + lead;
        for (int frame = 1; frame < cutAt + 12; ++frame) {
            if (frame == 6) {
                harness.decoder.prepareSource(path, codedTimeUs(80));
            }
            const int source = frame < cutAt ? frame : 80 + frame - cutAt;
            QElapsedTimer timer;
            timer.start();
            harness.request(path, codedTimeUs(source), 1.0);
            const double waited = static_cast<double>(timer.nsecsElapsed()) / 1e6;
            (frame < cutAt ? before : after) = std::max(frame < cutAt ? before : after, waited);
            exact = std::llabs(harness.last.ptsUs - codedTimeUs(source)) <= 1 && exact;
            QTest::qWait(std::max(0, 41 - static_cast<int>(waited)));
        }
        const FFmpegVideoDecoder::Statistics statistics = harness.decoder.statistics();
        std::printf("8K cut announced %d frames ahead: longest wait %.0f ms before it, %.0f ms from it on\n", lead, before,
                    after);
        check(exact, "every frame before and after the cut is the asked one");
        check(!statistics.hardware || before < 60.0, "preparing a cut holds up the running clip");
        check(!statistics.hardware || lead < 24 || after < 60.0, "a prepared cut waits");
        check(statistics.prepared == 1 || lead < 24, "the cut was prepared");
    }
}

// UHD numbers of this machine (printed) and the one bound that matters: with
// a hardware decoder playback keeps up with 24 fps.
void measureUhd(const QTemporaryDir& directory) {
    ExportFormat format;
    format.codec = ExportCodec::HEVC;
    if (!FFmpegVideoEncoder::selectEncoder(format).available()) {
        return;
    }
    const QString path = directory.filePath(QStringLiteral("uhd.mp4"));
    require(writeCodedClip(path, ExportCodec::HEVC, QSize(3840, 2160)), "Could not write the coded clip.");
    const std::shared_ptr<VulkanFrameUploader> uploader = VulkanFrameUploader::shared(nullptr);
    for (const bool hardware : {true, false}) {
        FFmpegVideoDecoder::Options options;
        options.hardware = hardware;
        DecoderHarness harness(options);
        if (uploader) {
            harness.decoder.setFrameAllocator(uploader->hostFramePool());
        }
        QElapsedTimer timer;
        timer.start();
        harness.request(path, 0, 0.0);
        const double openMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;
        timer.start();
        harness.request(path, codedTimeUs(40), 0.0);
        const double seekMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;
        const FFmpegVideoDecoder::Statistics seek = harness.decoder.statistics();
        harness.request(path, codedTimeUs(41), 1.0);
        timer.start();
        for (int frame = 42; frame < 90; ++frame) {
            harness.request(path, codedTimeUs(frame), 1.0);
        }
        const double playMs = static_cast<double>(timer.nsecsElapsed()) / 1e6 / 48.0;
        std::printf("UHD HEVC %s: open %.0f ms, seek 40 frames into the GOP %.0f ms, playback %.1f ms/frame, "
                    "%s, cache %d frames / %lld MB\n",
                    seek.hardware ? "hardware" : "software", openMs, seekMs, playMs,
                    harness.last.frame.planeBlock ? "zero-copy" : "copied", seek.cachedFrames,
                    static_cast<long long>(seek.cachedBytes >> 20));
        check(!seek.hardware || playMs < 41.0, "UHD playback in hardware keeps up with 24 fps");
    }
}

// The frames of the GOP cache on the scratch drive: a cache that holds far
// more than its RAM gives every frame back unchanged, in GPU-readable memory.
void testSpilledCache(const QTemporaryDir& directory) {
    constexpr int Frames = 48;
    constexpr std::size_t Bytes = std::size_t(12) << 20;
    MemoryTierManager::Settings settings;
    settings.hostBytes = 10 * Bytes;
    settings.scratchDirectory = directory.path();
    settings.scratchBytes = std::uint64_t(2) << 30;
    settings.compressBelow = 0.0;
    const auto memory = MemoryTierManager::create(settings);
    const std::shared_ptr<VulkanFrameUploader> uploader = VulkanFrameUploader::shared(nullptr);
    if (!uploader || !memory->canSpill()) {
        std::printf("spilled GOP cache: skipped, no Vulkan or no scratch file\n");
        return;
    }
    const auto pool = uploader->hostFramePool();
    GopCache cache(static_cast<qint64>(4 * Bytes), memory);
    cache.setAllocator(pool);
    const QString path = QStringLiteral("large.mp4");
    cache.reset(path);
    for (int index = 0; index < Frames; ++index) {
        DecodedFrame frame;
        const std::shared_ptr<FrameBufferBlock> block = pool->allocate(Bytes);
        require(block != nullptr, "No GPU-readable memory.");
        std::fill_n(block->data, Bytes, static_cast<std::uint8_t>(index + 1));
        VideoFrameDescriptor& picture = frame.picture;
        picture.size = QSize(4096, 2048);
        picture.ptsUs = index * FrameUs;
        picture.yStride = picture.uStride = picture.vStride = 4096;
        picture.uOffset = 4096 * 2048;
        picture.vOffset = picture.uOffset + 1;
        picture.chromaStep = 2;
        picture.chromaShiftX = picture.chromaShiftY = 1;
        picture.externalPlanes = {block->data, block->data + picture.uOffset, block->data + picture.vOffset};
        picture.planeBlock = block;
        frame.durationUs = FrameUs;
        cache.setPlayhead(index * FrameUs, false);
        // Faster than the drive writes, the cache would give frames up.
        DecoderHarness::waitFor([&] { return memory->fits(Bytes); }, 10000);
        check(cache.insert(frame), "a GOP larger than the RAM budget is cached whole");
    }
    check(DecoderHarness::waitFor([&] { return memory->statistics().residentBytes <= 8 * Bytes; }, 10000),
          "the cache moves to the scratch drive");
    bool same = cache.size() == Frames;
    double slowest = 0.0;
    double sum = 0.0;
    for (int index = Frames - 1; index >= 0; --index) {
        QElapsedTimer timer;
        timer.start();
        cache.setPlayhead(index * FrameUs, true);
        const std::optional<DecodedFrame> frame = cache.find(path, index * FrameUs);
        const double milliseconds = static_cast<double>(timer.nsecsElapsed()) / 1e6;
        slowest = std::max(slowest, milliseconds);
        sum += milliseconds;
        const auto value = static_cast<std::uint8_t>(index + 1);
        same = same && frame && frame->picture.planeBlock &&
               pool->bufferFor(frame->picture.planeBlock.get()) != VK_NULL_HANDLE &&
               frame->picture.externalPlanes[2] == frame->picture.planeBlock->data + frame->picture.vOffset &&
               std::all_of(frame->picture.planeBlock->data, frame->picture.planeBlock->data + Bytes,
                           [value](std::uint8_t byte) { return byte == value; });
    }
    std::printf("spilled GOP cache: %d frames of 12 MB in 120 MB of RAM, reverse %.2f ms/frame, max %.2f ms\n", Frames,
                sum / Frames, slowest);
    check(same, "every frame comes back from the drive unchanged");
}

// 8K at the viewer resolutions: the hardware scales, the pictures stay exact
// in time and tell their full size.
void testScaledDecoding(const QTemporaryDir& directory) {
    ExportFormat format;
    format.codec = ExportCodec::HEVC;
    if (!FFmpegVideoEncoder::selectEncoder(format).available()) {
        return;
    }
    const QSize full(7680, 4320);
    const QString path = directory.filePath(QStringLiteral("8k.mp4"));
    require(writeCodedClip(path, ExportCodec::HEVC, full, 40), "Could not write the 8K clip.");
    const std::shared_ptr<VulkanFrameUploader> uploader = VulkanFrameUploader::shared(nullptr);
    DecoderHarness harness;
    if (uploader) {
        harness.decoder.setFrameAllocator(uploader->hostFramePool());
    }
    for (const int scale : {1, 2, 4, 1}) {
        harness.decoder.setResolution(forcedResolution(scale));
        bool exact = true;
        QElapsedTimer timer;
        timer.start();
        for (const int index : {17, 5, 39, 0, 22, 9, 31, 2, 26, 12}) { // more seeks than spare surfaces
            exact = codedIndex(harness.request(path, codedTimeUs(index), 0.0).frame) == index && exact;
        }
        const double seekMs = static_cast<double>(timer.nsecsElapsed()) / 10e6;
        exact = codedIndex(harness.request(path, codedTimeUs(3), 1.0).frame) == 3 && exact;
        double playMs = 0.0;
        for (int index = 4; index < 36; ++index) {
            timer.start();
            const Delivery delivery = harness.request(path, codedTimeUs(index), 1.0);
            playMs += static_cast<double>(timer.nsecsElapsed()) / 32e6;
            exact = std::llabs(delivery.ptsUs - codedTimeUs(index)) <= 1 && exact;
        }
        // Decoding ahead meets the end of the file; then back.
        DecoderHarness::waitFor([&] { return harness.decoder.statistics().idle; }, 5000);
        exact = codedIndex(harness.request(path, codedTimeUs(20), -1.0).frame) == 20 && exact;
        const VideoFrameDescriptor& frame = harness.last.frame;
        const bool hardware = harness.decoder.statistics().hardware;
        std::printf("8K HEVC at 1/%d: %dx%d, %.1f MB per frame, seek %.0f ms, playback %.1f ms/frame%s\n", scale,
                    frame.size.width(), frame.size.height(), static_cast<double>(frame.uploadSizeBytes()) / 1e6, seekMs,
                    playMs, hardware ? "" : " (software)");
        check(exact, "scaled decoding delivers exactly the requested frames");
        check(frame.pictureSize() == full, "a scaled picture knows its full size");
        check(frame.size * frame.storedScale == full && (!hardware || frame.storedScale == scale),
              "the hardware scales by the viewer resolution");
    }
}

// Another size while it plays: every frame in its time, none missing, no stop;
// at once when the picture stands still.
void testSwitchWhilePlaying(const QTemporaryDir& directory) {
    ExportFormat format;
    format.codec = ExportCodec::HEVC;
    if (!FFmpegVideoEncoder::selectEncoder(format).available()) {
        return;
    }
    const QString path = directory.filePath(QStringLiteral("8k_long.mp4"));
    require(writeCodedClip(path, ExportCodec::HEVC, QSize(7680, 4320), 96), "Could not write the 8K clip.");
    const std::shared_ptr<VulkanFrameUploader> uploader = VulkanFrameUploader::shared(nullptr);
    for (const bool second : {false, true}) { // the main picture, and one asked for frame by frame
        FFmpegVideoDecoder::Options options;
        options.gopCacheBytes = second ? 0 : FFmpegVideoDecoder::DefaultGopCacheBytes;
        FFmpegVideoDecoder decoder(options, nullptr);
        if (uploader) {
            decoder.setFrameAllocator(uploader->hostFramePool());
        }
        std::vector<std::pair<qint64, int>> shown; // time and 1 / size
        QObject::connect(&decoder, &FFmpegVideoDecoder::frameDecoded, &decoder,
                         [&](const QString&, quint64, const VideoFrameDescriptor& frame) {
                             shown.emplace_back(frame.ptsUs, frame.storedScale);
                         });
        decoder.startProcessing();
        const double speed = second ? 0.0 : 1.0;
        decoder.enqueueFrame(path, 0, 1, speed);
        check(DecoderHarness::waitFor([&] { return shown.size() == 1; }, 10000), "the first frame");
        double worst = 0.0;
        bool exact = true;
        int switchedAt = -1;
        for (int index = 1; index < 90; ++index) {
            if (index == 10) {
                decoder.setResolution(DecodeResolution::ForceQuarter, true);
                check(!decoder.statistics().hardware || decoder.statistics().switching, "the switch is on its way");
            }
            QElapsedTimer timer;
            timer.start();
            decoder.enqueueFrame(path, codedTimeUs(index), 1, speed);
            exact = DecoderHarness::waitFor([&] { return shown.size() == static_cast<std::size_t>(index) + 1; }, 10000) && exact;
            worst = std::max(worst, static_cast<double>(timer.nsecsElapsed()) / 1e6);
            exact = std::llabs(shown.back().first - codedTimeUs(index)) <= 1 && exact;
            if (switchedAt < 0 && shown.back().second == 4) {
                switchedAt = index;
            }
            exact = (switchedAt < 0) == (shown.back().second == 1) && exact; // once, not back and forth
            QTest::qWait(std::max(0, 41 - static_cast<int>(timer.elapsed())));
        }
        const bool hardware = decoder.statistics().hardware;
        std::printf("8K, full to a quarter while playing%s: seen %d frames later, longest wait for a frame %.0f ms\n",
                    second ? " (second picture)" : "", switchedAt - 10, worst);
        check(exact, "every frame comes once and in its time, across the switch");
        check(!hardware || (switchedAt > 0 && !decoder.statistics().switching), "the new size arrives");
        check(!hardware || worst < 150.0, "the switch stops the playback");

        // Paused in the middle of a switch.
        decoder.setResolution(DecodeResolution::ForceHalf, true);
        decoder.enqueueFrame(path, codedTimeUs(90), 1, speed);
        check(DecoderHarness::waitFor([&] { return shown.size() == 91; }, 10000), "a frame while it switches");
        decoder.setResolution(DecodeResolution::ForceFull);
        decoder.enqueueFrame(path, codedTimeUs(90), 2, 0.0);
        check(DecoderHarness::waitFor([&] { return shown.size() == 92; }, 10000) && shown.back().second == 1 &&
                  std::llabs(shown.back().first - codedTimeUs(90)) <= 1,
              "a still picture is full with the next answer");
    }
}

void testMissingFile(const QTemporaryDir& directory) {
    FFmpegVideoDecoder decoder;
    int failed = 0;
    QObject::connect(&decoder, &FFmpegVideoDecoder::decodeFailed, &decoder,
                     [&](const QString&, quint64 generation, const QString& message) {
                         failed += generation == 7 && !message.isEmpty() ? 1 : 0;
                     });
    decoder.startProcessing();
    decoder.enqueueFrame(directory.filePath(QStringLiteral("missing.mp4")), 0, 7);
    check(DecoderHarness::waitFor([&] { return failed == 1; }, 5000), "a missing file is reported");
}

} // namespace

int main(int argc, char* argv[]) {
    QGuiApplication application(argc, argv);
    testQueue();
    QTemporaryDir directory;
    require(directory.isValid(), "No temporary directory.");
    testDecoder(directory);
    testPartnerFrames(directory);
    testGopCache();
    for (const ExportCodec codec : {ExportCodec::H264, ExportCodec::HEVC, ExportCodec::AV1}) {
        testLongGop(directory, codec);
    }
    testSameFileCut(directory);
    testSpilledCache(directory);
    testScaledDecoding(directory);
    testSwitchWhilePlaying(directory);
    testCutWhilePlaying(directory);
    testMissingFile(directory);
    measureUhd(directory);
    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("video_decoder_tests passed\n");
    return 0;
}
