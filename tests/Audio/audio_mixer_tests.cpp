#include "backend/Audio/Playback/AudioMixer.h"
#include "backend/Audio/Playback/DeviceLatencyEstimator.h"
#include "Support/MemoryOutput.h"
#ifdef Q_OS_WIN
#include "backend/Audio/Playback/AsioDriver.h"
#include "backend/Audio/Playback/DirectBackends.h"
#undef near // macros of windows.h
#undef far
#endif

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QThread>

#include <array>
#include <atomic>
#include <thread>
#include <chrono>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace {

bool near(float actual, float expected) {
    return std::abs(actual - expected) < 1e-5F;
}

std::vector<float> constantSource(int frames, float left, float right) {
    std::vector<float> samples(static_cast<std::size_t>(frames) * 2);
    for (int frame = 0; frame < frames; ++frame) {
        samples[static_cast<std::size_t>(frame) * 2] = left;
        samples[static_cast<std::size_t>(frame) * 2 + 1] = right;
    }
    return samples;
}

// Streams the clips at `sample` (render() reads what the streams hold).
void cueAt(AudioMixer& mixer, qint64 sample) {
    const bool ready = mixer.cue(sample, 2000);
    assert(ready);
    (void)ready;
}

// The mix as it is summed: nothing between the clips and the output.
AudioMix withoutLimiter() {
    AudioMix mix;
    mix.setLimiterCeiling(std::nullopt);
    return mix;
}

void testMixingFollowsTheSchedule() {
    AudioMixer mixer;
    mixer.setMix(withoutLimiter());
    mixer.setOutputEnabled(false);
    mixer.setFrameRate(FrameRate(24, 1));
    mixer.setMasterVolume(1.0F);
    const int rate = mixer.sampleRate();
    const int samplesPerFrame = rate / 24;

    // Source A: a ramp, so the source offset is visible in the output.
    std::vector<float> ramp(static_cast<std::size_t>(rate) * 2);
    for (int frame = 0; frame < rate; ++frame) {
        ramp[static_cast<std::size_t>(frame) * 2] = static_cast<float>(frame) / rate;
        ramp[static_cast<std::size_t>(frame) * 2 + 1] = -static_cast<float>(frame) / rate;
    }
    mixer.setSourceSamplesForTesting(QStringLiteral("a.wav"), ramp);
    mixer.setSourceSamplesForTesting(QStringLiteral("b.wav"),
                                     constantSource(rate, 0.25F, 0.25F));

    AudioMixerClip clipA;
    clipA.id = 1;
    clipA.sourcePath = QStringLiteral("a.wav");
    clipA.startFrame = 10;
    clipA.durationFrames = 5;
    clipA.sourceStartFrame = 2;
    AudioMixerClip clipB;
    clipB.id = 2;
    clipB.sourcePath = QStringLiteral("b.wav");
    clipB.startFrame = 12;
    clipB.durationFrames = 10;
    mixer.setClips({clipA, clipB});

    std::vector<float> output(static_cast<std::size_t>(samplesPerFrame) * 2);

    // Before any clip: silence.
    cueAt(mixer, 0);
    mixer.render(0, output.data(), samplesPerFrame);
    for (float value : output) {
        assert(near(value, 0.0F));
    }

    // Frame 10: only clip A, starting at its source frame 2.
    cueAt(mixer, 10LL * samplesPerFrame);
    mixer.render(10LL * samplesPerFrame, output.data(), samplesPerFrame);
    const float expectedStart = static_cast<float>(2 * samplesPerFrame) / rate;
    assert(near(output[0], expectedStart));
    assert(near(output[1], -expectedStart));

    // Frame 12: A and B overlap and are summed.
    cueAt(mixer, 12LL * samplesPerFrame);
    mixer.render(12LL * samplesPerFrame, output.data(), samplesPerFrame);
    const float expectedA = static_cast<float>(4 * samplesPerFrame) / rate;
    assert(near(output[0], expectedA + 0.25F));
    assert(near(output[1], -expectedA + 0.25F));

    // Frame 15: A has ended, only B.
    cueAt(mixer, 15LL * samplesPerFrame);
    mixer.render(15LL * samplesPerFrame, output.data(), samplesPerFrame);
    assert(near(output[0], 0.25F));

    // Master volume scales the mix.
    mixer.setMasterVolume(0.5F);
    cueAt(mixer, 15LL * samplesPerFrame);
    mixer.render(15LL * samplesPerFrame, output.data(), samplesPerFrame);
    assert(near(output[0], 0.125F));

    // Clipping protects the output stage.
    mixer.setMasterVolume(2.0F);
    mixer.setSourceSamplesForTesting(QStringLiteral("b.wav"), constantSource(rate, 0.9F, 0.9F));
    cueAt(mixer, 15LL * samplesPerFrame);
    mixer.render(15LL * samplesPerFrame, output.data(), samplesPerFrame);
    assert(near(output[0], 1.0F));

    // With the limiter of a new project it never gets there, and the clips
    // stay where they were: the first sample of B is that of frame 12.
    mixer.setMix(AudioMix());
    mixer.setMasterVolume(1.0F);
    mixer.setClips({clipB});
    mixer.resetLoudness(); // it was loud above
    const qint64 first = 12LL * samplesPerFrame;
    cueAt(mixer, first - 100);
    mixer.takeLevels();
    mixer.render(first - 100, output.data(), samplesPerFrame);
    // (Its band limit rounds the edge, evenly before and after.)
    assert(output[(100 - BandLimiter::Latency - 1) * 2] == 0.0F && std::abs(output[98 * 2]) < 0.15F &&
           output[100 * 2] > 0.3F && output[102 * 2] > 0.65F);
    mixer.render(first - 100 + samplesPerFrame, output.data(), samplesPerFrame);
    assert(output[200] < 0.8913F && output[200] > 0.7F);
    const AudioMixer::Levels levels = mixer.takeLevels();
    assert(levels.limiterGain < 1.0F && levels.loudness.truePeak < -0.9F);
    assert(mixer.takeLevels().limiterGain == 1.0F);
}

// The mixer streams its clips: only clips near the playhead have a stream,
// a stream that has not got the frames yet gives silence but never a
// shifted sample, start() waits at most StartWaitMs, levels arrive.
void testStreamingMixer() {
    AudioMixer mixer;
    mixer.setMix(withoutLimiter());
    mixer.setOutputEnabled(false);
    mixer.setFrameRate(FrameRate(24, 1));
    mixer.setMasterVolume(1.0F);
    const int rate = mixer.sampleRate();
    // Every frame of the source has its own value: a shift is visible.
    const auto valueAt = [](qint64 frame) {
        return static_cast<float>(frame % 100000) * 1e-5F;
    };
    std::vector<float> source(static_cast<std::size_t>(rate) * 20 * 2);
    for (qint64 frame = 0; frame < static_cast<qint64>(source.size() / 2); ++frame) {
        source[frame * 2] = valueAt(frame);
        source[frame * 2 + 1] = -valueAt(frame);
    }
    mixer.setSourceSamplesForTesting(QStringLiteral("long.wav"), source);
    AudioMixerClip near;
    near.id = 1;
    near.sourcePath = QStringLiteral("long.wav");
    near.startFrame = 0;
    near.durationFrames = 24 * 20;
    near.trackId = 7;
    AudioMixerClip far = near;
    far.id = 2;
    far.startFrame = 24 * 60;
    far.durationFrames = 48;
    far.trackId = 8;
    mixer.setClips({near, far});
    assert(mixer.activeStreamCount() == 1); // the far clip is outside the window
    cueAt(mixer, 60LL * rate);
    assert(mixer.activeStreamCount() == 1); // now only the far one

    // A consumer that does not wait: whatever comes out is silence or the
    // exact sample of that timeline position.
    const qint64 from = 5LL * rate;
    // Centre pan is sqrt(2) cos(pi/4): the same gain the mixer applies.
    const std::array<float, 2> gains = AudioMix().trackGains(7);
    mixer.cue(from, 0);
    constexpr int Block = 512;
    std::vector<float> output(Block * 2);
    qint64 delivered = 0;
    bool exact = true;
    for (qint64 sample = from; sample < from + rate; sample += Block) {
        mixer.render(sample, output.data(), Block);
        for (int frame = 0; frame < Block; ++frame) {
            const float left = output[frame * 2];
            if (left != 0.0F) {
                ++delivered;
                exact = exact && left == valueAt(sample + frame) * (1.0F * gains[0]) &&
                        output[frame * 2 + 1] == -valueAt(sample + frame) * (1.0F * gains[1]);
            }
        }
        QElapsedTimer pace;
        pace.start();
        while (pace.nsecsElapsed() < 1000000) {
            QThread::yieldCurrentThread();
        }
    }
    std::printf("streaming mixer: %.0f%% of 1 s delivered without waiting, %lld frames of "
                "underrun, every delivered frame exact: %d\n",
                100.0 * static_cast<double>(delivered) / rate,
                static_cast<long long>(mixer.sourceUnderrunFrames()), exact ? 1 : 0);
    assert(exact);
    assert(delivered > rate / 2);
    const AudioMixer::Levels levels = mixer.takeLevels();
    assert(levels.tracks.count(7) == 1 && levels.tracks.at(7)[0] > 0.0F);
    assert(levels.master[0] > 0.0F);

    // start() cues the playhead and waits at most StartWaitMs.
    mixer.start(12000000);
    std::printf("start waited %.1f ms for its streams\n", mixer.lastStartWaitUs() / 1000.0);
    assert(mixer.lastStartWaitUs() < (AudioMixer::StartWaitMs + 20) * 1000);
    assert(mixer.cue(12LL * rate, 0)); // ready without further waiting
    mixer.stop();
}

// A surround bus on a stereo output: the ITU downmix by default, both ears on
// headphones, one meter per bus channel, and changes of mix, layout and
// monitoring while the audio thread renders.
void testSurroundMonitoring() {
    AudioMixer mixer;
    mixer.setOutputEnabled(false);
    mixer.setFrameRate(FrameRate(24, 1));
    mixer.setMasterVolume(1.0F);
    const int rate = mixer.sampleRate();
    mixer.setSourceSamplesForTesting(QStringLiteral("a.wav"), constantSource(rate, 0.25F, 0.25F));
    AudioMixerClip clip;
    clip.id = 1;
    clip.trackId = 5;
    clip.sourcePath = QStringLiteral("a.wav");
    clip.durationFrames = 24;
    mixer.setClips({clip});

    // On the left surround speaker of 5.1.
    AudioMix mix;
    mix.setLayout(SpeakerLayout::Surround51);
    mix.setLfeFilter(LfeFilter::Off); // its all-pass and the band limit reshape a hard start
    mix.setLimiterCeiling(std::nullopt);
    AudioTrackMix strip;
    strip.mode = AudioTrackMode::Surround;
    const double angle = 110.0 * 3.14159265358979 / 180.0;
    strip.spatial.edit(0, {static_cast<float>(-std::sin(angle)), static_cast<float>(std::cos(angle)),
                           0.0F, 0.0F}, false);
    mix.setTrack(5, strip);
    mixer.setMix(mix);
    assert(mixer.outputLayout() == SpeakerLayout::Stereo);
    cueAt(mixer, 0);
    std::vector<float> output(4096 * 2);
    mixer.takeLevels();
    mixer.render(0, output.data(), 4096);
    assert(std::abs(output[8000] - 0.25F * 0.70711F) < 1e-4F && std::abs(output[8001]) < 1e-4F);
    const AudioMixer::Levels levels = mixer.takeLevels();
    assert(levels.layout == SpeakerLayout::Surround51);
    for (std::size_t channel = 0; channel < levels.master.size(); ++channel) {
        assert(std::abs(levels.master[channel] - (channel == 4 ? 0.25F : 0.0F)) < 1e-4F);
    }
    assert(std::abs(levels.tracks.at(5)[0] - 0.25F) < 1e-5F);

    // Headphones: the far ear hears it too, quieter; the same after a jump
    // back, whatever was in the delay lines.
    std::vector<float> tone = constantSource(rate, 0.25F, 0.25F);
    for (std::size_t index = 0; index < tone.size(); ++index) {
        tone[index] *= std::sin(0.13F * static_cast<float>(index / 2));
    }
    mixer.setSourceSamplesForTesting(QStringLiteral("a.wav"), tone);
    mixer.setMonitorMode(AudioMixer::MonitorMode::Binaural);
    assert(!mixer.isBinauralReady()); // read in the background, a downmix until then
    const auto ready = [&mixer] {
        QElapsedTimer timer;
        timer.start();
        while (!mixer.isBinauralReady() && timer.elapsed() < 5000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        }
        std::printf("head responses ready after %lld ms\n", static_cast<long long>(timer.elapsed()));
        return mixer.isBinauralReady();
    };
    assert(ready());
    cueAt(mixer, 0);
    mixer.render(0, output.data(), 4096);
    std::array<float, 2> ears{};
    for (std::size_t index = 0; index < output.size(); ++index) {
        ears[index % 2] += output[index] * output[index];
    }
    assert(ears[1] > 0.01F && ears[0] > ears[1]);
    const std::vector<float> first = output;
    cueAt(mixer, 0);
    mixer.render(0, output.data(), 4096);
    assert(output == first);
    // An own set that is none: said, and replaced by the built-in one.
    QString status;
    mixer.setStatusHandler([&status](const QString& text) { status = text; });
    mixer.setHrtfFile(QStringLiteral("no such file.sofa"));
    assert(!mixer.isBinauralReady() && ready());
    assert(status.contains(QStringLiteral("no such file.sofa")));
    mixer.setStatusHandler(nullptr);
    cueAt(mixer, 0);
    mixer.render(0, output.data(), 4096);
    assert(output == first);
    mixer.setHrtfFile(QString());
    // A stereo project without a track in the room is not touched by the headphone mode.
    mixer.setSourceSamplesForTesting(QStringLiteral("a.wav"), constantSource(rate, 0.25F, 0.25F));
    AudioMix stereo;
    mixer.setMix(stereo);
    cueAt(mixer, 0);
    mixer.render(0, output.data(), 4096);
    assert(near(output[8000], 0.25F) && near(output[8001], 0.25F));
    // With one it is heard in the room: what circles the listener changes in more
    // than its level. The meters stay those of the project. Noise: in the middle a
    // single tone tells places apart by nothing but its phase.
    std::vector<float> noise = tone;
    std::uint32_t state = 1;
    for (std::size_t index = 0; index < noise.size(); index += 2) {
        state = state * 1664525U + 1013904223U;
        noise[index] = noise[index + 1] = 0.25F * (static_cast<float>(state >> 8U) / 8388608.0F - 1.0F);
    }
    mixer.setSourceSamplesForTesting(QStringLiteral("a.wav"), noise);
    const auto heardAt = [&](const SpatialPosition& position) {
        AudioTrackMix object;
        object.moveInRoom(0, position, false);
        stereo.setTrack(5, object);
        mixer.setMix(stereo);
        assert(ready());
        cueAt(mixer, 0);
        mixer.takeLevels();
        mixer.render(0, output.data(), 4096);
        const AudioMixer::Levels shown = mixer.takeLevels();
        assert(shown.layout == SpeakerLayout::Stereo && shown.master[0] + shown.master[1] > 0.1F);
        assert(std::all_of(shown.master.begin() + 2, shown.master.end(), [](float peak) { return peak == 0.0F; }));
        return output;
    };
    const auto unlike = [](const std::vector<float>& a, const std::vector<float>& b) {
        double ab = 0.0, aa = 0.0, bb = 0.0;
        for (std::size_t index = 0; index < a.size(); ++index) {
            ab += static_cast<double>(a[index]) * b[index];
            aa += static_cast<double>(a[index]) * a[index];
            bb += static_cast<double>(b[index]) * b[index];
        }
        return 1.0 - ab * ab / (aa * bb); // 0: the same but for the level
    };
    const std::vector<float> front = heardAt({0.0F, 1.0F, 0.0F, 0.0F});
    const double behind = unlike(front, heardAt({0.0F, -1.0F, 0.0F, 0.0F}));
    const double above = unlike(front, heardAt({0.0F, 0.01F, 1.0F, 0.0F}));
    std::printf("stereo project on headphones, against the front: behind %.3f, above %.3f\n", behind, above);
    assert(behind > 0.05 && above > 0.05);
    mixer.setSourceSamplesForTesting(QStringLiteral("a.wav"), tone);

    // The audio thread against edits: never a wrong or wild sample.
    std::atomic<bool> stop{false};
    std::atomic<int> wild{0};
    std::atomic<int> blocks{0};
    std::thread audio([&] {
        std::vector<float> block(512 * 2);
        for (qint64 sample = 0; !stop.load(); sample = (sample + 512) % (rate / 2)) {
            mixer.render(sample, block.data(), 512);
            ++blocks;
            for (const float value : block) {
                wild += std::isfinite(value) && std::abs(value) <= 1.0F ? 0 : 1;
            }
        }
    });
    for (int edit = 0; edit < 120; ++edit) {
        const std::vector<SpeakerLayout>& layouts = speakerLayouts();
        mix.setLayout(layouts[static_cast<std::size_t>(edit) % layouts.size()]);
        strip.spatial.edit(edit % 24, {std::sin(edit * 0.1F), std::cos(edit * 0.1F), 0.5F, 0.2F}, true);
        mix.setTrack(5, strip);
        mixer.setMix(mix);
        mixer.setMonitorMode(edit % 3 == 0 ? AudioMixer::MonitorMode::Binaural
                                           : AudioMixer::MonitorMode::Downmix);
        mixer.takeLevels();
        QCoreApplication::processEvents(); // head responses arrive in between
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    stop.store(true);
    audio.join();
    std::printf("surround monitoring: 120 edits against %d rendered blocks\n", blocks.load());
    assert(wild.load() == 0 && blocks.load() > 0);
}

void testClockWithoutDeviceIsMonotonicWallTime() {
    AudioMixer mixer;
    mixer.setOutputEnabled(false);
    mixer.start(2000000);
    assert(mixer.isRunning());
    assert(!mixer.isAudioMaster());
    const qint64 first = mixer.positionUs();
    assert(first >= 2000000);
    QThread::msleep(60);
    const qint64 second = mixer.positionUs();
    assert(second >= first + 40000);
    mixer.stop();
    const qint64 stopped = mixer.positionUs();
    QThread::msleep(20);
    assert(mixer.positionUs() == stopped);
    assert(!mixer.isRunning());

    // Restart (seek) re-anchors the clock.
    mixer.start(0);
    assert(mixer.positionUs() < 100000);
    mixer.stop();
}

// The estimate is the largest excess of processed over elapsed time inside
// the window, measured from the anchor; begin() starts over (new device).
void testLatencyEstimator() {
    DeviceLatencyEstimator estimator(300000, 400000);
    assert(estimator.latencyUs() == 0 && !estimator.measuring());
    const qint64 ms = 1000000; // ns per ms
    // Wired output: 80 ms buffer filled at once, then real time.
    estimator.begin(1000 * ms, 0);
    assert(estimator.observe(80000, 1000 * ms) == 80000);
    assert(estimator.observe(130000, 1050 * ms) == 80000);
    assert(estimator.observe(178000, 1100 * ms) == 80000); // jitter does not lower it
    // Outside the window the estimate is frozen.
    assert(estimator.observe(900000, 1400 * ms) == 80000);
    assert(!estimator.measuring());

    // Bluetooth connects: new anchor in the running stream, ~220 ms buffer.
    estimator.begin(2000 * ms, 1000000);
    assert(estimator.measuring() && estimator.latencyUs() == 0);
    assert(estimator.observe(1000000 + 220000, 2000 * ms) == 220000);
    assert(estimator.observe(1000000 + 260000, 2040 * ms) == 220000);
    assert(estimator.measurements() == 2);

    // Implausible reports are clamped, negative excess is zero.
    estimator.begin(3000 * ms, 0);
    assert(estimator.observe(5000000, 3000 * ms) == 400000);
    estimator.begin(4000 * ms, 0);
    assert(estimator.observe(10000, 4100 * ms) == 0);
}

// An output change while running keeps the position monotonic and running
// (here without a device: the clock continues as wall time).
void testOutputChangeKeepsTheClock() {
    AudioMixer mixer;
    mixer.setOutputEnabled(false);
    mixer.start(5000000);
    QThread::msleep(30);
    const qint64 before = mixer.positionUs();
    mixer.handleOutputChange(QStringLiteral("test device change"));
    assert(mixer.isRunning());
    const qint64 after = mixer.positionUs();
    assert(after >= before && after < before + 20000);
    QThread::msleep(30);
    assert(mixer.positionUs() >= after + 20000);
    mixer.stop();
    // Not running: only the output format is chosen again.
    const qint64 stopped = mixer.positionUs();
    mixer.handleOutputChange(QStringLiteral("test device change"));
    assert(!mixer.isRunning() && mixer.positionUs() == stopped);
}

// --- Direct output ------------------------------------------------------------------------

// What a device of its own makes of the samples, and what it is asked for.
void testDirectSamples() {
    using Type = DirectOutput::SampleType;
    const float mix[] = {1.0F, -1.0F, 0.25F, 2.0F}; // two frames of two channels; 2 is too loud
    const auto written = [&](Type type) {
        std::vector<std::byte> bytes(static_cast<std::size_t>(2 * 3 * DirectOutput::sampleBytes(type)),
                                     std::byte{0xAA});
        DirectOutput::writeSamples(mix, {0, 1}, 2, {48000, 3, type, 0}, bytes.data());
        return bytes;
    };
    const auto at = [](const std::vector<std::byte>& bytes, int sample, int size) {
        std::int64_t value = 0;
        for (int index = size - 1; index >= 0; --index) {
            value = value * 256 + std::to_integer<int>(bytes[static_cast<std::size_t>(sample * size + index)]);
        }
        const std::int64_t half = std::int64_t{1} << (size * 8 - 1);
        return value >= half ? value - 2 * half : value;
    };
    for (const auto& [type, full] : {std::pair(Type::Int16, 32767LL), std::pair(Type::Int24, 8388607LL),
                                     std::pair(Type::Int24Low32, 8388607LL),
                                     std::pair(Type::Int24In32, 8388607LL * 256),
                                     std::pair(Type::Int32, 2147483647LL)}) {
        const std::vector<std::byte> bytes = written(type);
        const int size = DirectOutput::sampleBytes(type);
        assert(at(bytes, 0, size) == full && at(bytes, 1, size) == -full && at(bytes, 2, size) == 0);
        assert(std::abs(at(bytes, 3, size) - full / 4) <= 128 && at(bytes, 4, size) == full && at(bytes, 5, size) == 0);
    }
    float samples[6];
    std::memcpy(samples, written(Type::Float32).data(), sizeof(samples));
    assert(samples[0] == 1.0F && samples[1] == -1.0F && samples[2] == 0.0F && samples[4] == 1.0F);

    double wide[6];
    std::memcpy(wide, written(Type::Float64).data(), sizeof(wide));
    assert(wide[0] == 1.0 && wide[1] == -1.0 && wide[2] == 0.0 && wide[3] == 0.25);
    // Crosswise, one channel nowhere, the rest silent.
    DirectOutput::writeSamples(mix, {2, -1}, 2, {48000, 3, Type::Float32, 0}, reinterpret_cast<std::byte*>(samples));
    assert(samples[0] == 0.0F && samples[1] == 0.0F && samples[2] == 1.0F && samples[5] == 0.25F);

    const std::vector<DirectOutput::Format> formats = DirectOutput::candidates(10, 0x563F);
    assert(formats[0].sampleRate == 48000 && formats[0].channels == 10 && formats[0].type == Type::Float32 &&
           formats[0].speakerMask == 0x563F && formats[1].speakerMask == 0);
    for (const DirectOutput::Format& format : formats) {
        assert(format.channels >= 10 && (format.speakerMask == 0 || format.channels == 10));
    }
}

// The bus one to one on a device of its own: ten channels, a change of layout
// while it plays, a device with too few channels, and one that goes away.
void testDirectOutput() {
    const auto run = [](AudioMixer& mixer, int milliseconds) {
        QElapsedTimer wall;
        wall.start();
        while (wall.elapsed() < milliseconds) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(2);
            mixer.positionUs();
        }
    };
    const auto device = std::make_shared<fxtest::MemoryOutput::Record>();
    fxtest::MemoryOutput::Record& record = *device;
    AudioMixer mixer;
    QStringList messages;
    mixer.setStatusHandler([&](const QString& message) { messages.append(message); });
    mixer.setFrameRate(FrameRate(24, 1));
    mixer.setMasterVolume(1.0F);
    mixer.setDirectOutputForTesting(std::make_unique<fxtest::MemoryOutput>(10, device));
    assert(mixer.directDevices().size() == 1 && !mixer.isDirect());

    // An object right above the left ear: on Ltf, the ninth output.
    AudioMix mix = withoutLimiter();
    mix.setLayout(SpeakerLayout::Surround712);
    mix.setLfeFilter(LfeFilter::Off);
    AudioTrackMix strip;
    strip.mode = AudioTrackMode::Surround;
    strip.spatial.edit(0, {-0.70711F, 0.0F, 0.70711F, 0.0F}, false);
    mix.setTrack(5, strip);
    mixer.setMix(mix);
    mixer.setDirectDevice(fxtest::MemoryOutput::id());
    assert(mixer.isDirect() && mixer.outputLayout() == SpeakerLayout::Surround712 && mixer.sampleRate() == 48000);
    mixer.setSourceSamplesForTesting(QStringLiteral("a.wav"), constantSource(48000 * 10, 0.25F, 0.25F));
    AudioMixerClip clip;
    clip.id = 1;
    clip.trackId = 5;
    clip.sourcePath = QStringLiteral("a.wav");
    clip.durationFrames = 240;
    mixer.setClips({clip});
    assert(record.starts == 0); // taken while playing only
    mixer.start(0);
    run(mixer, 300);
    assert(record.starts == 1 && record.playChannels == 10);
    for (std::size_t channel = 0; channel < 10; ++channel) {
        assert(std::abs(record.last[channel] - (channel == 8 ? 0.25F : 0.0F)) < 1e-3F);
    }
    const qint64 first = mixer.positionUs();
    std::printf("direct output: clock at %lld us after 300 ms, latency %lld us\n",
                static_cast<long long>(first), static_cast<long long>(mixer.deviceLatencyUs()));
    assert(mixer.isAudioMaster() && first > 200000 && first < 420000);
    assert(mixer.deliveryThreads().ownerThread == 0 && mixer.deliveryThreads().otherThread > 20);

    // 9.1 has ten channels too, but others: the output starts again.
    mix.setLayout(SpeakerLayout::Surround91);
    mixer.setMix(mix);
    run(mixer, 100);
    assert(record.starts == 2 && mixer.outputLayout() == SpeakerLayout::Surround91 &&
           mixer.positionUs() > first + 60000);

    // Gone: the system output (or the wall clock) goes on from there. Volume 0:
    // a real device may be opened here.
    mixer.setMasterVolume(0.0F);
    const qint64 before = mixer.positionUs();
    assert(messages.isEmpty());
    record.fail = true;
    run(mixer, 200);
    assert(!mixer.isDirect() && messages.size() >= 1 && messages.first().contains(QStringLiteral("unplugged")));
    assert(mixer.isRunning() && mixer.positionUs() > before + 100000);
    mixer.stop();

    // Too few channels: the stereo monitor. Picked again it is tried again.
    record.fail = false;
    mixer.setDirectOutputForTesting(std::make_unique<fxtest::MemoryOutput>(8, device));
    mixer.setDirectDevice(fxtest::MemoryOutput::id());
    assert(mixer.isDirect() && mixer.outputLayout() == SpeakerLayout::Stereo);
    mixer.setDirectDevice(QStringLiteral("not there"));
    assert(!mixer.isDirect());
    // On outputs 9 to 18: too few of them, or enough.
    std::vector<int> shifted;
    for (int channel = 0; channel < 10; ++channel) {
        shifted.push_back(channel + 8);
    }
    mixer.setDirectOutputForTesting(std::make_unique<fxtest::MemoryOutput>(18, device));
    mixer.setDirectDevice(fxtest::MemoryOutput::id(), shifted);
    assert(mixer.isDirect() && mixer.outputLayout() == SpeakerLayout::Surround91);
    mixer.start(0);
    run(mixer, 50);
    assert(record.first == 8 && record.playChannels == 10);
    mixer.stop();
    shifted[0] = 18;
    mixer.setDirectDevice(fxtest::MemoryOutput::id(), shifted);
    assert(!mixer.isDirect());
    mixer.setDirectDevice(QString());
    assert(!mixer.isDirect());
}

#ifdef Q_OS_WIN
// --- ASIO ---------------------------------------------------------------------------------

// An ASIO driver in memory: 18 outputs of 24 bits in 32, 64 frames per period.
struct FakeAsio {
    enum class Mood { Good, NoInit, Hangs, NoStart };
    std::atomic<Mood> mood{Mood::Good};
    std::atomic<int> loaded{0};
    std::atomic<int> opened{0}; // createBuffers() so far
    std::atomic<int> buffers{0}; // sets that exist now
    std::atomic<bool> silent{false}; // stops asking for samples
    std::atomic<long> frames{64};
    std::atomic<double> rate{44100.0};
    std::atomic<bool> wrongThread{false};
    std::array<std::atomic<std::int32_t>, 18> last{};
    std::atomic<asio::Callbacks*> host{nullptr};
};

class FakeAsioDriver final : public asio::Driver {
public:
    explicit FakeAsioDriver(FakeAsio* state) : state_(state), thread_(GetCurrentThreadId()) { ++state_->loaded; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override {
        onThread();
        assert(!running_.joinable());
        --state_->loaded;
        delete this;
        return 0;
    }
    long STDMETHODCALLTYPE init(void*) override {
        if (state_->mood == FakeAsio::Mood::Hangs) {
            Sleep(1500);
        }
        return state_->mood == FakeAsio::Mood::NoInit ? 0 : 1;
    }
    void STDMETHODCALLTYPE driverName(char* name) override { std::strcpy(name, "Fake"); }
    long STDMETHODCALLTYPE driverVersion() override { return 1; }
    void STDMETHODCALLTYPE errorMessage(char* text) override { std::strcpy(text, "no interface found"); }
    long STDMETHODCALLTYPE start() override {
        onThread();
        if (state_->mood == FakeAsio::Mood::NoStart) {
            return -999;
        }
        stop_ = false;
        running_ = std::thread([this] {
            fxtest::DeviceClock clock;
            auto due = std::chrono::steady_clock::now();
            for (long half = 0; !stop_; half = 1 - half) {
                if (!state_->silent) {
                    for (const asio::BufferInfo& info : infos_) { // input n hears a tenth of n
                        if (info.isInput != 0) {
                            std::fill_n(static_cast<std::int32_t*>(info.buffers[half]), frames_,
                                        static_cast<std::int32_t>(std::lround(0.1 * static_cast<double>(info.channel + 1) * 8388607.0)));
                        }
                    }
                    if (half == 0) {
                        callbacks_->bufferSwitch(half, 1);
                    } else {
                        callbacks_->bufferSwitchTimeInfo(nullptr, half, 1);
                    }
                    for (const asio::BufferInfo& info : infos_) {
                        if (info.isInput != 0) {
                            continue;
                        }
                        const auto* samples = static_cast<const std::int32_t*>(info.buffers[half]);
                        state_->last[static_cast<std::size_t>(info.channel)] = samples[frames_ - 1];
                    }
                }
                due += std::chrono::microseconds(static_cast<int>(frames_ * 1e6 / state_->rate));
                clock.sleepUntil(due);
            }
        });
        return 0;
    }
    long STDMETHODCALLTYPE stop() override {
        onThread();
        stop_ = true;
        if (running_.joinable()) {
            running_.join();
        }
        return 0;
    }
    long STDMETHODCALLTYPE channels(long* inputs, long* outputs) override {
        *inputs = 4;
        *outputs = 18;
        return 0;
    }
    long STDMETHODCALLTYPE latencies(long* input, long* output) override {
        *input = 0;
        *output = 480;
        return 0;
    }
    long STDMETHODCALLTYPE bufferSize(long* least, long* most, long* preferred, long* step) override {
        *least = *most = *preferred = state_->frames;
        *step = 0;
        return 0;
    }
    long STDMETHODCALLTYPE canSampleRate(double rate) override { return rate == 48000.0 ? 0 : -995; }
    long STDMETHODCALLTYPE sampleRate(double* rate) override {
        *rate = state_->rate;
        return 0;
    }
    long STDMETHODCALLTYPE setSampleRate(double rate) override {
        state_->rate = rate;
        return 0;
    }
    long STDMETHODCALLTYPE clockSources(void*, long*) override { return -1000; }
    long STDMETHODCALLTYPE setClockSource(long) override { return -1000; }
    long STDMETHODCALLTYPE samplePosition(void*, void*) override { return -1000; }
    long STDMETHODCALLTYPE channelInfo(asio::ChannelInfo* info) override {
        info->type = asio::Int32Low24;
        std::snprintf(info->name, sizeof(info->name), info->isInput == 0 ? "Analog %ld" : "Mic %ld", info->channel + 1);
        return info->channel < (info->isInput == 0 ? 18 : 4) ? 0 : -998;
    }
    long STDMETHODCALLTYPE createBuffers(asio::BufferInfo* infos, long count, long frames,
                                         asio::Callbacks* callbacks) override {
        onThread();
        frames_ = frames;
        callbacks_ = callbacks;
        memory_.assign(static_cast<std::size_t>(2 * count * frames), 0x55555555);
        for (long index = 0; index < 2 * count; ++index) {
            infos[index / 2].buffers[index % 2] = memory_.data() + static_cast<std::ptrdiff_t>(index) * frames;
        }
        infos_.assign(infos, infos + count);
        ++state_->opened;
        ++state_->buffers;
        state_->host = callbacks;
        return 0;
    }
    long STDMETHODCALLTYPE disposeBuffers() override {
        onThread();
        assert(!running_.joinable());
        state_->host = nullptr;
        --state_->buffers;
        return 0;
    }
    long STDMETHODCALLTYPE controlPanel() override { return -1000; }
    long STDMETHODCALLTYPE future(long, void*) override { return -998; }
    long STDMETHODCALLTYPE outputReady() override { return -1000; }

private:
    // All but the callbacks belongs to the thread that loaded the driver.
    void onThread() { state_->wrongThread = state_->wrongThread || GetCurrentThreadId() != thread_; }

    FakeAsio* state_;
    DWORD thread_;
    long frames_ = 0;
    asio::Callbacks* callbacks_ = nullptr;
    std::vector<asio::BufferInfo> infos_;
    std::vector<std::int32_t> memory_;
    std::atomic<bool> stop_{false};
    std::thread running_;
};

class FakeDrivers final : public asio::Drivers {
public:
    explicit FakeDrivers(std::shared_ptr<FakeAsio> state) : state_(std::move(state)) {}
    std::vector<Entry> list() const override { return {{QStringLiteral("{1}"), QStringLiteral("Fake")}}; }
    asio::Driver* load(const QString& id) const override {
        return id == QStringLiteral("{1}") ? new FakeAsioDriver(state_.get()) : nullptr;
    }

private:
    std::shared_ptr<FakeAsio> state_;
};

void testAsio() {
    const auto state = std::make_shared<FakeAsio>();
    const QString id = QStringLiteral("{1}");
    const auto wait = [](const auto& done, int milliseconds = 3000) {
        QElapsedTimer timer;
        timer.start();
        while (!done() && timer.elapsed() < milliseconds) {
            QThread::msleep(2);
        }
        return done();
    };
    auto output = createAsioOutput(std::make_shared<FakeDrivers>(state));
    assert(output->devices().size() == 1 && output->devices()[0].name == QStringLiteral("ASIO: Fake"));
    assert(state->loaded == 0); // listing loads nothing
    const std::vector<QString> names = output->outputs(id);
    assert(names.size() == 18 && names[9] == QStringLiteral("Analog 10"));
    const auto format = output->findFormat(id, 10, 0);
    assert(format && format->channels == 18 && format->sampleRate == 48000 &&
           format->type == DirectOutput::SampleType::Int24Low32);
    assert(!output->findFormat(id, 19, 0) && !output->findFormat(QStringLiteral("{2}"), 2, 0));
    assert(state->loaded == 0);

    // Ten channels on outputs 9 to 18, one of them left out.
    std::vector<int> routing;
    for (int channel = 0; channel < 10; ++channel) {
        routing.push_back(channel == 3 ? -1 : channel + 8);
    }
    std::atomic<qint64> played{0};
    std::atomic<qint64> queued{0};
    std::atomic<bool> backwards{false};
    std::atomic<int> largest{0};
    std::mutex lock;
    QString reason;
    DirectOutput::Callbacks callbacks;
    callbacks.render = [&](float* samples, int frames) {
        largest = frames;
        for (int index = 0; index < frames * 10; ++index) {
            samples[index] = 0.05F * static_cast<float>(index % 10 + 1);
        }
    };
    callbacks.position = [&](qint64 us, qint64 frames) {
        backwards = backwards || us < played;
        played = us;
        queued = frames;
    };
    callbacks.failed = [&](const QString& why) {
        const std::lock_guard<std::mutex> guard(lock);
        reason = why;
    };
    const auto failure = [&] {
        const std::lock_guard<std::mutex> guard(lock);
        return reason;
    };
    QString error;
    assert(output->start(id, *format, routing, callbacks, &error) && error.isEmpty());
    assert(output->outputs(id).size() == 18 && state->loaded == 1); // asked while it plays: from memory
    assert(wait([&] { return played > 100000; }));
    for (int channel = 0; channel < 18; ++channel) {
        const float expected = channel < 8 || channel == 11 ? 0.0F : 0.05F * static_cast<float>(channel - 7);
        assert(std::abs(static_cast<float>(state->last[static_cast<std::size_t>(channel)]) / 8388607.0F - expected) <
               1e-6F);
    }
    assert(queued == 480 + 64 && state->rate == 48000.0);

    // Another buffer size in the panel of the driver: opened again, the clock
    // goes on.
    state->frames = 256;
    state->host.load()->message(asio::ResetRequest, 0, nullptr, nullptr);
    assert(wait([&] { return state->opened == 2 && largest == 256; }) && failure().isEmpty() && !backwards);
    assert(state->host.load()->message(asio::IsSupported, asio::ResetRequest, nullptr, nullptr) == 1 &&
           state->host.load()->message(asio::EngineVersion, 0, nullptr, nullptr) == 2);
    // Another rate: the mix does not fit any more.
    state->host.load()->sampleRateChanged(96000.0);
    assert(wait([&] { return !failure().isEmpty(); }) && failure().contains(QStringLiteral("96000")));
    output->stop();
    assert(state->loaded == 0 && state->buffers == 0 && !state->wrongThread);

    // No more callbacks: noticed after a while.
    reason.clear();
    assert(output->start(id, *format, routing, callbacks, &error));
    state->silent = true;
    assert(wait([&] { return !failure().isEmpty(); }, 6000) && state->loaded == 0);
    state->silent = false;
    // Often on and off.
    for (int run = 0; run < 20; ++run) {
        assert(output->start(id, *format, routing, callbacks, &error));
        QThread::msleep(static_cast<unsigned long>(run % 5));
        output->stop();
        assert(state->loaded == 0 && state->buffers == 0);
    }
    state->mood = FakeAsio::Mood::NoStart;
    assert(!output->start(id, *format, routing, callbacks, &error) && error == QStringLiteral("no interface found"));
    state->mood = FakeAsio::Mood::NoInit;
    assert(!output->start(id, *format, routing, callbacks, &error) && !output->findFormat(id, 2, 0));
    assert(state->loaded == 0 && state->buffers == 0 && !state->wrongThread);

    // The inputs of the same interface: alone, beside the output in one stream,
    // and alone again.
    state->mood = FakeAsio::Mood::Good;
    const auto drivers = std::make_shared<FakeDrivers>(state);
    const auto input = createAsioInput(drivers);
    const std::vector<QString> mics = input->inputs(id);
    assert(input->devices().size() == 1 && mics.size() == 4 && mics[2] == QStringLiteral("Mic 3") && state->loaded == 0);
    std::atomic<qint64> heard{0};
    std::atomic<bool> wrong{false};
    QString inputReason;
    AudioInput::Callbacks capture;
    capture.captured = [&](const float* samples, int frames) {
        for (int frame = 0; frame < frames; ++frame) {
            wrong = wrong || std::abs(samples[2 * frame] - 0.2F) > 1e-6F || std::abs(samples[2 * frame + 1] - 0.4F) > 1e-6F;
        }
        heard += frames;
    };
    capture.failed = [&](const QString& why) {
        const std::lock_guard<std::mutex> guard(lock);
        inputReason = why;
    };
    const auto goesOn = [&] {
        const qint64 before = heard;
        return wait([&] { return heard > before + 2000; }) && !wrong;
    };
    assert(input->start(id, {1, 4}, capture, &error) == 0 && !error.isEmpty() && state->loaded == 0); // there is no fifth
    assert(input->start(id, {1, 3}, capture, &error) == 48000 && goesOn());
    const auto second = createAsioInput(drivers);
    assert(second->start(id, {0}, capture, &error) == 0 && goesOn()); // one at a time
    played = 0;
    assert(output->start(id, *format, routing, callbacks, &error) && state->loaded == 1);
    assert(goesOn() && wait([&] { return played > 50000; }) && std::abs(static_cast<float>(state->last[8]) / 8388607.0F - 0.05F) < 1e-6F);
    output->stop();
    assert(goesOn() && state->loaded == 1);
    assert(output->start(id, *format, routing, callbacks, &error) && goesOn());
    input->stop();
    const qint64 stopped = heard;
    played = 0;
    assert(wait([&] { return played > 50000; }) && heard == stopped);
    assert(input->start(id, {1, 3}, capture, &error) == 48000 && goesOn()); // into the running output
    output->stop();
    assert(goesOn());
    input->stop();
    assert(state->loaded == 0 && state->buffers == 0 && !state->wrongThread);

    // A driver that hangs is given up; the program goes on. Nothing is heard
    // when it starts late after all.
    state->mood = FakeAsio::Mood::Good;
    output = createAsioOutput(std::make_shared<FakeDrivers>(state), std::chrono::milliseconds(500));
    assert(output->findFormat(id, 2, 0));
    state->mood = FakeAsio::Mood::Hangs;
    largest = 0;
    QElapsedTimer timer;
    timer.start();
    assert(!output->start(id, *format, routing, callbacks, &error) && timer.elapsed() < 1000);
    timer.start();
    assert(output->outputs(id).empty());
    output.reset();
    assert(timer.elapsed() < 100);
    assert(wait([&] { return state->loaded == 0; }) && largest == 0 && state->buffers == 0); // its thread ends by itself
    std::printf("asio: routing, reset, rate change, silence, 20 restarts and a hanging driver\n");
}
#endif

// Opt-in (FX_AUDIO_DIRECT_TEST=part of a device name, or "list"): what the
// devices of this machine take directly, and a silent second on that one.
void testDirectDevice(const QString& wanted) {
    const std::unique_ptr<DirectOutput> output = DirectOutput::create();
    for (const DirectOutput::Device& device : output->devices()) {
        std::printf("%s:", qPrintable(device.name));
        for (const int channels : {2, 6, 8, 10}) {
            const auto format = output->findFormat(device.id, channels, 0);
            format ? std::printf(" [%d wanted: %d ch, %d Hz, %d bit]", channels, format->channels, format->sampleRate,
                                 DirectOutput::sampleBytes(format->type) * 8)
                   : std::printf(" [%d wanted: no]", channels);
        }
        const std::vector<QString> outputs = output->outputs(device.id);
        std::printf(" outputs: %zu%s%s\n", outputs.size(), outputs.empty() ? "" : ", first: ",
                    outputs.empty() ? "" : qPrintable(outputs.front()));
        std::fflush(stdout);
        if (!device.name.contains(wanted, Qt::CaseInsensitive)) {
            continue;
        }
        AudioMixer mixer;
        mixer.setStatusHandler([](const QString& message) { std::printf("  %s\n", qPrintable(message)); });
        mixer.setMasterVolume(0.0F);
        mixer.setDirectDevice(device.id);
        assert(mixer.isDirect());
        mixer.start(0);
        QElapsedTimer wall;
        wall.start();
        while (wall.elapsed() < 1000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(5);
            mixer.positionUs();
        }
        const AudioMixer::DeliveryThreads before = mixer.deliveryThreads();
        QThread::msleep(300); // the GUI thread does nothing
        const qint64 meanwhile = mixer.deliveryThreads().otherThread - before.otherThread;
        const qint64 elapsed = wall.nsecsElapsed() / 1000;
        std::printf("  direct=%d clock %lld us after %lld us, %lld periods while the GUI thread slept\n",
                    mixer.isDirect() ? 1 : 0, static_cast<long long>(mixer.positionUs()),
                    static_cast<long long>(elapsed), static_cast<long long>(meanwhile));
        std::fflush(stdout);
        assert(mixer.isDirect() && mixer.isAudioMaster() && meanwhile > 5);
        assert(mixer.positionUs() > elapsed - 200000 && mixer.positionUs() < elapsed + 20000);
        mixer.stop();
    }
}

// Opt-in (FX_AUDIO_DEVICE_TEST=1): needs a real audio output. Checks that the
// device pulls samples, the played-sample clock becomes master and runs at
// real-time speed.
void testClockWithAudioDevice() {
    AudioMixer mixer;
    // A streamed clip under the whole run (monitoring volume 0: inaudible),
    // so the device path reads the streams the whole time.
    mixer.setMasterVolume(0.0F);
    mixer.setFrameRate(FrameRate(24, 1));
    mixer.setSourceSamplesForTesting(QStringLiteral("device.wav"),
                                     constantSource(mixer.sampleRate() * 10, 0.1F, 0.1F));
    AudioMixerClip clip;
    clip.id = 1;
    clip.sourcePath = QStringLiteral("device.wav");
    clip.durationFrames = 24 * 10;
    mixer.setClips({clip});
    mixer.start(0);
    std::printf("start waited %.1f ms for its streams\n", mixer.lastStartWaitUs() / 1000.0);
    QElapsedTimer wall;
    wall.start();
    while (wall.elapsed() < 1200) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
        mixer.positionUs();
    }
    const qint64 position = mixer.positionUs();
    const bool master = mixer.isAudioMaster();
    std::printf("audio device clock: master=%d position=%lld us after %lld ms\n",
                master ? 1 : 0, static_cast<long long>(position),
                static_cast<long long>(wall.elapsed()));
    std::fflush(stdout);
    assert(master);
    // Device start-up latency is allowed; the clock must not run fast.
    assert(position > 900000 && position <= wall.elapsed() * 1000 + 20000);
    std::printf("device latency %lld us (%d measurements)\n",
                static_cast<long long>(mixer.deviceLatencyUs()), mixer.latencyMeasurements());
    assert(mixer.latencyMeasurements() >= 1);

    // Which thread runs the device callback (QIODevice::readData)? And does
    // the device keep pulling while the GUI thread is blocked (no event
    // loop for 300 ms)? If readData ran on the GUI thread, it would stop.
    const AudioMixer::DeliveryThreads threads = mixer.deliveryThreads();
    std::printf("device callbacks: %lld on the GUI thread, %lld on other threads\n",
                static_cast<long long>(threads.ownerThread),
                static_cast<long long>(threads.otherThread));
    const AudioMixer::DeliveryThreads beforeBlock = mixer.deliveryThreads();
    QThread::msleep(300);
    const AudioMixer::DeliveryThreads afterBlock = mixer.deliveryThreads();
    const qint64 duringBlock = (afterBlock.ownerThread + afterBlock.otherThread) -
                               (beforeBlock.ownerThread + beforeBlock.otherThread);
    std::printf("GUI thread blocked 300 ms: %lld device callbacks meanwhile\n",
                static_cast<long long>(duringBlock));
    std::printf("source underrun so far: %lld frames\n",
                static_cast<long long>(mixer.sourceUnderrunFrames()));
    // The streams are filled by their worker, the device by the output
    // thread: a blocked GUI thread starves neither.
    assert(mixer.sourceUnderrunFrames() == 0);
    std::fflush(stdout);
    // The device is fed on the audio output thread, also while the GUI
    // thread does not run its event loop.
    assert(threads.ownerThread == 0 && threads.otherThread > 0);
    assert(duringBlock > 0);

    // A device change (simulated) measures again and keeps the clock.
    const qint64 beforeChange = mixer.positionUs();
    mixer.handleOutputChange(QStringLiteral("test device change"));
    wall.restart();
    while (wall.elapsed() < 800) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
        mixer.positionUs();
    }
    const qint64 afterChange = mixer.positionUs();
    std::printf("after change: master=%d +%lld us, latency %lld us (%d measurements)\n",
                mixer.isAudioMaster() ? 1 : 0,
                static_cast<long long>(afterChange - beforeChange),
                static_cast<long long>(mixer.deviceLatencyUs()), mixer.latencyMeasurements());
    assert(mixer.isAudioMaster() && mixer.latencyMeasurements() >= 2);
    assert(afterChange > beforeChange + 600000 && afterChange <= beforeChange + 900000);

    // A 5.1 mix: discrete on a device set up for it, else the stereo monitor;
    // the clock goes on either way.
    AudioMix surround;
    surround.setLayout(SpeakerLayout::Surround51);
    mixer.setMix(surround);
    wall.restart();
    while (wall.elapsed() < 800) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
        mixer.positionUs();
    }
    std::printf("5.1 mix plays as %s, clock +%lld us\n", speakerLayoutInfo(mixer.outputLayout()).id,
                static_cast<long long>(mixer.positionUs() - afterChange));
    assert(mixer.isAudioMaster() && mixer.positionUs() > afterChange + 600000);
    mixer.stop();
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication application(argc, argv);
    testMixingFollowsTheSchedule();
    testStreamingMixer();
    testSurroundMonitoring();
    testClockWithoutDeviceIsMonotonicWallTime();
    testLatencyEstimator();
    testOutputChangeKeepsTheClock();
    testDirectSamples();
    testDirectOutput();
#ifdef Q_OS_WIN
    testAsio();
#endif
    if (const QString device = qEnvironmentVariable("FX_AUDIO_DIRECT_TEST"); !device.isEmpty()) {
        testDirectDevice(device);
    }
    if (qEnvironmentVariableIntValue("FX_AUDIO_DEVICE_TEST") == 1) {
        testClockWithAudioDevice();
    }
    return 0;
}
