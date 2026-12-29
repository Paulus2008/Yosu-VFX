#include "SpectrumAnalyzer.h"

#include <algorithm>
#include <cmath>

SpectrumAnalyzer::SpectrumAnalyzer()
    : spectrum_(std::make_unique<Fft<Points>::Spectrum>()), other_(std::make_unique<Fft<Points>::Spectrum>()) {
    for (std::size_t index = 0; index < window_.size(); ++index) {
        // With the gain of the window and of a sine's two halves taken out.
        const double turn = 2.0 * 3.14159265358979323846 * static_cast<double>(index) / Points;
        window_[index] = static_cast<float>((1.0 - std::cos(turn)) * 2.0 / Points);
    }
    levels_.fill(FloorDb);
}

void SpectrumAnalyzer::add(const float* samples, int frames) noexcept {
    for (int frame = 0; frame < frames; ++frame) {
        history_[next_] = samples[frame];
        next_ = (next_ + 1) % history_.size();
    }
}

void SpectrumAnalyzer::clear() noexcept {
    history_.fill(0.0F);
    levels_.fill(FloorDb);
}

const std::array<float, SpectrumAnalyzer::Bins>& SpectrumAnalyzer::update(float fallDb) noexcept {
    for (std::size_t index = 0; index < history_.size(); ++index) {
        (*spectrum_)[index] = history_[(next_ + index) % history_.size()] * window_[index];
        (*spectrum_)[index + Points] = 0.0F;
    }
    Fft<Points>::forward(*spectrum_, *other_);
    for (std::size_t bin = 0; bin < levels_.size(); ++bin) {
        const float re = (*spectrum_)[bin];
        const float im = (*spectrum_)[bin + Points];
        const float level = 10.0F * std::log10(std::max(re * re + im * im, 1e-12F));
        levels_[bin] = std::max({level, levels_[bin] - fallDb, FloorDb});
    }
    return levels_;
}
