#include "OfflineMix.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace {

// Tracks that make no sound are not decoded: without clips there is nothing
// to read and nothing to check.
AudioMixPlan audiblePlan(AudioMixPlan plan) {
    std::vector<AudioMixdownClip> clips;
    std::vector<AudioMixdownTrack> tracks;
    for (AudioMixdownTrack& track : plan.tracks) {
        if (track.level == 0.0F) {
            continue;
        }
        const auto first = plan.clips.begin() + static_cast<std::ptrdiff_t>(track.firstClip);
        track.firstClip = clips.size();
        std::move(first, first + static_cast<std::ptrdiff_t>(track.clipCount),
                  std::back_inserter(clips));
        tracks.push_back(std::move(track));
    }
    plan.clips = std::move(clips);
    plan.tracks = std::move(tracks);
    return plan;
}

} // namespace

OfflineMix::Line::Line(int channels, int latency)
    : samples(static_cast<std::size_t>(channels) * BlockFrames),
      view{samples.data(), channels, BlockFrames},
      delay(channels, latency, BlockFrames) {
    delay.setDelay(latency);
}

OfflineMix::OfflineMix(AudioMixPlan plan, SpeakerLayout output, Form form)
    : plan_(audiblePlan(std::move(plan))),
      output_(output == plan_.layout || form == Form::Objects ? plan_.layout : SpeakerLayout::Stereo),
      form_(form),
      reader_(plan_.clips, plan_.sampleRate),
      sum_(speakerCount(plan_.layout), MasterLimiter::latencyFor(plan_.sampleRate)),
      track_(static_cast<std::size_t>(speakerCount(plan_.layout)) * BlockFrames),
      trackRoom_(BlockFrames),
      room_(BlockFrames),
      objectRuns_(form == Form::Objects ? static_cast<std::size_t>(ObjectParts) * BlockFrames : 0),
      scratch_(static_cast<std::size_t>(MixScratchChannels) * BlockFrames) {
    limiter_.configure(plan_.sampleRate);
    meter_.configure(output_, plan_.sampleRate);
    for (const AudioMixdownTrack& track : plan_.tracks) {
        strips_.push_back(track.strip.isOff() ? nullptr : std::make_unique<ChannelStrip>());
        stripOfTrack_.push_back(strips_.back().get());
    }
    if (!plan_.sendsToRoom()) {
        plan_.room.reset();
    } else if (!plan_.room) {
        plan_.room = std::make_shared<const RoomFilters>(
            makeRoomResponse(plan_.roomSettings, plan_.layout, plan_.sampleRate));
    }
}

bool OfflineMix::checkSources(QString* error) {
    if (!reader_.checkSources(error)) {
        return false;
    }
    objects_.clear();
    for (std::size_t index = 0; form_ == Form::Objects && index < plan_.tracks.size(); ++index) {
        const AudioMixdownTrack& track = plan_.tracks[index];
        if (track.mode != AudioTrackMode::Surround) {
            continue;
        }
        bool mono = false;
        bool stereo = false;
        for (std::size_t clip = track.firstClip; clip < track.firstClip + track.clipCount; ++clip) {
            const SourceChannels& source = reader_.channels(clip);
            mono = mono || source.mono;
            stereo = stereo || (!source.mono && (!source.isMultichannel() || track.multichannel == MultichannelKind::Object));
        }
        if (mono) {
            objects_.push_back({index, ObjectPart::Centre});
        }
        if (stereo) {
            objects_.push_back({index, ObjectPart::Left});
            objects_.push_back({index, ObjectPart::Right});
        }
    }
    return true;
}

void OfflineMix::restart(qint64 timelineSample, bool stems) {
    limiter_.reset();
    meter_.reset();
    const int late = limiter_.latency();
    const auto clear = [&](Line& line) {
        line.crossover.configure(plan_.lfeCutoffHz, plan_.sampleRate);
        line.crossover.reset();
        line.eq.reset(plan_.eq);
        if (line.reverb) {
            line.reverb->reset();
        }
        line.band.configure(plan_.limiterCeiling > 0.0F, plan_.sampleRate);
        line.band.reset();
        line.delay.reset();
    };
    const auto giveRoom = [this](Line& line) {
        if (plan_.room && !line.reverb) {
            line.reverb = std::make_unique<ConvolutionReverb>(plan_.sampleRate);
        }
    };
    for (const std::unique_ptr<ChannelStrip>& strip : strips_) {
        if (strip) {
            *strip = ChannelStrip();
        }
    }
    if (form_ == Form::Mix) {
        giveRoom(sum_);
    }
    clear(sum_);
    stems_.clear();
    bed_.clear();
    const int channels = speakerCount(plan_.layout);
    if (stems) {
        for (std::size_t track = 0; track < plan_.tracks.size(); ++track) {
            stems_.emplace_back(channels, late);
            if (plan_.tracks[track].roomGain > 0.0F) {
                giveRoom(stems_.back());
            }
            clear(stems_.back());
        }
    }
    if (form_ == Form::Objects) {
        bed_.emplace_back(channels, late);
        giveRoom(bed_.back());
        clear(bed_.back());
        for (std::size_t object = 0; object < objects_.size(); ++object) {
            bed_.emplace_back(1, late);
            clear(bed_.back());
        }
    }
    // What the filter and the limiter look ahead: the output of this block belongs before
    // the start and is dropped.
    const int ahead = latency();
    mix(timelineSample, ahead, stems);
    const float* gain = limiter_.detect(sum_.view, ahead, plan_.limiterCeiling);
    sum_.delay.process(sum_.view, ahead, gain);
    for (std::vector<Line>* lines : {&stems_, &bed_}) {
        for (Line& line : *lines) {
            line.delay.process(line.view, ahead, gain);
        }
    }
}

void OfflineMix::mix(qint64 timelineSample, int frames, bool stems) {
    sum_.view = {sum_.samples.data(), speakerCount(plan_.layout), BlockFrames};
    sum_.view.clear(frames);
    for (Line& line : bed_) {
        line.view.clear(frames);
    }
    const AudioBusView bus{track_.data(), speakerCount(plan_.layout), BlockFrames};
    const auto filterLfe = [&](Line& line, int lfeChannel) {
        line.crossover.process(line.view, lfeChannel, frames);
    };
    const auto addRoom = [&](Line& line, const std::vector<float>& sent) {
        if (line.reverb) {
            line.reverb->process(*plan_.room, sent.data(), frames, line.view);
        }
    };
    MixWork work;
    work.scratch = scratch_.data();
    work.strips = stripOfTrack_.data();
    work.room = plan_.room ? trackRoom_.data() : nullptr;
    std::fill_n(room_.data(), frames, 0.0F);
    std::size_t object = 0; // next of objects_
    for (std::size_t track = 0; track < plan_.tracks.size(); ++track) {
        bus.clear(frames);
        std::fill_n(trackRoom_.data(), frames, 0.0F);
        const bool objects = form_ == Form::Objects;
        mixAudioTrack(plan_, track, reader_, timelineSample, frames, bus, work, objects ? objectRuns_.data() : nullptr);
        for (std::size_t frame = 0; plan_.room && frame < static_cast<std::size_t>(frames); ++frame) {
            room_[frame] += trackRoom_[frame];
        }
        if (objects) {
            addBus(bus, frames, bed_.front().view);
            for (; object < objects_.size() && objects_[object].track == track; ++object) {
                Line& line = bed_[1 + object];
                const auto part = static_cast<std::ptrdiff_t>(objects_[object].part);
                std::copy_n(objectRuns_.data() + part * frames, frames, line.view.data);
                // Filtered first, then placed, as who plays the file does.
                filterLfe(line, -1);
                panObject(plan_, track, objects_[object].part, line.view.data, timelineSample,
                          frames, sum_.view);
            }
            continue;
        }
        addBus(bus, frames, sum_.view);
        if (stems) {
            Line& stem = stems_[track];
            stem.view = {stem.samples.data(), bus.channels, BlockFrames};
            std::copy(track_.begin(), track_.end(), stem.samples.begin());
            addRoom(stem, trackRoom_);
            filterLfe(stem, plan_.lfeChannel);
        }
    }
    if (form_ == Form::Objects) {
        addRoom(bed_.front(), room_);
        filterLfe(bed_.front(), plan_.lfeChannel);
        addBus(bed_.front().view, frames, sum_.view);
    } else {
        addRoom(sum_, room_);
        filterLfe(sum_, plan_.lfeChannel);
    }
    // From here on the lines have the channels that are written.
    if (output_ != plan_.layout) {
        foldToStereo(sum_.view, plan_.layout, frames);
        for (Line& line : stems_) {
            foldToStereo(line.view, plan_.layout, frames);
        }
    }
    const auto master = [&](Line& line) {
        line.eq.process(plan_.eq, line.view, frames);
        for (int channel = 0; trim_ != 1.0F && channel < line.view.channels; ++channel) {
            float* const samples = line.view.channel(channel);
            std::transform(samples, samples + frames, samples, [this](float value) { return value * trim_; });
        }
        line.band.process(line.view, frames);
    };
    master(sum_);
    for (std::vector<Line>* lines : {&stems_, &bed_}) {
        for (Line& line : *lines) {
            master(line);
        }
    }
    reader_.releaseBefore(timelineSample + frames);
}

bool OfflineMix::render(qint64 timelineSample, int frames, float* interleaved,
                        const StemSink& stems) {
    if (timelineSample != next_ || (stems && stems_.size() != plan_.tracks.size())) {
        restart(timelineSample, stems != nullptr);
    }
    next_ = timelineSample + frames;
    mix(timelineSample + latency(), frames, stems != nullptr);
    const float* gain = limiter_.detect(sum_.view, frames, plan_.limiterCeiling);
    sum_.delay.process(sum_.view, frames, gain);
    meter_.process(sum_.view, frames);
    if (form_ == Form::Mix) {
        interleave(sum_.view, frames, interleaved, sum_.view.channels);
    }
    int channel = 0;
    for (Line& line : bed_) {
        line.delay.process(line.view, frames, gain);
        interleave(line.view, frames, interleaved + channel, outputChannels());
        channel += line.view.channels;
    }
    if (stems) {
        stemSamples_.resize(static_cast<std::size_t>(BlockFrames) *
                            static_cast<std::size_t>(sum_.view.channels));
        for (std::size_t track = 0; track < stems_.size(); ++track) {
            Line& line = stems_[track];
            line.delay.process(line.view, frames, gain);
            interleave(line.view, frames, stemSamples_.data(), line.view.channels);
            stems(track, stemSamples_.data());
        }
    }
    return reader_.error().isEmpty();
}
