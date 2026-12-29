#pragma once

#include "backend/Audio/Dsp/Fft.h"

#include <array>
#include <memory>

// The spectrum of a running signal for a display: a Hann window over the last
// 4096 samples, transformed when a picture is wanted. Belongs to one thread.
class SpectrumAnalyzer final {
public:
    static constexpr int Points = 4096;
    static constexpr int Bins = Points / 2;
    static constexpr float FloorDb = -120.0F;

    SpectrumAnalyzer();

    void add(const float* samples, int frames) noexcept;
    void clear() noexcept;
    // Levels in dBFS (a sine at full scale is 0), bin n at n * rate / Points.
    // Rises at once, falls by `fallDb` at most since the last call.
    const std::array<float, Bins>& update(float fallDb) noexcept;

private:
    std::array<float, Points> history_{}; // a ring
    std::size_t next_ = 0;
    std::array<float, Bins> levels_;
    std::array<float, Points> window_;
    std::unique_ptr<Fft<Points>::Spectrum> spectrum_;
    std::unique_ptr<Fft<Points>::Spectrum> other_;
};
