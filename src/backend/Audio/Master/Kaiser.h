#pragma once

#include <algorithm>
#include <cmath>

// Kaiser window at `position` (-1 .. 1, 1 in the middle) for filter design.
inline double kaiser(double position, double beta) noexcept {
    const auto bessel = [](double x) {
        double sum = 1.0;
        double term = 1.0;
        for (int k = 1; k < 30; ++k) {
            term *= (x / (2.0 * k)) * (x / (2.0 * k));
            sum += term;
        }
        return sum;
    };
    return bessel(beta * std::sqrt(std::max(0.0, 1.0 - position * position))) / bessel(beta);
}
