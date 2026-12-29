#include "AudioMixdown.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

// source[i] * gain into `target`; returns the peak of what was added.
float addScaled(const float* source, int step, float gain, int frames, float* target) noexcept {
    float peak = 0.0F;
    for (int frame = 0; frame < frames; ++frame) {
        const float value = source[static_cast<std::ptrdiff_t>(frame) * step] * gain;
        peak = std::max(peak, std::abs(value));
        target[frame] += value;
    }
    return peak;
}

// source[i] * gain into `target`, where the gain follows `gainAt(node)` on the
// grid of the timeline and runs linearly in between.
template<typename GainAt>
void addAutomated(const float* source, qint64 timelineSample, int frames, float* target,
                  GainAt gainAt) noexcept {
    qint64 node = timelineSample / SpatialGridSamples;
    float from = gainAt(node);
    for (int done = 0; done < frames; ++node) {
        const float to = gainAt(node + 1);
        const float slope = (to - from) / SpatialGridSamples;
        const int phase = static_cast<int>(timelineSample + done - node * SpatialGridSamples);
        const int count = std::min(frames - done, SpatialGridSamples - phase);
        if (from != 0.0F || slope != 0.0F) {
            for (int index = 0; index < count; ++index) {
                target[done + index] +=
                    source[done + index] * (from + slope * static_cast<float>(phase + index));
            }
        }
        done += count;
        from = to;
    }
}

// The keyed fader on `frames` interleaved frames, on the same grid.
// `gainAt`: linear gain at a sample of the timeline.
template <typename GainAt>
void applyGain(qint64 timelineSample, int channels, int frames, float* samples, GainAt gainOf) noexcept {
    const auto gainAt = [&](qint64 node) { return gainOf(node * SpatialGridSamples); };
    qint64 node = timelineSample / SpatialGridSamples;
    float from = gainAt(node);
    for (int done = 0; done < frames; ++node) {
        const float to = gainAt(node + 1);
        const float slope = (to - from) / SpatialGridSamples;
        const int phase = static_cast<int>(timelineSample + done - node * SpatialGridSamples);
        const int count = std::min(frames - done, SpatialGridSamples - phase);
        float* const block = samples + static_cast<std::ptrdiff_t>(done) * channels;
        for (int index = 0; index < count; ++index) {
            const float gain = from + slope * static_cast<float>(phase + index);
            for (int channel = 0; channel < channels; ++channel) {
                block[index * channels + channel] *= gain;
            }
        }
        done += count;
        from = to;
    }
}

float levelAt(const LevelAutomation& level, double framesPerSample, qint64 sample) noexcept {
    return AudioMix::decibelsToGain(level.at(static_cast<double>(sample) * framesPerSample));
}

double framesPerSample(const AudioMixPlan& plan) noexcept {
    return static_cast<double>(plan.frameRate.num) /
           (static_cast<double>(plan.frameRate.den) * plan.sampleRate);
}

// Adds an ambisonic source (interleaved, order `order`) to the bus, from
// `offset` of its block on, which is `timelineSample`. Returns the peak of its
// stereo downmix.
std::array<float, 2> addField(const AudioMixPlan& plan, const AudioMixdownTrack& track, int order,
                              const float* source, float level, qint64 timelineSample, int frames,
                              const AudioBusView& bus, int offset) noexcept {
    const int channels = (order + 1) * (order + 1);
    const double scale = framesPerSample(plan);
    // With the weights of the order and the level.
    const auto gainsAt = [&](qint64 node) {
        AmbisonicDecoder::Gains gains =
            track.turning ? plan.fields->field(track.rotation.at(
                                static_cast<double>(node * SpatialGridSamples) * scale))
                          : track.field;
        for (int channel = 0; channel < channels; ++channel) {
            const int degree = channel >= 9 ? 3 : channel >= 4 ? 2 : channel >= 1 ? 1 : 0;
            for (float& gain : gains[static_cast<std::size_t>(channel)]) {
                gain *= level * plan.fields->weight(order, degree);
            }
        }
        return gains;
    };
    std::array<float, 2> peak{0.0F, 0.0F};
    std::array<std::array<float, SpatialGridSamples>, MaxAmbisonicChannels> planar;
    qint64 node = timelineSample / SpatialGridSamples;
    AmbisonicDecoder::Gains from = gainsAt(node);
    for (int done = 0; done < frames; ++node) {
        const AmbisonicDecoder::Gains to = track.turning ? gainsAt(node + 1) : from;
        const int phase = static_cast<int>(timelineSample + done - node * SpatialGridSamples);
        const int count = std::min(frames - done, SpatialGridSamples - phase);
        const float* const block = source + static_cast<std::ptrdiff_t>(done) * channels;
        for (int channel = 0; channel < channels; ++channel) {
            float* const samples = planar[static_cast<std::size_t>(channel)].data();
            for (int index = 0; index < count; ++index) {
                samples[index] = block[index * channels + channel];
            }
        }
        for (int target = 0; target < bus.channels; ++target) {
            float* const output = bus.channel(target) + offset + done;
            for (std::size_t channel = 0; channel < static_cast<std::size_t>(channels); ++channel) {
                const float start = from[channel][static_cast<std::size_t>(target)];
                const float slope =
                    (to[channel][static_cast<std::size_t>(target)] - start) / SpatialGridSamples;
                if (start == 0.0F && slope == 0.0F) {
                    continue;
                }
                const float* const samples = planar[channel].data();
                for (int index = 0; index < count; ++index) {
                    output[index] += samples[index] * (start + slope * static_cast<float>(phase + index));
                }
            }
        }
        for (int index = 0; index < count; ++index) {
            const float middle = planar[0][static_cast<std::size_t>(index)];
            const float side = planar[1][static_cast<std::size_t>(index)];
            peak[0] = std::max(peak[0], std::abs(middle + side));
            peak[1] = std::max(peak[1], std::abs(middle - side));
        }
        done += count;
        from = to;
    }
    const float loudness = std::abs(level) * AmbisonicDecoder::StereoGain;
    return {peak[0] * loudness, peak[1] * loudness};
}

// Switches the channels of `mask` off and raises the peak of the others.
void switchChannels(std::uint16_t mask, int channels, float level, int frames, float* samples,
                    AudioTrackPeaks* peaks) noexcept {
    for (int channel = 0; channel < channels; ++channel) {
        float* const run = samples + channel;
        if ((mask >> channel & 1U) != 0) {
            for (int frame = 0; frame < frames; ++frame) {
                run[static_cast<std::ptrdiff_t>(frame) * channels] = 0.0F;
            }
        } else if (peaks) {
            float peak = 0.0F;
            for (int frame = 0; frame < frames; ++frame) {
                peak = std::max(peak, std::abs(run[static_cast<std::ptrdiff_t>(frame) * channels]));
            }
            float& loudest = peaks->channels[static_cast<std::size_t>(channel)];
            loudest = std::max(loudest, peak * std::abs(level));
        }
    }
}

// The stereo downmix of a source with many channels, in place: a bed as the
// ITU table says, a sound field as two cardioids.
void foldSource(const SourceChannels& source, MultichannelKind kind, int frames, float* samples) noexcept {
    const auto channels = static_cast<std::size_t>(source.count);
    BedRouter::Gains gains{};
    if (source.orderAs(kind) > 0) {
        gains[0] = {AmbisonicDecoder::StereoGain, AmbisonicDecoder::StereoGain};
        gains[1] = {AmbisonicDecoder::StereoGain, -AmbisonicDecoder::StereoGain};
    } else {
        BedRouter::forLayout(SpeakerLayout::Stereo).route(source, gains);
    }
    for (std::size_t frame = 0; frame < static_cast<std::size_t>(frames); ++frame) {
        const float* const from = samples + frame * channels;
        float left = 0.0F;
        float right = 0.0F;
        for (std::size_t channel = 0; channel < channels; ++channel) {
            left += from[channel] * gains[channel][0];
            right += from[channel] * gains[channel][1];
        }
        samples[frame * 2] = left;
        samples[frame * 2 + 1] = right;
    }
}

// Speakers of a Direct track. With a pair among them, those on the left get
// the left channel and those on the right the right one; the others, or all if
// there is no pair, get the mean of both. A speaker the layout does not have
// is replaced as BedRouter does.
std::array<SpatialPanner::Gains, 2> speakerGains(const SpeakerSends& sends, const BedRouter& beds, float level) {
    // -1 left, 0 middle, +1 right.
    const auto sideOf = [](int maskBit) {
        for (const SpeakerLayout layout : speakerLayouts()) {
            const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
            for (int index = 0; index < info.channels; ++index) {
                const Speaker& speaker = info.speakers[static_cast<std::size_t>(index)];
                if (speaker.maskBit == maskBit) {
                    return speaker.lowFrequency || speaker.azimuth == 0.0F ? 0 : speaker.azimuth < 0.0F ? -1 : 1;
                }
            }
        }
        return 0;
    };
    const auto has = [&](int side) {
        return std::any_of(sends.all().begin(), sends.all().end(),
                           [&](const SpeakerSends::Send& send) { return sideOf(send.maskBit) == side; });
    };
    const bool pair = has(-1) && has(1);
    std::array<SpatialPanner::Gains, 2> gains{};
    for (const SpeakerSends::Send& send : sends.all()) {
        const int side = pair ? sideOf(send.maskBit) : 0;
        const float gain = send.gainDb <= SpeakerSends::MinimumGainDb ? 0.0F : level * AudioMix::decibelsToGain(send.gainDb);
        const std::array<float, MaxSpeakers>& speakers = beds.speaker(send.maskBit);
        for (std::size_t channel = 0; channel < speakers.size(); ++channel) {
            gains[0][channel] += speakers[channel] * gain * (side == 0 ? 0.5F : side < 0 ? 1.0F : 0.0F);
            gains[1][channel] += speakers[channel] * gain * (side == 0 ? 0.5F : side > 0 ? 1.0F : 0.0F);
        }
    }
    return gains;
}

// Which side a sound is on, for a meter with two bars: as the stereo downmix has
// it, the louder side at its full level.
std::array<float, 2> meterSidesOf(const SpatialPosition& position) noexcept {
    const SpatialPanner::Gains ears = SpatialPanner::forLayout(SpeakerLayout::Stereo).gains(position);
    const float louder = std::max({ears[0], ears[1], 1e-6F});
    return {ears[0] / louder, ears[1] / louder};
}

// Of a sound close to the listener less comes back from the walls than one hears directly.
float roomShare(const SpatialPosition& position) noexcept {
    return std::clamp(std::sqrt(position.x * position.x + position.y * position.y + position.z * position.z), 0.1F, 1.0F);
}

} // namespace

bool AudioMixPlan::sendsToRoom() const noexcept {
    return std::any_of(tracks.begin(), tracks.end(), [](const AudioMixdownTrack& track) { return track.roomGain > 0.0F; });
}

bool AudioMixdownTrack::placesAs(const AudioMixdownTrack& o) const noexcept {
    return mode == o.mode && level == o.level && fader == o.fader && sides == o.sides && speakers == o.speakers &&
           gains == o.gains && animated == o.animated && levelByDistance == o.levelByDistance &&
           distanceGain == o.distanceGain && spatial == o.spatial && multichannel == o.multichannel &&
           field == o.field && turning == o.turning && rotation == o.rotation && lfeGain == o.lfeGain &&
           lfeAnimated == o.lfeAnimated && lfeSend == o.lfeSend && roomGain == o.roomGain &&
           roomByDistance == o.roomByDistance && channelMutes == o.channelMutes && channelSolos == o.channelSolos;
}

SpatialPosition objectPosition(const SpatialPosition& track, ObjectPart part) noexcept {
    return part == ObjectPart::Centre ? track
                                      : track.stereoHalf(part == ObjectPart::Left ? -1.0F : 1.0F);
}

void panObject(const AudioMixPlan& plan, std::size_t trackIndex, ObjectPart part,
               const float* object, qint64 timelineSample, int frames, const AudioBusView& bus) noexcept {
    const AudioMixdownTrack& track = plan.tracks[trackIndex];
    if (!track.animated) {
        for (int channel = 0; channel < bus.channels; ++channel) {
            const float gain =
                track.gains[static_cast<std::size_t>(part)][static_cast<std::size_t>(channel)];
            if (gain != 0.0F) {
                addScaled(object, 1, gain, frames, bus.channel(channel));
            }
        }
        return;
    }
    const double scale = framesPerSample(plan);
    const auto positionAt = [&](qint64 node) {
        return objectPosition(
            track.spatial.at(static_cast<double>(node * SpatialGridSamples) * scale), part);
    };
    qint64 node = timelineSample / SpatialGridSamples;
    SpatialPosition position = positionAt(node);
    SpatialPanner::Gains from = plan.panner->gains(position);
    for (int done = 0; done < frames; ++node) {
        const SpatialPosition nextPosition = positionAt(node + 1);
        const SpatialPanner::Gains to =
            nextPosition == position ? from : plan.panner->gains(nextPosition);
        const int phase = static_cast<int>(timelineSample + done - node * SpatialGridSamples);
        const int count = std::min(frames - done, SpatialGridSamples - phase);
        for (int channel = 0; channel < bus.channels; ++channel) {
            const float start = from[static_cast<std::size_t>(channel)];
            const float slope =
                (to[static_cast<std::size_t>(channel)] - start) / SpatialGridSamples;
            if (start == 0.0F && slope == 0.0F) {
                continue;
            }
            float* target = bus.channel(channel) + done;
            for (int index = 0; index < count; ++index) {
                target[index] +=
                    object[done + index] * (start + slope * static_cast<float>(phase + index));
            }
        }
        done += count;
        position = nextPosition;
        from = to;
    }
}

AudioMixdownClip AudioMixdownClip::fromFrames(const QString& sourcePath, qint64 startFrame,
                                              qint64 durationFrames, qint64 sourceStartFrame,
                                              const FrameRate& frameRate, int sampleRate) {
    // Exact: frames * den / num seconds, rounded to the nearest sample.
    const auto toSamples = [&](qint64 frames) {
        return frameRate.timeOfFrame(frames).roundScaled(sampleRate);
    };
    AudioMixdownClip clip;
    clip.sourcePath = sourcePath;
    clip.startSample = toSamples(startFrame);
    clip.endSample = toSamples(startFrame + std::max<qint64>(0, durationFrames));
    clip.sourceStartSample = toSamples(std::max<qint64>(0, sourceStartFrame));
    return clip;
}

void AudioMixdownClip::setLevel(const LevelAutomation& level, qint64 fadeInFrames, qint64 fadeOutFrames,
                                const FrameRate& frameRate, int sampleRate) {
    const auto toSamples = [&](qint64 frames) { return frameRate.timeOfFrame(frames).roundScaled(sampleRate); };
    volume = level;
    gain = level.isAnimated() ? 1.0F : AudioMix::decibelsToGain(level.at(0.0));
    fadeInSamples = std::min(toSamples(fadeInFrames), endSample - startSample);
    fadeOutSamples = std::min(toSamples(fadeOutFrames), endSample - startSample);
}

AudioMixPlan AudioMixPlan::build(std::vector<AudioMixdownClip> clips, const AudioMix& mix,
                                 const FrameRate& frameRate, int sampleRate) {
    AudioMixPlan plan;
    plan.layout = mix.layout();
    plan.frameRate = frameRate;
    plan.sampleRate = sampleRate;
    plan.panner = &SpatialPanner::forLayout(plan.layout);
    plan.beds = &BedRouter::forLayout(plan.layout);
    BedRouter::forLayout(SpeakerLayout::Stereo); // built here, not while mixing
    plan.fields = &AmbisonicDecoder::forLayout(plan.layout);
    const SpeakerLayoutInfo& info = speakerLayoutInfo(plan.layout);
    for (int channel = 0; channel < info.channels; ++channel) {
        if (info.speakers[static_cast<std::size_t>(channel)].lowFrequency) {
            plan.lfeChannel = channel;
        }
    }
    plan.lfeCutoffHz = plan.lfeChannel < 0 || mix.lfeFilter() == LfeFilter::Off ? 0.0F
                       : mix.lfeFilter() == LfeFilter::Hz80                     ? 80.0F
                                                                                : 120.0F;
    plan.limiterCeiling =
        mix.limiterCeiling() ? std::pow(10.0F, *mix.limiterCeiling() / 20.0F) : 0.0F;
    plan.clips = std::move(clips);
    std::stable_sort(plan.clips.begin(), plan.clips.end(),
                     [](const AudioMixdownClip& a, const AudioMixdownClip& b) {
                         return a.trackId != b.trackId ? a.trackId < b.trackId : a.startSample < b.startSample;
                     });
    plan.eq = EqCurve::of(mix.eq(), sampleRate);
    plan.roomSettings = mix.room();
    for (std::size_t index = 0; index < plan.clips.size(); ++index) {
        const int trackId = plan.clips[index].trackId;
        if (!plan.tracks.empty() && plan.tracks.back().trackId == trackId) {
            ++plan.tracks.back().clipCount;
            continue;
        }
        const AudioTrackMix strip = mix.track(trackId);
        AudioMixdownTrack track;
        track.trackId = trackId;
        track.firstClip = index;
        track.clipCount = 1;
        track.mode = strip.mode;
        track.level = mix.trackLevel(trackId);
        track.channelMutes = strip.channelMutes;
        track.channelSolos = strip.channelSolos;
        if (strip.gain.isAnimated()) {
            track.fader = strip.gain;
        }
        track.spatial = strip.spatial;
        track.multichannel = strip.multichannel;
        if (strip.mode == AudioTrackMode::Surround) {
            track.rotation = strip.rotation;
            track.turning = strip.rotation.isAnimated();
            track.field = plan.fields->field(strip.rotation.at(0.0));
        }
        track.strip = StripPlan::of(strip.strip, sampleRate);
        if (plan.roomSettings.kind != RoomKind::Off && strip.roomSendDb > AudioTrackMix::RoomSendOff) {
            track.roomByDistance = strip.roomByDistance && strip.mode == AudioTrackMode::Surround;
            track.roomGain = track.level * AudioMix::decibelsToGain(strip.roomSendDb);
        }
        track.levelByDistance = strip.levelByDistance && strip.mode == AudioTrackMode::Surround;
        if (track.levelByDistance && !strip.spatial.isAnimated()) {
            track.distanceGain = strip.spatial.at(0.0).distanceGain();
        }
        if (strip.mode == AudioTrackMode::Stereo) {
            track.sides = mix.trackGains(trackId);
        } else if (strip.mode == AudioTrackMode::Direct) {
            track.speakers = speakerGains(strip.speakers, *plan.beds, track.level);
        } else if (strip.spatial.isAnimated()) {
            track.animated = true;
        } else {
            for (std::size_t part = 0; part < track.gains.size(); ++part) {
                const SpatialPosition position = objectPosition(strip.spatial.at(0.0), static_cast<ObjectPart>(part));
                track.gains[part] = plan.panner->gains(position);
                track.meterSides[part] = meterSidesOf(position);
            }
        }
        if (plan.lfeChannel >= 0 && !strip.lfeSend.isOff()) {
            track.lfeAnimated = strip.lfeSend.isAnimated();
            track.lfeSend = strip.lfeSend;
            track.lfeGain = track.level * AudioMix::decibelsToGain(strip.lfeSend.at(0.0));
        }
        plan.tracks.push_back(std::move(track));
    }
    return plan;
}

void addBus(const AudioBusView& from, int frames, const AudioBusView& to) noexcept {
    for (int channel = 0; channel < to.channels; ++channel) {
        const float* const source = from.channel(channel);
        float* const target = to.channel(channel);
        for (int frame = 0; frame < frames; ++frame) {
            target[frame] += source[frame];
        }
    }
}

namespace {

// One block of one track on its way to the bus: the clips, through the
// processing of the track if it has any, then fader, meters, sends and the
// speakers.
class TrackBlock final {
public:
    TrackBlock(const AudioMixPlan& plan, std::size_t index, qint64 timelineSample, int frames, const AudioBusView& bus,
               const MixWork& work, float* objects, AudioTrackPeaks* peaks, TrackBlock* before = nullptr) noexcept
        : before_(before), plan_(plan), track_(plan.tracks[index]), index_(index), timelineSample_(timelineSample), frames_(frames),
          bus_(bus), work_(work), objects_(objects), peaks_(peaks), clip_(work.scratch),
          processed_(clip_ + size(MaxSourceChannels)), send_(processed_ + size(MaxSourceChannels)),
          subs_(send_ + frames), runs_(objects ? objects : subs_ + frames),
          toLfe_(plan.lfeChannel >= 0 && (track_.lfeAnimated || track_.lfeGain != 0.0F)),
          toRoom_(work.room && track_.roomGain > 0.0F) {}

    bool mix(AudioClipReader& reader) noexcept {
        if (objects_) {
            std::fill_n(objects_, size(ObjectParts), 0.0F);
        }
        ChannelStrip* strip = work_.strips ? work_.strips[index_] : nullptr;
        // A track that was just muted is still on its way out.
        const bool silent = track_.level == 0.0F && !(before_ && before_->track_.level != 0.0F);
        if (strip && (silent || !strip->begin(track_.strip, timelineSample_, frames_))) {
            strip = nullptr;
        }
        // The channels of the track, planar, from `runStart` on of one kind.
        const auto openRun = [this](const SourceChannels& source, int from) {
            const AudioBusView opened{processed_, source.mono ? 1 : source.count, frames_};
            AudioBusView{processed_ + from, opened.channels, frames_}.clear(frames_ - from);
            return opened;
        };
        AudioBusView run = strip ? openRun(strip->source(), 0) : AudioBusView{};
        int runStart = 0;
        bool sounding = false;
        const qint64 endSample = timelineSample_ + frames_;
        for (std::size_t index = track_.firstClip; index < track_.firstClip + track_.clipCount; ++index) {
            const AudioMixdownClip& clip = plan_.clips[index];
            const qint64 first = std::max(timelineSample_, clip.startSample);
            const qint64 last = std::min(endSample, clip.endSample);
            if (first >= last) {
                continue;
            }
            const int count = static_cast<int>(last - first);
            const int offset = static_cast<int>(first - timelineSample_);
            // Silent tracks are read too: a playback stream follows its reader.
            const SourceChannels source =
                reader.read(index, clip.sourceStartSample + (first - clip.startSample), count, clip_);
            if (silent) {
                continue;
            }
            rampClip(clip, source.count, first, count);
            if (!strip) {
                deliver(source, clip.gain, first, count, offset);
                continue;
            }
            const bool other = !(source == strip->source());
            const AudioBusView before = run;
            if (other) {
                run = openRun(source, offset);
            }
            const std::uint16_t muted = silentChannels(source);
            for (int channel = 0; channel < run.channels; ++channel) {
                if ((muted >> channel & 1U) == 0) {
                    addScaled(clip_ + channel, source.count, clip.gain, count, run.channel(channel) + offset);
                }
            }
            if (other) { // now the memory of the clip is free for what came before it
                process(*strip, before, runStart, offset, sounding);
                strip->setSource(track_.strip, source);
                runStart = offset;
            }
            sounding = true;
        }
        if (strip) {
            process(*strip, run, runStart, frames_, sounding);
        }
        finish();
        if (before_) {
            before_->finish();
        }
        return sounded_;
    }

private:
    std::ptrdiff_t size(int channels) const noexcept { return static_cast<std::ptrdiff_t>(frames_) * channels; }
    float* object(ObjectPart part) const noexcept { return runs_ + size(static_cast<int>(part)); }
    std::uint16_t silentChannels(const SourceChannels& source) const noexcept {
        const std::uint16_t silent = track_.channelMuteMask(source.mono ? 1 : source.count);
        return source.mono && silent != 0 ? 3 : silent; // both are the one of the file
    }

    // Keys and fades of the clip.
    void rampClip(const AudioMixdownClip& clip, int channels, qint64 first, int count) noexcept {
        if (!clip.isRamped()) {
            return;
        }
        applyGain(first, channels, count, clip_, [&clip, step = framesPerSample(plan_)](qint64 sample) {
            const auto ramp = [](qint64 inside, qint64 length) {
                return length <= 0 ? 1.0F
                                   : std::clamp(static_cast<float>(inside) / static_cast<float>(length), 0.0F, 1.0F);
            };
            return (clip.volume.isAnimated() ? levelAt(clip.volume, step, sample) : 1.0F) *
                   ramp(sample - clip.startSample, clip.fadeInSamples) *
                   ramp(clip.endSample - sample, clip.fadeOutSamples);
        });
    }

    // The frames [from, to) of the run through the processing and on.
    void process(ChannelStrip& strip, const AudioBusView& run, int from, int to, bool sounding) noexcept {
        const int count = to - from;
        if (count <= 0) {
            return;
        }
        const AudioBusView part{run.data + from, run.channels, run.stride};
        const ChannelStrip::Reduction reduction = strip.process(track_.strip, part, count, sounding, subs_);
        if (peaks_) {
            peaks_->reduction.gate = std::min(peaks_->reduction.gate, reduction.gate);
            peaks_->reduction.compressor = std::min(peaks_->reduction.compressor, reduction.compressor);
        }
        const SourceChannels source = strip.source();
        if (source.mono) {
            interleave({part.data, 1, part.stride}, count, clip_, 2);
            interleave({part.data, 1, part.stride}, count, clip_ + 1, 2);
        } else {
            interleave(part, count, clip_, source.count);
        }
        const qint64 first = timelineSample_ + from;
        if (plan_.lfeChannel >= 0 && std::any_of(subs_, subs_ + count, [](float value) { return value != 0.0F; })) {
            if (const int fading = framesLeaving(from, count); fading > 0) {
                std::copy_n(subs_, fading, before_->subs_);
                fade(subs_, 1, fading, from, true);
                fade(before_->subs_, 1, fading, from, false);
                before_->placeSubs(first, fading, from);
            }
            placeSubs(first, count, from);
        }
        deliver(source, 1.0F, first, count, from);
    }

    // The sub-harmonics of the strip, in subs_.
    void placeSubs(qint64 first, int count, int offset) noexcept {
        if (track_.fader.isAnimated()) {
            applyGain(first, 1, count, subs_, [this](qint64 sample) {
                return levelAt(track_.fader, framesPerSample(plan_), sample);
            });
        }
        addScaled(subs_, 1, track_.level, count, bus_.channel(plan_.lfeChannel) + offset);
        sounded_ = true;
    }

    // Of the `count` frames from `offset` on, those that are still heard as before too.
    int framesLeaving(int offset, int count) const noexcept {
        return before_ ? std::clamp(PlanChange::Frames - work_.change.done - offset, 0, count) : 0;
    }

    void fade(float* samples, int channels, int count, int offset, bool in) const noexcept {
        for (int frame = 0; frame < count; ++frame) {
            const float share = static_cast<float>(work_.change.done + offset + frame) / static_cast<float>(PlanChange::Frames);
            for (int channel = 0; channel < channels; ++channel) {
                samples[frame * channels + channel] *= in ? share : 1.0F - share;
            }
        }
    }

    // place(), and right after a change also to where the track went before.
    void deliver(const SourceChannels& source, float gain, qint64 first, int count, int offset) noexcept {
        if (work_.heard && track_.trackId == work_.heardTrack) {
            const int channels = source.count;
            for (int channel = 0; channel < channels; ++channel) {
                addScaled(clip_ + channel, channels, gain / static_cast<float>(channels), count, work_.heard + offset);
            }
        }
        if (const int fading = framesLeaving(offset, count); fading > 0) {
            std::copy_n(clip_, static_cast<std::ptrdiff_t>(fading) * source.count, before_->clip_);
            fade(clip_, source.count, fading, offset, true);
            fade(before_->clip_, source.count, fading, offset, false);
            before_->place(source, gain, first, fading, offset);
        }
        place(source, gain, first, count, offset);
    }

    // `count` frames in clip_, which begin at `first`, to where the track goes.
    void place(SourceChannels source, float gain, qint64 first, int count, int offset) noexcept {
        sounded_ = true;
        const int channels = source.count;
        if (track_.fader.isAnimated()) {
            applyGain(first, channels, count, clip_, [this, step = framesPerSample(plan_)](qint64 sample) {
                return levelAt(track_.fader, step, sample);
            });
        }
        if (const std::uint16_t silent = silentChannels(source); silent != 0 || peaks_) {
            switchChannels(silent, channels, gain * track_.level, count, clip_, peaks_);
        }
        if (source.isMultichannel() &&
            (track_.mode != AudioTrackMode::Surround || track_.multichannel == MultichannelKind::Object)) {
            foldSource(source, track_.multichannel, count, clip_);
            source = SourceChannels();
        }
        if ((toLfe_ || toRoom_) && !hasSend_) {
            std::fill_n(send_, frames_, 0.0F);
            hasSend_ = true;
        }
        if (const int order = source.isMultichannel() ? source.orderAs(track_.multichannel) : 0) {
            const std::array<float, 2> loudest =
                addField(plan_, track_, order, clip_, gain * track_.level, first, count, bus_, offset);
            peak_ = {std::max(peak_[0], loudest[0]), std::max(peak_[1], loudest[1])};
            if (hasSend_) {
                addScaled(clip_, source.count, gain, count, send_ + offset); // the omni channel
            }
        } else if (source.isMultichannel()) {
            placeBed(source, gain, count, offset);
        } else {
            if (hasSend_) {
                const float half = 0.5F * gain;
                for (int frame = 0; frame < count; ++frame) {
                    send_[offset + frame] += (clip_[frame * 2] + clip_[frame * 2 + 1]) * half;
                }
            }
            if (track_.mode == AudioTrackMode::Stereo) {
                for (int side = 0; side < 2; ++side) {
                    raise(side, addScaled(clip_ + side, 2, gain * track_.sides[static_cast<std::size_t>(side)], count,
                                          bus_.channel(side) + offset));
                }
            } else if (track_.mode == AudioTrackMode::Direct) {
                placeDirect(gain, count, offset);
            } else {
                placeObjects(source.mono, gain * track_.level * track_.distanceGain, count, offset);
            }
        }
    }

    void placeBed(const SourceChannels& source, float gain, int count, int offset) noexcept {
        BedRouter::Gains speakers;
        BedRouter::Gains sides;
        plan_.beds->route(source, speakers);
        BedRouter::forLayout(SpeakerLayout::Stereo).route(source, sides);
        for (std::size_t channel = 0; channel < static_cast<std::size_t>(source.count); ++channel) {
            float loudest = 0.0F;
            for (int target = 0; target < bus_.channels; ++target) {
                const float share = speakers[channel][static_cast<std::size_t>(target)] * gain * track_.level;
                if (share != 0.0F) {
                    loudest = std::max(loudest, addScaled(clip_ + channel, source.count, share, count,
                                                          bus_.channel(target) + offset));
                }
            }
            for (std::size_t side = 0; side < 2; ++side) {
                raise(static_cast<int>(side), sides[channel][side] > 0.0F ? loudest : 0.0F);
            }
            const float share = 0.5F * gain * (sides[channel][0] + sides[channel][1]);
            if (hasSend_ && share != 0.0F) {
                addScaled(clip_ + channel, source.count, share, count, send_ + offset);
            }
        }
    }

    void placeDirect(float gain, int count, int offset) noexcept {
        for (int target = 0; target < bus_.channels; ++target) {
            for (int side = 0; side < 2; ++side) {
                const float share =
                    track_.speakers[static_cast<std::size_t>(side)][static_cast<std::size_t>(target)] * gain;
                if (share != 0.0F) {
                    addScaled(clip_ + side, 2, share, count, bus_.channel(target) + offset);
                }
            }
        }
        if (peaks_) {
            for (int side = 0; side < 2; ++side) {
                float loudest = 0.0F;
                for (int frame = 0; frame < count; ++frame) {
                    loudest = std::max(loudest, std::abs(clip_[frame * 2 + side]));
                }
                raise(side, loudest * gain * track_.level);
            }
        }
    }

    // Both halves at one place are the mean of the channels.
    void placeObjects(bool mono, float level, int count, int offset) noexcept {
        for (int side = 0; side < (mono ? 1 : 2); ++side) {
            const ObjectPart part = mono ? ObjectPart::Centre : side == 0 ? ObjectPart::Left : ObjectPart::Right;
            const float share = mono ? 1.0F : 0.5F;
            bool& has = hasObject_[static_cast<std::size_t>(part)];
            if (!has && !objects_) {
                std::fill_n(object(part), frames_, 0.0F);
            }
            has = true;
            const float loudest = addScaled(clip_ + side, 2, level * share, count, object(part) + offset) / share;
            if (!peaks_) {
                continue;
            }
            std::array<float, 2> sides = track_.meterSides[static_cast<std::size_t>(part)];
            float near = 1.0F;
            if (track_.animated) {
                const SpatialPosition position =
                    track_.spatial.at(static_cast<double>(timelineSample_ + offset) * framesPerSample(plan_));
                sides = meterSidesOf(objectPosition(position, part));
                near = track_.levelByDistance ? position.distanceGain() : 1.0F;
            }
            raise(0, loudest * sides[0] * near);
            raise(1, loudest * sides[1] * near);
        }
    }

    // What the whole track has gathered: objects and sends.
    void finish() noexcept {
        for (int part = 0; part < ObjectParts; ++part) {
            if (!hasObject_[static_cast<std::size_t>(part)]) {
                continue;
            }
            const auto each = static_cast<ObjectPart>(part);
            if (track_.levelByDistance && track_.animated) {
                applyGain(timelineSample_, 1, frames_, object(each), [this, step = framesPerSample(plan_)](qint64 sample) {
                    return track_.spatial.at(static_cast<double>(sample) * step).distanceGain();
                });
            }
            if (!objects_) {
                panObject(plan_, index_, each, object(each), timelineSample_, frames_, bus_);
            }
        }
        const double scale = framesPerSample(plan_);
        const auto timeOf = [scale](qint64 node) { return static_cast<double>(node * SpatialGridSamples) * scale; };
        if (hasSend_ && toLfe_) {
            float* const lfe = bus_.channel(plan_.lfeChannel);
            if (track_.lfeAnimated) {
                addAutomated(send_, timelineSample_, frames_, lfe, [&](qint64 node) {
                    return track_.level * AudioMix::decibelsToGain(track_.lfeSend.at(timeOf(node)));
                });
            } else {
                addScaled(send_, 1, track_.lfeGain, frames_, lfe);
            }
        }
        if (hasSend_ && toRoom_) {
            const auto gainAt = [&](qint64 node) {
                return track_.roomGain * roomShare(track_.spatial.at(timeOf(node)));
            };
            if (track_.roomByDistance && track_.animated) {
                addAutomated(send_, timelineSample_, frames_, work_.room, gainAt);
            } else {
                addScaled(send_, 1, track_.roomByDistance ? gainAt(0) : track_.roomGain, frames_, work_.room);
            }
        }
        if (peaks_) {
            for (std::size_t side = 0; side < 2; ++side) {
                peaks_->sides[side] = std::max(peaks_->sides[side], peak_[side]);
            }
        }
    }

    void raise(int side, float value) noexcept {
        float& peak = peak_[static_cast<std::size_t>(side)];
        peak = std::max(peak, value);
    }

    TrackBlock* before_; // the same track in the plan before, while the change is heard
    const AudioMixPlan& plan_;
    const AudioMixdownTrack& track_;
    std::size_t index_;
    qint64 timelineSample_;
    int frames_;
    const AudioBusView& bus_;
    const MixWork& work_;
    float* objects_;
    AudioTrackPeaks* peaks_;
    // Scratch, each a run of `frames` per channel.
    float* clip_;      // one clip, interleaved
    float* processed_; // the track before its fader, planar
    float* send_;      // to the LFE and the room, mono
    float* subs_;      // of the sub-harmonics to the LFE
    float* runs_;      // objects
    bool toLfe_;
    bool toRoom_;
    bool hasSend_ = false;
    bool sounded_ = false;
    std::array<bool, ObjectParts> hasObject_{};
    std::array<float, 2> peak_{0.0F, 0.0F};
};

} // namespace

bool mixAudioTrack(const AudioMixPlan& plan, std::size_t track, AudioClipReader& reader, qint64 timelineSample,
                   int frames, const AudioBusView& bus, const MixWork& work, float* objects, AudioTrackPeaks* peaks) {
    if (const AudioMixPlan* const from = work.change.from; from && work.change.done < PlanChange::Frames && !objects) {
        const AudioMixdownTrack& now = plan.tracks[track];
        const auto old = std::find_if(from->tracks.begin(), from->tracks.end(),
                                      [&now](const AudioMixdownTrack& each) { return each.trackId == now.trackId; });
        if (old != from->tracks.end() && !old->placesAs(now)) {
            MixWork leaving;
            leaving.scratch = work.change.scratch;
            leaving.room = work.room;
            TrackBlock before(*from, static_cast<std::size_t>(old - from->tracks.begin()), timelineSample, frames, bus,
                              leaving, nullptr, nullptr);
            return TrackBlock(plan, track, timelineSample, frames, bus, work, nullptr, peaks, &before).mix(reader);
        }
    }
    return TrackBlock(plan, track, timelineSample, frames, bus, work, objects, peaks).mix(reader);
}

void mixAudioTracks(const AudioMixPlan& plan, AudioClipReader& reader, qint64 timelineSample, int frames,
                    const AudioBusView& bus, const MixWork& work, AudioTrackPeaks* trackPeaks) {
    if (frames <= 0) {
        return;
    }
    bus.clear(frames);
    // Behind what mixAudioTrack() uses.
    const AudioBusView own{work.scratch + static_cast<std::ptrdiff_t>(frames) * (MixScratchChannels - MaxSpeakers),
                           bus.channels, frames};
    own.clear(frames);
    for (std::size_t track = 0; track < plan.tracks.size(); ++track) {
        if (!mixAudioTrack(plan, track, reader, timelineSample, frames, own, work, nullptr,
                           trackPeaks ? trackPeaks + track : nullptr)) {
            continue;
        }
        if (work.tap) {
            work.tap->take(track, own, timelineSample, frames);
        }
        addBus(own, frames, bus);
        own.clear(frames);
    }
}
