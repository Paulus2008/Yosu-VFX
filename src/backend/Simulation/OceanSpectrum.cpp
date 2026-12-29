#include "OceanSpectrum.h"

#include "SimulationParameters.h"

#include "backend/Concurrency/Parallel.h"

#include <algorithm>
#include <cmath>
#include <complex>

namespace {

constexpr double Pi = 3.14159265358979323846;
constexpr double Gravity = 9.81;
constexpr double Smaller = 0.16180339887; // of the next square: no common multiple
constexpr double Fewest = 6.0;            // times the longest wave of a square fits into it

double at(const std::vector<float>& values, int index) { return static_cast<double>(values[static_cast<std::size_t>(index)]); }

// Even, 0 to 1, the same everywhere.
double evenOf(std::uint32_t seed, std::uint32_t i) {
    std::uint64_t x = (static_cast<std::uint64_t>(seed) << 32 | i) + 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return (static_cast<double>((x ^ (x >> 31)) >> 12) + 0.5) / 4503599627370496.0;
}

struct Wind {
    double speed, peak, energy, towards;

    explicit Wind(const std::vector<float>& v)
        : speed(std::max(at(v, OceanValues::WindSpeed), 0.1)), peak(0.0), energy(0.0), towards(at(v, OceanValues::Direction) * Pi / 180.0) {
        const double fetch = std::max(at(v, OceanValues::Fetch), 0.01) * 1000.0;
        // No sea is older than fully developed (Pierson and Moskowitz).
        peak = std::max(22.0 * std::cbrt(Gravity * Gravity / (speed * fetch)), 0.855 * Gravity / speed);
        energy = 0.076 * std::pow(speed * speed / (fetch * Gravity), 0.22);
    }
    // m^2 s of waves that go round with `omega`.
    double of(double omega) const {
        const double width = omega <= peak ? 0.07 : 0.09;
        const double off = (omega - peak) / (width * peak);
        return energy * Gravity * Gravity / std::pow(omega, 5.0) * std::exp(-1.25 * std::pow(peak / omega, 4.0)) * std::pow(3.3, std::exp(-0.5 * off * off));
    }
    // The share of them that goes `angle` off the wind, 1 / rad.
    double spread(double omega, double angle, double swell) const {
        const double ratio = omega / peak;
        const double s = (ratio <= 1.0 ? 6.97 * std::pow(ratio, 4.06) : 9.77 * std::pow(ratio, -2.33 - 1.45 * (speed * peak / Gravity - 1.17))) + 16.0 * swell * std::tanh(1.0 / ratio);
        const double whole = std::exp((2.0 * s - 1.0) * std::log(2.0) + 2.0 * std::lgamma(s + 1.0) - std::lgamma(2.0 * s + 1.0)) / Pi;
        return whole * std::pow(std::abs(std::cos(0.5 * angle)), 2.0 * s);
    }
};

} // namespace

OceanSpectrum OceanSpectrum::of(const std::vector<float>& values) {
    OceanSpectrum out;
    out.size = OceanWaveCounts[std::clamp(static_cast<int>(std::lround(at(values, OceanValues::Waves))), 0, static_cast<int>(std::size(OceanWaveCounts)) - 1)];
    const Wind wind(values);
    const double swell = std::clamp(at(values, OceanValues::Swell), 0.0, 1.0);
    const auto seed = static_cast<std::uint32_t>(std::max(at(values, OceanValues::Seed), 0.0));
    const std::int32_t n = out.size;
    const std::size_t count = static_cast<std::size_t>(n) * static_cast<std::size_t>(n);
    out.waves.assign(count * 4 * Squares, 0.0F);
    double length = std::max(at(values, OceanValues::Patch), 1.0);
    double all = 0.0;
    for (int square = 0; square < Squares; ++square, length *= Smaller) {
        const double apart = 2.0 * Pi / length;
        const double least = square == 0 ? 0.0 : Fewest * apart;
        const double most = square + 1 < Squares ? Fewest * apart / Smaller : 0.5 * n * apart;
        std::vector<std::complex<double>> heights(count);
        std::vector<double> energies(static_cast<std::size_t>(n));
        std::vector<double> lengths(static_cast<std::size_t>(n));
        parallelFor(n, [&](int begin, int end) {
            for (int z = begin; z < end; ++z) {
                for (int x = 0; x < n; ++x) {
                    const double kx = (x < n / 2 ? x : x - n) * apart;
                    const double kz = (z < n / 2 ? z : z - n) * apart;
                    const double k = std::hypot(kx, kz);
                    if (k <= 0.0 || k < least || k >= most || x == n / 2 || z == n / 2) {
                        continue;
                    }
                    const double omega = std::sqrt(Gravity * k);
                    // Of a wave number: d omega / d k = omega / 2 k.
                    const double energy = wind.of(omega) * wind.spread(omega, std::atan2(kz, kx) - wind.towards, swell) * 0.5 * omega / (k * k) * apart * apart;
                    const auto cell = static_cast<std::uint32_t>(square * n * n + z * n + x) * 2;
                    const double size = std::sqrt(-2.0 * std::log(evenOf(seed, cell)));
                    const double turn = 2.0 * Pi * evenOf(seed, cell + 1);
                    const std::size_t row = static_cast<std::size_t>(z);
                    heights[row * static_cast<std::size_t>(n) + static_cast<std::size_t>(x)] = std::polar(size * std::sqrt(energy * 0.25), turn);
                    energies[row] += energy;
                    lengths[row] += energy * k;
                }
            }
        });
        double energy = 0.0;
        double sum = 0.0;
        for (std::size_t row = 0; row < energies.size(); ++row) {
            energy += energies[row];
            sum += lengths[row];
        }
        out.squares[static_cast<std::size_t>(square)] = {static_cast<float>(length), static_cast<float>(energy > 0.0 ? sum / energy : Fewest * apart)};
        all += energy;
        float* to = out.waves.data() + static_cast<std::size_t>(square) * count * 4;
        for (int z = 0; z < n; ++z) {
            for (int x = 0; x < n; ++x, to += 4) {
                const std::complex<double> one = heights[static_cast<std::size_t>(z * n + x)];
                const std::complex<double> other = heights[static_cast<std::size_t>((n - z) % n * n + (n - x) % n)];
                to[0] = static_cast<float>(one.real());
                to[1] = static_cast<float>(one.imag());
                to[2] = static_cast<float>(other.real());
                to[3] = static_cast<float>(-other.imag());
            }
        }
    }
    out.height = static_cast<float>(4.0 * std::sqrt(all));
    out.fastest = static_cast<float>(4.0 * std::sqrt(all) * wind.peak);
    return out;
}
