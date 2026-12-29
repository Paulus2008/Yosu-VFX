#include "GainEnvelope.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr double DensitySeconds = 0.2;
constexpr float FasterRelease = 2.0F; // added to 1 after a single peak

float perFrame(double seconds, int sampleRate) noexcept {
    return static_cast<float>(1.0 - std::exp(-1.0 / (seconds * sampleRate)));
}

// Eight sums side by side: one vector for the compiler.
float weightedMean(const float* values, const float* weights, int count) noexcept {
    std::array<float, 8> sums{};
    int at = 0;
    for (; at + 8 <= count; at += 8) {
        for (int lane = 0; lane < 8; ++lane) {
            sums[static_cast<std::size_t>(lane)] += values[at + lane] * weights[at + lane];
        }
    }
    float sum = 0.0F;
    for (; at < count; ++at) {
        sum += values[at] * weights[at];
    }
    for (const float lane : sums) {
        sum += lane;
    }
    return sum;
}

} // namespace

void GainEnvelope::configure(int lookahead, int window, double releaseSeconds,
                             int sampleRate) noexcept {
    lookahead_ = lookahead;
    window_ = std::min(window, MaximumWindow);
    release_ = perFrame(releaseSeconds, sampleRate);
    density_ = perFrame(DensitySeconds, sampleRate);
    for (int at = 0; at < lookahead; ++at) {
        weights_[static_cast<std::size_t>(at)] = static_cast<float>(
            (1.0 - std::cos(2.0 * 3.14159265358979323846 * (at + 1) / (lookahead + 1))) / (lookahead + 1));
    }
    reset();
}

void GainEnvelope::reset() noexcept {
    head_ = tail_ = 0;
    frame_ = 0;
    envelope_.fill(1.0F);
    now_ = 1.0F;
    usual_ = 1.0F;
    openFrames_ = lookahead_;
}

float GainEnvelope::next(float required) noexcept {
    constexpr unsigned Mask = RingFrames - 1;
    while (head_ != tail_ && gain_[(tail_ - 1) & Mask] >= required) {
        --tail_;
    }
    gain_[tail_ & Mask] = required;
    end_[tail_ & Mask] = frame_ + window_;
    ++tail_;
    while (end_[head_ & Mask] <= frame_) {
        ++head_;
    }
    const float held = gain_[head_ & Mask];
    // How much of the present reduction is unusual for this material.
    const float single = now_ < 1.0F ? std::max(0.0F, usual_ - now_) / (1.0F - now_) : 0.0F;
    const float released = now_ + (1.0F - now_) * release_ * (1.0F + FasterRelease * single);
    now_ = std::min(held, released > 0.999F ? 1.0F : released);
    usual_ += (now_ - usual_) * density_;
    if (usual_ > 0.999F && now_ >= 1.0F) {
        usual_ = 1.0F;
    }

    const unsigned at = static_cast<unsigned>(frame_) & Mask;
    envelope_[at] = envelope_[at + RingFrames] = now_;
    ++frame_;
    openFrames_ = now_ >= 1.0F ? std::min(openFrames_ + 1, lookahead_) : 0;
    if (openFrames_ == lookahead_) {
        return 1.0F; // exactly, no rounding left over
    }
    const float* const newest = envelope_.data() + at + RingFrames;
    return std::min(1.0F, weightedMean(newest - (lookahead_ - 1), weights_.data(), lookahead_));
}
