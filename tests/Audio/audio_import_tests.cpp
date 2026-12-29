// Audio import: from a media file to the samples the timeline mixes.
//
// Every fixture (tests/Support/MediaFixtures) carries a known stereo tone
// (left 440 Hz, right 660 Hz) and is written by FFmpeg in the formats users
// import: MP4/MOV/MKV with video (H.264) and AAC, PCM, AC-3 or FLAC sound,
// audio-only WAV and M4A, mono, 5.1, 44.1/48/96 kHz, and audio that starts
// after the first video frame (phone recordings).
//
// 1. Probe: container facts and the length of the media timeline.
// 2. Decode (AudioFileDecoder): 48 kHz stereo float with the right length,
//    level, channel assignment (no swap, mono on both sides at full level,
//    5.1 downmixed), the tone where the media timeline has it (offset kept,
//    AAC priming removed) and much faster than real time.
// 3. Peak cache (AudioPeakCache, the waveform): results on the GUI thread,
//    one analysis per path, peaks equal the full decode, cancel reports nothing.
// 4. Timeline mixer (AudioMixer, streaming): an imported MP4's audio clip starts in the
//    mix exactly where the media timeline puts it (A/V sync).
// 5. More than two channels: beds, sound fields (Ambisonics), and what is
//    neither.
// 6. Failures: missing file, video without audio, damaged data, memory limit.

#include "Support/MediaFixtures.h"
#include "Support/TestCheck.h"

#include "backend/Audio/Stream/AudioPeakCache.h"
#include "backend/Audio/Decode/AudioFileDecoder.h"
#include "backend/Audio/Decode/AudioSourceReader.h"
#include "backend/Audio/Spatial/AmbisonicDecoder.h"
#include "backend/Audio/Playback/AudioMixer.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
}

#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace fxtest;

namespace {

constexpr int MixRate = 48000;
constexpr double Amplitude = 0.5;
// RMS of a sine with the fixture amplitude.
const double ToneRms = Amplitude / std::sqrt(2.0);

struct ImportCase {
    const char* label;
    ToneFileSpec spec;
};

ToneFileSpec makeSpec(const char* container, const char* codec, int rate, int channels,
                      bool video, double audioStart = 0.0, double seconds = 2.0) {
    ToneFileSpec spec;
    spec.container = QString::fromLatin1(container);
    spec.audioCodec = QString::fromLatin1(codec);
    spec.sampleRate = rate;
    spec.channels = channels;
    spec.withVideo = video;
    spec.audioStartSeconds = audioStart;
    spec.seconds = seconds;
    spec.amplitude = Amplitude;
    return spec;
}

std::vector<ImportCase> importCases() {
    return {
        {"mp4 H.264 + AAC 48 kHz", makeSpec("mp4", "aac", 48000, 2, true)},
        {"mp4 H.264 + AAC 44.1 kHz", makeSpec("mp4", "aac", 44100, 2, true)},
        {"mp4 H.264 + AAC mono", makeSpec("mp4", "aac", 48000, 1, true)},
        {"mp4 H.264 + AAC 5.1", makeSpec("mp4", "aac", 48000, 6, true)},
        {"mp4 H.264 + AC-3 5.1", makeSpec("mp4", "ac3", 48000, 6, true)},
        {"mp4 AAC starts 0.5 s late", makeSpec("mp4", "aac", 48000, 2, true, 0.5)},
        {"mov H.264 + PCM", makeSpec("mov", "pcm_s16le", 48000, 2, true)},
        {"mov PCM starts 0.25 s late", makeSpec("mov", "pcm_s16le", 48000, 2, true, 0.25)},
        {"mkv H.264 + FLAC 96 kHz", makeSpec("mkv", "flac", 96000, 2, true)},
        {"m4a AAC 44.1 kHz", makeSpec("m4a", "aac", 44100, 2, false)},
        {"m4a ALAC", makeSpec("m4a", "alac", 48000, 2, false)},
        {"wav PCM 44.1 kHz", makeSpec("wav", "pcm_s16le", 44100, 2, false)},
        {"wav PCM mono", makeSpec("wav", "pcm_s16le", 48000, 1, false)},
    };
}

QString fixturePath(const QTemporaryDir& directory, const ImportCase& testCase) {
    QString name = QString::fromLatin1(testCase.label);
    name.replace(QLatin1Char(' '), QLatin1Char('_'))
        .replace(QLatin1Char('+'), QLatin1Char('_'))
        .replace(QLatin1Char('.'), QLatin1Char('_'));
    return directory.filePath(name + QLatin1Char('.') + testCase.spec.container);
}

bool hasVideoStream(const ToneFileSpec& spec) {
    return spec.withVideo && spec.container != QStringLiteral("wav") &&
           spec.container != QStringLiteral("m4a");
}

// Expected tone frequency of output channel `channel`: mono sources carry the
// left tone on both sides.
double expectedHz(const ToneFileSpec& spec, int channel) {
    return channel == 0 || spec.channels == 1 ? spec.leftHz : spec.rightHz;
}
double otherHz(const ToneFileSpec& spec, int channel) {
    return expectedHz(spec, channel) == spec.leftHz ? spec.rightHz : spec.leftHz;
}

// Checks decoded mixer samples against the fixture; returns a summary line.
QString checkDecodedTone(const QString& label, const ToneFileSpec& spec,
                         const std::vector<float>& samples, int rate) {
    const qint64 frames = static_cast<qint64>(samples.size() / 2);
    const qint64 offsetFrames = std::llround(spec.audioStartSeconds * rate);
    const qint64 toneFrames = std::llround(spec.seconds * rate);
    // AAC/AC-3 end on a whole codec frame: up to one frame (1536) extra.
    check(frames >= offsetFrames + toneFrames - 64 && frames <= offsetFrames + toneFrames + 1600,
          label + QStringLiteral(": %1 frames decoded, expected %2 (offset %3 + tone %4).")
                      .arg(frames)
                      .arg(offsetFrames + toneFrames)
                      .arg(offsetFrames)
                      .arg(toneFrames));

    // Where the tone starts: the media timeline position of the first sample.
    const qint64 onset = firstOnsetFrame(samples, 2, 0.1);
    const qint64 onsetError = onset - offsetFrames;
    check(onset >= 0 && std::abs(onsetError) <= rate * 3 / 1000,
          label + QStringLiteral(": the tone starts at %1 s instead of %2 s (A/V offset %3 ms).")
                      .arg(static_cast<double>(onset) / rate, 0, 'f', 4)
                      .arg(spec.audioStartSeconds, 0, 'f', 4)
                      .arg(1000.0 * static_cast<double>(onsetError) / rate, 0, 'f', 1));
    // Leading silence is silent.
    if (offsetFrames > rate / 100) {
        const ToneAnalysis lead = analyseChannel(samples, 2, 0, rate, spec.leftHz, spec.rightHz,
                                                 0, offsetFrames - rate / 100);
        check(lead.peak < 0.01,
              label + QStringLiteral(": the lead-in before the audio is not silent."));
    }

    // Level and channel content over the steady middle of the tone.
    const qint64 first = offsetFrames + rate / 10;
    const qint64 count = toneFrames - rate / 5;
    QString summary;
    for (int channel = 0; channel < 2; ++channel) {
        const ToneAnalysis analysis = analyseChannel(samples, 2, channel, rate,
                                                     expectedHz(spec, channel),
                                                     otherHz(spec, channel), first, count);
        const QString side = channel == 0 ? QStringLiteral("left") : QStringLiteral("right");
        // A 5.1 downmix may lower the front channels; a mono source must keep
        // its level on both sides (no -3 dB pan law on import).
        const double minimumRms = spec.channels > 2 ? ToneRms * 0.4 : ToneRms * 0.93;
        check(analysis.rms >= minimumRms && analysis.rms <= ToneRms * 1.07,
              label + QStringLiteral(": %1 level %2, expected %3.")
                          .arg(side)
                          .arg(analysis.rms, 0, 'f', 3)
                          .arg(ToneRms, 0, 'f', 3));
        check(analysis.expectedToneRatio > 0.95 && analysis.otherToneRatio < 0.02,
              label + QStringLiteral(": %1 channel carries the wrong tone (%2 Hz share %3, "
                                     "%4 Hz share %5) - channels swapped or mixed?")
                          .arg(side)
                          .arg(expectedHz(spec, channel))
                          .arg(analysis.expectedToneRatio, 0, 'f', 3)
                          .arg(otherHz(spec, channel))
                          .arg(analysis.otherToneRatio, 0, 'f', 3));
        summary += QStringLiteral("%1 rms %2 tone %3  ")
                       .arg(side)
                       .arg(analysis.rms, 0, 'f', 3)
                       .arg(analysis.expectedToneRatio, 0, 'f', 2);
    }
    return summary + QStringLiteral("onset %1 ms").arg(1000.0 * onset / rate, 0, 'f', 1);
}

// --- 1./2. Probe and decode --------------------------------------------------------

void testProbeAndDecode(const QTemporaryDir& directory, QHash<QString, ToneFileSpec>* written) {
    std::printf("== probe and decode\n");
    for (const ImportCase& testCase : importCases()) {
        const QString label = QString::fromLatin1(testCase.label);
        const QString path = fixturePath(directory, testCase);
        QString error;
        // Every fixture uses FFmpeg's built-in encoders: writing must work.
        if (!check(writeToneFile(path, testCase.spec, &error),
                   label + QStringLiteral(": could not write the fixture: ") + error)) {
            continue;
        }
        written->insert(path, testCase.spec);
        const bool video = hasVideoStream(testCase.spec);

        const AudioSourceInfo info = AudioFileDecoder::probe(path);
        check(info.hasAudio, label + QStringLiteral(": probe found no audio."));
        check(info.hasVideo == video, label + QStringLiteral(": probe video flag is wrong."));
        check(info.sampleRate == testCase.spec.sampleRate &&
                  info.channels == testCase.spec.channels,
              label + QStringLiteral(": probe reports %1 Hz / %2 ch.")
                          .arg(info.sampleRate)
                          .arg(info.channels));
        // Media timeline length: the video's with video, else the audio's.
        const double expectedSeconds =
            video ? testCase.spec.seconds : testCase.spec.seconds + testCase.spec.audioStartSeconds;
        check(std::abs(static_cast<double>(info.durationUs) / 1e6 - expectedSeconds) < 0.05,
              label + QStringLiteral(": probed length %1 s, expected %2 s.")
                          .arg(static_cast<double>(info.durationUs) / 1e6)
                          .arg(expectedSeconds));

        QElapsedTimer timer;
        timer.start();
        const DecodedAudio decoded = AudioFileDecoder::decode(path, MixRate);
        const qint64 elapsedMs = timer.elapsed();
        check(decoded.ok(), label + QStringLiteral(": decode failed: ") + decoded.error);
        check(decoded.sampleRate == MixRate && !decoded.truncated,
              label + QStringLiteral(": wrong rate or truncated."));
        const QString summary = checkDecodedTone(label, testCase.spec, decoded.samples, MixRate);
        std::printf("%-30s %-9s %5d Hz %d ch -> %.3f s in %3lld ms | %s\n", testCase.label,
                    qPrintable(info.codec), info.sampleRate, info.channels,
                    static_cast<double>(decoded.frames()) / MixRate,
                    static_cast<long long>(elapsedMs), qPrintable(summary));
        std::fflush(stdout);
    }

    // A source decoded at another mixer rate (44.1 kHz output device).
    const ImportCase first = importCases().front();
    const DecodedAudio at44 = AudioFileDecoder::decode(fixturePath(directory, first), 44100);
    check(at44.ok() && at44.sampleRate == 44100,
          QStringLiteral("Decoding for a 44.1 kHz mixer failed: ") + at44.error);
    checkDecodedTone(QStringLiteral("mp4 at 44.1 kHz mixer rate"), first.spec, at44.samples,
                     44100);
}

// Long phone-style clip: must decode far faster than real time (the former
// Qt decoder took ~65 s for 90 s, leaving the clip silent meanwhile).
void testDecodeSpeed(const QTemporaryDir& directory) {
    std::printf("== decode speed\n");
    const ToneFileSpec spec = makeSpec("mp4", "aac", 48000, 2, true, 0.0, 120.0);
    const QString path = directory.filePath(QStringLiteral("long-120s.mp4"));
    QString error;
    require(writeToneFile(path, spec, &error),
            QStringLiteral("Could not write the long fixture: ") + error);
    QElapsedTimer timer;
    timer.start();
    const DecodedAudio decoded = AudioFileDecoder::decode(path, MixRate);
    const qint64 elapsedMs = timer.elapsed();
    std::printf("120 s mp4 decoded in %lld ms (%.0fx real time)\n",
                static_cast<long long>(elapsedMs),
                120000.0 / static_cast<double>(std::max<qint64>(1, elapsedMs)));
    check(decoded.ok() && std::abs(decoded.frames() - 120LL * MixRate) < 2048,
          QStringLiteral("The long clip did not decode completely."));
    check(elapsedMs < 12000, QStringLiteral("Decoding 120 s took %1 ms: not much faster than "
                                            "real time.")
                                 .arg(elapsedMs));
}

// --- 3. Peak cache ----------------------------------------------------------------------

// The waveform's worker path (AudioPeakCache) over every fixture: reports on
// the GUI thread, one analysis per path however often it is requested, the
// streamed peaks equal the peaks of the full decode, cancelled requests
// report nothing.
void testPeakCache(const QHash<QString, ToneFileSpec>& written) {
    std::printf("== peak cache\n");
    AudioPeakCache cache;
    QHash<QString, AudioPeakCache::Result> results;
    int reports = 0;
    cache.addReadyHandler([&](const AudioSourceRef& source, const AudioPeakCache::Result& result) {
        check(QThread::currentThread() == QCoreApplication::instance()->thread(),
              QStringLiteral("The peak cache reported off the GUI thread."));
        results.insert(source.path, result);
        ++reports;
    });
    for (auto it = written.cbegin(); it != written.cend(); ++it) {
        cache.request(it.key());
        cache.request(it.key()); // requested twice: analysed once
    }
    check(QTest::qWaitFor([&] { return cache.isIdle(); }, 60000),
          QStringLiteral("The peak cache did not finish."));
    check(reports == written.size() && cache.analysisCount() == written.size(),
          QStringLiteral("%1 reports and %2 analyses for %3 sources.")
              .arg(reports)
              .arg(cache.analysisCount())
              .arg(written.size()));
    for (auto it = written.cbegin(); it != written.cend(); ++it) {
        const AudioPeakCache::Result result = results.value(it.key());
        if (!check(result && result->ok(), QStringLiteral("Peak cache: no result for ") + it.key())) {
            continue;
        }
        // Reference: every channel of the source, read at once.
        AudioSourceReader reader;
        const bool opened = reader.open(it.key(), AudioPeakCache::AnalysisRate, AudioSourceReader::ChannelMode::Native);
        const int stride = reader.channels().count;
        const int width = reader.channels().mono ? 1 : stride;
        std::vector<float> samples(static_cast<std::size_t>(result->frames + 4096) * static_cast<std::size_t>(stride));
        const int frames = opened ? reader.read(samples.data(), static_cast<int>(result->frames + 4096)) : 0;
        std::vector<std::uint16_t> expected;
        for (int first = 0; first < frames; first += AudioPeaks::FramesPerPeak) {
            const int last = std::min(frames, first + AudioPeaks::FramesPerPeak);
            for (int channel = 0; channel < width; ++channel) {
                float peak = 0.0F;
                for (int frame = first; frame < last; ++frame) {
                    peak = std::max(peak, std::abs(samples[static_cast<std::size_t>(frame * stride + channel)]));
                }
                expected.push_back(AudioPeaks::encoded(peak));
            }
        }
        check(frames > 0 && result->frames == frames && result->width == width && result->values == expected,
              QStringLiteral("Peak cache: the peaks of %1 differ from the full decode.")
                  .arg(QFileInfo(it.key()).fileName()));
    }
    std::printf("%d sources analysed, %d reports, %zu bytes cached\n",
                static_cast<int>(written.size()), reports, cache.cachedBytes());

    // Cached: answered right away, no new analysis.
    const QString any = written.cbegin().key();
    const int analyses = cache.analysisCount();
    reports = 0;
    cache.request(any);
    check(reports == 1 && cache.analysisCount() == analyses,
          QStringLiteral("A cached envelope was not answered from RAM."));

    // Cancelled requests (after the cache is emptied) report nothing.
    cache.clear();
    reports = 0;
    cache.request(any);
    cache.cancel(any);
    cache.request(any);
    cache.cancelAll();
    QTest::qWait(300);
    check(reports == 0, QStringLiteral("Cancelled analyses were reported."));
    check(cache.isIdle() && cache.cachedBytes() == 0,
          QStringLiteral("The cache is not idle and empty after clear()/cancelAll()."));
}

// --- 4. Timeline mixer ---------------------------------------------------------------

// The audio clip of an imported MP4 (linked to its video clip) at timeline
// frame 10: the tone must start at frame 10 + the file's audio offset.
void testMixerImport(const QTemporaryDir& directory) {
    std::printf("== timeline mixer\n");
    for (const double audioStart : {0.0, 0.5}) {
        const ToneFileSpec spec = makeSpec("mp4", "aac", 48000, 2, true, audioStart, 2.0);
        const QString path =
            directory.filePath(QStringLiteral("mixer-%1.mp4").arg(static_cast<int>(audioStart * 10)));
        QString error;
        require(writeToneFile(path, spec, &error), QStringLiteral("Mixer fixture: ") + error);

        AudioMixer mixer;
        mixer.setOutputEnabled(false);
        mixer.setFrameRate(FrameRate(24, 1));
        AudioMix plain;
        plain.setLimiterCeiling(std::nullopt); // its band limit rings past the end of a clip
        mixer.setMix(plain);
        mixer.setMasterVolume(1.0F);
        const int rate = mixer.sampleRate();

        AudioMixerClip clip;
        clip.id = 1;
        clip.sourcePath = path;
        clip.startFrame = 10;
        clip.durationFrames = 48; // the clip length of the 2 s video
        clip.trackId = 100;
        mixer.setClips({clip});
        const qint64 clipStart = FrameRate(24, 1).timeOfFrame(10).roundScaled(rate);
        const int frames = rate * 3;
        std::vector<float> output(static_cast<std::size_t>(frames) * 2);
        // Pulled in device-sized blocks; the streams are cued before each
        // (render() mixes what they hold).
        constexpr int Block = 4800;
        bool cued = true;
        for (int first = 0; first < frames; first += Block) {
            const int count = std::min(Block, frames - first);
            cued = mixer.cue(first, 5000) && cued;
            mixer.render(first, output.data() + static_cast<std::size_t>(first) * 2, count);
        }
        check(cued, QStringLiteral("The mixer streams were not ready in time."));
        const qint64 onset = firstOnsetFrame(output, 2, 0.1);
        const qint64 expected = clipStart + std::llround(audioStart * rate);
        std::printf("audio offset %.2f s: tone at %.4f s in the mix, expected %.4f s\n",
                    audioStart, static_cast<double>(onset) / rate,
                    static_cast<double>(expected) / rate);
        check(std::abs(onset - expected) <= rate * 3 / 1000,
              QStringLiteral("Mixer: the MP4 audio (offset %1 s) starts %2 ms off its video.")
                  .arg(audioStart)
                  .arg(1000.0 * static_cast<double>(onset - expected) / rate, 0, 'f', 1));
        const ToneAnalysis left = analyseChannel(output, 2, 0, rate, spec.leftHz, spec.rightHz,
                                                 expected + rate / 10, rate / 2);
        check(std::abs(left.rms - ToneRms) < ToneRms * 0.07,
              QStringLiteral("Mixer: wrong level %1 of the imported audio.").arg(left.rms));
        // The clip ends with its video: silence after frame 10 + 48.
        const qint64 clipEnd = FrameRate(24, 1).timeOfFrame(58).roundScaled(rate);
        const ToneAnalysis after = analyseChannel(output, 2, 0, rate, spec.leftHz, spec.rightHz,
                                                  clipEnd + 1, rate / 4);
        check(after.peak == 0.0, QStringLiteral("Mixer: audio continues after the clip end."));
        // start() in the middle of the clip: cues the MP4 stream there and
        // waits at most AudioMixer::StartWaitMs.
        mixer.start(1000000);
        std::printf("start at 1 s: waited %.1f ms for the MP4 stream\n",
                    mixer.lastStartWaitUs() / 1000.0);
        check(mixer.lastStartWaitUs() < (AudioMixer::StartWaitMs + 20) * 1000 &&
                  mixer.cue(rate, 0),
              QStringLiteral("start() did not get the stream ready in time."));
        mixer.stop();

        // The device rate changes (44.1 kHz): the streams are rebuilt at the
        // new rate and the tone stays at the same time in the mix.
        mixer.setSampleRateForTesting(44100);
        const int newRate = mixer.sampleRate();
        const qint64 newClipStart = FrameRate(24, 1).timeOfFrame(10).roundScaled(newRate);
        const qint64 newExpected = newClipStart + std::llround(audioStart * newRate);
        const int newFrames = newRate * 3;
        std::vector<float> resampled(static_cast<std::size_t>(newFrames) * 2);
        bool newCued = true;
        for (int first = 0; first < newFrames; first += Block) {
            const int count = std::min(Block, newFrames - first);
            newCued = mixer.cue(first, 5000) && newCued;
            mixer.render(first, resampled.data() + static_cast<std::size_t>(first) * 2, count);
        }
        const qint64 newOnset = firstOnsetFrame(resampled, 2, 0.1);
        const ToneAnalysis newLeft = analyseChannel(resampled, 2, 0, newRate, spec.leftHz,
                                                    spec.rightHz, newExpected + newRate / 10,
                                                    newRate / 2);
        std::printf("after a switch to %d Hz: tone at %.4f s, expected %.4f s, tone ratio %.2f\n",
                    newRate, static_cast<double>(newOnset) / newRate,
                    static_cast<double>(newExpected) / newRate, newLeft.expectedToneRatio);
        check(newRate == 44100 && newCued && std::abs(newOnset - newExpected) <= newRate * 3 / 1000,
              QStringLiteral("Mixer: after the rate change the audio is off its video."));
        check(std::abs(newLeft.rms - ToneRms) < ToneRms * 0.07 &&
                  newLeft.expectedToneRatio > 0.9,
              QStringLiteral("Mixer: wrong tone after the rate change (tone ratio %1, rms %2).")
                  .arg(newLeft.expectedToneRatio)
                  .arg(newLeft.rms));
    }
}

// --- 5. Failures ---------------------------------------------------------------------

void testFailures(const QTemporaryDir& directory) {
    std::printf("== failures\n");
    const DecodedAudio missing =
        AudioFileDecoder::decode(directory.filePath(QStringLiteral("missing.mp4")), MixRate);
    check(!missing.ok() && !missing.error.isEmpty(), QStringLiteral("A missing file decoded."));

    const ToneFileSpec silent = makeSpec("mp4", "", 48000, 2, true);
    const QString videoOnly = directory.filePath(QStringLiteral("video-only.mp4"));
    QString error;
    require(writeToneFile(videoOnly, silent, &error),
            QStringLiteral("Video-only fixture: ") + error);
    const AudioSourceInfo info = AudioFileDecoder::probe(videoOnly);
    check(info.hasVideo && !info.hasAudio, QStringLiteral("Video-only MP4: wrong probe."));
    const DecodedAudio noAudio = AudioFileDecoder::decode(videoOnly, MixRate);
    check(!noAudio.ok() && noAudio.error.contains(QStringLiteral("no audio")),
          QStringLiteral("Video-only MP4 must fail with 'no audio': ") + noAudio.error);

    const QString garbage = directory.filePath(QStringLiteral("garbage.mp4"));
    QFile file(garbage);
    require(file.open(QIODevice::WriteOnly), QStringLiteral("Could not write garbage file."));
    QByteArray bytes(64 * 1024, '\0');
    for (int index = 0; index < bytes.size(); ++index) {
        bytes[index] = static_cast<char>((index * 7919) & 0xFF);
    }
    file.write(bytes);
    file.close();
    const DecodedAudio damaged = AudioFileDecoder::decode(garbage, MixRate);
    check(!damaged.ok(), QStringLiteral("A damaged file decoded without error."));

    // Memory limit: the start is kept and the result marked truncated.
    const ToneFileSpec spec = makeSpec("wav", "pcm_s16le", 48000, 2, false, 0.0, 2.0);
    const QString wav = directory.filePath(QStringLiteral("limit.wav"));
    require(writeToneFile(wav, spec, &error), QStringLiteral("Limit fixture: ") + error);
    const DecodedAudio limited = AudioFileDecoder::decode(wav, MixRate, MixRate * 2);
    check(limited.truncated && limited.frames() == MixRate,
          QStringLiteral("The memory limit kept %1 frames.").arg(limited.frames()));

    // Cancel: a set flag stops the decode.
    std::atomic<bool> cancel{true};
    const DecodedAudio cancelled = AudioFileDecoder::decode(wav, MixRate, 0, &cancel);
    check(cancelled.cancelled && !cancelled.ok(),
          QStringLiteral("Cancel did not stop the decode."));
    std::printf("missing, video-only, damaged, limit and cancel handled\n");
}

} // namespace

// A 5.1 file in the running mixer: a bed on a surround track, its downmix on
// a stereo track, and back while playing.
void testBedPlayback(const QTemporaryDir& directory) {
    std::printf("== a 5.1 file in the mixer\n");
    ToneFileSpec spec;
    spec.container = QStringLiteral("wav");
    spec.audioCodec = QStringLiteral("pcm_s16le");
    spec.channels = 6; // tones on L and R, the rest silent
    spec.seconds = 3.0;
    const QString path = directory.filePath(QStringLiteral("bed.wav"));
    QString error;
    require(writeToneFile(path, spec, &error), error);
    AudioMixer mixer;
    mixer.setOutputEnabled(false);
    mixer.setFrameRate(FrameRate(24, 1));
    AudioMixerClip clip;
    clip.id = 1;
    clip.sourcePath = path;
    clip.durationFrames = 72;
    clip.trackId = 5;
    mixer.setClips({clip});
    qint64 sample = 0;
    std::vector<float> output(4800 * 2);
    for (const AudioTrackMode mode : {AudioTrackMode::Surround, AudioTrackMode::Stereo, AudioTrackMode::Surround}) {
        AudioMix mix;
        mix.setLayout(SpeakerLayout::Surround51);
        mix.setLfeFilter(LfeFilter::Off); // its all-pass reshapes a hard start
        AudioTrackMix strip;
        strip.mode = mode;
        mix.setTrack(5, strip);
        mixer.setMix(mix);
        check(mixer.activeStreamCount() == 1 && mixer.cue(sample, 5000),
              QStringLiteral("The stream is not ready after a change of mode."));
        mixer.takeLevels();
        for (int block = 0; block < 4; ++block) {
            mixer.cue(sample, 5000);
            mixer.render(sample, output.data(), 4800);
            sample += 4800;
        }
        const AudioMixer::Levels levels = mixer.takeLevels();
        // As an object it would come from the centre in front.
        check(levels.sources.count(5) == 1 && levels.sources.at(5).count == 6 &&
                  std::abs(levels.master[0] - 0.5F) < 0.02F && std::abs(levels.master[1] - 0.5F) < 0.02F &&
                  levels.master[2] < 1e-3F && levels.master[4] < 1e-3F,
              QStringLiteral("Wrong channels: L %1, R %2, C %3.").arg(levels.master[0]).arg(levels.master[1])
                  .arg(levels.master[2]));
    }
}

// A WAV file with the constant 0.02 * (n + 1) on channel n. `mask` below 0:
// a plain header, which has no word for speakers.
QString writeLevels(const QTemporaryDir& directory, int channels, qint64 mask) {
    constexpr int Frames = 4800;
    QByteArray format;
    QByteArray samples;
    const auto put = [](QByteArray& to, quint64 value, int bytes) {
        for (int index = 0; index < bytes; ++index) {
            to.append(static_cast<char>(value >> (8 * index) & 0xFFU));
        }
    };
    put(format, mask < 0 ? 1U : 0xFFFEU, 2);
    put(format, static_cast<quint64>(channels), 2);
    put(format, MixRate, 4);
    put(format, static_cast<quint64>(MixRate * channels * 3), 4);
    put(format, static_cast<quint64>(channels * 3), 2);
    put(format, 24, 2);
    if (mask >= 0) {
        put(format, 22, 2);
        put(format, 24, 2);
        put(format, static_cast<quint64>(mask), 4);
        format += QByteArray::fromHex("0100000000001000800000aa00389b71");
    }
    for (int frame = 0; frame < Frames; ++frame) {
        for (int channel = 0; channel < channels; ++channel) {
            put(samples, static_cast<quint64>(std::lround(0.02 * (channel + 1) * 8388608.0)), 3);
        }
    }
    QByteArray bytes("RIFF");
    put(bytes, static_cast<quint64>(20 + format.size() + 8 + samples.size()), 4);
    bytes += "WAVEfmt ";
    put(bytes, static_cast<quint64>(format.size()), 4);
    bytes += format + "data";
    put(bytes, static_cast<quint64>(samples.size()), 4);
    QFile file(directory.filePath(QStringLiteral("levels-%1-%2.wav").arg(channels).arg(mask)));
    require(file.open(QIODevice::WriteOnly) && file.write(bytes + samples) == bytes.size() + samples.size(),
            QStringLiteral("Could not write a file."));
    return file.fileName();
}

// An Opus file (Matroska) that says it is a sound field of 1st order, with
// `extra` channels beside it (channel mapping family 2, RFC 8486); a tone on
// one channel. FFmpeg writes it as separate channels, the header is patched.
QString writeOpusField(const QTemporaryDir& directory, int extra, int loud) {
    const QString path = directory.filePath(QStringLiteral("field-%1-%2.mka").arg(extra).arg(loud));
    const int channels = 4 + extra;
    const auto ok = [](int status) { require(status >= 0, QStringLiteral("FFmpeg cannot write the Opus fixture.")); };
    AVFormatContext* file = nullptr;
    ok(avformat_alloc_output_context2(&file, nullptr, "matroska", path.toUtf8().constData()));
    const AVCodec* codec = avcodec_find_encoder_by_name("libopus");
    require(codec != nullptr, QStringLiteral("No Opus encoder."));
    AVCodecContext* context = avcodec_alloc_context3(codec);
    context->sample_fmt = AV_SAMPLE_FMT_FLT;
    context->sample_rate = MixRate;
    context->bit_rate = 128000LL * channels;
    context->time_base = {1, MixRate};
    context->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    av_channel_layout_default(&context->ch_layout, channels);
    ok(av_opt_set_int(context->priv_data, "mapping_family", 255, 0));
    ok(avcodec_open2(context, codec, nullptr));
    AVStream* stream = avformat_new_stream(file, nullptr);
    ok(avcodec_parameters_from_context(stream->codecpar, context));
    require(stream->codecpar->extradata_size > 18, QStringLiteral("No Opus header."));
    stream->codecpar->extradata[18] = 2;
    ok(avio_open(&file->pb, path.toUtf8().constData(), AVIO_FLAG_WRITE));
    ok(avformat_write_header(file, nullptr));
    AVFrame* frame = av_frame_alloc();
    AVPacket* packet = av_packet_alloc();
    for (int block = 0; block <= 40; ++block) {
        if (block < 40) {
            frame->nb_samples = context->frame_size;
            frame->format = AV_SAMPLE_FMT_FLT;
            frame->pts = static_cast<int64_t>(block) * context->frame_size;
            ok(av_channel_layout_copy(&frame->ch_layout, &context->ch_layout));
            ok(av_frame_get_buffer(frame, 0));
            auto* samples = reinterpret_cast<float*>(frame->data[0]);
            for (int index = 0; index < frame->nb_samples * channels; ++index) {
                samples[index] = index % channels == loud ? static_cast<float>(
                    0.5 * std::sin(0.0576 * (static_cast<double>(frame->pts) + index / channels))) : 0.0F;
            }
        }
        ok(avcodec_send_frame(context, block < 40 ? frame : nullptr));
        av_frame_unref(frame);
        while (avcodec_receive_packet(context, packet) >= 0) {
            av_packet_rescale_ts(packet, context->time_base, stream->time_base);
            ok(av_interleaved_write_frame(file, packet));
        }
    }
    ok(av_write_trailer(file));
    av_packet_free(&packet);
    av_frame_free(&frame);
    avcodec_free_context(&context);
    avio_closep(&file->pb);
    avformat_free_context(file);
    return path;
}

void testMultichannelFiles(const QTemporaryDir& directory) {
    std::printf("== beds and sound fields\n");
    struct Case {
        int channels;
        qint64 mask;
        int order;           // expected
        int count;           // expected, native
        std::uint64_t speakers; // expected as a bed
    };
    for (const Case& each : {Case{4, -1, 1, 4, 0x33}, Case{4, 0, 1, 4, 0x33}, Case{4, 0x33, 0, 4, 0x33},
                             Case{9, -1, 2, 9, 0x180000637}, Case{16, -1, 3, 16, 0}, Case{6, -1, 0, 6, 0x3F},
                             Case{12, 0x2D63F, 0, 12, 0x2D63F}, Case{20, -1, 0, 2, 0}}) {
        const QString path = writeLevels(directory, each.channels, each.mask);
        const QString label = QStringLiteral("%1 channels, mask %2: ").arg(each.channels).arg(each.mask);
        AudioSourceReader reader;
        const bool opened = reader.open(path, MixRate, AudioSourceReader::ChannelMode::Native);
        const SourceChannels source = reader.channels();
        std::vector<float> samples(static_cast<std::size_t>(100 * source.count));
        if (!opened || reader.read(samples.data(), 100) != 100) {
            // No downmix is known for so many channels.
            check(each.channels == 20, label + QStringLiteral("cannot be read: ") + reader.error());
            continue;
        }
        check(source.count == each.count && source.ambisonicOrder == each.order,
              label + QStringLiteral("read as %1 channels of order %2.").arg(source.count).arg(source.ambisonicOrder));
        std::uint64_t speakers = 0;
        bool inPlace = true;
        for (int channel = 0; channel < source.count && source.count > 2; ++channel) {
            speakers |= std::uint64_t{1} << source.maskBits[static_cast<std::size_t>(channel)];
            inPlace = inPlace && std::abs(samples[static_cast<std::size_t>(50 * source.count + channel)] -
                                          0.02F * static_cast<float>(channel + 1)) < 1e-5F;
        }
        check(inPlace, label + QStringLiteral("the channels are mixed up."));
        check(each.speakers == 0 || speakers == each.speakers, label + QStringLiteral("other speakers: %1.").arg(speakers, 0, 16));
        if (each.order > 0) {
            // In stereo: two cardioids of the first two channels.
            AudioSourceReader stereo;
            require(stereo.open(path, MixRate) && stereo.read(samples.data(), 100) == 100, stereo.error());
            check(stereo.channels().count == 2 &&
                      std::abs(samples[100] - AmbisonicDecoder::StereoGain * 0.06F) < 1e-5F &&
                      std::abs(samples[101] + AmbisonicDecoder::StereoGain * 0.02F) < 1e-5F,
                  label + QStringLiteral("wrong stereo downmix."));
        }
    }
    // Named by the file; a stereo pair beside the field stays in stereo.
    for (const auto& [extra, loud] : {std::pair(0, 1), std::pair(0, 3), std::pair(2, 1), std::pair(2, 5)}) {
        const QString path = writeOpusField(directory, extra, loud);
        AudioSourceReader native;
        require(native.open(path, MixRate, AudioSourceReader::ChannelMode::Native), native.error());
        const SourceChannels source = native.channels();
        check(extra == 0 ? source.count == 4 && source.ambisonicOrder == 1 : source.count == 2,
              QStringLiteral("An Opus sound field is read as %1 channels.").arg(source.count));
        AudioSourceReader reader;
        require(reader.open(path, MixRate), reader.error());
        std::vector<float> samples(2 * 9600);
        require(reader.read(samples.data(), 9600) == 9600, reader.error());
        double sum = 0.0;
        double cross = 0.0;
        std::array<double, 2> power{};
        for (std::size_t frame = 4800; frame < 9600; ++frame) {
            const double l = static_cast<double>(samples[frame * 2]);
            const double r = static_cast<double>(samples[frame * 2 + 1]);
            power[0] += l * l / 4800.0;
            power[1] += r * r / 4800.0;
            cross += l * r / 4800.0;
        }
        sum = power[0] + power[1];
        const double field = 0.125 * 0.375; // of the tone, times StereoGain squared
        const bool right = loud == 1   ? std::abs(power[0] / field - 1.0) < 0.1 && cross < -0.9 * field
                           : loud == 3 ? sum < 1e-4 // front minus back: not in this downmix
                                       : power[0] < 1e-4 && std::abs(power[1] / 0.125 - 1.0) < 0.1;
        check(right, QStringLiteral("Opus field, %1 beside it, tone on %2: %3 / %4 in stereo.").arg(extra).arg(loud)
                         .arg(power[0]).arg(power[1]));
    }
}

int main(int argc, char* argv[]) {
    QCoreApplication application(argc, argv);
    QTemporaryDir directory;
    require(directory.isValid(), QStringLiteral("No temporary directory."));
    if (qEnvironmentVariableIsSet("FX_AUDIO_TEST_OUTPUT")) {
        directory.setAutoRemove(false);
        std::printf("files kept in %s\n", qPrintable(directory.path()));
    }
    QHash<QString, ToneFileSpec> written;
    testProbeAndDecode(directory, &written);
    testDecodeSpeed(directory);
    testPeakCache(written);
    testMixerImport(directory);
    testBedPlayback(directory);
    testMultichannelFiles(directory);
    testFailures(directory);
    return finish("audio_import_tests");
}
