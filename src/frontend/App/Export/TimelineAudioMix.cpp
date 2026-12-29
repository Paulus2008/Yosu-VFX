#include "TimelineAudioMix.h"

#include <utility>

AudioMixPlan timelineAudioMix(const TimelineModel& timeline, const AudioMix& mix,
                              const FrameRate& frameRate, int sampleRate) {
    std::vector<AudioMixdownClip> audio;
    for (const TimelineClip& clip : timeline.clips()) {
        if (clip.disabled || timeline.isVideoClip(clip)) {
            continue;
        }
        audio.push_back(AudioMixdownClip::fromFrames(
            QString::fromStdString(clip.sourcePath), clip.startFrame, clip.durationFrames,
            clip.sourceStartFrame, frameRate, sampleRate));
        audio.back().setLevel(clip.volume(), clip.fadeInFrames, clip.fadeOutFrames, frameRate, sampleRate);
        audio.back().trackId = clip.trackId;
        audio.back().sourceStream = clip.audioStream;
    }
    return AudioMixPlan::build(std::move(audio), mix, frameRate, sampleRate);
}
