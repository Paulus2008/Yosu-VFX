#include "HeadModel.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace {

constexpr double Pi = 3.14159265358979323846;
constexpr double HeadRadius = 0.0875;  // m
constexpr double SpeedOfSound = 343.0; // m/s
constexpr double EarAzimuth = 100.0;   // degrees: the ears lie a little behind the middle
constexpr double ShadowFloor = 0.1;    // how much of the high notes is left behind the head
constexpr double ShadowAngle = 150.0;  // degrees: the darkest place, not quite opposite
constexpr double Seconds = 0.005;
constexpr double Lead = 0.0003;        // s before the first sound: room for the rise of an impulse

// Echoes of the outer ear: strength, and the delay in samples at 44.1 kHz.
struct Echo {
    double strength;
    double swing;
    double offset;
    double scale;
};
constexpr std::array<Echo, 5> Echoes{{{0.5, 1.0, 2.0, 1.0}, {-1.0, 5.0, 4.0, 0.5}, {0.5, 5.0, 7.0, 0.5}, {-0.25, 5.0, 11.0, 0.5}, {0.25, 5.0, 13.0, 0.5}}};
constexpr double EchoLevel = 0.5; // the published ones color the front strongly

// An impulse between two samples.
void addImpulse(std::vector<double>* samples, double at, double strength) {
    constexpr int Half = 12;
    const int middle = static_cast<int>(std::floor(at));
    for (int index = std::max(0, middle - Half + 1); index <= std::min(static_cast<int>(samples->size()) - 1, middle + Half); ++index) {
        const double x = index - at;
        const double window = 0.5 + 0.5 * std::cos(Pi * x / (Half + 1));
        (*samples)[static_cast<std::size_t>(index)] += strength * window * (std::abs(x) < 1e-9 ? 1.0 : std::sin(Pi * x) / (Pi * x));
    }
}

std::vector<float> ear(double azimuth, double elevation, double earAzimuth, int sampleRate) {
    // The angle between the sound and the axis of this ear.
    const double cosine = std::cos(elevation) * std::cos(azimuth - earAzimuth);
    const double angle = std::acos(std::clamp(cosine, -1.0, 1.0));
    const double travel = HeadRadius / SpeedOfSound; // s
    const double delay = angle < Pi / 2.0 ? travel * (1.0 - cosine) : travel * (1.0 + angle - Pi / 2.0);

    std::vector<double> dry(static_cast<std::size_t>(Seconds * sampleRate));
    const double start = (Lead + delay) * sampleRate;
    addImpulse(&dry, start, 1.0);
    // Seen from the ear's own side: 0 in front, 90 degrees at the ear.
    const double side = std::asin(std::clamp(std::cos(elevation) * std::sin(azimuth) * (earAzimuth > 0.0 ? 1.0 : -1.0), -1.0, 1.0));
    const double height = std::atan2(std::sin(elevation), std::cos(elevation) * std::cos(azimuth)); // over the head and down behind it
    for (const Echo& echo : Echoes) {
        const double samples = echo.swing * std::cos(side / 2.0) * std::sin(echo.scale * (Pi / 2.0 - height)) + echo.offset;
        addImpulse(&dry, start + samples / 44100.0 * sampleRate, echo.strength * EchoLevel);
    }

    // The shadow: (1 + a s / 2w) / (1 + s / 2w), high notes louder at the near ear.
    const double a = (1.0 + ShadowFloor / 2.0) + (1.0 - ShadowFloor / 2.0) * std::cos(angle * 180.0 / ShadowAngle);
    const double k = sampleRate * travel; // 2 fs / 2w
    const double b0 = (1.0 + a * k) / (1.0 + k);
    const double b1 = (1.0 - a * k) / (1.0 + k);
    const double a1 = (1.0 - k) / (1.0 + k);
    std::vector<float> result(dry.size());
    double before = 0.0;
    double out = 0.0;
    for (std::size_t index = 0; index < dry.size(); ++index) {
        out = b0 * dry[index] + b1 * before - a1 * out;
        before = dry[index];
        result[index] = static_cast<float>(out);
    }
    return result;
}

} // namespace

EarPair calculatedHead(float azimuth, float elevation, int sampleRate) {
    constexpr double Radians = Pi / 180.0;
    return {ear(azimuth * Radians, elevation * Radians, -EarAzimuth * Radians, sampleRate), ear(azimuth * Radians, elevation * Radians, EarAzimuth * Radians, sampleRate)};
}
