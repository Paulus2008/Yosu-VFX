// A sound that moves through the room: the levels that really leave the mix, on
// every speaker, against the place the keys give it, in playback (a device in
// memory), in the export and on headphones; and the picture of it: the room
// follows the playhead while the timeline plays and while it is scrubbed, also
// in a window of its own. The levels the room shows: at the moment they are
// heard, on the right speaker, also after a change of the layout and in shuttle.

#include "App/Audio/SpatialPanel.h"
#include "App/Audio/SpatialViewport.h"
#include "App/MainWindow.h"
#include "App/Theme/AppTheme.h"
#include "App/Timeline/TimelineWidget.h"
#include "Support/MediaFixtures.h"
#include "Support/MemoryOutput.h"
#include "Support/SystemFont.h"
#include "Support/TestCheck.h"
#include "backend/Audio/Playback/AudioMixer.h"
#include "backend/Audio/Record/WaveFileWriter.h"
#include "backend/Audio/Spatial/BinauralRenderer.h"
#include "backend/Audio/Spatial/SofaFile.h"
#include "backend/Audio/Stream/OfflineMix.h"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QMouseEvent>
#include <QSettings>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <new>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace {
std::atomic<long long> allocations{0};
}

void* operator new(std::size_t size) {
    allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* memory = std::malloc(size ? size : 1)) {
        return memory;
    }
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

using fxtest::check;
using fxtest::require;

namespace {

constexpr int Rate = 48000;
constexpr int SamplesPerFrame = Rate / 24;
constexpr int Leg = 24; // frames from one key to the next
constexpr double Amplitude = 0.25;
constexpr double Pi = 3.14159265358979323846;
const FrameRate Fps{24, 1};
constexpr SpeakerLayout Layout = SpeakerLayout::Surround712;

using Levels = std::array<double, MaxSpeakers>; // RMS by channel

QString text(const char* value) { return QString::fromUtf8(value); }
double decibels(double ratio) { return 20.0 * std::log10(std::max(ratio, 1e-6)); }

int channelOf(SpeakerLayout layout, const char* label) {
    const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
    for (int channel = 0; channel < info.channels; ++channel) {
        if (QLatin1String(info.speakers[static_cast<std::size_t>(channel)].label) == QLatin1String(label)) {
            return channel;
        }
    }
    require(false, text("No speaker ") + QLatin1String(label));
    return -1;
}

// Where a speaker stands.
SpatialPosition at(const char* label) {
    const Speaker& speaker = speakerLayoutInfo(Layout).speakers[static_cast<std::size_t>(channelOf(Layout, label))];
    const double azimuth = speaker.azimuth * Pi / 180.0;
    const double elevation = speaker.elevation * Pi / 180.0;
    return {static_cast<float>(std::sin(azimuth) * std::cos(elevation)),
            static_cast<float>(std::cos(azimuth) * std::cos(elevation)), static_cast<float>(std::sin(elevation)), 0.0F};
}

// Once around the room and over the head, from speaker to speaker.
constexpr std::array<const char*, 10> Stations{"L", "C", "R", "Rss", "Rb", "Lb", "Lss", "Ltf", "Rtf", "R"};
constexpr int Frames = Leg * (static_cast<int>(Stations.size()) - 1);

AudioTrackMix flight() {
    AudioTrackMix strip;
    strip.levelByDistance = false; // the loudness of the panner, on straight lines past the listener
    strip.mode = AudioTrackMode::Surround;
    for (std::size_t station = 0; station < Stations.size(); ++station) {
        strip.spatial.edit(static_cast<std::int64_t>(station) * Leg, at(Stations[station]), true);
    }
    return strip;
}

AudioMix mixOf(const AudioTrackMix& strip, SpeakerLayout layout = Layout) {
    AudioMix mix;
    mix.setLayout(layout);
    mix.setLfeFilter(LfeFilter::Off);
    mix.setLimiterCeiling(std::nullopt);
    mix.setTrack(0, strip);
    return mix;
}

QString writeTone(const QTemporaryDir& directory, double seconds) {
    const auto frames = static_cast<int>(seconds * Rate);
    std::vector<float> samples(static_cast<std::size_t>(frames));
    for (int frame = 0; frame < frames; ++frame) { // from the first sample on
        samples[static_cast<std::size_t>(frame)] = static_cast<float>(Amplitude * std::cos(2.0 * Pi * 960.0 * frame / Rate));
    }
    const QString path = directory.filePath(text("mono.wav"));
    WaveFileWriter writer;
    QString error;
    require(writer.open(path, 1, Rate, &error) && writer.write(samples.data(), frames, &error) && writer.close(&error), error);
    return path;
}

std::vector<float> exported(const QString& path, const AudioMix& mix, int frames, SpeakerLayout output) {
    AudioMixdownClip clip = AudioMixdownClip::fromFrames(path, 0, frames, 0, Fps, Rate);
    clip.trackId = 0;
    OfflineMix offline(AudioMixPlan::build({clip}, mix, Fps, Rate), output);
    QString error;
    require(offline.checkSources(&error), error);
    const auto channels = static_cast<std::size_t>(offline.outputChannels());
    const qint64 count = static_cast<qint64>(frames) * SamplesPerFrame;
    std::vector<float> samples(static_cast<std::size_t>(count) * channels);
    for (qint64 done = 0; done < count; done += OfflineMix::BlockFrames) {
        const auto block = static_cast<int>(std::min<qint64>(OfflineMix::BlockFrames, count - done));
        require(offline.render(done, block, samples.data() + static_cast<std::size_t>(done) * channels), offline.error());
    }
    return samples;
}

// RMS of one picture (100 ms / 2.4: 40 whole periods of the tone).
Levels levelsAt(const std::vector<float>& samples, int channels, qint64 first) {
    Levels levels{};
    for (int channel = 0; channel < channels; ++channel) {
        double sum = 0.0;
        for (qint64 frame = first; frame < first + SamplesPerFrame; ++frame) {
            const double value = samples[static_cast<std::size_t>(frame * channels + channel)];
            sum += value * value;
        }
        levels[static_cast<std::size_t>(channel)] = std::sqrt(sum / SamplesPerFrame);
    }
    return levels;
}

double power(const Levels& levels) {
    double sum = 0.0;
    for (const double level : levels) {
        sum += level * level;
    }
    return sum;
}

// --- 1. What leaves the mix ---------------------------------------------------------

// `first`: sample of timeline frame 0. What is known without the panner: the
// tone is alone on the speaker it stands at, it gets steadily quieter on the
// one it leaves and louder on the one it goes to, and its power stays.
void checkFlight(const std::vector<float>& samples, qint64 first, const char* what) {
    const double full = Amplitude / std::sqrt(2.0);
    const int lfe = channelOf(Layout, "LFE");
    double swing = 0.0;
    for (int frame = 0; frame < Frames; ++frame) {
        const Levels levels = levelsAt(samples, 10, first + static_cast<qint64>(frame) * SamplesPerFrame);
        swing = std::max(swing, std::abs(decibels(std::sqrt(power(levels)) / full)));
        check(levels[static_cast<std::size_t>(lfe)] < 1e-6, text("%1: the LFE gets sound without a send").arg(what));
    }
    check(swing < 0.1, text("%1: the loudness changes by %2 dB on the way").arg(what).arg(swing));

    for (std::size_t leg = 0; leg + 1 < Stations.size(); ++leg) {
        const auto from = static_cast<std::size_t>(channelOf(Layout, Stations[leg]));
        const auto to = static_cast<std::size_t>(channelOf(Layout, Stations[leg + 1]));
        const QString where = text("%1, %2 to %3").arg(what, Stations[leg], Stations[leg + 1]);
        Levels before = levelsAt(samples, 10, first + static_cast<qint64>(leg) * Leg * SamplesPerFrame);
        const Levels start = before;
        double others = 0.0;
        for (std::size_t channel = 0; channel < 10; ++channel) {
            others += channel == from ? 0.0 : start[channel] * start[channel];
        }
        // Over the first picture it has already moved on by a 24th of the way.
        check(std::abs(decibels(start[from] / full)) < 0.2, where + text(": the first speaker is at %1 dB").arg(decibels(start[from] / full)));
        check(std::sqrt(others) < 0.2 * full, where + text(": the others get %1 dB at the start").arg(decibels(std::sqrt(others) / full)));
        for (int frame = 1; frame < Leg; ++frame) {
            const Levels now = levelsAt(samples, 10, first + (static_cast<qint64>(leg) * Leg + frame) * SamplesPerFrame);
            check(now[from] <= before[from] + 1e-4 && now[to] >= before[to] - 1e-4,
                  where + text(": the level jumps back at frame %1").arg(frame));
            before = now;
        }
        check(before[from] < 0.2 * full && before[to] > 0.95 * full, where + text(": it does not arrive"));
    }
    // Half way between two speakers that are alike both are 3 dB down.
    const Levels middle = levelsAt(samples, 10, first + static_cast<qint64>(4 * Leg + Leg / 2) * SamplesPerFrame - SamplesPerFrame / 2);
    const double left = decibels(middle[static_cast<std::size_t>(channelOf(Layout, "Lb"))] / full);
    const double right = decibels(middle[static_cast<std::size_t>(channelOf(Layout, "Rb"))] / full);
    std::printf("   %s: loudness within %.3f dB; between Rb and Lb %.2f / %.2f dB\n", what, swing, right, left);
    check(std::abs(left + 3.01) < 0.15 && std::abs(right + 3.01) < 0.15, text("%1: no constant power: %2 / %3 dB").arg(what).arg(left).arg(right));
}

void printFlight(const std::vector<float>& samples) {
    std::printf("   dB re the source      ");
    const SpeakerLayoutInfo& info = speakerLayoutInfo(Layout);
    for (int channel = 0; channel < 10; ++channel) {
        std::printf("%6s", info.speakers[static_cast<std::size_t>(channel)].label);
    }
    for (int frame = 0; frame < Frames; frame += Leg / 2) {
        const Levels levels = levelsAt(samples, 10, static_cast<qint64>(frame) * SamplesPerFrame);
        std::printf("\n   frame %3d %-4s%s%-6s", frame, Stations[static_cast<std::size_t>(frame / Leg)], frame % Leg ? "-> " : "   ",
                    frame % Leg ? Stations[static_cast<std::size_t>(frame / Leg + 1)] : "");
        for (int channel = 0; channel < 10; ++channel) {
            const double level = decibels(levels[static_cast<std::size_t>(channel)] * std::sqrt(2.0) / Amplitude);
            level < -60.0 ? std::printf("     .") : std::printf("%6.1f", level);
        }
    }
    std::printf("\n");
}

// The timeline mixer on a device with ten outputs, in real time.
std::vector<float> played(const QString& path, const AudioMix& mix, int frames) {
    AudioMixer mixer;
    const auto device = std::make_shared<fxtest::MemoryOutput::Record>();
    mixer.setDirectOutputForTesting(std::make_unique<fxtest::MemoryOutput>(10, device));
    mixer.setDirectDevice(fxtest::MemoryOutput::id());
    mixer.setMasterVolume(1.0F);
    mixer.setFrameRate(Fps);
    mixer.setMix(mix);
    AudioMixerClip clip;
    clip.id = 1;
    clip.trackId = 0;
    clip.sourcePath = path;
    clip.durationFrames = frames;
    mixer.setClips({clip});
    require(mixer.isDirect() && mixer.cue(0, 5000), text("the mixer does not take the device"));
    mixer.start(0);
    QTest::qWait(frames * 1000 / 24 + 400);
    mixer.stop();
    check(mixer.sourceUnderrunFrames() == 0, text("playback has holes"));
    return device->take();
}

void testLevels(const QString& path) {
    std::printf("== levels of a flight through 7.1.2\n");
    const AudioMix mix = mixOf(flight());
    const std::vector<float> file = exported(path, mix, Frames, Layout);
    printFlight(file);
    checkFlight(file, 0, "export");

    const std::vector<float> heard = played(path, mix, Frames);
    // The tone begins with its loudest sample, on L: there is frame 0.
    qint64 first = 0;
    const qint64 count = static_cast<qint64>(heard.size() / 10);
    while (first < count && std::abs(heard[static_cast<std::size_t>(first * 10)]) < 0.5 * Amplitude) {
        ++first;
    }
    require(first + static_cast<qint64>(Frames) * SamplesPerFrame <= count, text("playback is too short: %1 of %2").arg(count - first).arg(Frames * SamplesPerFrame));
    checkFlight(heard, first, "playback");
    double worst = 0.0;
    for (int frame = 0; frame < Frames; ++frame) {
        const Levels a = levelsAt(file, 10, static_cast<qint64>(frame) * SamplesPerFrame);
        const Levels b = levelsAt(heard, 10, first + static_cast<qint64>(frame) * SamplesPerFrame);
        for (std::size_t channel = 0; channel < 10; ++channel) {
            worst = std::max(worst, std::abs(a[channel] - b[channel]));
        }
    }
    std::printf("   playback against export: largest difference of a level %.1e\n", worst);
    check(worst < 1e-4, text("playback and export differ by %1").arg(worst));

    // The LFE follows its send, not the place.
    AudioTrackMix strip = flight();
    strip.lfeSend.edit(0, -60.0F);
    strip.lfeSend.toggleKey(0);
    strip.lfeSend.edit(Frames - 1, 0.0F);
    const std::vector<float> withSend = exported(path, mixOf(strip), Frames, Layout);
    const auto lfe = static_cast<std::size_t>(channelOf(Layout, "LFE"));
    const double early = levelsAt(withSend, 10, 0)[lfe];
    const double late = levelsAt(withSend, 10, static_cast<qint64>(Frames - 1) * SamplesPerFrame)[lfe];
    std::printf("   LFE send with keys: %.1f to %.1f dB\n", decibels(early * std::sqrt(2.0) / Amplitude), decibels(late * std::sqrt(2.0) / Amplitude));
    check(early < 1e-3 && std::abs(decibels(late * std::sqrt(2.0) / Amplitude)) < 0.5, text("the LFE does not follow its send"));

    // Every layout keeps the power; Stereo is the downmix, whose power is not.
    for (const SpeakerLayout layout : speakerLayouts()) {
        if (layout == SpeakerLayout::Stereo) {
            continue;
        }
        const int channels = speakerCount(layout);
        const std::vector<float> samples = exported(path, mixOf(flight(), layout), Frames, layout);
        double swing = 0.0;
        std::set<int> loudest;
        for (int frame = 0; frame < Frames; ++frame) {
            const Levels levels = levelsAt(samples, channels, static_cast<qint64>(frame) * SamplesPerFrame);
            swing = std::max(swing, std::abs(decibels(std::sqrt(2.0 * power(levels)) / Amplitude)));
            loudest.insert(static_cast<int>(std::max_element(levels.begin(), levels.end()) - levels.begin()));
        }
        std::printf("   %-6s %d speakers are the loudest once, loudness within %.3f dB\n", speakerLayoutInfo(layout).id, static_cast<int>(loudest.size()), swing);
        check(swing < 0.1 && static_cast<int>(loudest.size()) >= 5, QString::fromLatin1(speakerLayoutInfo(layout).id) + text(": the sound does not move"));
    }
}

// A track is dragged, muted or sent elsewhere while it plays: every change is
// heard with the next block, without a click, and nothing of the old one stays.
void testLiveChanges(const QString& path) {
    std::printf("== the mix is changed while it plays\n");
    constexpr int Block = 480;
    // Largest step from sample to sample on one channel.
    const auto steepest = [](const std::vector<float>& samples, std::size_t channels) {
        float step = 0.0F;
        for (std::size_t index = channels; index < samples.size(); ++index) {
            step = std::max(step, std::abs(samples[index] - samples[index - channels]));
        }
        return step;
    };
    AudioMixerClip clip;
    clip.id = 1;
    clip.trackId = 0;
    clip.sourcePath = path;
    clip.durationFrames = Frames;
    const auto run = [&](const std::vector<AudioMix>& mixes, const QString& what) {
        AudioMixer mixer;
        const auto device = std::make_shared<fxtest::MemoryOutput::Record>();
        mixer.setDirectOutputForTesting(std::make_unique<fxtest::MemoryOutput>(10, device));
        mixer.setDirectDevice(fxtest::MemoryOutput::id());
        mixer.setMasterVolume(1.0F);
        mixer.setFrameRate(Fps);
        mixer.setMix(mixes.front());
        mixer.setClips({clip});
        require(mixer.isDirect() && mixer.cue(0, 5000), text("the mixer does not take the device"));
        const auto channels = static_cast<std::size_t>(speakerCount(mixer.outputLayout()));
        std::vector<float> block(Block * channels);
        float worst = 0.0F; // step of a change over the steepest of the two tones
        float calm = 0.0F;  // steepest step of the mix before, once it stands
        qint64 sample = Rate;
        require(mixer.cue(sample, 5000), text("no stream"));
        mixer.render(sample, block.data(), Block);
        for (const AudioMix& mix : mixes) {
            std::vector<float> change(block.end() - static_cast<std::ptrdiff_t>(channels), block.end());
            mixer.setMix(mix);
            for (int part = 0; part < 3; ++part) { // the last of them has nothing of the change any more
                sample += Block;
                mixer.render(sample, block.data(), Block);
                change.insert(change.end(), block.begin(), block.end());
            }
            const std::vector<float> wanted = [&] {
                AudioMixdownClip from = AudioMixdownClip::fromFrames(path, 0, Frames, 0, Fps, Rate);
                from.trackId = 0;
                OfflineMix offline(AudioMixPlan::build({from}, mix, Fps, Rate), mix.layout());
                std::vector<float> samples(Block * channels);
                require(offline.render(sample, Block, samples.data()), offline.error());
                return samples;
            }();
            float off = 0.0F;
            for (std::size_t index = 0; index < block.size(); ++index) {
                off = std::max(off, std::abs(block[index] - wanted[index]));
            }
            const float after = steepest(wanted, channels);
            worst = std::max(worst, steepest(change, channels) - std::max(calm, after));
            calm = after;
            check(off < 1e-5F, what + text(": a level of before is still there (%1)").arg(static_cast<double>(off)));
        }
        std::printf("   %-28s steps at a change %.4f above those of the tone\n", qPrintable(what), static_cast<double>(worst));
        // The fade itself: a full level in 512 samples.
        check(worst < 0.0015F, what + text(": a change clicks, %1 too steep").arg(static_cast<double>(worst)));
    };
    const auto placed = [](const SpatialPosition& position, SpeakerLayout layout) {
        AudioTrackMix strip;
        strip.mode = AudioTrackMode::Surround;
        strip.levelByDistance = false;
        strip.spatial.edit(0, position, false);
        return mixOf(strip, layout);
    };
    for (const SpeakerLayout layout : speakerLayouts()) {
        std::vector<AudioMix> drag;
        for (const SpatialPosition& position : std::vector<SpatialPosition>{
                 {-1.0F, 0.0F, 0.0F, 0.0F}, {1.0F, 0.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F, 0.0F}, {0.0F, -1.0F, 0.0F, 0.0F}, {0.7F, 0.0F, 0.7F, 0.5F}}) {
            drag.push_back(placed(position, layout));
        }
        run(drag, text("dragged, ") + QLatin1String(speakerLayoutInfo(layout).label));
    }
    AudioTrackMix strip;
    strip.mode = AudioTrackMode::Surround;
    strip.spatial.edit(0, {0.5F, 0.5F, 0.0F, 0.0F}, false);
    const AudioTrackMix plain = strip;
    std::vector<AudioMix> others{mixOf(strip)};
    strip.levelByDistance = false;
    others.push_back(mixOf(strip));
    strip.lfeSend.edit(0, 0.0F);
    others.push_back(mixOf(strip));
    strip.mute = true;
    others.push_back(mixOf(strip));
    others.push_back(mixOf(plain));
    strip = plain;
    strip.gain.edit(0, -20.0F);
    others.push_back(mixOf(strip));
    strip.setMode(AudioTrackMode::Direct, Layout);
    strip.speakers.clear();
    strip.speakers.set(4, 0.0F);
    others.push_back(mixOf(strip));
    strip.setMode(AudioTrackMode::Stereo, Layout);
    others.push_back(mixOf(strip));
    run(others, text("mute, level, sends, modes"));
}

// The downmix and the headphones: from the left ear to the right one and back.
void testTwoEars(const QString& path) {
    std::printf("== downmix and headphones\n");
    const AudioMix mix = mixOf(flight());
    const std::vector<float> bus = exported(path, mix, Frames, Layout);
    const std::vector<float> stereo = exported(path, mix, Frames, SpeakerLayout::Stereo);
    SpeakerResponses responses;
    QString error;
    require(loadSpeakerResponses(QString(), Layout, Rate, &responses, &error), error);
    const BinauralFilters filters(responses);
    const auto count = static_cast<int>(bus.size() / 10);
    std::vector<float> planar(bus.size());
    for (std::size_t index = 0; index < bus.size(); ++index) {
        planar[index % 10 * static_cast<std::size_t>(count) + index / 10] = bus[index];
    }
    std::vector<float> ears(static_cast<std::size_t>(count) * 2);
    BinauralRenderer renderer;
    renderer.process(filters, {planar.data(), 10, count}, count, ears.data());
    const auto lean = [](const std::vector<float>& samples, int frame) { // dB louder on the right
        const Levels levels = levelsAt(samples, 2, static_cast<qint64>(frame) * SamplesPerFrame);
        return decibels(levels[1] / std::max(levels[0], 1e-6));
    };
    for (std::size_t station = 0; station + 1 < Stations.size(); ++station) {
        const int frame = static_cast<int>(station) * Leg + 1;
        const float side = at(Stations[station]).x;
        const double folded = lean(stereo, frame);
        const double heard = lean(ears, frame);
        std::printf("   %-4s right against left: downmix %+6.1f dB, headphones %+6.1f dB\n", Stations[station], folded, heard);
        if (std::abs(side) < 0.1F) {
            check(std::abs(folded) < 2.0 && std::abs(heard) < 2.0, text("the centre is not in the middle"));
        } else {
            check(folded * side > 0.0 && std::abs(folded) > 10.0, text("%1 is on the wrong side of the downmix").arg(Stations[station]));
            check(heard * side > 0.0 && std::abs(heard) > 2.0, text("%1 is on the wrong side of the head").arg(Stations[station]));
        }
    }
}

// Pulled to the far right: on two speakers nothing is left of it on the left,
// whatever the layout; so say the two bars of the track. For headphones the left
// ear hears it too, quieter.
void testFarRight(const QString& path) {
    std::printf("== far right on two speakers\n");
    std::vector<float> stereo(static_cast<std::size_t>(Rate) * 4);
    for (std::size_t index = 0; index < stereo.size(); ++index) {
        stereo[index] = static_cast<float>(Amplitude * std::cos(2.0 * Pi * 960.0 * static_cast<double>(index / 2) / Rate));
    }
    for (const bool mono : {true, false}) {
        for (const SpeakerLayout layout : speakerLayouts()) {
            for (const bool keyed : {false, true}) {
                AudioMixer mixer;
                mixer.setOutputEnabled(false);
                mixer.setFrameRate(Fps);
                mixer.setMasterVolume(1.0F);
                if (!mono) {
                    mixer.setSourceSamplesForTesting(path, stereo);
                }
                AudioTrackMix strip;
                strip.moveInRoom(0, {1.0F, 0.0F, 0.0F, 0.0F}, keyed);
                mixer.setMix(mixOf(strip, layout));
                AudioMixerClip clip;
                clip.id = 1;
                clip.trackId = 0;
                clip.sourcePath = path;
                clip.durationFrames = 24;
                mixer.setClips({clip});
                const auto lean = [&] {
                    require(mixer.cue(0, 5000), text("the clip does not come"));
                    std::vector<float> heard(static_cast<std::size_t>(Rate) / 2);
                    mixer.render(0, heard.data(), static_cast<int>(heard.size() / 2));
                    const Levels levels = levelsAt(heard, 2, 6000);
                    return decibels(levels[1] / std::max(levels[0], 1e-9));
                };
                const double speakers = lean();
                const std::array<float, 2> bars = mixer.takeLevels().tracks.at(0);
                mixer.setMonitorMode(AudioMixer::MonitorMode::Binaural);
                (void)QTest::qWaitFor([&] { return mixer.isBinauralReady(); }, 5000);
                const double headphones = lean();
                if (!keyed) {
                    std::printf("   %-6s %-6s speakers %+6.1f dB, headphones %+6.1f dB, bars %.3f %.3f\n", speakerLayoutInfo(layout).id, mono ? "mono" : "stereo",
                                speakers, headphones, static_cast<double>(bars[0]), static_cast<double>(bars[1]));
                }
                check(speakers > 60.0, text("far right is heard on the left: %1 dB").arg(speakers));
                check(bars[0] < 1e-3F && std::abs(bars[1] - 0.25F) < 0.01F, text("the bars of the track do not show the side"));
                check(headphones > 3.0 && headphones < 30.0, text("headphones: %1 dB").arg(headphones));
            }
        }
    }
}

// Noise, the same on every channel: its time between the ears can be measured.
QString writeNoise(const QTemporaryDir& directory, int channels) {
    const int frames = 6 * Rate;
    std::vector<float> samples(static_cast<std::size_t>(frames) * static_cast<std::size_t>(channels));
    std::uint32_t state = 1;
    for (std::size_t frame = 0; frame < static_cast<std::size_t>(frames); ++frame) {
        state = state * 1664525U + 1013904223U;
        const float value = 0.25F * (static_cast<float>(state >> 8U) / 8388608.0F - 1.0F);
        std::fill_n(samples.begin() + static_cast<std::ptrdiff_t>(frame) * channels, channels, value);
    }
    const QString path = directory.filePath(text("noise%1.wav").arg(channels));
    WaveFileWriter writer;
    QString error;
    require(writer.open(path, channels, Rate, &error) && writer.write(samples.data(), frames, &error) && writer.close(&error), error);
    return path;
}

struct Ears {
    double level = 0.0; // dB louder on the right
    double time = 0.0;  // us sooner on the right
};

Ears earsAt(const std::vector<float>& heard, std::size_t first, std::size_t frames) {
    const auto sample = [&](std::size_t frame, std::size_t side) { return static_cast<double>(heard[(first + frame) * 2 + side]); };
    double left = 0.0;
    double right = 0.0;
    for (std::size_t frame = 0; frame < frames; ++frame) {
        left += sample(frame, 0) * sample(frame, 0);
        right += sample(frame, 1) * sample(frame, 1);
    }
    constexpr int Most = 48; // 1 ms
    double best = -1.0;
    int lag = 0;
    for (int shift = -Most; shift <= Most; ++shift) {
        double sum = 0.0;
        for (std::size_t frame = Most; frame + Most < frames; ++frame) {
            sum += sample(static_cast<std::size_t>(static_cast<int>(frame) + shift), 0) * sample(frame, 1);
        }
        if (sum > best) {
            best = sum;
            lag = shift;
        }
    }
    return {10.0 * std::log10((right + 1e-12) / (left + 1e-12)), lag * 1e6 / Rate};
}

// From the keys to the device, while it plays: AudioTrackMix, a new plan, the swap
// of the snapshot, the callback of the device. A project in stereo on headphones, a
// sound from front left over the head to behind on the right, in two seconds.
void testLiveTrace(const QTemporaryDir& directory) {
    std::printf("== live: from the keys to the device\n");
    std::map<int, QString> noise;
    for (const int channels : {1, 2, 6}) {
        noise[channels] = writeNoise(directory, channels);
    }
    const SpatialPosition from{-1.0F, 1.0F, 0.0F, 0.0F};
    const SpatialPosition to{1.0F, -1.0F, 1.0F, 0.0F};
    struct Case {
        const char* name;
        int channels;
        MultichannelKind kind;
        bool moves;
    };
    for (const Case& each : {Case{"mono", 1, MultichannelKind::Automatic, true}, Case{"stereo", 2, MultichannelKind::Automatic, true},
                             Case{"5.1 as bed", 6, MultichannelKind::Automatic, false}, Case{"5.1 as object", 6, MultichannelKind::Object, true}}) {
        const auto device = std::make_shared<fxtest::MemoryOutput::Record>();
        AudioMixer mixer;
        mixer.setDirectOutputForTesting(std::make_unique<fxtest::MemoryOutput>(2, device));
        mixer.setDirectDevice(fxtest::MemoryOutput::id());
        mixer.setFrameRate(Fps);
        mixer.setMonitorMode(AudioMixer::MonitorMode::Binaural);
        AudioTrackMix strip;
        strip.mode = AudioTrackMode::Surround;
        strip.multichannel = each.kind;
        strip.spatial.edit(0, from, true);
        strip.spatial.edit(48, to, true);
        mixer.setMix(mixOf(strip, SpeakerLayout::Stereo));
        AudioMixerClip clip;
        clip.id = 1;
        clip.trackId = 0;
        clip.sourcePath = noise.at(each.channels);
        clip.durationFrames = 120;
        mixer.setClips({clip});
        require(QTest::qWaitFor([&] { return mixer.isBinauralReady(); }, 10000), text("the head is not loaded"));
        const auto next = [&](std::size_t frames) {
            std::vector<float> heard;
            require(QTest::qWaitFor([&] {
                const std::vector<float> more = device->take();
                heard.insert(heard.end(), more.begin(), more.end());
                return heard.size() >= frames * 2;
            }, 20000), text("the device gets no sound"));
            return heard;
        };
        // Eight stretches of `heard` from `first` on.
        const auto trace = [&](const char* what, const std::vector<float>& heard, std::size_t first, std::size_t length) {
            std::array<Ears, 8> ears;
            std::printf("   %-13s %-9s", each.name, what);
            for (std::size_t index = 0; index < ears.size(); ++index) {
                ears[index] = earsAt(heard, first + index * length, length);
                std::printf(" %+5.1f dB %+4.0f us |", ears[index].level, ears[index].time);
            }
            std::printf("\n");
            return ears;
        };
        const auto wanders = [&](const std::array<Ears, 8>& ears, double side, const char* what) { // side: where it ends
            check(ears[0].level * side < -3.0 && ears[7].level * side > 3.0, text("%1, %2: the level does not wander").arg(text(each.name), text(what)));
            check(ears[0].time * side < -100.0 && ears[7].time * side > 100.0, text("%1, %2: the time between the ears does not wander").arg(text(each.name), text(what)));
        };
        device->take();
        mixer.start(0, 1.0);
        const auto played = trace("play", next(2 * Rate), 0, Rate / 4);
        mixer.stop();
        if (!each.moves) {
            for (const Ears& ears : played) {
                check(std::abs(ears.level - played[0].level) < 1.0, text("a bed moves"));
            }
            continue;
        }
        wanders(played, 1.0, "play");

        // Keys changed while it plays: when does the device get it?
        AudioTrackMix still = strip;
        still.spatial = {};
        still.spatial.edit(0, from, true);
        still.spatial.edit(119, from, true);
        mixer.setMix(mixOf(still, SpeakerLayout::Stereo));
        device->take();
        mixer.start(0, 1.0);
        std::vector<float> heard = next(Rate / 2);
        still.spatial.edit(0, to, true);
        still.spatial.edit(119, to, true);
        const std::vector<float> until = device->take();
        heard.insert(heard.end(), until.begin(), until.end());
        const std::size_t changed = heard.size() / 2;
        mixer.setMix(mixOf(still, SpeakerLayout::Stereo));
        const std::vector<float> after = next(Rate / 2);
        mixer.stop();
        heard.insert(heard.end(), after.begin(), after.end());
        constexpr std::size_t Step = 480;
        std::size_t at = changed > Step ? changed - Step : 0;
        while (at + Step * 2 < heard.size() / 2 && earsAt(heard, at, Step).level < 0.0) {
            at += Step;
        }
        const double late = (static_cast<double>(at) - static_cast<double>(changed)) * 1000.0 / Rate;
        std::printf("   %-13s keys changed while playing: heard %.0f ms later\n", each.name, late);
        check(earsAt(heard, changed - Rate / 4, Rate / 8).level < -3.0 && late < 100.0, text("a change of the keys is not heard at once"));

        // L twice, and J from the end: the same way through the same head.
        mixer.setMix(mixOf(strip, SpeakerLayout::Stereo));
        for (const double speed : {2.0, -1.0}) {
            device->take();
            mixer.start(speed > 0.0 ? 0 : 2000000, speed);
            const std::size_t length = speed > 0.0 ? Rate / 8 : Rate / 4;
            // The first grains wait for the thread that renders them.
            const std::vector<float> shuttled = next(length * 8 + Rate / 10);
            mixer.stop();
            const char* const what = speed > 0.0 ? "L at 2x" : "J at 1x";
            wanders(trace(what, shuttled, Rate / 20, length), speed > 0.0 ? 1.0 : -1.0, what);
        }
    }
}

// The meters against the clock, on a device that buffers 120 ms: a tone from
// 1 s to 2 s of the timeline has to be seen when it is heard.
void testMeterTime(const QString& path) {
    std::printf("== levels against the clock\n");
    AudioMixer mixer;
    const auto device = std::make_shared<fxtest::MemoryOutput::Record>();
    mixer.setDirectOutputForTesting(std::make_unique<fxtest::MemoryOutput>(10, device, 5760));
    mixer.setDirectDevice(fxtest::MemoryOutput::id());
    mixer.setFrameRate(Fps);
    AudioTrackMix strip;
    strip.mode = AudioTrackMode::Surround;
    strip.spatial.edit(0, at("Rss"), false);
    mixer.setMix(mixOf(strip));
    AudioMixerClip clip;
    clip.id = 1;
    clip.trackId = 0;
    clip.sourcePath = path;
    clip.startFrame = 24;
    clip.durationFrames = 24;
    mixer.setClips({clip});
    require(mixer.isDirect() && mixer.cue(0, 5000), text("the mixer does not take the device"));
    const auto speaker = static_cast<std::size_t>(channelOf(Layout, "Rss"));

    struct Seen { double from = -1.0; double to = -1.0; };
    const auto watch = [&](qint64 startUs, double speed, int ms, auto levelOf) {
        Seen seen;
        mixer.start(startUs, speed);
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < ms) {
            QTest::qWait(5);
            const double now = static_cast<double>(mixer.positionUs()) / 1000.0;
            if (levelOf(mixer.takeLevels()) > 0.02F) {
                seen.from = seen.from < 0.0 ? now : seen.from;
                seen.to = now;
            }
        }
        return seen;
    };
    const auto master = [speaker](const AudioMixer::Levels& levels) { return levels.master[speaker]; };
    const auto track = [](const AudioMixer::Levels& levels) {
        const auto found = levels.tracks.find(0);
        return found == levels.tracks.end() ? 0.0F : found->second[1]; // it stands on the right
    };
    Seen seen = watch(0, 1.0, 2400, master);
    std::printf("   speaker: seen from %.0f to %.0f ms, heard from 1000 to 2000 ms\n", seen.from, seen.to);
    check(std::abs(seen.from - 1000.0) < 40.0 && std::abs(seen.to - 2000.0) < 40.0, text("the level of the speaker is not that of the sound: %1 to %2 ms").arg(seen.from).arg(seen.to));
    seen = watch(500000, 1.0, 800, track);
    std::printf("   track:   seen from %.0f ms\n", seen.from);
    check(std::abs(seen.from - 1000.0) < 40.0, text("the level of the track comes at %1 ms").arg(seen.from));

    // Stopped in the middle of the tone: what was still in the buffer is never heard.
    mixer.stop();
    check(mixer.takeLevels().master[speaker] == 0.0F, text("a level after the stop"));

    // Another layout while it plays: no level of the old one on a speaker of the new one.
    // Rss is channel 7 in 7.1.2 and 6 in 9.0, where 7 is Lw.
    mixer.start(1100000);
    QTest::qWait(300);
    check(mixer.takeLevels().master[speaker] > 0.1F, text("no level while it plays"));
    mixer.setMix(mixOf(strip, SpeakerLayout::Surround90));
    const auto wide = static_cast<std::size_t>(channelOf(SpeakerLayout::Surround90, "Lw"));
    const auto side = static_cast<std::size_t>(channelOf(SpeakerLayout::Surround90, "Rss"));
    float wrong = 0.0F;
    float right = 0.0F;
    for (int turn = 0; turn < 40; ++turn) {
        const AudioMixer::Levels levels = mixer.takeLevels();
        check(levels.layout == SpeakerLayout::Surround90, text("the levels name the old layout"));
        wrong = std::max(wrong, levels.master[wide]);
        right = std::max(right, levels.master[side]);
        QTest::qWait(10);
    }
    std::printf("   new layout: %.3f on Rss, %.3f on Lw\n", static_cast<double>(right), static_cast<double>(wrong));
    check(right > 0.1F && wrong < 0.01F, text("levels on the wrong speaker after a change of the layout"));
    mixer.stop();

    // Shuttle is heard in stereo, but measured on the speaker the sound stands at.
    float beside = 0.0F;
    float others = 0.0F;
    watch(1000000, 0.5, 900, [&](const AudioMixer::Levels& levels) {
        beside = std::max(beside, levels.master[side]);
        for (std::size_t channel = 0; channel < levels.master.size(); ++channel) {
            others = std::max(others, channel == side ? 0.0F : levels.master[channel]);
        }
        return 0.0F;
    });
    mixer.stop();
    std::printf("   shuttle: %.3f on Rss, %.3f elsewhere\n", static_cast<double>(beside), static_cast<double>(others));
    check(beside > 0.05F && others < 0.01F, text("shuttle shows no level, or on the wrong speaker"));
}

// --- 2. What the room shows ------------------------------------------------------------

void save(QWidget& widget, const char* name) {
    if (const QString directory = qEnvironmentVariable("FX_UI_GRAB"); !directory.isEmpty()) {
        widget.grab().save(QDir(directory).filePath(QLatin1String(name)));
    }
}

void testPicture(const QString& path) {
    std::printf("== picture of the room\n");
    const AudioTrackMix strip = flight();
    AudioTrackMix turning;
    turning.mode = AudioTrackMode::Surround;
    turning.rotation.edit(0, {0.0F, 0.0F, 0.0F}, true);
    turning.rotation.edit(48, {180.0F, 0.0F, 0.0F}, true);
    SpatialViewport view;
    view.resize(520, 520);
    view.setLayout(Layout);
    using Source = SpatialViewport::Source;
    view.setNodes({{0, text("Flight"), QColor(0x4f, 0xa3, 0xe3), strip.spatial, {}, Source::Mono},
                   {1, text("Field"), QColor(0xe6, 0x8a, 0x3c), {}, turning.rotation, Source::Field}});
    view.setSelected(0);
    view.show();

    // The lines are what is measured in the export.
    const std::vector<float> file = exported(path, mixOf(strip), Frames, Layout);
    double worst = 0.0;
    for (int frame = 0; frame < Frames; ++frame) {
        view.setPlayhead(frame);
        const SpatialPanner::Gains shares = view.speakerShares(view.nodes()[0]);
        // The first grid step of the picture: there the place is that of `frame`.
        for (int channel = 0; channel < 10; ++channel) {
            double sum = 0.0;
            for (int sample = 0; sample < 50; ++sample) { // one period
                const double value = file[static_cast<std::size_t>((frame * SamplesPerFrame + sample) * 10 + channel)];
                sum += value * value;
            }
            worst = std::max(worst, std::abs(std::sqrt(sum / 25.0) / Amplitude - static_cast<double>(shares[static_cast<std::size_t>(channel)])));
        }
    }
    std::printf("   lines against the measured levels: largest difference %.4f\n", worst);
    check(worst < 0.01, text("the lines to the speakers are not what is heard: %1").arg(worst));

    // The front of the field turns to the right, by way of the right side.
    const std::array<float, 3> half = view.fieldFront(view.nodes()[1], 24.0);
    const std::array<float, 3> back = view.fieldFront(view.nodes()[1], 48.0);
    check(half[0] > 0.99F && back[1] < -0.99F, text("the field turns the wrong way"));

    // Another picture at every frame, in both views; nothing allocated by moving
    // the playhead, and no noticeable time.
    for (const bool perspective : {false, true}) {
        view.setPerspective(perspective);
        view.setPlayhead(0);
        QImage before = view.grab().toImage();
        int same = 0;
        for (int frame = 1; frame < Leg * 3; ++frame) {
            view.setPlayhead(frame);
            QImage now = view.grab().toImage();
            same += now == before ? 1 : 0;
            before = std::move(now);
        }
        check(same == 0, text("%1 frames look like the one before").arg(same));
        QImage canvas(view.size(), QImage::Format_ARGB32_Premultiplied);
        QElapsedTimer timer;
        timer.start();
        constexpr int Pictures = 200;
        long long moving = 0;
        for (int frame = 0; frame < Pictures; ++frame) {
            const long long start = allocations;
            view.setPlayhead(frame % Frames);
            view.speakerShares(view.nodes()[0]);
            moving += allocations - start;
            view.render(&canvas);
        }
        const double cost = static_cast<double>(timer.nsecsElapsed()) / 1e6 / Pictures;
        std::printf("   %s: %.2f ms a picture, %lld allocations for the movement\n", perspective ? "3D" : "2D", cost, moving);
        check(cost < 8.0, text("a picture of the room takes %1 ms").arg(cost));
        check(moving <= Pictures * 2, text("moving the playhead allocates: %1").arg(moving)); // update() posts an event
        view.setPlayhead(40);
        save(view, perspective ? "surround-live-3d.png" : "surround-live-2d.png");
    }
}

// How much of the box of a speaker its level fills, and with what, seen on the picture.
struct BoxFill {
    double share = 0.0;
    QColor color;
};
BoxFill boxFill(SpatialViewport& view, int channel) {
    const QImage picture = view.grab().toImage();
    const QRectF box = view.speakerBox(channel);
    const int x = qRound(box.left() + 2.5); // beside the name
    BoxFill result;
    int filled = 0;
    int height = 0;
    for (int y = qRound(box.top()) + 2; y <= qRound(box.bottom()) - 2; ++y, ++height) {
        const QColor color = picture.pixelColor(x, y);
        if (color.value() > 0x3d + 20) { // brighter than an empty box
            if (++filled == 2) { // near the top: the line through a muted one begins at the bottom
                result.color = color;
            }
        }
    }
    result.share = static_cast<double>(filled) / height;
    return result;
}

// One speaker after the other, in every layout: its box alone shows the level, as
// high as it is, and as a grey one if the speaker is not heard.
void testBoxes() {
    std::printf("== levels in the boxes\n");
    SpatialViewport view;
    view.resize(620, 620);
    view.show();
    double worst = 0.0;
    int wrong = 0;
    for (const SpeakerLayout layout : speakerLayouts()) {
        view.setLayout(layout);
        const int channels = speakerCount(layout);
        for (int channel = 0; channel < channels; ++channel) {
            std::array<float, MaxSpeakers> peaks{};
            for (int tick = 0; tick < 100; ++tick) {
                view.setSpeakerLevels(peaks);
            }
            peaks[static_cast<std::size_t>(channel)] = 0.0316228F; // -30 dB: half of the box
            view.setSpeakerLevels(peaks);
            for (int other = 0; other < channels; ++other) {
                const double share = boxFill(view, other).share;
                if (other == channel) {
                    worst = std::max(worst, std::abs(share - 0.5));
                } else if (share > 0.0) {
                    ++wrong;
                }
            }
        }
    }
    std::printf("   half full is off by %.2f at most, %d boxes light up for another speaker\n", worst, wrong);
    check(worst < 0.13 && wrong == 0, text("the boxes do not show their channel")); // a box is some 15 pixels high

    // Full at once, then down as fast as the meter of the master: 20 dB in a second.
    view.setLayout(Layout);
    std::array<float, MaxSpeakers> loud{};
    loud.fill(0.5F);
    view.setSpeakerLevels(loud);
    check(std::abs(view.shownLevelDb(3) + 6.02F) < 0.01F, text("a level is shown at once"));
    for (int tick = 0; tick < 30; ++tick) {
        view.setSpeakerLevels({});
    }
    check(std::abs(view.shownLevelDb(3) + 27.02F) < 0.1F, text("falls to %1 dB in a second").arg(view.shownLevelDb(3)));

    // Not heard: grey. Heard: coloured. The solo wins over all that have none.
    view.setSpeakerLevels(loud);
    const int centre = channelOf(Layout, "C");
    const int left = channelOf(Layout, "L");
    check(boxFill(view, left).color.saturation() > 100, text("a level without colour"));
    view.setSpeakerStates({1U << left, 0});
    check(boxFill(view, left).color.saturation() < 60 && boxFill(view, centre).color.saturation() > 100, text("a muted speaker looks as if it were heard"));
    view.setSpeakerStates({0, 1U << centre});
    check(boxFill(view, left).color.saturation() < 60 && boxFill(view, centre).color.saturation() > 100, text("a speaker behind a solo looks as if it were heard"));
    save(view, "surround-boxes-solo.png");
    view.setSpeakerStates({});

    // What was there before does not come back.
    view.setLayout(SpeakerLayout::Surround90);
    check(view.shownLevelDb(7) == -60.0F, text("the level of the old layout stays on another speaker"));
    view.setSpeakerLevels(loud);
    view.hide();
    view.show();
    check(view.shownLevelDb(0) == -60.0F, text("an old level when the room is shown again"));
}

template<typename Widget>
Widget* child(QWidget& parent, const char* name) {
    auto* found = parent.findChild<QWidget*>(QLatin1String(name));
    auto* widget = dynamic_cast<Widget*>(found);
    require(widget != nullptr, text("Widget missing: ") + QLatin1String(name));
    return widget;
}

// The whole program on a device with two outputs, as a user has it: a clip, the
// mouse pulls its track to the far right, play. What the device gets is measured.
void testDragInProgram(const QString& path) {
    std::printf("== dragged to the far right in the program\n");
    QSettings settings;
    settings.setValue(text("audio/outputId"), fxtest::MemoryOutput::id());
    settings.setValue(text("audio/headphones"), true); // of a version before: for every device
    const auto measure = [&](SpeakerLayout layout, bool headphones) {
        MainWindow window;
        window.resize(1600, 1000);
        window.show();
        const auto device = std::make_shared<fxtest::MemoryOutput::Record>();
        for (QObject* object : window.findChildren<QObject*>()) {
            if (auto* mixer = dynamic_cast<AudioMixer*>(object)) {
                mixer->setDirectOutputForTesting(std::make_unique<fxtest::MemoryOutput>(2, device));
                mixer->setDirectDevice(QString());
                mixer->setDirectDevice(fxtest::MemoryOutput::id());
                break; // that of the timeline; the source monitor makes its own later
            }
        }
        auto* timeline = child<TimelineWidget>(window, "timelineWidget");
        QString error;
        require(timeline->loadClips({QJsonObject{{text("id"), 1}, {text("trackId"), 5}, {text("source"), path},
                                                 {text("startFrame"), 0}, {text("durationFrames"), Frames}, {text("sourceStartFrame"), 0}}}, &error), error);
        child<QAbstractButton>(window, "page_audio")->click();
        auto* layouts = child<QComboBox>(window, "mixerLayout");
        layouts->setCurrentIndex(layouts->findData(static_cast<int>(layout)));
        auto* switched = child<QAbstractButton>(window, "spatialHeadphones");
        check(switched->isChecked() == headphones, text("headphones are on: %1").arg(switched->isChecked()));
        auto* view = child<SpatialViewport>(window, "spatialViewport");
        QTest::qWait(50);
        const SpatialProjection room = view->projection();
        const QPoint from = room.project(view->positionOf(view->nodes().front())).pixel.toPoint();
        const QPoint to = room.project(1.0, 0.0, 0.0).pixel.toPoint();
        // The dot lies on the box of the centre speaker: the drag has to take it along.
        QTest::mousePress(view, Qt::LeftButton, {}, from);
        for (int step = 1; step <= 10; ++step) {
            const QPoint at = from + (to - from) * step / 10;
            QMouseEvent move(QEvent::MouseMove, at, view->mapToGlobal(at), Qt::NoButton, Qt::LeftButton, {});
            QApplication::sendEvent(view, &move);
        }
        QTest::mouseRelease(view, Qt::LeftButton, {}, to);
        check(view->positionOf(view->nodes().front()).x > 0.97F && !view->nodes().front().path.isAnimated(), text("the drag does not arrive, or sets a key"));
        const auto lean = [&] {
            timeline->seekToFrame(0);
            timeline->togglePlayback();
            require(QTest::qWaitFor([&] { return device->running.load(); }, 5000), text("the program does not play"));
            QTest::qWait(300);
            device->take();
            QTest::qWait(200);
            const std::vector<float> heard = device->take();
            timeline->pausePlayback();
            require(device->playChannels == 2 && heard.size() > 4 * static_cast<std::size_t>(SamplesPerFrame), text("too little is heard"));
            const Levels levels = levelsAt(heard, 2, 0);
            check(levels[1] > 0.05, text("nothing on the right"));
            return decibels(levels[1] / std::max(levels[0], 1e-9));
        };
        const double found = lean();
        std::printf("   %-6s %-10s right against left %+6.1f dB\n", speakerLayoutInfo(layout).id, headphones ? "headphones" : "speakers", found);
        check(headphones ? found > 3.0 && found < 30.0 : found > 60.0, text("far right in the program: %1 dB").arg(found));

    };
    // Two outputs begin with headphones, until somebody says speakers.
    const auto say = [&](const char* mode) {
        settings.setValue(text("audio/monitorModes"), QVariantMap{{fxtest::MemoryOutput::id(), text(mode)}});
    };
    for (const SpeakerLayout layout : speakerLayouts()) {
        settings.remove(text("audio/monitorModes"));
        measure(layout, true);
        say("speakers");
        measure(layout, false);
    }
    check(!settings.contains(text("audio/headphones")), text("the old setting is still there"));
    // What a version before remembered for this device.
    settings.setValue(text("audio/headphonesOn"), fxtest::MemoryOutput::id());
    measure(SpeakerLayout::Surround712, true);
    check(!settings.contains(text("audio/headphonesOn")), text("the setting for one device is still there"));
    settings.remove(text("audio/monitorModes"));
}

// With the mouse in the program, step by step and before the button is let go:
// every speaker of the layout, in the list of the master strip, follows.
void testDragMovesSpeakers(const QString& path) {
    std::printf("== speaker levels while the mouse moves a track\n");
    QSettings settings;
    settings.setValue(text("audio/outputId"), fxtest::MemoryOutput::id());
    MainWindow window;
    window.resize(1600, 1000);
    window.show();
    const auto device = std::make_shared<fxtest::MemoryOutput::Record>();
    for (QObject* object : window.findChildren<QObject*>()) {
        if (auto* mixer = dynamic_cast<AudioMixer*>(object)) {
            mixer->setDirectOutputForTesting(std::make_unique<fxtest::MemoryOutput>(10, device));
            mixer->setDirectDevice(QString());
            mixer->setDirectDevice(fxtest::MemoryOutput::id());
            break;
        }
    }
    auto* timeline = child<TimelineWidget>(window, "timelineWidget");
    QString error;
    require(timeline->loadClips({QJsonObject{{text("id"), 1}, {text("trackId"), 5}, {text("source"), path},
                                             {text("startFrame"), 0}, {text("durationFrames"), Frames}, {text("sourceStartFrame"), 0}}}, &error), error);
    child<QAbstractButton>(window, "page_audio")->click();
    auto* view = child<SpatialViewport>(window, "spatialViewport");
    auto* layouts = child<QComboBox>(window, "mixerLayout");
    const auto node = [&]() -> const SpatialViewport::Node& { return view->nodes().front(); };
    const auto drag = [&](double x, double y, double z) {
        const SpatialProjection room = view->projection();
        const QPoint from = room.project(view->positionOf(node())).pixel.toPoint();
        const QPoint to = room.project(x, y, z).pixel.toPoint();
        QTest::mousePress(view, Qt::LeftButton, {}, from);
        for (int step = 1; step <= 10; ++step) {
            const QPoint at = from + (to - from) * step / 10;
            QMouseEvent move(QEvent::MouseMove, at, view->mapToGlobal(at), Qt::NoButton, Qt::LeftButton, {});
            QApplication::sendEvent(view, &move);
        }
        return to;
    };
    QTest::qWait(50);
    QTest::mouseRelease(view, Qt::LeftButton, {}, drag(0.0, -1.0, 0.0));
    require(node().inRoom, text("a drag does not take a Stereo track into the room"));
    check(view->noticeFor(node()).contains(text("Stereo")), text("nobody says that a Stereo project has no speakers behind"));
    layouts->setCurrentIndex(layouts->findData(static_cast<int>(Layout)));
    QTest::qWait(50);
    check(view->noticeFor(node()).isEmpty(), text("a notice where all is well: ") + view->noticeFor(node()));
    // Not behind a scroll bar.
    for (const Speaker& speaker : speakerLayoutInfo(Layout).speakers) {
        if (!speaker.label) {
            break;
        }
        auto* bar = child<QWidget>(window, (std::string("speakerLevel") + speaker.label).c_str());
        check(bar->visibleRegion().boundingRect().size() == bar->size(), text("the level of %1 is not in sight").arg(QLatin1String(speaker.label)));
    }
    save(window, "surround-speakers.png");
    timeline->seekToFrame(0);
    timeline->togglePlayback();
    require(QTest::qWaitFor([&] { return device->running.load(); }, 5000), text("the program does not play"));
    for (const auto& [x, y, wanted] : {std::tuple{-1.0, 0.0, "Lss"}, {1.0, 0.0, "Rss"}, {-0.7, -0.7, "Lb"}, {0.7, -0.7, "Rb"}, {0.0, 1.0, "C"}}) {
        const QPoint to = drag(x, y, 0.0);
        QTest::qWait(150);
        device->take();
        QTest::qWait(100);
        const std::vector<float> heard = device->take(); // the button is still down
        QTest::mouseRelease(view, Qt::LeftButton, {}, to);
        require(heard.size() > 10 * static_cast<std::size_t>(SamplesPerFrame), text("too little is heard"));
        const Levels levels = levelsAt(heard, 10, 0);
        const int loudest = static_cast<int>(std::max_element(levels.begin(), levels.end()) - levels.begin());
        const char* const found = speakerLayoutInfo(Layout).speakers[static_cast<std::size_t>(loudest)].label;
        std::printf("   to (%4.1f %4.1f): loudest at the output %s\n", x, y, found);
        check(QLatin1String(found) == QLatin1String(wanted), text("pulled to %1, but %2 is the loudest").arg(QLatin1String(wanted), QLatin1String(found)));
    }
    timeline->pausePlayback();

    // A path from wall to wall cannot move as a whole: that is said.
    auto* autoKey = child<QAbstractButton>(window, "spatialAutoKey");
    autoKey->click();
    timeline->seekToFrame(0);
    QTest::mouseRelease(view, Qt::LeftButton, {}, drag(-1.0, 0.3, 0.0));
    timeline->seekToFrame(40);
    QTest::mouseRelease(view, Qt::LeftButton, {}, drag(1.0, 0.3, 0.0));
    autoKey->click();
    timeline->seekToFrame(20);
    QTest::mouseRelease(view, Qt::LeftButton, {}, drag(0.6, 0.3, 0.0));
    check(view->noticeFor(node()).contains(text("Auto-Key")), text("the path is held and nobody says why"));
    autoKey->click();
    check(view->noticeFor(node()).isEmpty(), text("the notice stays"));
    QTest::mouseRelease(view, Qt::LeftButton, {}, drag(0.6, 0.3, 0.0));
    check(std::abs(view->positionOf(node()).x - 0.6F) < 0.03F && view->noticeFor(node()).isEmpty(), text("with Auto-Key it does not follow the mouse"));
}

// The whole program: plays the timeline and looks at the room meanwhile.
void testWindow(const QString& path) {
    std::printf("== main window\n");
    QSettings().setValue(text("audio/outputId"), fxtest::MemoryOutput::id());
    MainWindow window;
    window.resize(1600, 1000);
    window.show();
    auto* timeline = child<TimelineWidget>(window, "timelineWidget");
    QString error;
    require(timeline->loadClips({QJsonObject{{text("id"), 1}, {text("trackId"), 5}, {text("source"), path},
                                             {text("startFrame"), 0}, {text("durationFrames"), Frames}, {text("sourceStartFrame"), 0}}}, &error), error);
    child<QAbstractButton>(window, "page_audio")->click();
    auto* layout = child<QComboBox>(window, "mixerLayout");
    layout->setCurrentIndex(layout->findText(text("7.1.2")));
    auto* panel = child<QWidget>(window, "spatialPanel");
    auto* view = child<SpatialViewport>(window, "spatialViewport");
    auto* tracks = child<QComboBox>(window, "spatialTrack");
    tracks->setCurrentIndex(tracks->findData(5));
    // Both switches for headphones are one.
    auto* headphones = child<QAbstractButton>(*panel, "spatialHeadphones");
    auto* monitor = child<QComboBox>(window, "mixerMonitor");
    const auto remembered = [] { return QSettings().value(text("audio/monitorModes")).toMap().value(fxtest::MemoryOutput::id()).toString(); };
    check(headphones->isChecked() && remembered().isEmpty(), text("two outputs do not begin with headphones"));
    headphones->click();
    check(!headphones->isChecked() && monitor->currentIndex() == 0, text("the switch for headphones does not reach the mixer"));
    check(remembered() == text("speakers"), text("speakers are not remembered for the device"));
    monitor->setCurrentIndex(1);
    check(headphones->isChecked() && remembered() == text("headphones"), text("the mixer does not reach the switch for headphones"));
    child<QAbstractButton>(*panel, "spatialAutoKey")->click();
    const std::array<const char*, 4> fields{"spatialX", "spatialY", "spatialZ", "spatialRadius"};
    for (const int frame : {0, 72}) {
        timeline->seekToFrame(frame);
        const std::array<double, 4> values = frame == 0 ? std::array<double, 4>{-0.8, 0.6, 0.0, 0.0} : std::array<double, 4>{0.8, -0.6, 0.6, 0.5};
        for (std::size_t index = 0; index < fields.size(); ++index) {
            child<QDoubleSpinBox>(*panel, fields[index])->setValue(values[index]);
        }
    }
    const auto node = [&]() -> const SpatialViewport::Node& {
        const auto found = std::find_if(view->nodes().begin(), view->nodes().end(), [](const auto& each) { return each.trackId == 5; });
        require(found != view->nodes().end(), text("the track is not in the room"));
        return *found;
    };
    const auto follows = [&](const char* when) {
        const int frame = timeline->timeline().playheadFrame();
        const SpatialPosition wanted = node().path.at(frame);
        return check(view->positionOf(node()) == wanted &&
                         std::abs(child<QDoubleSpinBox>(*panel, "spatialX")->value() - static_cast<double>(wanted.x)) < 0.006,
                     text("%1: at frame %2 the room shows another place").arg(when).arg(frame));
    };
    for (const int frame : {60, 7, 33, 71, 0}) {
        timeline->seekToFrame(frame);
        follows("scrubbing");
    }
    check(std::abs(node().path.at(36).x) < 0.01F, text("half way it is not in the middle"));

    const auto run = [&](const char* when) {
        timeline->seekToFrame(0);
        timeline->togglePlayback();
        std::set<int> shown;
        QElapsedTimer timer;
        timer.start();
        qint64 longest = 0;
        while (timer.elapsed() < 6000 && timeline->timeline().playheadFrame() < 70) {
            const qint64 before = timer.nsecsElapsed();
            QApplication::processEvents(QEventLoop::AllEvents, 5);
            if (!shown.empty()) {
                longest = std::max(longest, timer.nsecsElapsed() - before);
            }
            if (timeline->timeline().playheadFrame() > 0 && shown.insert(timeline->timeline().playheadFrame()).second && !follows(when)) {
                break;
            }
            QTest::qSleep(1);
        }
        timeline->pausePlayback();
        std::printf("   %s: %d of 70 frames shown, longest round of the window %.1f ms\n", when, static_cast<int>(shown.size()), static_cast<double>(longest) / 1e6);
        check(shown.size() >= 60, text("%1: only %2 of 70 frames are shown").arg(when).arg(shown.size()));
    };
    run("in the tab");
    // All of the room is in sight: every speaker and its level.
    const QRect seen = view->visibleRegion().boundingRect();
    for (int channel = 0; channel < speakerCount(Layout); ++channel) {
        check(QRectF(seen).contains(view->speakerBox(channel)), text("the box of speaker %1 is cut off").arg(channel));
    }
    check(seen.width() >= view->width(), text("%1 of %2 pixels of the room are in sight").arg(seen.width()).arg(view->width()));
    save(window, "surround-live-window.png");
    child<QAbstractButton>(window, "popoutButton")->click();
    QTest::qWait(50);
    require(view->isVisible() && view->window() != &window, text("the room has no window of its own"));
    run("in its own window");
}

} // namespace

int main(int argc, char* argv[]) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    fxtest::useSystemFont();
    AppTheme::apply(application);
    QTemporaryDir directory;
    require(directory.isValid(), text("a folder"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    const QString tone = writeTone(directory, 10.0);
    testLevels(tone);
    testLiveChanges(tone);
    testTwoEars(tone);
    testFarRight(tone);
    testMeterTime(tone);
    testLiveTrace(directory);
    testBoxes();
    testPicture(tone);
    testDragInProgram(tone);
    testDragMovesSpeakers(tone);
    testWindow(tone);
    return fxtest::finish("surround_live_anim_tests");
}
