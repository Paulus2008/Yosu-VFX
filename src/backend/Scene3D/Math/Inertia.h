#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// How something heavy turns: it follows an angle as if a spring drew it there. It starts late,
// swings past and settles. A pure function of the angles wanted so far, so any frame can be
// asked for alone.
struct Inertia {
    double swing = 0.0;  // seconds of one swing to and fro; 0: no weight
    double settle = 0.4; // below 1 it swings past, from 1 on it creeps there

    // Frames back after which nothing is felt any more (less than a thousandth).
    std::int64_t memory(double framesPerSecond) const {
        const double slowest = settle <= 1.0 ? settle : settle - std::sqrt(settle * settle - 1.0);
        return swing > 0.0 ? static_cast<std::int64_t>(std::ceil(7.0 * swing * framesPerSecond / (2.0 * Pi * slowest))) : 0;
    }
    // At `frame`, where `wanted(frame)` says what the keys say.
    template <class Wanted>
    double at(std::int64_t frame, double framesPerSecond, const Wanted& wanted) const {
        if (swing <= 0.0 || framesPerSecond <= 0.0) {
            return wanted(frame);
        }
        const double pull = 2.0 * Pi / swing;
        const int parts = std::max(1, static_cast<int>(std::ceil(pull / framesPerSecond * 20.0)));
        const double dt = 1.0 / (framesPerSecond * parts);
        const std::int64_t first = frame - memory(framesPerSecond);
        double before = wanted(first);
        double angle = before;
        double speed = 0.0;
        for (std::int64_t f = first + 1; f <= frame; ++f) {
            const double now = wanted(f);
            for (int part = 1; part <= parts; ++part) {
                const double goal = before + (now - before) * part / parts;
                speed = (speed + pull * pull * (goal - angle) * dt) / (1.0 + 2.0 * settle * pull * dt);
                angle += speed * dt;
            }
            before = now;
        }
        return angle;
    }

private:
    static constexpr double Pi = 3.14159265358979323846;
};
