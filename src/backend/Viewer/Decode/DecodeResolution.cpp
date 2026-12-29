#include "DecodeResolution.h"

#include <algorithm>

double DecodeLoad::share() const noexcept {
    return std::max(static_cast<double>(pixels) / static_cast<double>(4 * Pixels8K), memory);
}

void FramePace::shown(std::int64_t nowNs, std::int64_t frameNs) noexcept {
    if (frameNs != frameNs_) {
        reset();
        frameNs_ = frameNs;
    }
    times_[count_++ % times_.size()] = nowNs;
}

double FramePace::share() const noexcept {
    if (count_ <= static_cast<std::uint32_t>(Frames) || frameNs_ <= 0) {
        return 0.0;
    }
    std::int64_t sum = 0;
    std::int64_t longest = 0;
    std::int64_t second = 0;
    for (std::uint32_t next = count_ - Frames; next < count_; ++next) {
        const std::int64_t time = times_[next % times_.size()] - times_[(next - 1) % times_.size()];
        sum += time;
        second = std::max(second, std::min(longest, time));
        longest = std::max(longest, time);
    }
    return static_cast<double>(sum - longest - second) / static_cast<double>(frameNs_ * (Frames - 2));
}

void AdaptiveResolution::setPolicy(DecodeResolutionPolicy policy) noexcept {
    *this = AdaptiveResolution();
    policy_ = policy;
}

DecodeResolutionPolicy AdaptiveResolution::next(const DecodeLoad& load) noexcept {
    if (policy_.testFlag(DecodeResolution::HoldFullOnPause) && !load.playing) {
        setPolicy(policy_); // the next playback starts from here
        return DecodeResolution::ForceFull;
    }
    if (!policy_.testFlag(DecodeResolution::Auto)) {
        return forcedResolution(decodeScale(policy_));
    }
    scale_ = load.magnified ? 1 : step(load);
    return forcedResolution(scale_);
}

int AdaptiveResolution::step(const DecodeLoad& load) noexcept {
    const bool late = load.frameTime > HalfAboveFrameTime;
    int wanted = 1;
    if (load.share() > QuarterAbove) {
        wanted = 4;
    } else if (load.pixels > 2 * DecodeLoad::Pixels8K || load.streams4K > HalfAbove4K ||
               load.memory > HalfAboveMemory) {
        wanted = 2;
    }
    if (late) { // how much smaller helps is not known: one step at a time
        wanted = std::max(wanted, std::min(4, scale_ * 2));
    }
    sinceUp_ = std::min(sinceUp_ + 1, MaximumCalmFrames);
    if (wanted > scale_) {
        if (sinceUp_ < MaximumCalmFrames) {
            needed_ = std::min(needed_ * 2, MaximumCalmFrames);
        }
        calm_ = 0;
        return wanted;
    }
    // Until pictures of this size were seen to be in time, nothing is calm.
    const bool calm = load.frameTime > 0.0 && !late && wanted < scale_ && load.share() < UpBelow;
    calm_ = calm ? calm_ + 1 : 0;
    if (calm_ < needed_) {
        return scale_;
    }
    calm_ = 0;
    sinceUp_ = 0;
    return scale_ / 2;
}
