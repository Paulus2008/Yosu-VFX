// Streaming audio layer: AudioSourceReader (seekable decoder), AudioStream
// (lock-free ring addressed by source frame) and AudioStreamWorker (decode
// thread). The reference is the full decode of the same file
// (AudioFileDecoder::decode), which audio_import_tests checks against the
// known fixture tones.
//
// 1. Reader: read in odd pieces equals the full decode.
// 2. Seek: forward, backward, near the start, in the lead-in of audio that
//    starts late, past the end; the samples after the seek equal the full
//    decode at the same frames (sample-exact where the container's
//    timestamps resolve samples and no resampling is involved).
// 3. Stream + worker: seek latency until 100 ms are buffered, data equals
//    the reference, no underrun at real-time speed, bounded memory.
// 4. Underrun: a consumer faster than the decoder hears silence but never a
//    shifted sample; the worker catches up.
// 5. Jumps: a request behind the buffer or far ahead seeks by itself.
// 6. End and failure: silence past the end, a missing file fails quietly.
// 7. Concurrency: seeks from a control thread while the audio thread reads;
//    every delivered frame is the right one.
// 8. Export (SequentialClipReader): overlapping clips of one file equal the
//    reference mix; readers close after their clip.
// 9. Peak cache: streamed peaks equal the full decode, cached in RAM,
//    analysed again when the file changes.

#include "Support/MediaFixtures.h"
#include "Support/TestCheck.h"

#include "backend/Audio/Decode/AudioFileDecoder.h"
#include "backend/Audio/Decode/AudioSourceReader.h"
#include "backend/Audio/Record/WaveFileWriter.h"
#include "backend/Audio/Stream/AudioStream.h"
#include "backend/Audio/Stream/AudioStreamWorker.h"
#include "backend/Audio/Stream/AudioDetailCache.h"
#include "backend/Audio/Stream/AudioPeakCache.h"
#include "backend/Audio/Stream/SequentialClipReader.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QEventLoop>
#include <QHash>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <random>
#include <thread>
#include <vector>

using namespace fxtest;

namespace {

SourceChannels channels; // of the last read(); stereo unless a test asks for more

constexpr int Rate = 48000;

enum class Precision {
    Exact,      // bit-identical after a seek
    Dithered,   // same timing, the decoder adds its own noise (AC-3 dither restarts on a seek)
    Resampled,  // same timing, values within the resampler's warm-up
    Coarse,     // container timestamps in ms (Matroska): placed within 1 ms
};

struct StreamCase {
    const char* label;
    ToneFileSpec spec;
    Precision precision;
};

ToneFileSpec makeSpec(const char* container, const char* codec, int rate, int channels,
                      bool video, double audioStart, double seconds) {
    ToneFileSpec spec;
    spec.container = QString::fromLatin1(container);
    spec.audioCodec = QString::fromLatin1(codec);
    spec.sampleRate = rate;
    spec.channels = channels;
    spec.withVideo = video;
    spec.audioStartSeconds = audioStart;
    spec.seconds = seconds;
    return spec;
}

std::vector<StreamCase> streamCases() {
    return {
        {"mp4 AAC 48 kHz", makeSpec("mp4", "aac", 48000, 2, true, 0.0, 4.0), Precision::Exact},
        {"mp4 AAC 44.1 kHz", makeSpec("mp4", "aac", 44100, 2, true, 0.0, 4.0),
         Precision::Resampled},
        {"mp4 AAC starts 0.5 s late", makeSpec("mp4", "aac", 48000, 2, true, 0.5, 4.0),
         Precision::Exact},
        {"mp4 AC-3 5.1", makeSpec("mp4", "ac3", 48000, 6, true, 0.0, 4.0), Precision::Dithered},
        {"mov PCM starts 0.25 s late", makeSpec("mov", "pcm_s16le", 48000, 2, true, 0.25, 4.0),
         Precision::Exact},
        {"mkv FLAC 96 kHz", makeSpec("mkv", "flac", 96000, 2, true, 0.0, 4.0), Precision::Coarse},
        {"m4a ALAC", makeSpec("m4a", "alac", 48000, 2, false, 0.0, 4.0), Precision::Exact},
        {"wav PCM 44.1 kHz", makeSpec("wav", "pcm_s16le", 44100, 2, false, 0.0, 4.0),
         Precision::Resampled},
        {"wav PCM mono", makeSpec("wav", "pcm_s16le", 48000, 1, false, 0.0, 4.0),
         Precision::Exact},
    };
}

QString fixturePath(const QTemporaryDir& directory, const char* label, const QString& container) {
    QString name = QString::fromLatin1(label);
    name.replace(QLatin1Char(' '), QLatin1Char('_')).replace(QLatin1Char('.'), QLatin1Char('_'));
    return directory.filePath(name + QLatin1Char('.') + container);
}

qint64 framesOf(const std::vector<float>& samples) {
    return static_cast<qint64>(samples.size() / 2);
}

// Reference frames [first, first + count) (silence past the end).
std::vector<float> slice(const std::vector<float>& full, qint64 first, qint64 count) {
    std::vector<float> result(static_cast<std::size_t>(count) * 2, 0.0F);
    for (qint64 frame = 0; frame < count; ++frame) {
        const qint64 source = first + frame;
        if (source >= 0 && source < framesOf(full)) {
            result[frame * 2] = full[source * 2];
            result[frame * 2 + 1] = full[source * 2 + 1];
        }
    }
    return result;
}

struct Comparison {
    float maxDiff = 0.0F;  // at lag 0
    int bestLag = 0;       // lag (frames) with the smallest squared error
    double bestRms = 0.0;  // RMS difference at that lag
};

// `got` against the reference at `first`; skips the first `skip` frames for
// the lag search (resampler warm-up).
Comparison compare(const std::vector<float>& full, qint64 first, const std::vector<float>& got,
                   int searchLag = 96) {
    Comparison result;
    const qint64 count = framesOf(got);
    const std::vector<float> reference = slice(full, first, count);
    for (std::size_t index = 0; index < got.size(); ++index) {
        result.maxDiff = std::max(result.maxDiff, std::abs(got[index] - reference[index]));
    }
    double best = 1e300;
    for (int lag = -searchLag; lag <= searchLag; ++lag) {
        const std::vector<float> shifted = slice(full, first + lag, count);
        double sum = 0.0;
        for (std::size_t index = 0; index < got.size(); ++index) {
            const double diff = got[index] - shifted[index];
            sum += diff * diff;
        }
        if (sum < best) {
            best = sum;
            result.bestLag = lag;
        }
    }
    result.bestRms = std::sqrt(best / std::max<std::size_t>(1, got.size()));
    return result;
}

bool sleepUntil(const std::function<bool()>& condition, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > timeoutMs) {
            return false;
        }
        // yield, not sleep: a Windows sleep lasts a timer tick (15.6 ms).
        std::this_thread::yield();
    }
    return true;
}

// --- 1./2. Reader: pieces and seeks -------------------------------------------------

void testReader(const QTemporaryDir& directory) {
    std::printf("== reader: pieces and seeks\n");
    for (const StreamCase& testCase : streamCases()) {
        const QString path = fixturePath(directory, testCase.label, testCase.spec.container);
        QString error;
        if (!writeToneFile(path, testCase.spec, &error)) {
            std::printf("%-28s skipped (%s)\n", testCase.label, qPrintable(error));
            continue;
        }
        const QString label = QString::fromLatin1(testCase.label);
        const DecodedAudio full = AudioFileDecoder::decode(path, Rate);
        require(full.ok(), label + QStringLiteral(": full decode failed: ") + full.error);
        const qint64 total = full.frames();

        // Pieces of odd sizes give the same frames as the full decode.
        AudioSourceReader reader;
        require(reader.open(path, Rate), label + QStringLiteral(": open: ") + reader.error());
        std::vector<float> pieces;
        const int sizes[] = {997, 1, 4801, 64, 12345};
        for (int index = 0;; ++index) {
            const int size = sizes[index % 5];
            const std::size_t offset = pieces.size();
            pieces.resize(offset + static_cast<std::size_t>(size) * 2);
            const int got = reader.read(pieces.data() + offset, size);
            pieces.resize(offset + static_cast<std::size_t>(got) * 2);
            if (got < size) {
                break;
            }
        }
        check(reader.atEnd() && pieces == full.samples,
              label + QStringLiteral(": reading in pieces gave %1 frames, the full decode %2 "
                                     "(or different samples).")
                          .arg(framesOf(pieces))
                          .arg(total));

        // Seeks in an order that exercises every path: near the start
        // (reopen), short forward (decode on), far forward and backward
        // (demuxer seek), the lead-in of late audio, past the end.
        const qint64 lead = std::llround(testCase.spec.audioStartSeconds * Rate);
        const std::vector<qint64> targets = {
            1, 480, 2400, lead + 1200, 82345, 90000, 150001, 30000, 4801, 0, total - 2000,
            120000, total + 1000, 61111};
        int exact = 0;
        float worstDiff = 0.0F;
        int worstLag = 0;
        double worstRms = 0.0;
        for (const qint64 target : targets) {
            const bool seeked = reader.seek(target);
            check(seeked && reader.position() == std::max<qint64>(0, target),
                  label + QStringLiteral(": seek to %1 failed: %2").arg(target).arg(reader.error()));
            std::vector<float> got(9600 * 2);
            const int count = reader.read(got.data(), 9600);
            got.resize(static_cast<std::size_t>(count) * 2);
            const qint64 expected = std::clamp<qint64>(total - target, 0, 9600);
            check(count == expected,
                  label + QStringLiteral(": after a seek to %1, %2 frames instead of %3.")
                              .arg(target)
                              .arg(count)
                              .arg(expected));
            if (count == 0) {
                continue;
            }
            const Comparison result = compare(full.samples, target, got);
            exact += result.maxDiff == 0.0F ? 1 : 0;
            worstDiff = std::max(worstDiff, result.maxDiff);
            worstLag = std::abs(result.bestLag) > std::abs(worstLag) ? result.bestLag : worstLag;
            worstRms = std::max(worstRms, result.bestRms);
            const QString where = label + QStringLiteral(": seek to %1").arg(target);
            switch (testCase.precision) {
            case Precision::Exact:
                check(result.maxDiff == 0.0F,
                      where + QStringLiteral(" is not sample-exact (max diff %1, best lag %2).")
                                  .arg(result.maxDiff)
                                  .arg(result.bestLag));
                break;
            case Precision::Dithered:
                // Dither is at -86 dB; a misplaced sample of the tone is not.
                check(result.maxDiff < 1e-3F,
                      where + QStringLiteral(" differs beyond the decoder dither (max diff %1, "
                                             "best lag %2).")
                                  .arg(result.maxDiff)
                                  .arg(result.bestLag));
                break;
            case Precision::Resampled:
                // The resampler runs on the same grid as the full decode.
                check(result.maxDiff < 1e-5F,
                      where + QStringLiteral(" is off the resampling grid (max diff %1, lag %2, "
                                             "rms %3).")
                                  .arg(result.maxDiff)
                                  .arg(result.bestLag)
                                  .arg(result.bestRms));
                break;
            case Precision::Coarse:
                check(std::abs(result.bestLag) <= Rate / 1000 && result.bestRms < 2e-3,
                      where + QStringLiteral(" is off by more than 1 ms (lag %1, rms %2).")
                                  .arg(result.bestLag)
                                  .arg(result.bestRms));
                break;
            }
        }
        std::printf("%-28s %lld frames, %d/%zu seeks bit-exact, worst diff %.2g, lag %d, rms %.2g\n",
                    testCase.label, static_cast<long long>(total), exact, targets.size(),
                    worstDiff, worstLag, worstRms);
    }
}

// --- 3.-7. Stream and worker ------------------------------------------------------

struct StreamFixture {
    QString path;
    std::vector<float> full;
};

StreamFixture longFixture(const QTemporaryDir& directory) {
    StreamFixture fixture;
    fixture.path = directory.filePath(QStringLiteral("stream-30s.mp4"));
    QString error;
    require(writeToneFile(fixture.path, makeSpec("mp4", "aac", 48000, 2, true, 0.0, 30.0), &error),
            QStringLiteral("Long fixture: ") + error);
    DecodedAudio full = AudioFileDecoder::decode(fixture.path, Rate);
    require(full.ok(), QStringLiteral("Long fixture decode: ") + full.error);
    fixture.full = std::move(full.samples);
    return fixture;
}

// Whether the delivered prefix of `block` equals the reference at `frame`.
bool deliveredMatches(const std::vector<float>& full, qint64 frame, const float* block,
                      int delivered, int frames) {
    for (int index = 0; index < frames; ++index) {
        const qint64 source = frame + index;
        for (int channel = 0; channel < 2; ++channel) {
            const float value = block[index * 2 + channel];
            if (index < delivered) {
                if (source >= framesOf(full) || value != full[source * 2 + channel]) {
                    return false;
                }
            } else if (value != 0.0F) {
                return false;
            }
        }
    }
    return true;
}

void testSeekLatencyAndPlayback(const StreamFixture& fixture) {
    std::printf("== stream: seek latency and playback\n");
    AudioStreamWorker worker;
    auto stream = std::make_shared<AudioStream>(fixture.path, Rate, Rate * 2);
    worker.add(stream);

    // Seek latency: from seek() until 100 ms are buffered at the target.
    const std::vector<qint64> targets = {0, 10 * Rate, 3 * Rate + 15840, 25 * Rate + 7,
                                         1 * Rate, 29 * Rate};
    qint64 worstUs = 0;
    for (const qint64 target : targets) {
        QElapsedTimer timer;
        timer.start();
        stream->seek(target);
        worker.wake();
        const bool ready =
            sleepUntil([&] { return stream->isReady(target, Rate / 10); }, 2000);
        const qint64 elapsedUs = timer.nsecsElapsed() / 1000;
        worstUs = std::max(worstUs, elapsedUs);
        check(ready, QStringLiteral("Seek to %1: not ready after 2 s.").arg(target));
        std::vector<float> block(4800 * 2);
        const int delivered = stream->read(target, 4800, block.data(), channels);
        check(delivered == 4800 &&
                  deliveredMatches(fixture.full, target, block.data(), delivered, 4800),
              QStringLiteral("Seek to %1: the first 100 ms differ from the reference "
                             "(%2 frames delivered).")
                  .arg(target)
                  .arg(delivered));
    }
    std::printf("seek until 100 ms buffered: worst %.1f ms over %zu seeks\n", worstUs / 1000.0,
                targets.size());
    check(worstUs < 50000,
          QStringLiteral("Seek latency %1 ms is above the 50 ms target.").arg(worstUs / 1000.0));

    // Playback at real-time pace (10 ms blocks) for 1.5 s from 5 s: no
    // underrun, every frame right, ring never above its capacity.
    stream->seek(5 * Rate);
    worker.wake();
    require(sleepUntil([&] { return stream->isReady(5 * Rate, Rate / 10); }, 2000),
            QStringLiteral("Not ready at 5 s."));
    const qint64 underrunsBefore = stream->underrunFrames();
    constexpr int Block = 480;
    std::vector<float> block(Block * 2);
    bool allRight = true;
    qint64 maximumAhead = 0;
    const auto begin = std::chrono::steady_clock::now();
    for (int step = 0; step < 150; ++step) {
        const qint64 frame = 5 * Rate + static_cast<qint64>(step) * Block;
        const int delivered = stream->read(frame, Block, block.data(), channels);
        allRight = allRight && delivered == Block &&
                   deliveredMatches(fixture.full, frame, block.data(), delivered, Block);
        maximumAhead = std::max(maximumAhead, stream->bufferedFrom(frame + Block));
        std::this_thread::sleep_until(begin + std::chrono::milliseconds(10 * (step + 1)));
    }
    check(allRight, QStringLiteral("Real-time playback delivered wrong or missing frames."));
    check(stream->underrunFrames() == underrunsBefore,
          QStringLiteral("Real-time playback ran dry (%1 frames).")
              .arg(stream->underrunFrames() - underrunsBefore));
    check(maximumAhead <= stream->capacityFrames(),
          QStringLiteral("Buffered %1 frames, more than the ring holds.").arg(maximumAhead));
    std::printf("real-time playback 1.5 s: exact, no underrun, at most %.2f s buffered\n",
                static_cast<double>(maximumAhead) / Rate);
}

void testUnderrunAndJumps(const StreamFixture& fixture) {
    std::printf("== stream: underrun and jumps\n");
    constexpr int Block = 1024;
    std::vector<float> block(Block * 4 * 2);
    {
        // Deterministic: the test is the worker and serves the stream by hand.
        AudioStream manual(fixture.path, Rate, Rate);
        const qint64 start = 2 * Rate;
        manual.seek(start);
        check(manual.service(4096), QStringLiteral("service() did not carry out the seek."));
        const int first = manual.read(start, Block, block.data(), channels);
        // Asks for 4096 with 3072 buffered: the rest is silence, an underrun.
        const int second = manual.read(start + Block, 4 * Block, block.data(), channels);
        check(first == Block && second == 3 * Block &&
                  deliveredMatches(fixture.full, start + Block, block.data(), second, 4 * Block),
              QStringLiteral("Partial read at an underrun: %1 + %2 frames.").arg(first).arg(second));
        check(manual.underrunFrames() == Block,
              QStringLiteral("Underrun of %1 frames counted, expected %2.")
                  .arg(manual.underrunFrames())
                  .arg(Block));
        // The consumer moves on while nothing is decoded: silence, no shift.
        const qint64 later = start + 5 * Block;
        check(manual.read(later, Block, block.data(), channels) == 0,
              QStringLiteral("Frames came out of an empty ring."));
        // The worker continues where the consumer is now, not where it was.
        manual.service(4096);
        const qint64 resume = later + Block;
        check(manual.bufferedFrom(resume) == 4096 && manual.seekCount() == 1,
              QStringLiteral("After the underrun the worker did not skip to the consumer "
                             "(%1 buffered, %2 seeks).")
                  .arg(manual.bufferedFrom(resume))
                  .arg(manual.seekCount()));
        const int resumed = manual.read(resume, Block, block.data(), channels);
        check(resumed == Block &&
                  deliveredMatches(fixture.full, resume, block.data(), resumed, Block),
              QStringLiteral("After the underrun the frames are shifted or wrong."));
    }

    AudioStreamWorker worker;
    // A small ring and a consumer that never waits: it overtakes the
    // decoder again and again (and jumps when far ahead).
    auto stream = std::make_shared<AudioStream>(fixture.path, Rate, 4096);
    worker.add(stream);
    stream->seek(2 * Rate);
    worker.wake();
    bool allRight = true;
    qint64 delivered = 0;
    qint64 frame = 2 * Rate;
    for (; frame < 8 * Rate; frame += Block) {
        const int got = stream->read(frame, Block, block.data(), channels);
        delivered += got;
        allRight = allRight && deliveredMatches(fixture.full, frame, block.data(), got, Block);
    }
    std::printf("consumer at full speed over 6 s: %.1f%% delivered, %lld frames of underrun, "
                "%d seeks\n",
                100.0 * static_cast<double>(delivered) / (6.0 * Rate),
                static_cast<long long>(stream->underrunFrames()), stream->seekCount());
    check(allRight, QStringLiteral("An underrun delivered a shifted or wrong frame."));
    check(stream->underrunFrames() > 0,
          QStringLiteral("The over-fast consumer did not register an underrun."));
    // Once the consumer waits, the worker catches up at its position.
    check(sleepUntil([&] { return stream->isReady(frame, 2048); }, 2000),
          QStringLiteral("The worker did not catch up after the underrun."));
    const int got = stream->read(frame, Block, block.data(), channels);
    check(got == Block && deliveredMatches(fixture.full, frame, block.data(), got, Block),
          QStringLiteral("After the underrun the stream does not continue at the consumer."));

    // Backward jump: silence at once, then the right frames.
    const int seeksBefore = stream->seekCount();
    const qint64 back = 1 * Rate + 333;
    check(stream->read(back, Block, block.data(), channels) == 0,
          QStringLiteral("A backward jump delivered frames of the old position."));
    check(sleepUntil([&] { return stream->isReady(back + Block, 2048); }, 2000) &&
              stream->seekCount() > seeksBefore,
          QStringLiteral("A backward jump did not seek."));
    const int afterBack = stream->read(back + Block, Block, block.data(), channels);
    check(afterBack == Block &&
              deliveredMatches(fixture.full, back + Block, block.data(), afterBack, Block),
          QStringLiteral("After a backward jump the frames are wrong."));

    // Forward jump beyond jumpFrames(): seeks instead of decoding through.
    const qint64 ahead = 20 * Rate;
    stream->read(ahead, Block, block.data(), channels);
    check(sleepUntil([&] { return stream->isReady(ahead + Block, 2048); }, 2000),
          QStringLiteral("A forward jump did not seek."));
    const int afterAhead = stream->read(ahead + Block, Block, block.data(), channels);
    check(afterAhead == Block &&
              deliveredMatches(fixture.full, ahead + Block, block.data(), afterAhead, Block),
          QStringLiteral("After a forward jump the frames are wrong."));
}

// The audio thread wakes the worker itself (no wake(), no poll): a jump it
// detects in read() and a drained ring get the worker going at once, well
// below the 15.6 ms Windows timer tick the old 5 ms poll amounted to.
void testWakeFromTheAudioThread(const StreamFixture& fixture) {
    std::printf("== stream: the audio thread wakes the worker\n");
    AudioStreamWorker worker;
    auto stream = std::make_shared<AudioStream>(fixture.path, Rate, Rate * 2);
    worker.add(stream);
    require(sleepUntil([&] { return stream->isReady(0, Rate); }, 2000),
            QStringLiteral("Not ready at 0."));
    // Let the worker go to sleep (ring full, nothing to do).
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    std::vector<float> block(512 * 2);
    qint64 worstUs = 0;
    const qint64 jumps[] = {12 * Rate, 3 * Rate, 21 * Rate + 99, 7 * Rate};
    for (const qint64 target : jumps) {
        std::this_thread::sleep_for(std::chrono::milliseconds(60)); // worker asleep again
        QElapsedTimer timer;
        timer.start();
        stream->read(target, 512, block.data(), channels); // jump: seeks, notifies
        const bool ready = sleepUntil([&] { return stream->isReady(target + 512, 4800); }, 2000);
        worstUs = std::max(worstUs, timer.nsecsElapsed() / 1000);
        check(ready, QStringLiteral("Jump to %1 from the audio thread: never ready.").arg(target));
    }
    std::printf("jump from read() until 100 ms buffered: worst %.1f ms\n", worstUs / 1000.0);
    check(worstUs < 8000, QStringLiteral("A jump from the audio thread took %1 ms: the worker "
                                         "was not woken.")
                              .arg(worstUs / 1000.0));

    // Draining below the refill mark wakes it as well: read 1.2 s of a full
    // 2 s ring in one go, then the ring must be topped up again quickly.
    const qint64 at = 7 * Rate + 512;
    require(sleepUntil([&] { return stream->bufferedFrom(at) >= Rate * 2 - 4096; }, 2000),
            QStringLiteral("Ring did not fill."));
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    std::vector<float> big(static_cast<std::size_t>(Rate) * 12 / 10 * 2);
    stream->read(at, Rate * 12 / 10, big.data(), channels);
    QElapsedTimer timer;
    timer.start();
    const qint64 next = at + Rate * 12 / 10;
    const bool refilled =
        sleepUntil([&] { return stream->bufferedFrom(next) >= Rate * 2 - 4096; }, 2000);
    std::printf("refill after draining 1.2 s: %.1f ms\n", timer.nsecsElapsed() / 1e6);
    check(refilled && timer.elapsed() < 30,
          QStringLiteral("Refill after draining took %1 ms.").arg(timer.elapsed()));
}

void testEndAndFailure(const QTemporaryDir& directory, const StreamFixture& fixture) {
    std::printf("== stream: end and failure\n");
    AudioStreamWorker worker;
    auto stream = std::make_shared<AudioStream>(fixture.path, Rate, Rate);
    worker.add(stream);
    const qint64 total = framesOf(fixture.full);
    const qint64 start = total - 3000;
    stream->seek(start);
    worker.wake();
    check(sleepUntil([&] { return stream->isReady(start, Rate / 10); }, 2000),
          QStringLiteral("Not ready before the end (a short tail must count as ready)."));
    check(stream->hasEnded(), QStringLiteral("The end of the source was not reported."));
    std::vector<float> block(2048 * 2);
    const qint64 underruns = stream->underrunFrames();
    const int first = stream->read(start, 2048, block.data(), channels);
    const int second = stream->read(start + 2048, 2048, block.data(), channels);
    const int third = stream->read(start + 4096, 2048, block.data(), channels);
    check(first == 2048 && second == 952 && third == 0,
          QStringLiteral("At the end: %1, %2, %3 frames instead of 2048, 952, 0.")
              .arg(first)
              .arg(second)
              .arg(third));
    check(deliveredMatches(fixture.full, start + 2048, block.data(), 0, 2048),
          QStringLiteral("Past the end is not silent."));
    check(stream->underrunFrames() == underruns,
          QStringLiteral("Frames past the end counted as an underrun."));

    auto missing = std::make_shared<AudioStream>(directory.filePath(QStringLiteral("none.mp4")),
                                                 Rate, Rate);
    worker.add(missing);
    worker.wake();
    check(sleepUntil([&] { return missing->hasFailed(); }, 2000) && !missing->error().isEmpty(),
          QStringLiteral("A missing file did not fail."));
    check(missing->isReady(0, Rate) && missing->read(0, 2048, block.data(), channels) == 0,
          QStringLiteral("A failed stream must be ready and silent."));
    std::printf("end reported, silence after it; missing file: %s\n",
                qPrintable(missing->error()));
}

void testConcurrentSeeks(const StreamFixture& fixture) {
    std::printf("== stream: seeks while the audio thread reads\n");
    AudioStreamWorker worker;
    auto stream = std::make_shared<AudioStream>(fixture.path, Rate, Rate);
    worker.add(stream);
    std::atomic<bool> stop{false};
    std::atomic<qint64> nextFrame{0};
    std::atomic<int> wrong{0};
    std::atomic<qint64> deliveredTotal{0};
    std::thread audio([&] {
        constexpr int Block = 256;
        std::vector<float> block(Block * 2);
        while (!stop.load()) {
            const qint64 frame = nextFrame.fetch_add(Block);
            const int got = stream->read(frame, Block, block.data(), channels);
            deliveredTotal += got;
            if (!deliveredMatches(fixture.full, frame, block.data(), got, Block)) {
                ++wrong;
            }
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
    });
    std::mt19937 random(1234);
    std::uniform_int_distribution<qint64> position(0, 28LL * Rate);
    for (int index = 0; index < 60; ++index) {
        // The control thread moves the playhead; the audio thread follows.
        const qint64 target = position(random);
        nextFrame.store(target);
        stream->seek(target);
        worker.wake();
        std::this_thread::sleep_for(std::chrono::milliseconds(index % 3 == 0 ? 1 : 15));
    }
    stop.store(true);
    audio.join();
    std::printf("60 seeks, %lld frames delivered, %d wrong blocks\n",
                static_cast<long long>(deliveredTotal.load()), wrong.load());
    check(wrong.load() == 0, QStringLiteral("%1 blocks carried wrong frames.").arg(wrong.load()));
    check(deliveredTotal.load() > 0, QStringLiteral("Nothing was delivered between the seeks."));
}

} // namespace

// --- 8. Export reader ------------------------------------------------------------

// The export mixes through SequentialClipReader: two overlapping clips of the
// same file (different in-points, one with gains) equal the reference mix of
// the full decode, readers close after their clip, a missing file fails
// before the export starts.
void testExportReader(const QTemporaryDir& directory, const StreamFixture& fixture) {
    std::printf("== export: sequential clip reader\n");
    std::vector<AudioMixdownClip> clips(2);
    clips[0].trackId = 0;
    clips[1].trackId = 1;
    clips[0].sourcePath = fixture.path;
    clips[0].startSample = Rate;
    clips[0].endSample = 6LL * Rate;
    clips[0].sourceStartSample = 2LL * Rate;
    clips[1].sourcePath = fixture.path;
    clips[1].startSample = 4LL * Rate + 123;
    clips[1].endSample = 7LL * Rate;
    clips[1].sourceStartSample = 10LL * Rate + 7;
    // The second track is quieter and panned: its strip as the plan has it.
    AudioMix mix;
    AudioTrackMix strip;
    strip.gain.edit(0, -6.0F);
    strip.pan = -0.4F;
    mix.setTrack(1, strip);
    const std::array<std::array<float, 2>, 2> gains{mix.trackGains(0), mix.trackGains(1)};
    const AudioMixPlan plan = AudioMixPlan::build(clips, mix, FrameRate{24, 1}, Rate);
    SequentialClipReader reader(plan.clips, Rate);
    QString error;
    check(reader.checkSources(&error), QStringLiteral("Export sources: ") + error);

    const qint64 total = 8LL * Rate;
    constexpr int Block = 1024; // the export dialog's chunk
    std::vector<float> mixed(Block * 2);
    const AudioBusView bus{mixed.data(), 2, Block};
    std::vector<float> scratch(Block * MixScratchChannels);
    double maxDiff = 0.0;
    int maxOpen = 0;
    bool closedAfterFirst = true;
    for (qint64 sample = 0; sample < total; sample += Block) {
        const int count = static_cast<int>(std::min<qint64>(Block, total - sample));
        mixAudioTracks(plan, reader, sample, count, bus, MixWork{scratch.data()});
        reader.releaseBefore(sample + count);
        maxOpen = std::max(maxOpen, reader.openReaderCount());
        if (sample > clips[0].endSample + Block && sample < clips[1].endSample - Block) {
            closedAfterFirst = closedAfterFirst && reader.openReaderCount() == 1;
        }
        for (int frame = 0; frame < count; ++frame) {
            const qint64 at = sample + frame;
            for (int channel = 0; channel < 2; ++channel) {
                float expected = 0.0F;
                for (std::size_t index = 0; index < clips.size(); ++index) {
                    const AudioMixdownClip& clip = clips[index];
                    if (at >= clip.startSample && at < clip.endSample) {
                        const qint64 source = at - clip.startSample + clip.sourceStartSample;
                        expected += fixture.full[source * 2 + channel] * gains[index][channel];
                    }
                }
                maxDiff = std::max(maxDiff, static_cast<double>(std::abs(
                                                bus.channel(channel)[frame] - expected)));
            }
        }
    }
    std::printf("8 s mixed from 2 clips of one file: max diff %.2g to the reference, "
                "at most %d readers open, %d open at the end\n",
                maxDiff, maxOpen, reader.openReaderCount());
    check(maxDiff < 1e-6, QStringLiteral("The export mix differs from the reference."));
    check(reader.error().isEmpty(), QStringLiteral("Export reader error: ") + reader.error());
    check(maxOpen <= 2 && closedAfterFirst && reader.openReaderCount() == 0,
          QStringLiteral("The readers of finished clips were not closed."));

    std::vector<AudioMixdownClip> missing(1);
    missing[0].sourcePath = directory.filePath(QStringLiteral("none.wav"));
    missing[0].endSample = Rate;
    SequentialClipReader missingReader(missing, Rate);
    QString missingError;
    check(!missingReader.checkSources(&missingError) && !missingError.isEmpty(),
          QStringLiteral("A missing export source was not reported."));
}

// --- 9. Peak cache -------------------------------------------------------------------

bool waitForEvents(const std::function<bool()>& condition, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > timeoutMs) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    return true;
}

// Peaks streamed from the file equal those of the full decode; the RAM cache
// answers a second request without analysing again, a changed file is
// analysed again, a missing file reports an error.
void testPeakCache(const QTemporaryDir& directory, const StreamFixture& fixture) {
    std::printf("== waveform: peak cache\n");
    QElapsedTimer timer;
    timer.start();
    const AudioPeaks peaks = AudioPeakCache::analyse(fixture.path, Rate);
    const double analyseMs = timer.nsecsElapsed() / 1e6;
    std::vector<std::uint16_t> expected;
    float loudest = 0.0F;
    const qint64 frames = framesOf(fixture.full);
    for (qint64 first = 0; first < frames; first += AudioPeaks::FramesPerPeak) {
        const qint64 last = std::min<qint64>(frames, first + AudioPeaks::FramesPerPeak);
        for (qint64 channel = 0; channel < 2; ++channel) {
            float peak = 0.0F;
            for (qint64 frame = first; frame < last; ++frame) {
                peak = std::max(peak, std::abs(fixture.full[frame * 2 + channel]));
            }
            expected.push_back(AudioPeaks::encoded(peak));
            loudest = std::max(loudest, peak);
        }
    }
    std::printf("30 s analysed in %.1f ms: %zu peaks (%zu bytes), equal to the full decode: %d\n",
                analyseMs, peaks.values.size(), peaks.bytes(), peaks.values == expected ? 1 : 0);
    check(peaks.ok() && peaks.frames == frames && peaks.width == 2 && peaks.values == expected,
          QStringLiteral("The streamed peaks differ from the full decode."));
    check(std::abs(peaks.peakBetween(0, frames) - loudest) <= AudioPeaks::Scale &&
              peaks.peakBetween(0, frames) == std::max(peaks.peakBetween(0, frames, 0), peaks.peakBetween(0, frames, 1)),
          QStringLiteral("peakBetween over the whole source is not the peak."));

    // Zoomed in: blocks of eight samples a peak, read on demand.
    AudioDetailCache details;
    int arrived = 0;
    details.setReadyHandler([&] { ++arrived; });
    timer.restart();
    check(!details.find(fixture.path, 2, Rate), QStringLiteral("A block was there before it was read."));
    check(waitForEvents([&] { return arrived > 0; }, 10000), QStringLiteral("No fine peaks arrived."));
    const double detailMs = timer.nsecsElapsed() / 1e6;
    const AudioDetailCache::Block block = details.find(fixture.path, 2, Rate);
    bool same = block && block->ok() && block->firstFrame == 2LL * AudioDetailCache::BlockFrames;
    for (qint64 index = 0; same && index < block->count(); ++index) {
        for (int channel = 0; channel < 2; ++channel) {
            float peak = 0.0F;
            for (int frame = 0; frame < AudioDetailCache::FramesPerPeak; ++frame) {
                const qint64 at = block->firstFrame + index * AudioDetailCache::FramesPerPeak + frame;
                peak = std::max(peak, std::abs(fixture.full[at * 2 + channel]));
            }
            same = same && std::abs(block->at(index, channel) - peak) <= AudioPeaks::Scale;
        }
    }
    check(same, QStringLiteral("The fine peaks are not those of the samples."));
    std::printf("fine peaks: one block of %d frames in %.1f ms, %zu bytes\n", AudioDetailCache::BlockFrames, detailMs,
                details.bytes());

    // A copy we can change.
    const QString path = directory.filePath(QStringLiteral("peaks.mp4"));
    QString error;
    require(writeToneFile(path, makeSpec("mp4", "aac", 48000, 2, true, 0.0, 2.0), &error),
            QStringLiteral("Peak fixture: ") + error);
    AudioPeakCache cache;
    QHash<QString, AudioPeakCache::Result> ready;
    cache.addReadyHandler(
        [&](const AudioSourceRef& source, const AudioPeakCache::Result& result) { ready[source.path] = result; });
    cache.request(path);
    check(waitForEvents([&] { return ready.contains(path); }, 10000) && ready[path]->ok(),
          QStringLiteral("The peak cache did not report."));
    const qint64 firstFrames = ready[path] ? ready[path]->frames : 0;
    ready.clear();
    cache.request(path); // cached: reported before request() returns
    check(ready.contains(path) && cache.analysisCount() == 1,
          QStringLiteral("A cached envelope was analysed again."));

    // A changed file (other length; the stamp includes the modification time).
    QThread::msleep(1100);
    require(writeToneFile(path, makeSpec("mp4", "aac", 48000, 2, true, 0.0, 3.0), &error),
            QStringLiteral("Changed peak fixture: ") + error);
    check(cache.find(path) == nullptr, QStringLiteral("A changed file was served from the cache."));
    ready.clear();
    cache.request(path);
    check(waitForEvents([&] { return ready.contains(path); }, 10000) && ready[path]->ok() &&
              ready[path]->frames > firstFrames && cache.analysisCount() == 2,
          QStringLiteral("A changed file was not analysed again."));
    std::printf("cache: %zu bytes, %d analyses for 3 requests (file changed once)\n",
                cache.cachedBytes(), cache.analysisCount());

    // The fine peaks of a file that is written again: not one from before,
    // whether it was there, being read, or the reader still had it open.
    const QString loud = directory.filePath(QStringLiteral("again.wav"));
    const auto writeLevel = [&](float level) {
        const std::vector<float> samples(static_cast<std::size_t>(AudioDetailCache::BlockFrames) * 2, level);
        // In place, as a program does that writes over a file somebody reads.
        const QString made = directory.filePath(QStringLiteral("made.wav"));
        QFile::remove(made);
        WaveFileWriter writer;
        QString failure;
        require(writer.open(made, 2, Rate, &failure) && writer.write(samples.data(), AudioDetailCache::BlockFrames, &failure) &&
                    writer.close(&failure), failure);
        QFile from(made);
        QFile to(loud);
        require(from.open(QIODevice::ReadOnly) && to.open(QIODevice::WriteOnly) && to.write(from.readAll()) == from.size(),
                QStringLiteral("Could not write over the file."));
    };
    const auto levelNow = [&] {
        AudioDetailCache::Block found;
        require(waitForEvents([&] { return (found = details.find(loud, 0, Rate)) != nullptr; }, 10000), QStringLiteral("No fine peaks."));
        return found->at(100, 0);
    };
    writeLevel(0.25F);
    const float before = levelNow();
    writeLevel(0.75F);
    details.forget(loud);
    const float afterwards = levelNow();
    details.forget(loud);
    check(!details.find(loud, 0, Rate), QStringLiteral("A forgotten block is still there."));
    writeLevel(0.5F);
    details.forget(loud); // that one was on its way
    const float last = levelNow();
    std::printf("fine peaks of a file written twice: %.2f, %.2f, %.2f\n", static_cast<double>(before), static_cast<double>(afterwards), static_cast<double>(last));
    check(std::abs(before - 0.25F) < 0.01F && std::abs(afterwards - 0.75F) < 0.01F && std::abs(last - 0.5F) < 0.01F,
          QStringLiteral("The fine peaks are those of the file before."));

    const QString none = directory.filePath(QStringLiteral("none.mp3"));
    cache.request(none);
    check(waitForEvents([&] { return ready.contains(none); }, 10000) && !ready[none]->ok() &&
              cache.find(none) == nullptr,
          QStringLiteral("A missing file did not report an error (or was cached)."));
}

// A 5.1 file: folded to stereo as ever, or with all its channels; the ring
// has the size of what is asked for.
void testNativeChannels(const QTemporaryDir& directory) {
    std::printf("== stream: all channels of the source\n");
    ToneFileSpec spec;
    spec.container = QStringLiteral("wav");
    spec.audioCodec = QStringLiteral("pcm_s16le");
    spec.channels = 6;
    spec.seconds = 1.0;
    const QString path = directory.filePath(QStringLiteral("bed.wav"));
    QString error;
    require(writeToneFile(path, spec, &error), error);
    int rate = 0;
    int count = 0;
    const std::vector<float> reference = decodeAudioReference(path, &rate, &count);
    require(count == 6 && rate == Rate, QStringLiteral("The 5.1 fixture is none."));
    for (const auto mode : {AudioSourceReader::ChannelMode::Stereo, AudioSourceReader::ChannelMode::Native}) {
        const bool native = mode == AudioSourceReader::ChannelMode::Native;
        AudioStream stream(path, Rate, Rate, mode);
        stream.seek(0);
        stream.service(8192);
        std::vector<float> block(4096 * 6);
        SourceChannels got;
        const int frames = stream.read(0, 4096, block.data(), got);
        check(frames == 4096 && got.count == (native ? 6 : 2) && got.isMultichannel() == native,
              QStringLiteral("Wrong channels: %1.").arg(got.count));
        if (native) {
            check(std::equal(block.begin(), block.end(), reference.begin()) && got.maskBits[3] == 3,
                  QStringLiteral("The channels of the bed are not those of the file."));
        }
    }
    // Nothing decoded yet is silence of a known shape.
    AudioStream cold(path, Rate, Rate, AudioSourceReader::ChannelMode::Native);
    std::vector<float> block(512 * MaxSpeakers, 1.0F);
    SourceChannels got;
    check(cold.read(0, 512, block.data(), got) == 0 &&
              std::all_of(block.begin(), block.begin() + 512 * got.count, [](float v) { return v == 0.0F; }),
          QStringLiteral("An unopened stream is not silent."));
}

int main(int argc, char* argv[]) {
    QCoreApplication application(argc, argv);
    QTemporaryDir directory;
    require(directory.isValid(), QStringLiteral("No temporary directory."));
    if (qEnvironmentVariableIsSet("FX_AUDIO_TEST_OUTPUT")) {
        directory.setAutoRemove(false);
        std::printf("files kept in %s\n", qPrintable(directory.path()));
    }
    testReader(directory);
    testNativeChannels(directory);
    const StreamFixture fixture = longFixture(directory);
    testSeekLatencyAndPlayback(fixture);
    testUnderrunAndJumps(fixture);
    testWakeFromTheAudioThread(fixture);
    testEndAndFailure(directory, fixture);
    testConcurrentSeeks(fixture);
    testExportReader(directory, fixture);
    testPeakCache(directory, fixture);
    return finish("audio_stream_tests");
}
