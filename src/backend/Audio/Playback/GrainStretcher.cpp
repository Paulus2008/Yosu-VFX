#include "GrainStretcher.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace {

constexpr double Pi = 3.14159265358979323846;
// The search compares every fourth sample at every second place; the shape
// of a waveform below 6 kHz decides, which is all that is heard as a seam.
constexpr int CompareStep = 4;
constexpr int SlipStep = 2;

} // namespace

void GrainStretcher::configure(int sampleRate) {
    hop_ = std::max(16, sampleRate * GrainMs / 2000);
    search_ = sampleRate * SearchMs / 1000;
    const auto hop = static_cast<std::size_t>(hop_);
    window_.resize(hop * 2);
    for (std::size_t index = 0; index < window_.size(); ++index) {
        window_[index] = static_cast<float>(0.5 - 0.5 * std::cos(Pi * (static_cast<double>(index) + 0.5) / hop_));
    }
    tail_.assign(hop * 2, 0.0F);
    expected_.assign(hop, 0.0F);
    read_.assign((hop * 3 + static_cast<std::size_t>(search_) * 2) * 2, 0.0F);
    continues_ = false;
}

void GrainStretcher::reset() {
    std::fill(tail_.begin(), tail_.end(), 0.0F);
    continues_ = false;
}

// Normalised correlation of each candidate start with the expected waveform.
int GrainStretcher::bestSlip(const float* candidates) const noexcept {
    int best = search_;
    float bestScore = 0.0F;
    for (int slip = 0; slip <= 2 * search_; slip += SlipStep) {
        float product = 0.0F;
        float energy = 1e-9F;
        const float* candidate = candidates + static_cast<std::ptrdiff_t>(slip) * 2;
        for (int index = 0; index < hop_; index += CompareStep) {
            const float mono = candidate[index * 2] + candidate[index * 2 + 1];
            product += mono * expected_[static_cast<std::size_t>(index)];
            energy += mono * mono;
        }
        const float score = product / std::sqrt(energy);
        if (score > bestScore) {
            bestScore = score;
            best = slip;
        }
    }
    return best;
}

void GrainStretcher::process(StereoSource& source, qint64 timelineSample, bool sounding,
                             float* output) noexcept {
    const int length = hop_ * 3 + 2 * search_;
    const bool sounds = sounding && source.read(timelineSample - search_, length, read_.data());
    if (!sounds) {
        std::copy(tail_.begin(), tail_.end(), output);
        reset();
        return;
    }
    const int slip = continues_ ? bestSlip(read_.data()) : search_;
    const float* grain = read_.data() + static_cast<std::ptrdiff_t>(slip) * 2;
    for (int frame = 0; frame < hop_; ++frame) {
        const auto index = static_cast<std::size_t>(frame);
        const auto later = static_cast<std::size_t>(frame + hop_);
        for (std::size_t channel = 0; channel < 2; ++channel) {
            output[index * 2 + channel] =
                tail_[index * 2 + channel] + grain[index * 2 + channel] * window_[index];
            tail_[index * 2 + channel] = grain[later * 2 + channel] * window_[later];
        }
        expected_[index] = grain[later * 2] + grain[later * 2 + 1];
    }
    continues_ = true;
}
