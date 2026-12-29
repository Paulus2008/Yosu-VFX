#include "TruePeak.h"

#include "Kaiser.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr int Taps = TruePeakDetector::Taps;

// The points between two samples: sinc under a Kaiser window. (The points on
// the samples are the samples.)
struct Interpolation {
    static constexpr int Oversampling = 8;
    // The table of the standard; its other two phases are these mirrored.
    static constexpr int StandardTaps = 12;
    static constexpr float Standard[2][StandardTaps] = {
        {0.0017089843750F, 0.0109863281250F, -0.0196533203125F, 0.0332031250000F, -0.0594482421875F,
         0.1373291015625F, 0.9721679687500F, -0.1022949218750F, 0.0476074218750F, -0.0266113281250F,
         0.0148925781250F, -0.0083007812500F},
        {-0.0291748046875F, 0.0292968750000F, -0.0517578125000F, 0.0891113281250F, -0.1665039062500F,
         0.4650878906250F, 0.7797851562500F, -0.2003173828125F, 0.1015625000000F, -0.0582275390625F,
         0.0330810546875F, -0.0189208984375F}};
    std::array<std::array<float, Taps>, Oversampling - 1> phases{};
    // No interpolated value is larger than the largest sample times this.
    float bound = 1.0F;

    Interpolation() {
        constexpr double Pi = 3.14159265358979323846;
        constexpr double Beta = 5.0;
        for (std::size_t phase = 0; phase < phases.size(); ++phase) {
            for (int tap = 0; tap < Taps; ++tap) {
                const double t = tap - Taps / 2 + static_cast<double>(phase + 1) / Oversampling;
                phases[phase][static_cast<std::size_t>(tap)] =
                    static_cast<float>(std::sin(Pi * t) / (Pi * t) * kaiser(t / (Taps / 2), Beta));
            }
            float sum = 0.0F;
            for (const float weight : phases[phase]) {
                sum += std::abs(weight);
            }
            bound = std::max(bound, sum * 1.0001F);
        }
        for (const auto& phase : Standard) {
            float sum = 0.0F;
            for (const float weight : phase) {
                sum += std::abs(weight);
            }
            bound = std::max(bound, sum * 1.0001F);
        }
    }
};
const Interpolation interpolation;

// Raises peaks[n] to |sum of weights[tap] * newest[n - tap]|. Tap by tap over
// the whole block: plain loops the compiler turns into vector code.
template<bool Mirrored = false>
void raise(const float* newest, const float* weights, int taps, int frames, float* peaks) noexcept {
    std::array<float, TruePeakDetector::MaximumFrames> sum;
    std::fill_n(sum.begin(), frames, 0.0F);
    for (int tap = 0; tap < taps; ++tap) {
        const float weight = weights[Mirrored ? taps - 1 - tap : tap];
        const float* const from = newest - tap;
        for (int frame = 0; frame < frames; ++frame) {
            sum[static_cast<std::size_t>(frame)] += weight * from[frame];
        }
    }
    for (int frame = 0; frame < frames; ++frame) {
        peaks[frame] = std::max(peaks[frame], std::abs(sum[static_cast<std::size_t>(frame)]));
    }
}

} // namespace

void TruePeakDetector::process(int channel, const float* samples, int frames,
                               float* peaks, float ignoreBelow) noexcept {
    std::array<float, Taps - 1>& history = history_[static_cast<std::size_t>(channel)];
    std::array<float, MaximumFrames + Taps - 1> line; // oldest first
    std::copy(history.begin(), history.end(), line.begin());
    std::copy_n(samples, frames, line.begin() + history.size());
    std::copy_n(line.begin() + frames, history.size(), history.begin());
    // The points on the samples.
    const float* centre = line.data() + (Taps - 1 - Delay);
    for (int frame = 0; frame < frames; ++frame) {
        peaks[frame] = std::max(peaks[frame], std::abs(centre[frame]));
    }
    float largest = 0.0F;
    for (int frame = 0; frame < frames + Taps - 1; ++frame) {
        largest = std::max(largest, std::abs(line[static_cast<std::size_t>(frame)]));
    }
    if (largest * interpolation.bound <= ignoreBelow) {
        return;
    }
    const float* const newest = line.data() + (Taps - 1);
    for (const auto& phase : interpolation.phases) {
        raise(newest, phase.data(), Taps, frames, peaks);
    }
    constexpr int First = (Taps - Interpolation::StandardTaps) / 2; // around the same frame
    for (const auto& phase : Interpolation::Standard) {
        raise<false>(newest - First, phase, Interpolation::StandardTaps, frames, peaks);
        raise<true>(newest - First, phase, Interpolation::StandardTaps, frames, peaks);
    }
}
