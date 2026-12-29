// Surround engine without files or device: layouts and downmix, panner,
// position keys, project form, the mix plan, headphone rendering, no
// allocation on the audio path, and what a full mix costs.

#include "Support/TestCheck.h"

#include "backend/Audio/Mix/AudioMixdown.h"
#include "backend/Audio/Spatial/SofaFile.h"

#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <numeric>
#include <random>
#include <vector>

using fxtest::check;

// Counts every allocation of the program: the audio path must not have any.
static std::atomic<long long> allocations{0};

void* operator new(std::size_t size) {
    ++allocations;
    if (void* memory = std::malloc(size > 0 ? size : 1)) {
        return memory;
    }
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

namespace {

constexpr int Rate = 48000;
constexpr double Pi = 3.14159265358979323846;

double powerOf(const SpatialPanner::Gains& gains) {
    return std::inner_product(gains.begin(), gains.end(), gains.begin(), 0.0);
}

double distance(const SpatialPanner::Gains& a, const SpatialPanner::Gains& b) {
    double sum = 0.0;
    for (std::size_t index = 0; index < a.size(); ++index) {
        sum += (a[index] - b[index]) * (a[index] - b[index]);
    }
    return std::sqrt(sum);
}

int channelOf(SpeakerLayout layout, const char* label) {
    const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
    for (int index = 0; index < info.channels; ++index) {
        if (QLatin1String(info.speakers[static_cast<std::size_t>(index)].label) ==
            QLatin1String(label)) {
            return index;
        }
    }
    return -1;
}

float gainOf(SpeakerLayout layout, const SpatialPosition& position, const char* label) {
    return SpatialPanner::forLayout(layout).gains(position)[static_cast<std::size_t>(
        channelOf(layout, label))];
}

QString name(SpeakerLayout layout) {
    return QString::fromLatin1(speakerLayoutInfo(layout).label);
}

// Deterministic noise as clip sources, one seed per clip; stereo.
class NoiseReader final : public AudioClipReader {
public:
    SourceChannels read(std::size_t clip, qint64 sourceFrame, int frames, float* output) override {
        for (int frame = 0; frame < frames; ++frame) {
            for (int side = 0; side < 2; ++side) {
                output[frame * 2 + side] = value(clip, sourceFrame + frame, side);
            }
        }
        return SourceChannels();
    }
    static float value(std::size_t clip, qint64 frame, int side) {
        auto hash = static_cast<std::uint32_t>(frame * 2 + side) * 2654435761U +
                    static_cast<std::uint32_t>(clip) * 40503U;
        hash ^= hash >> 15;
        hash *= 2246822519U;
        hash ^= hash >> 13;
        return static_cast<float>(hash & 0xFFFFU) / 65536.0F - 0.5F;
    }
};

SpeakerResponses headResponses(SpeakerLayout layout, int rate = Rate,
                               const QString& path = QString());

// --- 1. Layouts -----------------------------------------------------------------

void testLayouts() {
    std::printf("== layouts\n");
    const std::array<int, 6> channels{2, 6, 8, 10, 9, 10};
    const std::array<std::uint64_t, 3> masks{0x3, 0x3F, 0x63F};
    std::size_t position = 0;
    for (const SpeakerLayout layout : speakerLayouts()) {
        const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
        check(info.layout == layout && info.channels == channels[position],
              name(layout) + QStringLiteral(": wrong table row or channel count."));
        if (position < masks.size()) {
            check(info.channelMask() == masks[position], name(layout) + QStringLiteral(": wrong mask."));
        }
        // The bus is written without reordering: ascending mask bits.
        for (int index = 1; index < info.channels; ++index) {
            check(info.speakers[static_cast<std::size_t>(index)].maskBit >
                      info.speakers[static_cast<std::size_t>(index - 1)].maskBit,
                  name(layout) + QStringLiteral(": channels are not in mask order."));
        }
        check(speakerLayoutFromId(QLatin1String(info.id)) == layout,
              name(layout) + QStringLiteral(": the id does not lead back."));
        ++position;
    }
    check(speakerLayoutFromId(QStringLiteral("22.2")) == SpeakerLayout::Stereo,
          QStringLiteral("An unknown layout is not Stereo."));
    check(speakerLayoutFromId(QStringLiteral("headphones")) == SpeakerLayout::Stereo,
          QStringLiteral("A project can have the speakers of the headphones."));
}

void testDownmix() {
    std::printf("== ITU downmix\n");
    // One channel of 5.1 at a time.
    const std::array<std::array<float, 2>, 6> expected{{{1.0F, 0.0F}, {0.0F, 1.0F},
        {0.7071F, 0.7071F}, {0.0F, 0.0F}, {0.7071F, 0.0F}, {0.0F, 0.7071F}}};
    for (int channel = 0; channel < 6; ++channel) {
        std::vector<float> data(6 * 8, 0.0F);
        const AudioBusView bus{data.data(), 6, 8};
        std::fill_n(bus.channel(channel), 8, 1.0F);
        std::vector<float> stereo(16, 9.0F);
        writeInterleaved(bus, SpeakerLayout::Surround51, 8, SpeakerLayout::Stereo, stereo.data());
        const auto& want = expected[static_cast<std::size_t>(channel)];
        check(std::abs(stereo[6] - want[0]) < 1e-4F && std::abs(stereo[7] - want[1]) < 1e-4F,
              QStringLiteral("5.1 channel %1 is folded wrongly.").arg(channel));
        std::vector<float> direct(6 * 8, 9.0F);
        writeInterleaved(bus, SpeakerLayout::Surround51, 8, SpeakerLayout::Surround51, direct.data());
        for (int out = 0; out < 6; ++out) {
            check(direct[static_cast<std::size_t>(18 + out)] == (out == channel ? 1.0F : 0.0F),
                  QStringLiteral("5.1 channel %1 leaves in the wrong place.").arg(channel));
        }
    }
}

// --- 2. Panner --------------------------------------------------------------------

void testPanner() {
    std::printf("== panner\n");
    std::mt19937 random(7);
    std::uniform_real_distribution<float> plane(-1.0F, 1.0F);
    std::uniform_real_distribution<float> unit(0.0F, 1.0F);
    std::vector<SpeakerLayout> layouts = speakerLayouts();
    layouts.push_back(SpeakerLayout::Headphones);
    for (const SpeakerLayout layout : layouts) {
        const SpatialPanner& panner = SpatialPanner::forLayout(layout);
        const int lfe = channelOf(layout, "LFE");
        double worstPower = 0.0;
        double worstMirror = 0.0;
        bool clean = true;
        for (int index = 0; index < 20000; ++index) {
            const SpatialPosition position{plane(random), plane(random), unit(random),
                                           index % 3 == 0 ? 0.0F : unit(random)};
            const SpatialPanner::Gains gains = panner.gains(position);
            // Stereo is a fold of 7.1: its power depends on the direction.
            if (layout != SpeakerLayout::Stereo) {
                worstPower = std::max(worstPower, std::abs(powerOf(gains) - 1.0));
            }
            for (int channel = 0; channel < MaxSpeakers; ++channel) {
                const float gain = gains[static_cast<std::size_t>(channel)];
                clean = clean && std::isfinite(gain) && gain >= 0.0F &&
                        ((channel < speakerCount(layout) && channel != lfe) || gain == 0.0F);
            }
            // Mirrored left-right, the paired channels swap.
            const SpatialPanner::Gains mirrored =
                panner.gains({-position.x, position.y, position.z, position.radius});
            const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
            for (int a = 0; a < info.channels; ++a) {
                for (int b = 0; b < info.channels; ++b) {
                    const Speaker& left = info.speakers[static_cast<std::size_t>(a)];
                    const Speaker& right = info.speakers[static_cast<std::size_t>(b)];
                    if (left.lowFrequency == right.lowFrequency && left.azimuth == -right.azimuth &&
                        left.elevation == right.elevation) {
                        worstMirror = std::max(worstMirror, static_cast<double>(std::abs(
                            gains[static_cast<std::size_t>(a)] - mirrored[static_cast<std::size_t>(b)])));
                    }
                }
            }
        }
        std::printf("%-13s power error %.1e, mirror error %.1e\n", qPrintable(name(layout)),
                    worstPower, worstMirror);
        check(clean, name(layout) + QStringLiteral(": negative, invalid or LFE gains."));
        check(worstPower < 1e-4, name(layout) + QStringLiteral(": the loudness is not constant."));
        check(worstMirror < 1e-4, name(layout) + QStringLiteral(": left and right differ."));

        // A slow flight has no jumps: circle at ear height, over the head,
        // and straight through the listener.
        double worstStep = 0.0;
        for (int path = 0; path < 3; ++path) {
            constexpr int Steps = 4000;
            SpatialPanner::Gains previous{};
            for (int step = 0; step <= Steps; ++step) {
                const auto t = static_cast<float>(step) / Steps;
                const float angle = t * static_cast<float>(2.0 * Pi);
                const SpatialPosition position = path == 0
                    ? SpatialPosition{std::sin(angle), std::cos(angle), 0.0F, 0.0F}
                    : path == 1 ? SpatialPosition{0.3F, 1.0F - 2.0F * t, std::sin(t * 3.14F), 0.0F}
                                : SpatialPosition{0.0F, 1.0F - 2.0F * t, 0.0F, 0.0F};
                const SpatialPanner::Gains gains = panner.gains(position);
                if (step > 0) {
                    worstStep = std::max(worstStep, distance(gains, previous));
                }
                previous = gains;
            }
        }
        check(worstStep < 0.05, name(layout) + QStringLiteral(": a slow flight jumps by %1.").arg(worstStep));
    }

    // On a speaker only that speaker plays; between two, both alike.
    for (const SpeakerLayout layout : speakerLayouts()) {
        const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
        for (int channel = 0; channel < info.channels && layout != SpeakerLayout::Stereo; ++channel) {
            const Speaker& speaker = info.speakers[static_cast<std::size_t>(channel)];
            if (speaker.lowFrequency) {
                continue;
            }
            const double azimuth = speaker.azimuth * Pi / 180.0;
            const double elevation = speaker.elevation * Pi / 180.0;
            const SpatialPosition position{static_cast<float>(std::sin(azimuth) * std::cos(elevation)),
                                           static_cast<float>(std::cos(azimuth) * std::cos(elevation)),
                                           static_cast<float>(std::sin(elevation)), 0.0F};
            check(gainOf(layout, position, speaker.label) > 0.999F,
                  QStringLiteral("%1: a source at %2 leaks.").arg(name(layout), QLatin1String(speaker.label)));
        }
    }
    const SpatialPosition front{0.0F, 1.0F, 0.0F, 0.0F};
    check(std::abs(gainOf(SpeakerLayout::Stereo, front, "L") - 0.7071F) < 1e-3F &&
              std::abs(gainOf(SpeakerLayout::Stereo, front, "R") - 0.7071F) < 1e-3F,
          QStringLiteral("In stereo, the front is not the phantom centre."));
    // Height reaches the ceiling pair of 7.1.2.
    const SpatialPosition above{0.0F, 0.0F, 1.0F, 0.0F};
    check(gainOf(SpeakerLayout::Surround712, above, "Ltf") > 0.5F,
          QStringLiteral("A source above does not play from the height speakers."));

    // The radius opens the source step by step to all speakers alike.
    int previous = 0;
    for (const float radius : {0.0F, 0.3F, 0.6F, 1.0F}) {
        const auto gains = SpatialPanner::forLayout(SpeakerLayout::Surround71)
                               .gains({0.0F, 1.0F, 0.0F, radius});
        const auto audible = static_cast<int>(
            std::count_if(gains.begin(), gains.end(), [](float gain) { return gain > 0.05F; }));
        check(audible >= previous, QStringLiteral("A larger radius plays from fewer speakers."));
        previous = audible;
        if (radius == 1.0F) {
            check(audible == 7 && std::abs(gains[0] - gains[4]) < 1e-3F,
                  QStringLiteral("Radius 1 is not all speakers alike."));
        }
    }
}

// --- 3. Keys and project form -------------------------------------------------------

void testKeys() {
    std::printf("== position keys\n");
    SpatialTrack track;
    track.edit(5, {0.5F, 0.0F, 0.0F, 0.1F}, false);
    check(!track.isAnimated() &&
              track.at(900.0).x == 0.5F,
          QStringLiteral("Without Auto-Key a move must be static."));
    track.edit(0, {-1.0F, 1.0F, 0.0F, 0.0F}, true);
    track.edit(100, {1.0F, 1.0F, 1.0F, 1.0F}, true);
    check(track.keyFrames() == std::vector<std::int64_t>{0, 100} && track.hasKey(100) &&
              !track.hasKey(50),
          QStringLiteral("The keys are not where they were set."));
    const SpatialPosition half = track.at(50.0);
    check(std::abs(half.x) < 1e-4F && std::abs(half.z - 0.5F) < 1e-4F && std::abs(half.radius - 0.5F) < 1e-4F,
          QStringLiteral("Half way is not in the middle."));
    check(std::abs(track.at(50.25).x - 0.005F) < 1e-4F,
          QStringLiteral("Positions between two frames are not interpolated."));
    // Between two keys, without Auto-Key: no key, the path moves as a whole and
    // stays in the room. x reaches from -1 to 1 and cannot move at all.
    SpatialTrack moved = track;
    moved.edit(50, {0.9F, 0.4F, 0.5F, 0.5F}, false);
    check(moved.keyFrames() == track.keyFrames() && std::abs(moved.at(50.0).x) < 1e-4F &&
              std::abs(moved.at(0.0).y - 0.4F) < 1e-4F && std::abs(moved.at(100.0).y - 0.4F) < 1e-4F,
          QStringLiteral("Without Auto-Key a move between two keys has to move the whole path."));
    AudioTrackMix fresh;
    fresh.moveInRoom(7, {1.0F, 0.0F, 0.0F, 0.0F}, false);
    fresh.turnField(7, {90.0F, 0.0F, 0.0F}, false);
    check(fresh.mode == AudioTrackMode::Surround && !fresh.spatial.isAnimated() && !fresh.rotation.isAnimated() && fresh.spatial.at(900.0).x == 1.0F,
          QStringLiteral("Without Auto-Key the first move of a Stereo track sets a key."));
    fresh = {};
    fresh.moveInRoom(7, {1.0F, 0.0F, 0.0F, 0.0F}, true);
    check(fresh.spatial.keyFrames() == std::vector<std::int64_t>{7}, QStringLiteral("Auto-Key sets no key on a Stereo track."));
    track.edit(100, {0.6F, 1.0F, 1.0F, 1.0F}, false);
    check(std::abs(track.at(100.0).x - 0.6F) < 1e-5F,
          QStringLiteral("The key under the playhead cannot be edited."));
    check(track.previousKey(100) == 0 && track.nextKey(0) == 100 && !track.nextKey(100),
          QStringLiteral("Jumping between keys goes wrong."));
    check(SpatialTrack::fromJson(track.toJson()) == track,
          QStringLiteral("Keys do not survive the project file."));
    SpatialTrack faster = track;
    faster.rescale(FrameRate{24, 1}, FrameRate{48, 1});
    check(faster.hasKey(200) && std::abs(faster.at(100.0).x - track.at(50.0).x) < 1e-4F,
          QStringLiteral("A new frame rate moves the keys in time."));
    track.removeKey(0);
    track.removeKey(100);
    check(!track.isAnimated() && std::abs(track.at(0.0).x - 0.6F) < 1e-5F,
          QStringLiteral("Removing the last key moves the source."));

    AudioMix mix;
    mix.setLayout(SpeakerLayout::Surround712);
    AudioTrackMix strip;
    strip.mode = AudioTrackMode::Surround;
    strip.pan = 0.25F;
    strip.spatial = faster;
    mix.setTrack(6, strip);
    const QJsonDocument file(mix.toJson());
    check(AudioMix::fromJson(QJsonDocument::fromJson(file.toJson()).object()) == mix,
          QStringLiteral("The surround mix does not survive the project file."));
    // Keys along the timeline: moved by hand, and with time put in or cut out.
    using Keys = AudioTrackMix::Keys;
    AudioTrackMix keyed;
    keyed.gain.edit(0, -6.0F);
    check(!keyed.gain.isAnimated() && keyed.gain.at(77) == -6.0F, QStringLiteral("A fader without keys is not a value."));
    for (const int frame : {10, 50, 90}) {
        keyed.gain.toggleKey(frame);
        keyed.gain.edit(frame, static_cast<float>(-frame) / 10.0F);
        keyed.lfeSend.toggleKey(frame);
        keyed.moveInRoom(frame, {static_cast<float>(frame) / 100.0F, 0.0F, 0.0F, 0.0F}, true);
    }
    const auto at = [&](Keys keys) { return keyed.keyFrames(keys); };
    check(keyed.mode == AudioTrackMode::Surround && at(Keys::Room) == at(Keys::Gain) && at(Keys::Gain) == at(Keys::LfeSend) &&
              at(Keys::Gain) == std::vector<std::int64_t>{10, 50, 90},
          QStringLiteral("The three kinds of keys are not where they were set."));
    check(keyed.moveKey(Keys::Gain, 50, 60) && at(Keys::Gain) == std::vector<std::int64_t>{10, 60, 90} &&
              keyed.gain.at(60) == -5.0F && keyed.spatial.hasKey(50),
          QStringLiteral("A moved key loses its value or takes others along."));
    keyed.shiftKeys(50, 25);
    check(at(Keys::Gain) == std::vector<std::int64_t>{10, 85, 115} && at(Keys::Room) == std::vector<std::int64_t>{10, 75, 115},
          QStringLiteral("Time put in does not move the keys behind it."));
    keyed.shiftKeys(100, -20); // cuts out 80 to 100
    check(at(Keys::Gain) == std::vector<std::int64_t>{10, 95} && at(Keys::Room) == std::vector<std::int64_t>{10, 75, 95},
          QStringLiteral("Keys in the time that is cut out do not go with it."));
    mix.setTrack(7, keyed);
    check(AudioMix::fromJson(QJsonDocument::fromJson(QJsonDocument(mix.toJson()).toJson()).object()) == mix,
          QStringLiteral("The keys of a fader do not survive the project file."));

    // A project from before surround.
    const AudioMix old = AudioMix::fromJson(QJsonDocument::fromJson(
        R"({"master":-3,"tracks":[{"track":5,"gain":-6,"pan":0.5}]})").object());
    check(old.layout() == SpeakerLayout::Stereo && old.track(5).mode == AudioTrackMode::Stereo,
          QStringLiteral("An old project is not stereo."));
}

// --- 4. Mix ---------------------------------------------------------------------------

struct MixFixture {
    AudioMixPlan plan;
    qint64 frames = 0;
};

// `tracks` tracks with one clip each, every second one in the room on a path.
MixFixture makeMix(SpeakerLayout layout, int tracks, qint64 frames, bool allSurround = false) {
    AudioMix mix;
    mix.setLayout(layout);
    std::vector<AudioMixdownClip> clips;
    for (int track = 0; track < tracks; ++track) {
        AudioTrackMix strip;
        strip.gain.edit(0, -6.0F);
        strip.pan = 0.3F;
        if (allSurround || track % 2 == 1) {
            strip.mode = AudioTrackMode::Surround;
            for (int key = 0; key < 20; ++key) {
                const auto angle = static_cast<float>(key + track);
                strip.spatial.edit(key * 7, {std::sin(angle), std::cos(angle), 0.4F, 0.2F}, true);
            }
        }
        mix.setTrack(track, strip);
        AudioMixdownClip clip;
        clip.trackId = track;
        clip.startSample = track * 37;
        clip.endSample = frames - track * 11;
        clip.sourceStartSample = track * 5;
        clips.push_back(clip);
    }
    return {AudioMixPlan::build(std::move(clips), mix, FrameRate{24000, 1001}, Rate), frames};
}

// The bus from start to end, mixed in blocks from `blocks` in turn; planar.
std::vector<float> mixInBlocks(const MixFixture& fixture, const std::vector<int>& blocks) {
    const int channels = speakerCount(fixture.plan.layout);
    std::vector<float> result(static_cast<std::size_t>(fixture.frames) * channels);
    std::vector<float> scratch(4096 * MixScratchChannels);
    std::size_t next = 0;
    NoiseReader reader;
    for (qint64 sample = 0; sample < fixture.frames;) {
        const int count = static_cast<int>(
            std::min<qint64>(blocks[next++ % blocks.size()], fixture.frames - sample));
        const AudioBusView bus{result.data() + sample, channels, static_cast<int>(fixture.frames)};
        mixAudioTracks(fixture.plan, reader, sample, count, bus, MixWork{scratch.data()});
        sample += count;
    }
    return result;
}

void testMix() {
    std::printf("== mix\n");
    // A stereo track in a stereo project: exactly source × strip.
    AudioMix mix;
    AudioTrackMix strip;
    strip.gain.edit(0, -3.0F);
    strip.pan = 0.5F;
    mix.setTrack(3, strip);
    AudioMixdownClip clip;
    clip.trackId = 3;
    clip.startSample = 100;
    clip.endSample = 900;
    clip.sourceStartSample = 11;
    const std::array<float, 2> gains = mix.trackGains(3);
    for (const SpeakerLayout layout : speakerLayouts()) {
        mix.setLayout(layout);
        const MixFixture fixture{AudioMixPlan::build({clip}, mix, FrameRate{24, 1}, Rate), 1000};
        const std::vector<float> bus = mixInBlocks(fixture, {1000});
        double worst = 0.0;
        for (std::size_t index = 0; index < bus.size(); ++index) {
            const auto frame = static_cast<qint64>(index) % 1000;
            const auto channel = static_cast<int>(index / 1000);
            const float expected = channel < 2 && frame >= 100 && frame < 900
                ? NoiseReader::value(0, frame - 89, channel) * gains[static_cast<std::size_t>(channel)]
                : 0.0F;
            worst = std::max(worst, static_cast<double>(std::abs(bus[index] - expected)));
        }
        check(worst < 1e-6, name(layout) + QStringLiteral(": a stereo track is not front left and right."));
    }

    // A fader with keys: exactly source × its curve, stereo and in the room.
    AudioTrackMix riding;
    riding.gain.toggleKey(0);
    riding.gain.edit(0, 0.0F);
    riding.gain.toggleKey(1);
    riding.gain.edit(1, -40.0F);
    for (const AudioTrackMode mode : {AudioTrackMode::Stereo, AudioTrackMode::Surround}) {
        riding.mode = mode;
        AudioMix ride;
        ride.setTrack(3, riding);
        AudioTrackMix still = riding;
        still.gain = AudioTrackMix().gain;
        AudioMix full;
        full.setTrack(3, still);
        const std::vector<float> loud = mixInBlocks({AudioMixPlan::build({clip}, full, FrameRate{24, 1}, Rate), 1000}, {256});
        const std::vector<float> faded = mixInBlocks({AudioMixPlan::build({clip}, ride, FrameRate{24, 1}, Rate), 1000}, {256});
        double worst = 0.0;
        for (std::size_t index = 0; index < faded.size(); ++index) {
            const double frame = static_cast<double>(index % 1000) * 24.0 / Rate;
            const double gain = std::pow(10.0, static_cast<double>(riding.gain.at(frame)) / 20.0);
            worst = std::max(worst, std::abs(static_cast<double>(faded[index]) - static_cast<double>(loud[index]) * gain));
        }
        check(worst < 5e-3, QStringLiteral("The fader does not follow its keys: off by %1.").arg(worst));
    }

    // Moving sources do not depend on the block size.
    const MixFixture moving = makeMix(SpeakerLayout::Surround712, 4, 60000);
    const std::vector<float> reference = mixInBlocks(moving, {1024});
    for (const std::vector<int>& blocks : {std::vector<int>{64}, {441, 7, 1000}, {4096}}) {
        const std::vector<float> other = mixInBlocks(moving, blocks);
        double worst = 0.0;
        for (std::size_t index = 0; index < other.size(); ++index) {
            worst = std::max(worst, static_cast<double>(std::abs(other[index] - reference[index])));
        }
        check(worst < 1e-6, QStringLiteral("Blocks of %1 change the mix by %2.").arg(blocks[0]).arg(worst));
    }

    // Fader, mute and solo hold for surround tracks too.
    AudioTrackMix muted;
    muted.mode = AudioTrackMode::Surround;
    muted.mute = true;
    mix.setLayout(SpeakerLayout::Surround51);
    mix.setTrack(3, muted);
    const std::vector<float> silent =
        mixInBlocks({AudioMixPlan::build({clip}, mix, FrameRate{24, 1}, Rate), 1000}, {256});
    check(std::all_of(silent.begin(), silent.end(), [](float value) { return value == 0.0F; }),
          QStringLiteral("A muted surround track sounds."));
}

// --- 5. Beds and the LFE send -------------------------------------------------------------

// A source with one constant per channel: 0.1, 0.2, ...
class BedReader final : public AudioClipReader {
public:
    explicit BedReader(SpeakerLayout layout) {
        const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
        source.count = info.channels;
        for (int channel = 0; channel < info.channels; ++channel) {
            source.maskBits[static_cast<std::size_t>(channel)] =
                static_cast<std::uint8_t>(info.speakers[static_cast<std::size_t>(channel)].maskBit);
        }
    }
    SourceChannels read(std::size_t, qint64, int frames, float* output) override {
        for (int index = 0; index < frames * source.count; ++index) {
            output[index] = level(index % source.count);
        }
        return source;
    }
    static float level(int channel) { return 0.05F * static_cast<float>(channel + 1); }
    SourceChannels source;
};

AudioMixPlan oneTrack(SpeakerLayout layout, const AudioTrackMix& strip, qint64 frames) {
    AudioMix mix;
    mix.setLayout(layout);
    mix.setTrack(1, strip);
    AudioMixdownClip clip;
    clip.trackId = 1;
    clip.endSample = frames;
    return AudioMixPlan::build({clip}, mix, FrameRate{24, 1}, Rate);
}

// Last sample of every bus channel.
std::vector<float> busOf(const AudioMixPlan& plan, AudioClipReader& reader, int frames = 256,
                         qint64 from = 0) {
    const int channels = speakerCount(plan.layout);
    std::vector<float> data(static_cast<std::size_t>(channels * frames));
    std::vector<float> scratch(static_cast<std::size_t>(frames * MixScratchChannels));
    mixAudioTracks(plan, reader, from, frames, {data.data(), channels, frames}, MixWork{scratch.data()});
    std::vector<float> last;
    for (int channel = 0; channel < channels; ++channel) {
        last.push_back(data[static_cast<std::size_t>((channel + 1) * frames - 1)]);
    }
    return last;
}

// A stereo source on a surround track: two points the radius sets apart. A
// mono source: one object, as wide as the radius.
// The level of the distance against 1/r, written out by hand: the power on all
// speakers of a still and of a moving track, and what an old project gets.
void testDistance() {
    std::printf("== distance\n");
    NoiseReader reader;
    const auto powerAt = [&](float y, bool byDistance, bool keyed) {
        AudioTrackMix strip;
        strip.levelByDistance = byDistance;
        strip.moveInRoom(0, {0.0F, y, 0.0F, 0.0F}, keyed);
        double sum = 0.0;
        for (const float value : busOf(oneTrack(SpeakerLayout::Surround712, strip, 4096), reader)) {
            sum += static_cast<double>(value) * value;
        }
        return sum;
    };
    struct Expected {
        float distance;
        double decibels;
    };
    for (const bool keyed : {false, true}) {
        const double reference = powerAt(1.0F, false, keyed);
        for (const Expected& each : {Expected{1.0F, 0.0}, Expected{0.8F, 1.938}, Expected{0.5F, 6.021}, Expected{0.4F, 7.959},
                                     Expected{0.3F, 10.458}, Expected{0.1F, 10.458}}) {
            const double on = 10.0 * std::log10(powerAt(each.distance, true, keyed) / reference);
            const double off = 10.0 * std::log10(powerAt(each.distance, false, keyed) / reference);
            check(std::abs(on - each.decibels) < 0.02 && std::abs(off) < 0.02,
                  QStringLiteral("Distance %1: %2 dB, switched off %3 dB.").arg(static_cast<double>(each.distance)).arg(on).arg(off));
        }
    }
    AudioTrackMix strip;
    strip.moveInRoom(0, {0.0F, 0.5F, 0.0F, 0.0F}, false);
    AudioMix mix;
    mix.setTrack(5, strip);
    check(AudioMix::fromJson(mix.toJson()) == mix, QStringLiteral("The switch is not saved."));
    QJsonObject old = mix.toJson();
    QJsonArray tracks = old.value(QStringLiteral("tracks")).toArray();
    QJsonObject entry = tracks[0].toObject();
    entry.remove(QStringLiteral("levelByDistance"));
    tracks[0] = entry;
    old.insert(QStringLiteral("tracks"), tracks);
    check(AudioMix::fromJson(old).track(5).levelByDistance, QStringLiteral("The distance is not heard in an old project."));
}

void testStereoPairs() {
    std::printf("== stereo pairs\n");
    class Sides final : public AudioClipReader {
    public:
        explicit Sides(bool mono) : mono_(mono) {}
        SourceChannels read(std::size_t, qint64, int frames, float* output) override {
            for (int frame = 0; frame < frames; ++frame) {
                output[frame * 2] = 0.5F;
                output[frame * 2 + 1] = mono_ ? 0.5F : -0.25F;
            }
            SourceChannels source;
            source.mono = mono_;
            return source;
        }

    private:
        bool mono_;
    };
    const auto near = [](float a, float b) { return std::abs(a - b) < 1e-5F; };
    const SpatialPosition front{0.0F, 1.0F, 0.2F, 0.5F};
    const SpatialPosition left = front.stereoHalf(-1.0F);
    const SpatialPosition right = front.stereoHalf(1.0F);
    check(near(left.x, -0.5F) && near(right.x, 0.5F) && near(left.y, 1.0F) && near(right.y, 1.0F) &&
              left.z == front.z && left.radius == 0.0F,
          QStringLiteral("In front, the pair is not left and right."));
    const SpatialPosition side{-1.0F, 0.0F, 0.0F, 0.5F}; // seen from the listener, left is behind
    check(near(side.stereoHalf(-1.0F).y, -0.5F) && near(side.stereoHalf(1.0F).y, 0.5F),
          QStringLiteral("At the side, the pair does not lie across the line of sight."));
    // Straight through the listener nothing jumps.
    float jump = 0.0F;
    SpatialPosition last = SpatialPosition{0.02F, 1.0F, 0.0F, 0.6F}.stereoHalf(-1.0F);
    for (float y = 1.0F; y >= -1.0F; y -= 0.002F) {
        const SpatialPosition now = SpatialPosition{0.02F, y, 0.0F, 0.6F}.stereoHalf(-1.0F);
        jump = std::max({jump, std::abs(now.x - last.x), std::abs(now.y - last.y)});
        last = now;
    }
    check(jump < 0.01F, QStringLiteral("The pair jumps by %1 at the listener.").arg(jump));

    for (const SpeakerLayout layout : speakerLayouts()) {
        for (const bool animated : {false, true}) {
            for (const float radius : {0.0F, 0.6F}) {
                for (const bool byDistance : {false, true}) {
                    AudioTrackMix strip;
                    strip.mode = AudioTrackMode::Surround;
                    strip.levelByDistance = byDistance;
                    const float level = byDistance ? 1.0F / std::sqrt(0.89F) : 1.0F; // 0.4, 0.8, 0.3
                    const SpatialPosition at{0.4F, 0.8F, 0.3F, radius};
                    strip.spatial.edit(0, at, animated);
                    const AudioMixPlan plan = oneTrack(layout, strip, 4096);
                    const SpatialPanner& panner = SpatialPanner::forLayout(layout);
                    Sides stereo(false);
                    Sides mono(true);
                    const std::vector<float> pair = busOf(plan, stereo);
                    const std::vector<float> one = busOf(plan, mono);
                    const SpatialPanner::Gains l = panner.gains(at.stereoHalf(-1.0F));
                    const SpatialPanner::Gains r = panner.gains(at.stereoHalf(1.0F));
                    const SpatialPanner::Gains centre = panner.gains(at);
                    bool right = true;
                    for (std::size_t channel = 0; channel < pair.size(); ++channel) {
                        right = right && near(pair[channel], level * (0.25F * l[channel] - 0.125F * r[channel])) &&
                                near(one[channel], level * 0.5F * centre[channel]) &&
                                (radius > 0.0F || near(pair[channel], level * 0.125F * centre[channel]));
                    }
                    check(right, name(layout) + QStringLiteral(": a pair or a mono source is placed wrong."));
                }
            }
        }
    }
}

std::array<float, 3> directionOf(double azimuth, double elevation) {
    const double level = std::cos(elevation * Pi / 180.0);
    return {static_cast<float>(level * std::sin(azimuth * Pi / 180.0)),
            static_cast<float>(level * std::cos(azimuth * Pi / 180.0)),
            static_cast<float>(std::sin(elevation * Pi / 180.0))};
}

// The speakers a wave from `direction` comes out of.
SpatialPanner::Gains decoded(const AmbisonicDecoder& decoder, const AmbisonicDecoder::Gains& field, int order,
                             const std::array<float, 3>& direction) {
    const auto wave = AmbisonicDecoder::encode(direction);
    SpatialPanner::Gains gains{};
    for (int channel = 0; channel < (order + 1) * (order + 1); ++channel) {
        const int degree = static_cast<int>(std::sqrt(channel));
        for (std::size_t speaker = 0; speaker < gains.size(); ++speaker) {
            gains[speaker] += wave[static_cast<std::size_t>(channel)] * decoder.weight(order, degree) *
                              field[static_cast<std::size_t>(channel)][speaker];
        }
    }
    return gains;
}

// A wave in 3rd, 2nd or 1st order from one direction, turning or not.
class WaveReader final : public AudioClipReader {
public:
    WaveReader(int order, const std::array<float, 3>& direction) : wave_(AmbisonicDecoder::encode(direction)) {
        source.count = (order + 1) * (order + 1);
        source.ambisonicOrder = order;
        source.maskBits = {0, 1, 4, 5}; // as speakers: quad
    }
    SourceChannels read(std::size_t clip, qint64 sourceFrame, int frames, float* output) override {
        for (int frame = 0; frame < frames; ++frame) {
            for (int channel = 0; channel < source.count; ++channel) {
                *output++ = NoiseReader::value(clip, sourceFrame + frame, 0) *
                            wave_[static_cast<std::size_t>(channel)];
            }
        }
        return source;
    }
    SourceChannels source;

private:
    std::array<float, MaxAmbisonicChannels> wave_;
};

void testAmbisonics() {
    std::printf("== ambisonics\n");
    // The harmonics: within a degree they add up to the Legendre polynomial of
    // the angle between two directions (SN3D).
    std::mt19937 random(3);
    std::uniform_real_distribution<double> any(-1.0, 1.0);
    double worst = 0.0;
    for (int run = 0; run < 200; ++run) {
        const auto a = directionOf(any(random) * 180.0, any(random) * 90.0);
        const auto b = directionOf(any(random) * 180.0, any(random) * 90.0);
        const auto first = AmbisonicDecoder::encode(a);
        const auto second = AmbisonicDecoder::encode(b);
        const double z = static_cast<double>(a[0]) * b[0] + static_cast<double>(a[1]) * b[1] +
                         static_cast<double>(a[2]) * b[2];
        const double legendre[] = {1.0, z, 0.5 * (3.0 * z * z - 1.0), 0.5 * z * (5.0 * z * z - 3.0)};
        for (int degree = 0; degree <= 3; ++degree) {
            double sum = 0.0;
            for (int channel = degree * degree; channel < (degree + 1) * (degree + 1); ++channel) {
                sum += static_cast<double>(first[static_cast<std::size_t>(channel)]) *
                       second[static_cast<std::size_t>(channel)];
            }
            worst = std::max(worst, std::abs(sum - legendre[degree]));
        }
    }
    check(worst < 1e-5, QStringLiteral("The spherical harmonics are wrong by %1.").arg(worst));
    // AmbiX: W, Y left, Z up, X front.
    const auto left = AmbisonicDecoder::encode({-1.0F, 0.0F, 0.0F});
    const auto front = AmbisonicDecoder::encode({0.0F, 1.0F, 0.0F});
    check(left[0] == 1.0F && left[1] == 1.0F && left[3] == 0.0F && front[3] == 1.0F && front[1] == 0.0F &&
              AmbisonicDecoder::encode({0.0F, 0.0F, 1.0F})[2] == 1.0F,
          QStringLiteral("The channels are not in ACN order."));

    for (const SpeakerLayout layout : speakerLayouts()) {
        const AmbisonicDecoder& decoder = AmbisonicDecoder::forLayout(layout);
        const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
        const auto plain = decoder.field({});
        for (int order = 1; order <= 3; ++order) {
            double power = 0.0;
            double share = 0.0;
            double quietest = 1e9;
            double loudest = 0.0;
            double furthest = 0.0;
            double sum = 0.0;
            for (int elevation = -85; elevation <= 85; elevation += 10) {
                for (int azimuth = 0; azimuth < 360; azimuth += 10) {
                    const auto direction = directionOf(azimuth, elevation);
                    const auto gains = decoded(decoder, plain, order, direction);
                    const double level = powerOf(gains);
                    const double area = std::cos(elevation * Pi / 180.0);
                    power += level * area;
                    share += area;
                    if (std::abs(elevation) > 5) {
                        continue;
                    }
                    // At ear height: how even, and where it seems to come from.
                    quietest = std::min(quietest, level);
                    loudest = std::max(loudest, level);
                    double x = 0.0;
                    double y = 0.0;
                    for (int speaker = 0; speaker < info.channels; ++speaker) {
                        const double weight = std::pow(gains[static_cast<std::size_t>(speaker)], 2);
                        const auto to = directionOf(info.speakers[static_cast<std::size_t>(speaker)].azimuth, 0.0);
                        x += weight * to[0];
                        y += weight * to[1];
                        if (info.speakers[static_cast<std::size_t>(speaker)].lowFrequency) {
                            check(weight == 0.0, QStringLiteral("A sound field plays on the LFE."));
                        }
                    }
                    double off = std::abs(std::atan2(x, y) * 180.0 / Pi - azimuth);
                    off = std::min(off, std::abs(off - 360.0));
                    furthest = std::max(furthest, off);
                    sum += off;
                }
            }
            const double spread = 10.0 * std::log10(loudest / quietest);
            std::printf("%-13s order %d: mean power %.3f, %.1f dB between directions, %.0f degrees off (mean %.0f)\n",
                        qPrintable(name(layout)), order, power / share, spread, furthest, sum / 72.0);
            check(std::abs(power / share - 1.0) < 0.03, name(layout) + QStringLiteral(": wrong loudness."));
            if (layout != SpeakerLayout::Stereo) {
                check(spread < 4.0 && sum / 72.0 < 20.0, name(layout) + QStringLiteral(": the field is distorted."));
            }
        }
    }

    // Turned: the same as if the wave had come from the turned direction.
    const AmbisonicDecoder& decoder = AmbisonicDecoder::forLayout(SpeakerLayout::Surround712);
    const auto same = [&](const SoundfieldRotation& rotation, const std::array<float, 3>& from,
                          const std::array<float, 3>& to) {
        return distance(decoded(decoder, decoder.field(rotation), 3, from),
                        decoded(decoder, decoder.field({}), 3, to)) < 1e-4;
    };
    const std::array<float, 3> ahead{0.0F, 1.0F, 0.0F};
    const std::array<float, 3> right{1.0F, 0.0F, 0.0F};
    const std::array<float, 3> above{0.0F, 0.0F, 1.0F};
    check(same({90.0F, 0.0F, 0.0F}, ahead, right) && same({90.0F, 0.0F, 0.0F}, above, above),
          QStringLiteral("Yaw turns the wrong way."));
    check(same({0.0F, 90.0F, 0.0F}, ahead, above) && same({0.0F, 90.0F, 0.0F}, right, right),
          QStringLiteral("Pitch turns the wrong way."));
    check(same({0.0F, 0.0F, 90.0F}, above, right) && same({0.0F, 0.0F, 90.0F}, ahead, ahead),
          QStringLiteral("Roll turns the wrong way."));
    check(same({90.0F, 0.0F, 90.0F}, above, {0.0F, -1.0F, 0.0F}), QStringLiteral("The turns are in the wrong order."));
    check(same({360.0F, 0.0F, 0.0F}, directionOf(33.0, 21.0), directionOf(33.0, 21.0)) &&
              same({-70.0F, 0.0F, 0.0F}, directionOf(33.0, 21.0), directionOf(-37.0, 21.0)),
          QStringLiteral("A turn changes the field."));

    // In the mix: on the speakers of the decoder, for any block size, still or
    // turning; and what the user says beats the guess.
    AudioTrackMix strip;
    strip.mode = AudioTrackMode::Surround;
    strip.gain.edit(0, -6.0F);
    for (int order = 1; order <= 3; ++order) {
        WaveReader reader(order, directionOf(-50.0, 10.0));
        for (const bool turning : {false, true}) {
            strip.rotation = RotationTrack();
            strip.rotation.edit(0, {30.0F, 5.0F, -10.0F}, turning);
            if (turning) {
                strip.rotation.edit(3, {200.0F, 20.0F, 40.0F}, true);
            }
            const AudioMixPlan plan = oneTrack(SpeakerLayout::Surround712, strip, 8000);
            constexpr int Frames = 7000;
            const auto mixed = [&](int block) {
                std::vector<float> data(10 * Frames);
                std::vector<float> scratch(static_cast<std::size_t>(block * MixScratchChannels));
                for (int done = 0; done < Frames; done += block) {
                    const int count = std::min(block, Frames - done);
                    mixAudioTracks(plan, reader, done, count, {data.data() + done, 10, Frames}, MixWork{scratch.data()});
                }
                return data;
            };
            const std::vector<float> whole = mixed(1024);
            check(mixed(37) == whole, QStringLiteral("A sound field depends on the block size."));
            double wrong = 0.0;
            for (const int frame : {64, 640, 6400}) {
                const auto gains = decoded(decoder, decoder.field(strip.rotation.at(frame / 2000.0)), order,
                                           directionOf(-50.0, 10.0));
                for (int channel = 0; channel < 10; ++channel) {
                    wrong = std::max(wrong, std::abs(static_cast<double>(
                        whole[static_cast<std::size_t>(channel * Frames + frame)] -
                        NoiseReader::value(0, frame, 0) * AudioMix::decibelsToGain(-6.0F) *
                            gains[static_cast<std::size_t>(channel)])));
                }
            }
            check(wrong < 1e-4, QStringLiteral("A sound field is decoded wrong in the mix (%1).").arg(wrong));
        }
    }
    WaveReader quad(1, ahead);
    strip.gain.edit(0, 0.0F);
    strip.rotation = RotationTrack();
    strip.multichannel = MultichannelKind::Speakers;
    const std::vector<float> speakers = busOf(oneTrack(SpeakerLayout::Surround51, strip, 4096), quad);
    check(speakers[0] != 0.0F && speakers[5] == NoiseReader::value(0, 255, 0) && speakers[2] == 0.0F,
          QStringLiteral("Forced speakers are still a sound field."));
    quad.source.ambisonicOrder = 0;
    strip.multichannel = MultichannelKind::Ambisonics;
    check(busOf(oneTrack(SpeakerLayout::Surround51, strip, 4096), quad)[2] != 0.0F,
          QStringLiteral("A forced sound field still plays on speakers."));

    // In the project file.
    strip.rotation.edit(12, {10.0F, 20.0F, 30.0F}, true);
    AudioMix mix;
    mix.setTrack(3, strip);
    check(AudioMix::fromJson(mix.toJson()) == mix && !mix.toJson().isEmpty(),
          QStringLiteral("The rotation is lost in the project."));
    mix.rescaleKeys(FrameRate{24, 1}, FrameRate{48, 1});
    check(mix.track(3).rotation.hasKey(24), QStringLiteral("The rotation keys lose their time."));

    // Cost of one turning field of 3rd order.
    strip.rotation.edit(240, {360.0F, 0.0F, 90.0F}, true);
    const AudioMixPlan plan = oneTrack(SpeakerLayout::Surround712, strip, 480000);
    class Still final : public AudioClipReader {
    public:
        SourceChannels read(std::size_t, qint64, int frames, float* output) override {
            std::fill_n(output, frames * 16, 0.1F);
            SourceChannels source;
            source.count = 16;
            source.ambisonicOrder = 3;
            return source;
        }
    } still;
    std::vector<float> data(10 * 1024);
    std::vector<float> scratch(1024 * MixScratchChannels);
    const long long before = allocations.load();
    const auto start = std::chrono::steady_clock::now();
    for (qint64 sample = 0; sample + 1024 <= 480000; sample += 1024) {
        mixAudioTracks(plan, still, sample, 1024, {data.data(), 10, 1024}, MixWork{scratch.data()});
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::printf("a turning field of 3rd order in 7.1.2: %.2f %% of one core, %lld allocations\n", seconds * 10.0,
                allocations.load() - before);
    check(allocations.load() == before && seconds < 0.5, QStringLiteral("A sound field costs too much."));
}

void testBeds() {
    std::printf("== beds\n");
    AudioTrackMix strip;
    strip.mode = AudioTrackMode::Surround;
    // The position of the strip is for objects: a bed does not move.
    strip.spatial.edit(0, {1.0F, -1.0F, 0.0F, 0.0F}, false);
    for (const SpeakerLayout layout : speakerLayouts()) {
        if (layout == SpeakerLayout::Stereo) {
            continue;
        }
        BedReader reader(layout);
        // Into its own layout: every channel on its speaker, bit for bit.
        const std::vector<float> same = busOf(oneTrack(layout, strip, 4096), reader);
        bool exact = true;
        for (std::size_t channel = 0; channel < same.size(); ++channel) {
            exact = exact && same[channel] == BedReader::level(static_cast<int>(channel));
        }
        check(exact, name(layout) + QStringLiteral(": the bed is not on its own speakers."));
        // Into stereo: the ITU downmix, as if the whole bus were folded.
        const std::vector<float> folded = busOf(oneTrack(SpeakerLayout::Stereo, strip, 4096), reader);
        std::array<float, 2> expected{};
        std::vector<float> bus = same;
        writeInterleaved({bus.data(), speakerCount(layout), 1}, layout, 1, SpeakerLayout::Stereo,
                         expected.data());
        check(std::abs(folded[0] - expected[0]) < 1e-5F && std::abs(folded[1] - expected[1]) < 1e-5F,
              name(layout) + QStringLiteral(": the bed on a stereo bus is not its downmix."));
        // Into every other layout nothing gets lost but the LFE without one.
        for (const SpeakerLayout target : speakerLayouts()) {
            const std::vector<float> routed = busOf(oneTrack(target, strip, 4096), reader);
            const bool finite = std::all_of(routed.begin(), routed.end(), [](float value) {
                return std::isfinite(value) && value >= 0.0F && value < 2.0F;
            });
            check(finite && routed[0] >= BedReader::level(0) - 1e-6F,
                  name(layout) + QStringLiteral(" into ") + name(target) + QStringLiteral(" is wrong."));
        }
    }
    const auto at = [](const std::vector<float>& bus, SpeakerLayout layout, const char* label) {
        return bus[static_cast<std::size_t>(channelOf(layout, label))];
    };
    BedReader five(SpeakerLayout::Surround51);
    const std::vector<float> up = busOf(oneTrack(SpeakerLayout::Surround71, strip, 4096), five);
    check(at(up, SpeakerLayout::Surround71, "Lss") == BedReader::level(4) &&
              at(up, SpeakerLayout::Surround71, "LFE") == BedReader::level(3) &&
              at(up, SpeakerLayout::Surround71, "Lb") == 0.0F,
          QStringLiteral("5.1 in 7.1: the surrounds are not at the sides."));
    BedReader seven(SpeakerLayout::Surround71);
    const std::vector<float> down = busOf(oneTrack(SpeakerLayout::Surround51, strip, 4096), seven);
    const auto lb = static_cast<int>(channelOf(SpeakerLayout::Surround71, "Lb"));
    const auto lss = static_cast<int>(channelOf(SpeakerLayout::Surround71, "Lss"));
    check(std::abs(down[4] - BedReader::level(lss) - 0.70711F * BedReader::level(lb)) < 1e-5F,
          QStringLiteral("7.1 in 5.1: side and rear do not share the surrounds."));
}

void testLfeSend() {
    std::printf("== LFE send\n");
    const auto lfe = static_cast<std::size_t>(channelOf(SpeakerLayout::Surround51, "LFE"));
    class Mono final : public AudioClipReader {
    public:
        SourceChannels read(std::size_t, qint64, int frames, float* output) override {
            std::fill_n(output, frames * 2, 0.5F);
            return SourceChannels();
        }
    } reader;
    for (const AudioTrackMode mode : {AudioTrackMode::Stereo, AudioTrackMode::Surround}) {
        AudioTrackMix strip;
        strip.mode = mode;
        const std::vector<float> without = busOf(oneTrack(SpeakerLayout::Surround51, strip, 48000), reader);
        check(without[lfe] == 0.0F, QStringLiteral("Without a send the LFE sounds."));
        strip.gain.edit(0, -6.0F);
        strip.lfeSend.edit(0, 10.0F);
        std::vector<float> sent = busOf(oneTrack(SpeakerLayout::Surround51, strip, 48000), reader);
        const float expected = 0.5F * std::pow(10.0F, 4.0F / 20.0F);
        check(std::abs(sent[lfe] - expected) < 1e-4F,
              QStringLiteral("The send is not fader plus send: %1.").arg(static_cast<double>(sent[lfe])));
        // The other channels do not know of it, and a stereo bus neither.
        AudioTrackMix dry = strip;
        dry.lfeSend = LevelAutomation();
        std::vector<float> plain = busOf(oneTrack(SpeakerLayout::Surround51, dry, 48000), reader);
        plain[lfe] = sent[lfe];
        check(plain == sent && busOf(oneTrack(SpeakerLayout::Stereo, strip, 48000), reader) ==
                                   busOf(oneTrack(SpeakerLayout::Stereo, dry, 48000), reader),
              QStringLiteral("The send changes the main channels."));
    }
    // Keys: from off at frame 0 to 0 dB at frame 12 (half a second).
    AudioTrackMix strip;
    strip.mode = AudioTrackMode::Surround;
    strip.lfeSend.toggleKey(0);
    strip.lfeSend.edit(12, 0.0F);
    check(strip.lfeSend.isAnimated() && strip.lfeSend.hasKey(12) && !strip.lfeSend.isOff(),
          QStringLiteral("Keys of the send are missing."));
    const AudioMixPlan plan = oneTrack(SpeakerLayout::Surround51, strip, 48000);
    const float start = busOf(plan, reader, 64, 0)[lfe];
    const float middle = busOf(plan, reader, 256, 12000 - 256)[lfe];
    const float end = busOf(plan, reader, 256, 24000)[lfe];
    std::printf("keyed from off to 0 dB: %.4f, %.4f, %.4f\n", static_cast<double>(start),
                static_cast<double>(middle), static_cast<double>(end));
    check(start < 0.002F && middle > start && middle < end && std::abs(end - 0.5F) < 1e-4F,
          QStringLiteral("The send does not follow its keys."));
    // Project file, and the frame rate of the project changes.
    AudioMix mix;
    mix.setLayout(SpeakerLayout::Surround51);
    mix.setTrack(1, strip);
    mix.setLfeFilter(LfeFilter::Hz80);
    mix.setLimiterCeiling(-2.0F);
    const QJsonDocument file(mix.toJson());
    check(AudioMix::fromJson(QJsonDocument::fromJson(file.toJson()).object()) == mix,
          QStringLiteral("Send, LFE filter or limiter do not survive the project file."));
    const AudioMix old = AudioMix::fromJson(QJsonDocument::fromJson(R"({"master":-3})").object());
    check(!old.limiterCeiling() && old.track(1).lfeSend.isOff(),
          QStringLiteral("An old project gets a limiter it was not mixed with."));
    strip.lfeSend.rescale(FrameRate{24, 1}, FrameRate{48, 1});
    check(strip.lfeSend.hasKey(24) && !strip.lfeSend.hasKey(12),
          QStringLiteral("The keys of the send do not keep their time."));
    strip.lfeSend.toggleKey(0);
    strip.lfeSend.toggleKey(24);
    check(!strip.lfeSend.isAnimated() && strip.lfeSend.at(0) == 0.0F,
          QStringLiteral("Without keys the send loses its value."));
}

// --- 6. Headphones ----------------------------------------------------------------------

SpeakerResponses headResponses(SpeakerLayout layout, int rate, const QString& path) {
    SpeakerResponses responses;
    QString error;
    check(loadSpeakerResponses(path, layout, rate, &responses, &error), error);
    return responses;
}

// Response of the renderer to an impulse on one channel, both ears.
std::vector<float> earsOf(const BinauralFilters& filters, int channel) {
    constexpr int Frames = 2048;
    const int channels = speakerCount(filters.layout());
    std::vector<float> data(static_cast<std::size_t>(channels) * Frames, 0.0F);
    const AudioBusView bus{data.data(), channels, Frames};
    bus.channel(channel)[0] = 1.0F;
    std::vector<float> stereo(Frames * 2);
    BinauralRenderer renderer;
    renderer.process(filters, bus, Frames, stereo.data());
    return stereo;
}

int onset(const std::vector<float>& stereo, int ear) {
    float peak = 0.0F;
    for (std::size_t index = static_cast<std::size_t>(ear); index < stereo.size(); index += 2) {
        peak = std::max(peak, std::abs(stereo[index]));
    }
    for (std::size_t frame = 0; frame * 2 < stereo.size(); ++frame) {
        if (std::abs(stereo[frame * 2 + static_cast<std::size_t>(ear)]) > 0.15F * peak) {
            return static_cast<int>(frame);
        }
    }
    return -1;
}

double energy(const std::vector<float>& stereo, int ear) {
    double sum = 0.0;
    for (std::size_t index = static_cast<std::size_t>(ear); index < stereo.size(); index += 2) {
        sum += static_cast<double>(stereo[index]) * stereo[index];
    }
    return sum;
}

void testBinaural() {
    std::printf("== binaural (calculated head)\n");
    constexpr SpeakerLayout Layout = SpeakerLayout::Surround712;
    const SpeakerResponses responses = headResponses(Layout);
    const BinauralFilters filters(responses);
    const auto ears = [&](const char* label) { return earsOf(filters, channelOf(Layout, label)); };
    const std::vector<float> right = ears("Rss");
    const double delayUs = (onset(right, 0) - onset(right, 1)) * 1e6 / Rate;
    const double levelDb = 10.0 * std::log10(energy(right, 1) / energy(right, 0));
    std::printf("%d frames; from the right: left ear %.0f us later and %.1f dB quieter\n",
                responses.frames, delayUs, levelDb);
    check(delayUs > 400.0 && delayUs < 900.0, QStringLiteral("The ear delay is not that of a head."));
    check(levelDb > 3.0, QStringLiteral("The head casts no shadow."));
    const std::vector<float> centre = ears("C");
    check(std::abs(energy(centre, 0) + energy(centre, 1) - 1.0) < 0.01,
          QStringLiteral("The centre is not at -3 dB per ear."));
    const std::vector<float> lfe = ears("LFE");
    check(std::abs(energy(lfe, 0) - 0.5) < 0.01 && std::abs(energy(lfe, 1) - 0.5) < 0.01,
          QStringLiteral("The LFE does not reach both ears."));
    // A speaker above sounds different from the one below it, on the same side.
    const std::vector<float> front = ears("L");
    const std::vector<float> top = ears("Ltf");
    double difference = 0.0;
    for (std::size_t index = 0; index < front.size(); ++index) {
        difference += std::pow(static_cast<double>(front[index]) - top[index], 2);
    }
    check(difference > 0.1 * energy(front, 0), QStringLiteral("Height cannot be heard."));

    // Noise on all channels against the plain sum of the convolution, late by
    // one block; and whatever way the blocks are cut.
    constexpr int Frames = 3000;
    std::vector<float> data(10 * Frames);
    for (std::size_t index = 0; index < data.size(); ++index) {
        data[index] = NoiseReader::value(1, static_cast<qint64>(index), 0);
    }
    // A passage of silence in some channels: skipped lines must not differ.
    std::fill_n(data.begin() + 2 * Frames + 600, 1500, 0.0F);
    std::fill_n(data.begin() + 5 * Frames, Frames, 0.0F);
    BinauralRenderer renderer;
    std::vector<float> whole(Frames * 2);
    renderer.process(filters, {data.data(), 10, Frames}, Frames, whole.data());
    double worst = 0.0;
    for (int frame = 0; frame + BinauralFilters::BlockFrames < Frames; frame += 7) {
        for (int ear = 0; ear < 2; ++ear) {
            double sum = 0.0;
            for (int channel = 0; channel < 10; ++channel) {
                const float* response = responses.ear(channel, ear);
                for (int tap = 0; tap <= std::min(frame, responses.frames - 1); ++tap) {
                    sum += static_cast<double>(response[tap]) *
                           data[static_cast<std::size_t>(channel * Frames + frame - tap)];
                }
            }
            worst = std::max(worst, std::abs(sum - whole[static_cast<std::size_t>(
                (frame + BinauralFilters::BlockFrames) * 2 + ear)]));
        }
    }
    std::printf("against the direct convolution: largest difference %.1e\n", worst);
    check(worst < 1e-5, QStringLiteral("The partitioned convolution is wrong."));
    renderer.reset();
    std::vector<float> pieces(Frames * 2);
    for (int done = 0; done < Frames;) {
        const int count = std::min(done % 3 == 0 ? 100 : 37, Frames - done);
        renderer.process(filters, {data.data() + done, 10, Frames}, count, pieces.data() + done * 2);
        done += count;
    }
    check(whole == pieces, QStringLiteral("The headphone mix depends on the block size."));

    // Every layout and the usual rates; an own file; files that are none.
    for (const SpeakerLayout layout : speakerLayouts()) {
        for (const int rate : {44100, 96000}) {
            const SpeakerResponses other = headResponses(layout, rate);
            check(other.layout == layout && other.sampleRate == rate && other.frames > 100,
                  name(layout) + QStringLiteral(": no head responses."));
        }
    }
    QTemporaryDir directory;
    const QString own = directory.filePath(QString::fromUtf8("K\xC3\xB6pfe.sofa"));
    check(QFile::copy(QStringLiteral(FX_TEST_SOFA), own), QStringLiteral("Could not copy the SOFA file."));
    const SpeakerResponses measured = headResponses(Layout, Rate, own);
    const BinauralFilters measuredFilters(measured);
    const std::vector<float> ahead = earsOf(measuredFilters, channelOf(Layout, "C"));
    check(measured.samples != responses.samples && std::abs(energy(ahead, 0) + energy(ahead, 1) - 1.0) < 0.01,
          QStringLiteral("An own SOFA file is not read, or not as loud as the calculated head."));
    const QString broken = directory.filePath(QStringLiteral("broken.sofa"));
    QFile file(broken);
    check(file.open(QIODevice::WriteOnly) && file.write(QByteArray(5000, 'x')) == 5000,
          QStringLiteral("Could not write a file."));
    file.close();
    SpeakerResponses none;
    for (const QString& path : {broken, directory.filePath(QStringLiteral("missing.sofa"))}) {
        QString error;
        check(!loadSpeakerResponses(path, Layout, Rate, &none, &error) && !error.isEmpty(),
              QStringLiteral("A file without responses was accepted."));
    }
}

// --- 7. Cost ----------------------------------------------------------------------------

void testCost() {
    std::printf("== audio path: allocations and cost\n");
    constexpr int Block = 1024;
    constexpr int Tracks = 16;
    for (const SpeakerLayout layout : {SpeakerLayout::Stereo, SpeakerLayout::Surround51,
                                       SpeakerLayout::Surround712}) {
        const qint64 frames = 10LL * Rate;
        const MixFixture fixture = makeMix(layout, Tracks, frames, true);
        const int channels = speakerCount(layout);
        std::vector<float> data(static_cast<std::size_t>(channels) * Block);
        std::vector<float> scratch(Block * MixScratchChannels);
        std::vector<float> stereo(Block * 2);
        const AudioBusView bus{data.data(), channels, Block};
        const BinauralFilters filters(headResponses(layout));
        BinauralRenderer renderer;
        // Sources cost nothing here: only the mix is measured.
        class ConstantReader final : public AudioClipReader {
        public:
            SourceChannels read(std::size_t, qint64, int count, float* output) override {
                std::fill_n(output, count * 2, 0.1F);
                return SourceChannels();
            }
        } reader;
        const long long before = allocations.load();
        double best = 1e9;
        double worstBlock = 0.0;
        for (int run = 0; run < 3; ++run) {
            const auto start = std::chrono::steady_clock::now();
            for (qint64 sample = 0; sample + Block <= frames; sample += Block) {
                const auto blockStart = std::chrono::steady_clock::now();
                mixAudioTracks(fixture.plan, reader, sample, Block, bus, MixWork{scratch.data()});
                if (layout == SpeakerLayout::Stereo) {
                    writeInterleaved(bus, layout, Block, SpeakerLayout::Stereo, stereo.data());
                } else {
                    renderer.process(filters, bus, Block, stereo.data());
                }
                worstBlock = std::max(worstBlock, std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - blockStart).count());
            }
            best = std::min(best, std::chrono::duration<double>(
                std::chrono::steady_clock::now() - start).count());
        }
        const long long allocated = allocations.load() - before;
        std::printf("%-13s %d moving tracks: %.2f %% of one core, worst block %.3f ms of %.1f ms, "
                    "%lld allocations\n", qPrintable(name(layout)), Tracks, best / 10.0 * 100.0,
                    worstBlock, Block * 1000.0 / Rate, allocated);
        check(allocated == 0, name(layout) + QStringLiteral(": the audio path allocates."));
        check(best / 10.0 < 0.25, name(layout) + QStringLiteral(": the mix is too slow."));
    }
}

} // namespace

int main() {
    testLayouts();
    testDownmix();
    testPanner();
    testKeys();
    testMix();
    testBeds();
    testDistance();
    testStereoPairs();
    testAmbisonics();
    testLfeSend();
    testBinaural();
    testCost();
    return fxtest::finish("spatial_audio_tests");
}
