#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>

// The Fourier transform of the audio engine: complex, `Points` a power of two,
// single precision. Data is planar: `Points` real parts, then as many imaginary
// ones. Stockham's form has sorted output and inner loops without a stride, so
// the compiler vectorises them. No allocation.
template <int Points>
class Fft final {
    static_assert(Points >= 4 && (Points & (Points - 1)) == 0);

public:
    static constexpr int Half = Points / 2;
    using Spectrum = std::array<float, static_cast<std::size_t>(2 * Points)>;

    // In place; `other` is room to work in.
    static void forward(Spectrum& data, Spectrum& other) noexcept {
        float* from = data.data();
        float* to = other.data();
        for (int groups = Half, run = 1; groups >= 1; groups /= 2, run *= 2) {
            for (int group = 0; group < groups; ++group) {
                const float wr = turns.re[static_cast<std::size_t>(group * run)];
                const float wi = turns.im[static_cast<std::size_t>(group * run)];
                const float* ar = from + group * run;
                const float* br = ar + Half;
                const float* ai = ar + Points;
                const float* bi = br + Points;
                float* sr = to + 2 * group * run;
                float* dr = sr + run;
                float* si = sr + Points;
                float* di = dr + Points;
                for (int index = 0; index < run; ++index) {
                    const float re = ar[index] - br[index];
                    const float im = ai[index] - bi[index];
                    sr[index] = ar[index] + br[index];
                    si[index] = ai[index] + bi[index];
                    dr[index] = re * wr - im * wi;
                    di[index] = re * wi + im * wr;
                }
            }
            std::swap(from, to);
        }
        if (from != data.data()) {
            std::copy_n(from, 2 * Points, data.data());
        }
    }
    // Without the factor 1 / Points: forward, of the conjugate.
    static void inverse(Spectrum& data, Spectrum& other) noexcept {
        const auto conjugate = [&data] {
            for (std::size_t index = static_cast<std::size_t>(Points); index < data.size(); ++index) {
                data[index] = -data[index];
            }
        };
        conjugate();
        forward(data, other);
        conjugate();
    }

private:
    struct Turns {
        std::array<float, static_cast<std::size_t>(Half)> re{};
        std::array<float, static_cast<std::size_t>(Half)> im{};
        Turns() {
            for (int index = 0; index < Half; ++index) {
                const double angle = -2.0 * 3.14159265358979323846 * index / Points;
                re[static_cast<std::size_t>(index)] = static_cast<float>(std::cos(angle));
                im[static_cast<std::size_t>(index)] = static_cast<float>(std::sin(angle));
            }
        }
    };
    inline static const Turns turns;
};
