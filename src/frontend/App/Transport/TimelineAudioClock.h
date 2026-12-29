#pragma once

#include "App/Timeline/PlaybackClock.h"
#include "backend/Audio/Playback/AudioMixer.h"

#include <vector>

// Makes the timeline audio mixer the playback master clock: the playhead
// follows the samples the audio device has played.
class TimelineAudioClock final : public PlaybackClock {
public:
    explicit TimelineAudioClock(AudioMixer* mixer) : mixer_(mixer) {
        mixer_->setFrameRate(FrameRate(24, 1));
    }

    void setFrameRate(const FrameRate& rate) override { mixer_->setFrameRate(rate); }

    void prepare(const std::vector<TimelineClip>& audioClips) override {
        std::vector<AudioMixerClip> schedule;
        schedule.reserve(audioClips.size());
        for (const TimelineClip& clip : audioClips) {
            AudioMixerClip mixerClip;
            mixerClip.id = clip.id;
            mixerClip.sourcePath = QString::fromStdString(clip.sourcePath);
            mixerClip.startFrame = clip.startFrame;
            mixerClip.durationFrames = clip.durationFrames;
            mixerClip.sourceStartFrame = clip.sourceStartFrame;
            mixerClip.volume = clip.volume();
            mixerClip.fadeInFrames = clip.fadeInFrames;
            mixerClip.fadeOutFrames = clip.fadeOutFrames;
            mixerClip.trackId = clip.trackId;
            mixerClip.sourceStream = clip.audioStream;
            schedule.push_back(std::move(mixerClip));
        }
        mixer_->setClips(std::move(schedule));
    }
    void start(qint64 timelinePositionUs, double speed) override { mixer_->start(timelinePositionUs, speed); }
    void scrub(qint64 timelinePositionUs) override { mixer_->scrub(timelinePositionUs); }
    void stop() override { mixer_->stop(); }
    qint64 positionUs() override { return mixer_->positionUs(); }
    bool isAudioMaster() const override { return mixer_->isAudioMaster(); }

private:
    AudioMixer* mixer_ = nullptr;
};
