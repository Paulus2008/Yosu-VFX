// Sound at other speeds (J-K-L shuttle, scrubbing).
//
// 1. GrainStretcher alone: pitch kept at 0.25x .. 4x and backward, no clicks,
//    loops at a standstill, cost per grain.
// 2. ShuttleAudio on a real file: the right place sounds, silence beyond 4x,
//    a scrub ends by itself.
// 3. AudioMixer: the clock at any speed, forward and backward.

#include "Support/MediaFixtures.h"
#include "backend/Audio/Playback/AudioMixer.h"
#include "backend/Audio/Playback/ShuttleAudio.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {

constexpr int Rate = 48000;
constexpr double Pi = 3.14159265358979323846;
int failures = 0;

void check(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message);
        ++failures;
    }
}

class Sine final : public StereoSource {
public:
    explicit Sine(double hz) : hz_(hz) {}
    bool read(qint64 first, int frames, float* output) noexcept override {
        for (int frame = 0; frame < frames; ++frame) {
            const auto value = static_cast<float>(0.5 * std::sin(2.0 * Pi * hz_ * static_cast<double>(first + frame) / Rate));
            output[frame * 2] = output[frame * 2 + 1] = value;
        }
        return true;
    }

private:
    double hz_;
};

// Frequency by rising zero crossings of the left channel.
double frequencyOf(const std::vector<float>& stereo) {
    int crossings = 0;
    std::size_t first = 0;
    std::size_t last = 0;
    for (std::size_t frame = 1; frame < stereo.size() / 2; ++frame) {
        if (stereo[frame * 2 - 2] < 0.0F && stereo[frame * 2] >= 0.0F) {
            if (crossings++ == 0) {
                first = frame;
            }
            last = frame;
        }
    }
    return crossings > 1 ? (crossings - 1) * static_cast<double>(Rate) / static_cast<double>(last - first) : 0.0;
}

float peakOf(const std::vector<float>& samples) {
    float peak = 0.0F;
    for (const float sample : samples) {
        peak = std::max(peak, std::abs(sample));
    }
    return peak;
}

float largestStep(const std::vector<float>& stereo) {
    float step = 0.0F;
    for (std::size_t frame = 1; frame < stereo.size() / 2; ++frame) {
        step = std::max(step, std::abs(stereo[frame * 2] - stereo[frame * 2 - 2]));
    }
    return step;
}

void testStretcher() {
    GrainStretcher stretcher;
    stretcher.configure(Rate);
    const int hop = stretcher.hop();
    check(hop == Rate / 40, "a grain is 50 ms, half overlapping");
    for (const double speed : {0.25, 0.5, 2.0, 4.0, -0.5, -1.0, -4.0, 0.0}) {
        Sine source(440.0);
        stretcher.reset();
        std::vector<float> output;
        std::vector<float> grain(static_cast<std::size_t>(hop) * 2);
        double position = 10.0 * Rate;
        QElapsedTimer timer;
        timer.start();
        for (int index = 0; index < 40; ++index) {
            stretcher.process(source, std::llround(position), true, grain.data());
            position += speed * hop;
            output.insert(output.end(), grain.begin(), grain.end());
        }
        const double microseconds = static_cast<double>(timer.nsecsElapsed()) / 1000.0 / 40.0;
        output.erase(output.begin(), output.begin() + hop * 2); // fade in
        const double hz = frequencyOf(output);
        std::printf("%5.2fx: %.1f Hz, peak %.3f, %.0f us per 25 ms\n", speed, hz, peakOf(output), microseconds);
        check(std::abs(hz - 440.0) < 5.0, "the pitch stays");
        check(peakOf(output) > 0.45F && peakOf(output) < 0.55F, "the level stays");
        check(largestStep(output) < 0.04F, "no clicks between grains");
        check(microseconds < 2500.0, "a grain costs less than a tenth of its time");
    }
}

AudioMixPlan planFor(const QString& path, const AudioMix& mix = AudioMix()) {
    AudioMixdownClip clip = AudioMixdownClip::fromFrames(path, 0, 240, 0, FrameRate(24, 1), Rate);
    clip.trackId = 5;
    return AudioMixPlan::build({clip}, mix, FrameRate(24, 1), Rate);
}

std::vector<float> renderPaced(ShuttleAudio& audio, int milliseconds) {
    std::vector<float> output;
    std::vector<float> block(480 * 2);
    for (int done = 0; done < milliseconds; done += 10) {
        audio.render(block.data(), 480);
        output.insert(output.end(), block.begin(), block.end());
        QThread::msleep(2); // five times real time: harder than a device
    }
    return output;
}

void testShuttle(const QString& path) {
    ShuttleAudio audio;
    audio.setPlan(planFor(path));
    for (const double speed : {2.0, 4.0, -1.0, -4.0}) {
        audio.start(5 * Rate, speed);
        QThread::msleep(60); // the device's own start takes longer
        const int missedBefore = audio.missedGrains();
        std::vector<float> output = renderPaced(audio, 1000);
        output.erase(output.begin(), output.begin() + Rate / 10);
        const double hz = frequencyOf(output);
        std::printf("shuttle %4.1fx: %.1f Hz, %d silent grains\n", speed, hz, audio.missedGrains() - missedBefore);
        check(std::abs(hz - 440.0) < 6.0, "shuttle plays the file at its pitch");
        check(audio.missedGrains() == missedBefore, "the worker keeps ahead of the shuttle");
    }
    audio.start(5 * Rate, 8.0);
    check(peakOf(renderPaced(audio, 200)) < 0.5F && peakOf(renderPaced(audio, 100)) == 0.0F, "beyond 4x is silent");

    audio.scrub(3 * Rate);
    renderPaced(audio, 30);
    audio.scrub(3 * Rate);
    check(peakOf(renderPaced(audio, 100)) > 0.3F, "a scrubbed place sounds");
    renderPaced(audio, 200);
    check(peakOf(renderPaced(audio, 100)) == 0.0F, "a scrub ends by itself");
}

// A track is dragged while a place is scrubbed or the shuttle runs: it sounds
// on without gaps, and the levels of the speakers go with it.
void testDrag(const QString& path) {
    const auto placed = [](float x, float y) {
        AudioTrackMix strip;
        strip.mode = AudioTrackMode::Surround;
        strip.levelByDistance = false;
        strip.spatial.edit(0, {x, y, 0.0F, 0.0F}, false);
        AudioMix mix;
        mix.setLayout(SpeakerLayout::Surround71); // L R C LFE Lb Rb Lss Rss
        mix.setTrack(5, strip);
        return mix;
    };
    for (const bool scrubbing : {true, false}) {
        ShuttleAudio audio;
        audio.setPlan(planFor(path, placed(-1.0F, 0.0F)));
        scrubbing ? audio.scrub(3 * Rate) : audio.start(2 * Rate, 2.0);
        QThread::msleep(100);
        std::vector<float> block(480 * 2);
        const auto play = [&](int milliseconds) {
            float quietest = 1.0F;
            for (int done = 0; done < milliseconds; done += 25) {
                std::vector<float> heard;
                for (int part = 0; part < 5; ++part) { // 50 ms: a whole grain
                    audio.render(block.data(), 480);
                    heard.insert(heard.end(), block.begin(), block.end());
                }
                quietest = std::min(quietest, peakOf(heard));
                QThread::msleep(25);
            }
            return quietest;
        };
        play(100);
        std::array<float, MaxSpeakers> peaks = audio.takePeaks();
        check(peaks[6] > 0.3F && peaks[7] < 0.01F && peaks[2] < 0.01F, "a sound on the left is measured on the left speaker only");
        const int missed = audio.missedGrains();
        float quietest = 1.0F;
        for (int step = 0; step <= 40; ++step) { // from the left to the right, a step every 25 ms
            audio.setPlan(planFor(path, placed(-1.0F + static_cast<float>(step) / 20.0F, 0.2F)));
            if (scrubbing) {
                audio.scrub(3 * Rate);
            }
            quietest = std::min(quietest, play(25));
        }
        std::printf("dragged while %s: quietest 50 ms %.2f, %d silent grains\n", scrubbing ? "scrubbing" : "at 2x", quietest, audio.missedGrains() - missed);
        check(quietest > 0.05F && audio.missedGrains() == missed, "dragging tears holes into the sound");
        if (scrubbing) {
            audio.scrub(3 * Rate);
        }
        audio.setPlan(planFor(path, placed(1.0F, 0.0F)));
        play(100);
        audio.takePeaks();
        if (scrubbing) {
            audio.scrub(3 * Rate);
        }
        play(50);
        peaks = audio.takePeaks();
        check(peaks[7] > 0.3F && peaks[6] < 0.01F, "the levels do not arrive on the right");
        // Solo of the left side speaker: the right one is measured, but not heard.
        audio.setPlan(planFor(path, placed(1.0F, 0.0F)), {nullptr, ~(1U << 6)});
        if (scrubbing) {
            audio.scrub(3 * Rate);
        }
        play(100);
        if (scrubbing) {
            audio.scrub(3 * Rate);
        }
        audio.takePeaks();
        const float silent = play(50);
        check(silent < 1e-4F && audio.takePeaks()[7] > 0.3F, "a silenced speaker is heard in the shuttle");
        audio.stop();
    }
}

void testClock(const QString& path) {
    AudioMixer mixer;
    mixer.setOutputEnabled(false); // wall clock
    AudioMixerClip clip;
    clip.id = 1;
    clip.sourcePath = path;
    clip.durationFrames = 240;
    clip.trackId = 5;
    mixer.setClips({clip});
    for (const double speed : {1.0, 2.0, 16.0, -1.0, -4.0}) {
        const qint64 from = 4000000;
        mixer.start(from, speed);
        QElapsedTimer timer;
        timer.start();
        qint64 previous = from;
        bool monotonic = true;
        while (timer.elapsed() < 150) {
            const qint64 position = mixer.positionUs();
            monotonic = monotonic && (speed > 0.0 ? position >= previous : position <= previous) && position >= 0;
            previous = position;
            QThread::msleep(5);
        }
        const double wanted = static_cast<double>(from) + speed * static_cast<double>(timer.nsecsElapsed()) / 1000.0;
        const double error = std::abs(static_cast<double>(mixer.positionUs()) - wanted);
        mixer.stop();
        check(monotonic, "the clock moves in the direction of play");
        check(error < 20000.0 * std::max(1.0, std::abs(speed)), "the clock runs at the speed");
    }
    mixer.start(100000, -2.0);
    QThread::msleep(120);
    check(mixer.positionUs() == 0, "backward ends at the start of the timeline");
    mixer.stop();
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication application(argc, argv);
    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("tone.wav"));
    fxtest::ToneFileSpec spec;
    spec.container = QStringLiteral("wav");
    spec.audioCodec = QStringLiteral("pcm_s16le");
    spec.leftHz = 440.0;
    spec.rightHz = 440.0;
    spec.sampleRate = Rate;
    spec.channels = 2;
    spec.seconds = 10.0;
    QString error;
    if (!fxtest::writeToneFile(path, spec, &error)) {
        std::fprintf(stderr, "fixture: %s\n", qPrintable(error));
        return 1;
    }
    testStretcher();
    testShuttle(path);
    testDrag(path);
    testClock(path);
    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("shuttle_audio_tests passed\n");
    return 0;
}
