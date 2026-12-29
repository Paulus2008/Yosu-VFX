#pragma once

#include <array>

// From the gain every frame needs to a gain that moves without a step: the
// smallest value of a window, a release, and a mean over the look-ahead under
// a Hann window, which leaves no edges in the gain that could be heard as
// overtones. The mean of values that are all at or below what a peak needs is at or
// below it too, so no peak is missed. No allocation.
class GainEnvelope final {
public:
    static constexpr int MaximumWindow = 511;

    // The gain is down `lookahead` frames after a peak came in and stays
    // down for the rest of `window` (> lookahead). `releaseSeconds` is the
    // time constant after dense material; after a single peak the gain comes
    // back up to three times as fast.
    void configure(int lookahead, int window, double releaseSeconds, int sampleRate) noexcept;
    void reset() noexcept;
    float next(float required) noexcept;
    // next(1) returns 1 and changes nothing that matters.
    bool isIdle() const noexcept {
        return openFrames_ == lookahead_ && usual_ >= 1.0F &&
               (head_ == tail_ || gain_[head_ & (RingFrames - 1)] >= 1.0F);
    }

private:
    static constexpr int RingFrames = MaximumWindow + 1; // power of two

    int lookahead_ = 1;
    int window_ = 2;
    float release_ = 0.0F;
    float density_ = 0.0F;
    // Smallest value of the window: a queue of falling candidates (value and
    // the frame it leaves the window).
    std::array<float, RingFrames> gain_{};
    std::array<long long, RingFrames> end_{};
    unsigned head_ = 0;
    unsigned tail_ = 0;
    long long frame_ = 0;
    std::array<float, MaximumWindow> weights_{}; // of the mean, `lookahead_` of them
    std::array<float, 2 * RingFrames> envelope_{}; // twice, so that a window is one run
    float now_ = 1.0F;
    float usual_ = 1.0F; // slow mean of the gain: how dense the peaks are
    int openFrames_ = 0; // frames in a row with envelope 1
};
