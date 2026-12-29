// What runs between threads while the program plays and records: the ring, the
// envelopes of the timeline lanes, the spectrum, takes from an input in memory.

#include "MemoryInput.h"
#include "Suites.h"

#include "Support/TestCheck.h"

#include "backend/Audio/Meter/SpectrumAnalyzer.h"
#include "backend/Audio/Playback/AudioMixer.h"
#include "backend/Audio/Record/AudioRecorder.h"
#include "backend/Audio/Record/WaveFileWriter.h"
#include "Support/MediaFixtures.h"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <QThread>

#include <chrono>
#include <cmath>
#include <thread>

using fxtest::check;
using fxtest::require;
using protests::MemoryInput;

namespace {

constexpr int Rate = 48000;
constexpr double Pi = 3.14159265358979323846;

void testRing() {
    std::printf("== ring between two threads\n");
    SpscRing<std::uint32_t> ring(1000);
    constexpr std::uint32_t Count = 4000000;
    std::thread writer([&] {
        std::array<std::uint32_t, 61> block{};
        for (std::uint32_t next = 0; next < Count;) {
            const std::size_t count = std::min<std::size_t>(block.size(), Count - next);
            for (std::size_t index = 0; index < count; ++index) {
                block[index] = next + static_cast<std::uint32_t>(index);
            }
            const std::size_t written = ring.write(block.data(), count);
            next += static_cast<std::uint32_t>(written);
            if (written == 0) {
                std::this_thread::yield();
            }
        }
    });
    std::array<std::uint32_t, 97> block{};
    bool inOrder = true;
    std::uint32_t expected = 0;
    while (expected < Count) {
        const std::size_t count = ring.read(block.data(), block.size());
        for (std::size_t index = 0; index < count; ++index) {
            inOrder = inOrder && block[index] == expected++;
        }
        if (count == 0) {
            std::this_thread::yield();
        }
    }
    writer.join();
    check(inOrder && ring.size() == 0, QStringLiteral("everything arrives once and in order"));
}

void testLanes() {
    std::printf("== envelopes of the timeline lanes\n");
    AudioMixer mixer;
    mixer.setOutputEnabled(false);
    mixer.setSampleRateForTesting(Rate);
    mixer.setFrameRate(FrameRate{24, 1});
    std::vector<float> samples(static_cast<std::size_t>(2 * Rate * 2));
    for (std::size_t frame = 0; frame < samples.size() / 2; ++frame) {
        samples[frame * 2] = samples[frame * 2 + 1] =
            static_cast<float>(0.5 * std::sin(2.0 * Pi * 375.0 * static_cast<double>(frame) / Rate)); // whole waves per bin
    }
    mixer.setSourceSamplesForTesting(QStringLiteral("tone"), samples);
    AudioMix mix;
    mix.setLayout(SpeakerLayout::Surround51);
    mix.setLfeFilter(LfeFilter::Off);
    AudioTrackMix track;
    track.mode = AudioTrackMode::Direct;
    track.speakers.set(2, 0.0F);
    track.speakers.set(3, 8.0F); // too loud
    mix.setTrack(4, track);
    mix.setTrack(5, track);
    mixer.setMix(mix);
    AudioMixerClip clip;
    clip.id = 1;
    clip.trackId = 4;
    clip.sourcePath = QStringLiteral("tone");
    clip.durationFrames = 48;
    AudioMixerClip other = clip;
    other.id = 2;
    other.trackId = 5;
    mixer.setClips({clip, other});
    mixer.setWatchedTracks({4});
    require(mixer.cue(0, 3000), QStringLiteral("cue"));

    std::vector<float> out(960);
    std::map<std::int64_t, int> seen;
    LaneBin bin;
    double wrong = 0.0;
    long long allocated = 0;
    const auto take = [&] {
        while (mixer.popLaneBin(&bin)) {
            ++seen[bin.bin];
            check(bin.trackId == 4 && bin.channels == 6, QStringLiteral("only the watched track"));
            if (bin.bin >= 1 && bin.bin < 90) {
                wrong = std::max(wrong, std::abs(static_cast<double>(LaneBin::unpack(bin.high[2])) - 0.5));
                wrong = std::max(wrong, std::abs(static_cast<double>(LaneBin::unpack(bin.low[2])) + 0.5));
                wrong = std::max(wrong, std::abs(static_cast<double>(LaneBin::unpack(bin.high[3])) - 0.5 * std::pow(10.0, 0.4)));
                check(bin.high[0] == 0 && LaneBin::unpack(bin.high[3]) > 1.0F, QStringLiteral("each speaker on its own, clipping included"));
            }
        }
    };
    for (qint64 at = 0; at < Rate; at += 480) {
        const long long before = protests::allocations;
        mixer.render(at, out.data(), 480);
        allocated += protests::allocations - before;
        if (at % 4800 == 0) {
            take();
            QThread::msleep(10);
        }
    }
    take();
    check(wrong < 5e-3, QStringLiteral("the envelope is what is mixed, off by %1").arg(wrong));
    check(seen.size() >= 90 && std::all_of(seen.begin(), seen.end(), [](const auto& entry) { return entry.second == 1; }),
          QStringLiteral("one bin for every piece of the timeline: %1").arg(seen.size()));
    check(allocated == 0, QStringLiteral("no allocation on the audio thread: %1").arg(allocated));

    // Nobody reads: the audio thread neither waits nor writes over anything.
    for (int turn = 0; turn < 60; ++turn) {
        for (qint64 at = 0; at < Rate; at += 480) {
            mixer.render(at, out.data(), 480);
        }
    }
    int waiting = 0;
    while (mixer.popLaneBin(&bin)) {
        ++waiting;
    }
    check(waiting > 1000 && waiting <= 4096, QStringLiteral("a full ring drops: %1").arg(waiting));
    mixer.setWatchedTracks({});
    mixer.render(0, out.data(), 480);
    mixer.render(480, out.data(), 480);
    while (mixer.popLaneBin(&bin)) {
        check(bin.bin <= 1, QStringLiteral("nothing is measured for closed lanes"));
    }

    // Silent speakers are a matter of the ear: the meters go on.
    mixer.setSilentSpeakers(1U << 2 | 1U << 3);
    mixer.takeLevels();
    float loudest = 0.0F;
    mixer.cue(0, 1000);
    for (qint64 at = 0; at < 9600; at += 480) {
        mixer.render(at, out.data(), 480);
        for (const float value : out) {
            loudest = std::max(loudest, at > 4800 ? std::abs(value) : 0.0F);
        }
    }
    const float measured = mixer.takeLevels().master[2];
    check(loudest < 1e-4F && measured > 0.3F, QStringLiteral("a muted speaker is measured, not heard: %1, %2").arg(loudest).arg(measured));
}

void testSpectrum() {
    std::printf("== spectrum\n");
    SpectrumAnalyzer analyzer;
    std::vector<float> samples(8192);
    const int bin = 85; // 996 Hz
    for (std::size_t frame = 0; frame < samples.size(); ++frame) {
        samples[frame] = static_cast<float>(0.5 * std::sin(2.0 * Pi * bin * static_cast<double>(frame) / SpectrumAnalyzer::Points));
    }
    const long long before = protests::allocations;
    analyzer.add(samples.data(), static_cast<int>(samples.size()));
    const auto levels = analyzer.update(1000.0F);
    check(protests::allocations == before, QStringLiteral("no allocation"));
    check(std::abs(levels[bin] + 6.02F) < 0.05F && levels[bin + 20] < -100.0F, QStringLiteral("a tone where it belongs: %1 dB").arg(levels[bin]));
    analyzer.add(std::vector<float>(SpectrumAnalyzer::Points).data(), SpectrumAnalyzer::Points);
    check(std::abs(analyzer.update(3.0F)[bin] + 9.02F) < 0.05F, QStringLiteral("falls slowly"));
    analyzer.clear();
    check(analyzer.update(3.0F)[bin] == SpectrumAnalyzer::FloorDb, QStringLiteral("cleared at once"));
}

// An input in memory. push() is the thread of the device.
std::vector<float> fileSamples(const QString& path, int channels) {
    int rate = 0;
    int found = 0;
    std::vector<float> samples = fxtest::decodeAudioReference(path, &rate, &found);
    check(rate == Rate && found == channels, QStringLiteral("48 kHz with %1 channels").arg(channels));
    return samples;
}

void testRecording(const QTemporaryDir& directory) {
    std::printf("== recording\n");
    MemoryInput* input = nullptr;
    AudioRecorder recorder(std::make_unique<MemoryInput>(Rate, &input));
    QString error;
    check(!recorder.begin(directory.filePath(QStringLiteral("no.wav")), &error) && !error.isEmpty(), QStringLiteral("not armed, no take"));
    check(!recorder.arm(QStringLiteral("gone"), {0}, &error) && !recorder.isArmed(), QStringLiteral("a device that is not there"));
    check(!recorder.arm(QStringLiteral("in"), {0, 1, 2}, &error), QStringLiteral("three inputs are too many"));
    require(recorder.arm(QStringLiteral("in"), {0, 1}, &error), error);

    // Stereo, in time, with a level before the take.
    std::vector<float> signal(static_cast<std::size_t>(2 * Rate * 2));
    for (std::size_t index = 0; index < signal.size(); ++index) {
        signal[index] = static_cast<float>(0.4 * std::sin(static_cast<double>(index) * 0.013));
    }
    input->push(signal.data(), 480);
    check(recorder.takeLevels()[0] > 0.3F && recorder.takeLevels()[0] == 0.0F, QStringLiteral("the armed input shows its level"));
    const QString path = directory.filePath(QStringLiteral("take.wav"));
    require(recorder.begin(path, &error), error);
    check(!recorder.begin(path, &error) && !recorder.startedAt(), QStringLiteral("one take at a time"));
    long long allocated = 0;
    double slowest = 0.0;
    std::thread device([&] {
        auto due = std::chrono::steady_clock::now();
        for (std::size_t frame = 0; frame < signal.size() / 2; frame += 480) {
            const auto begun = std::chrono::steady_clock::now();
            input->push(signal.data() + frame * 2, 480);
            slowest = std::max(slowest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begun).count());
            due += std::chrono::microseconds(2500); // four times as fast as real
            std::this_thread::sleep_until(due);
        }
    });
    std::vector<AudioRecorder::Peak> peaks;
    QThread::msleep(250);
    recorder.takePeaks(&peaks);
    check(peaks.size() > 50 && recorder.startedAt().has_value(), QStringLiteral("the waveform grows during the take: %1").arg(peaks.size()));
    device.join();
    AudioRecorder::Take take = recorder.end();
    recorder.takePeaks(&peaks);
    check(take.error.isEmpty() && take.frames == 2 * Rate && take.channels == 2 && take.lostFrames == 0,
          QStringLiteral("two seconds: %1 frames, %2 lost %3").arg(take.frames).arg(take.lostFrames).arg(take.error));
    const std::vector<float> file = fileSamples(path, 2);
    double wrong = file.size() == signal.size() ? 0.0 : 1.0;
    for (std::size_t index = 0; index < std::min(file.size(), signal.size()); ++index) {
        wrong = std::max(wrong, std::abs(static_cast<double>(file[index]) - static_cast<double>(signal[index])));
    }
    check(wrong < 1.3e-7, QStringLiteral("24 bits of every sample, off by %1").arg(wrong));
    bool envelope = peaks.size() == static_cast<std::size_t>(2 * Rate / AudioRecorder::PeakFrames);
    for (std::size_t index = 0; envelope && index < peaks.size(); ++index) {
        const auto from = signal.begin() + static_cast<std::ptrdiff_t>(index * AudioRecorder::PeakFrames * 2);
        const auto [low, high] = std::minmax_element(from, from + AudioRecorder::PeakFrames * 2);
        envelope = peaks[index].low == std::min(0.0F, *low) && peaks[index].high == std::max(0.0F, *high);
    }
    check(envelope, QStringLiteral("the waveform is that of the take"));
    std::printf("   slowest device call %.3f ms\n", slowest);

    // Never over an existing file.
    check(!recorder.begin(path, &error) && QFile(path).size() > 500000, QStringLiteral("an existing take is safe"));

    // Much faster than any disk: the device never waits, the length is right,
    // what did not fit is silence and counted.
    const QString rush = directory.filePath(QStringLiteral("rush.wav"));
    require(recorder.begin(rush, &error), error);
    const long long before = protests::allocations;
    const auto begun = std::chrono::steady_clock::now();
    for (int turn = 0; turn < 30; ++turn) {
        for (std::size_t frame = 0; frame < signal.size() / 2; frame += 480) {
            input->push(signal.data() + frame * 2, 480);
        }
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begun).count();
    allocated = protests::allocations - before;
    QThread::msleep(300); // the ring runs empty
    input->push(signal.data(), 480);
    take = recorder.end();
    std::printf("   60 s in %.0f ms, %.1f s did not fit, %lld allocations beside it (writer thread)\n", seconds * 1e3,
                static_cast<double>(take.lostFrames) / Rate, allocated);
    check(take.frames == 60LL * Rate + 480 && take.error.isEmpty(), QStringLiteral("no shift after a gap: %1").arg(take.frames));

    // The device thread alone: no allocation, whatever is switched on.
    recorder.disarm();
    check(!recorder.isArmed() && recorder.takeLevels()[0] == 0.0F, QStringLiteral("disarmed"));
    require(recorder.arm(QStringLiteral("in"), {0}, &error), error);
    recorder.setMonitoring(true);
    check(recorder.isMonitoring(), QStringLiteral("monitoring"));
    QThread::msleep(50);
    const std::vector<float> loud(480, 1.0F);
    const long long quietBefore = protests::allocations;
    for (int block = 0; block < 40; ++block) {
        input->push(signal.data(), 480);
    }
    check(protests::allocations - quietBefore == 0, QStringLiteral("no allocation on the device thread"));
    for (int block = 0; block < 60; ++block) {
        input->push(loud.data(), 480);
    }
    check(!recorder.isMonitoring(), QStringLiteral("howling switches the monitoring off"));
    recorder.setMonitoring(false);
    recorder.setMonitoring(true);
    recorder.setMonitoring(false);

    // Taken away in the middle: what was recorded stays.
    const QString cut = directory.filePath(QStringLiteral("cut.wav"));
    require(recorder.begin(cut, &error), error);
    input->push(signal.data(), 480);
    input->fail();
    check(recorder.failure() == QStringLiteral("unplugged"), QStringLiteral("the failure is told"));
    take = recorder.end();
    check(take.frames == 480 && fileSamples(cut, 1).size() == 480, QStringLiteral("what was recorded is there"));
    check(!recorder.begin(directory.filePath(QStringLiteral("after.wav")), &error), QStringLiteral("no take from a dead input"));
    recorder.disarm();

    // Another rate: converted, same length and pitch.
    MemoryInput* slow = nullptr;
    AudioRecorder other(std::make_unique<MemoryInput>(44100, &slow));
    require(other.arm(QStringLiteral("in"), {0}, &error), error);
    const QString converted = directory.filePath(QStringLiteral("converted.wav"));
    require(other.begin(converted, &error), error);
    std::vector<float> tone(44100);
    for (std::size_t frame = 0; frame < tone.size(); ++frame) {
        tone[frame] = static_cast<float>(0.5 * std::sin(2.0 * Pi * 1000.0 * static_cast<double>(frame) / 44100.0));
    }
    for (std::size_t frame = 0; frame < tone.size(); frame += 441) {
        slow->push(tone.data() + frame, 441);
    }
    take = other.end();
    const fxtest::ToneAnalysis analysis = fxtest::analyseChannel(fileSamples(converted, 1), 1, 0, Rate, 1000.0, 1088.4, 2000, 44000);
    check(std::abs(take.frames - Rate) < 64 && analysis.expectedToneRatio > 0.99, QStringLiteral("44.1 kHz becomes 48 kHz: %1 frames").arg(take.frames));

    // Cut off by a crash: the header is at most a second old.
    WaveFileWriter writer;
    const QString open = directory.filePath(QStringLiteral("open.wav"));
    require(writer.open(open, 1, Rate, &error), error);
    for (int block = 0; block < 25; ++block) {
        writer.write(signal.data(), 4800, &error);
    }
    const QString copy = directory.filePath(QStringLiteral("copy.wav"));
    QFile::copy(open, copy);
    check(fileSamples(copy, 1).size() >= static_cast<std::size_t>(3 * Rate / 2), QStringLiteral("an unfinished file can be read"));
}

} // namespace

void protests::testLive() {
    const QTemporaryDir directory;
    require(directory.isValid(), QStringLiteral("temporary directory"));
    testRing();
    testLanes();
    testSpectrum();
    testRecording(directory);
}
