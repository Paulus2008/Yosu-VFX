#include "SoundSynthesis.h"

#include "SoundStage.h"

#include "backend/Audio/Dsp/Biquad.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>

namespace {

using namespace Synthesis;

// Everything one channel of a sound is made of. Which parts a sound uses is up
// to it; they all start from silence.
struct Voice {
    explicit Voice(int channel)
        : side(channel == 0 ? -1.0 : 1.0), noise(static_cast<std::uint32_t>(17 + channel)),
          tone{Oscillator(0.0), Oscillator(0.13 * channel), Oscillator(0.31 * channel), Oscillator(0.47 * channel),
               Oscillator(0.0), Oscillator(0.0), Oscillator(0.0), Oscillator(0.0)} {}
    double side; // -1 left, +1 right
    Noise noise;
    std::array<Oscillator, 8> tone;
    std::array<Sweep, 5> filter;
    Thump thump;
    Thump second;
    double steady = 0.0; // of a loop: what repeats with it exactly, beside the noise
};

double heartbeat(Voice& v, double t) {
    const double beat = std::fmod(t, 0.8);
    const double first = beat;
    const double after = beat - 0.27;
    return std::tanh(1.6 * (v.thump.at(first, 42.0, 38.0, 0.03, 0.35) + 0.7 * v.second.at(after, 50.0, 30.0, 0.025, 0.25)));
}

double brass(Voice& v, double t, double hz, double bright, int partials) {
    const double detune = 1.0 + 0.0015 * v.side;
    const double sum = v.tone[1].rich(hz * detune, partials, 0.9) + 0.7 * v.tone[2].rich(hz * 2.0 / detune, partials / 2, 0.9) +
                       0.45 * v.tone[3].rich(hz * 3.0 * detune, partials / 3, 1.0);
    v.filter[0].step(sum, bright, 0.8);
    return v.filter[0].low() * (1.0 + 0.03 * std::sin(Tau * 4.6 * t));
}

double boom(Voice& v, double t, double hz, double length) {
    v.filter[1].step(v.noise.next(), glide(1800.0, 60.0, t, 0.5), 0.7);
    return std::tanh(2.2 * v.thump.at(t, hz, 70.0, 0.05, length)) + 0.9 * v.filter[1].low() * rise(t, 0.001) * decay(t, length * 0.35);
}

// Something short that starts at `at`: how long ago, less than 0 before.
double click(Voice& v, double t, double hz, double length) {
    return t < 0.0 || t > 2.0 * length ? 0.0 : std::sin(Tau * hz * t) * rise(t, 0.0006) * decay(t, length) + 0.25 * v.noise.next() * decay(t, 0.25 * length) * rise(t, 0.0003);
}
// Past the listener: from the left to the right.
double passing(const Voice& v, double way) { return std::sqrt(0.5 * (1.0 + v.side * (2.0 * rise(way - 0.25, 0.5) - 1.0)) + 0.08); }

// Drops of rain: each a short ring of its own pitch; `each` seconds one on average.
double drops(Voice& v, double t, double each, double low, double high, double length) {
    double sum = 0.0;
    const int now = static_cast<int>(t / each);
    for (int i = std::max(0, now - 12); i <= now; ++i) {
        const int key = 3 * i + (v.side > 0.0 ? 1 : 0);
        const double since = t - (i + chance(key)) * each;
        if (since > 0.0 && since < 3.0 * length) {
            sum += std::sin(Tau * (low + (high - low) * chance(key, 1)) * since) * decay(since, length) * chance(key, 2) * chance(key, 3);
        }
    }
    return sum;
}

double newerSampleOf(std::size_t sound, Voice& v, double t, double seconds) {
    const double x = t / seconds;
    switch (sound) {
    case 16: // Abyss Sub Drop
        return std::tanh(1.6 * v.tone[0].rich(glide(110.0, 18.0, t, 4.5), 3, 1.9)) * rise(t, 0.004) * decay(t, 7.0) * rise(seconds - t, 1.0);
    case 17: // Double Cinema Hit
        return 0.8 * boom(v, t, 40.0, 1.2) * (t < 0.42 ? 1.0 : decay(t - 0.42, 0.2)) +
               std::tanh(2.4 * v.second.at(t - 0.42, 32.0, 90.0, 0.045, 3.4)) + (t > 0.42 ? 0.5 * v.noise.next() * decay(t - 0.42, 0.18) : 0.0);
    case 18: { // Debris Impact: a hit, then stones
        v.filter[0].step(drops(v, t, 0.035, 300.0, 2600.0, 0.05), 3000.0, 0.7);
        return boom(v, t, 42.0, 2.0) + 1.3 * v.filter[0].low() * rise(t, 0.15) * decay(t, 5.0);
    }
    case 19: { // Fast Whoosh
        v.filter[0].step(v.noise.next(), t < 0.5 ? glide(400.0, 5200.0, t, 0.5) : glide(5200.0, 500.0, t - 0.5, 0.5), 1.4);
        return v.filter[0].band() * std::pow(std::sin(Tau * 0.5 * x), 3.0) * passing(v, x);
    }
    case 20: { // Heavy Fly-By: lower behind than ahead
        const double near = 1.0 / (1.0 + 60.0 * (x - 0.5) * (x - 0.5));
        v.filter[0].step(v.noise.next(), 200.0 + 2600.0 * near, 0.9);
        const double hz = 92.0 - 26.0 * rise(x - 0.38, 0.24);
        return (0.9 * v.filter[0].low() + 0.7 * std::tanh(v.tone[0].rich(hz, 14, 0.8))) * near * passing(v, x) * rise(t, 0.2) * rise(seconds - t, 0.3);
    }
    case 21: { // Airy Transition Sweep
        v.filter[0].step(v.noise.next(), 2500.0 + 7000.0 * std::sin(Tau * 0.5 * x), 0.7);
        return (v.filter[0].high() + 0.25 * v.filter[0].band()) * std::pow(std::sin(Tau * 0.5 * x), 2.0) * passing(v, x);
    }
    case 22: { // Noise Riser
        v.filter[0].step(v.noise.next(), glide(200.0, 9000.0, t, seconds), 3.0);
        v.filter[1].step(v.noise.next(), glide(90.0, 1200.0, t, seconds), 1.0);
        const double pulse = 0.7 + 0.3 * v.tone[0].sine(glide(2.0, 16.0, t, seconds));
        return (v.filter[0].band() + 0.7 * v.filter[1].low() + 0.3 * v.tone[1].rich(glide(55.0, 440.0, t, seconds) * (1.0 + 0.005 * v.side), 8, 1.1) * x) *
               (0.03 + 0.97 * std::pow(x, 2.2)) * pulse * rise(seconds - t, 0.03);
    }
    case 23: // Deep Braam
        return std::tanh(1.6 * brass(v, t, 36.71, 300.0 + 2600.0 * decay(t, 3.4), 40)) * rise(t, 0.05) * decay(t, 9.0) * rise(seconds - t, 1.2) +
               0.8 * v.tone[0].sine(36.71) * rise(t, 0.02) * decay(t, 8.0);
    case 24: // Horn Impact
        return 0.7 * boom(v, t, 43.65, 2.4) + 0.5 * brass(v, t, 87.31, 350.0 + 3000.0 * decay(t, 1.6), 30) * rise(t, 0.015) * decay(t, 4.2);
    case 25: { // Distorted Braam
        const double growl = 1.0 + 0.35 * v.tone[4].sine(27.0) * decay(t, 6.0);
        return std::tanh(4.5 * growl * brass(v, t, 32.70 * (1.0 + 0.03 * decay(t, 0.4)), 260.0 + 3600.0 * decay(t, 2.6), 44)) * rise(t, 0.02) * decay(t, 7.0) *
               rise(seconds - t, 0.8);
    }
    case 26: { // Rising Horn Call: a fifth up
        const double hz = 73.42 * (1.0 + 0.4983 * rise(t - 1.4, 0.25));
        return brass(v, t, hz, 250.0 + 2200.0 * rise(t, 3.0), 30) * rise(t, 0.3) * rise(seconds - t, 1.4) * (0.5 + 0.5 * rise(t - 1.2, 1.0)) + 0.4 * v.tone[0].sine(36.71) * rise(t, 0.5) * rise(seconds - t, 1.0);
    }
    case 27: return click(v, t - 0.004, 2100.0, 0.05);
    case 28: return (std::sin(Tau * (t < 0.07 ? 1760.0 : 2640.0) * t) + 0.3 * std::sin(Tau * (t < 0.07 ? 3520.0 : 5280.0) * t)) * rise(t, 0.002) * decay(t < 0.07 ? t : t - 0.07, 0.25);
    case 29: { // Confirm: two notes
        const double after = t - 0.12;
        return (std::sin(Tau * 880.0 * t) * rise(t, 0.003) * decay(t, 0.4) + (after > 0.0 ? std::sin(Tau * 1318.5 * t) * rise(after, 0.003) * decay(after, 0.55) : 0.0)) *
               (1.0 + 0.1 * v.side * std::sin(Tau * 7.0 * t));
    }
    case 30: { // HUD Text Ticks: letters that appear
        double sum = 0.0;
        for (int i = 0; i < 22; ++i) {
            const double since = t - 0.06 * (i + 0.35 * chance(i));
            sum += since > 0.0 && since < 0.03 ? std::sin(Tau * (1800.0 + 1400.0 * chance(i, 1)) * since) * rise(since, 0.0005) * decay(since, 0.03) * (0.8 + 0.2 * v.side * (i % 2 ? 1.0 : -1.0)) : 0.0;
        }
        return sum;
    }
    case 31: { // Digital Glitch: held samples in blocks
        const int block = static_cast<int>(t / 0.04);
        const double hz = 90.0 * std::pow(2.0, std::floor(5.0 * chance(block)));
        const double square = v.tone[0].sine(hz) > 0.0 ? 1.0 : -1.0;
        const double on = chance(block, 1) > 0.35 ? 1.0 : 0.0;
        v.filter[0].step(on * (chance(block, 2) > 0.5 ? square : v.noise.next()), 7000.0, 0.7);
        return v.filter[0].low() * (0.7 + 0.3 * v.side * (block % 2 ? 1.0 : -1.0)) * rise(seconds - t, 0.1);
    }
    case 32: { // Glitch Stutter Hit: a hit that repeats faster and faster
        double start = 0.0;
        double length = 0.24;
        while (t >= start + length && length > 0.02) {
            start += length;
            length *= 0.78;
        }
        const double since = t - start;
        return std::tanh(2.0 * std::sin(Tau * (210.0 + 260.0 * std::exp(-since / 0.015)) * since)) * rise(since, 0.001) * rise(length - since, 0.004) * (1.0 - 0.5 * x) +
               0.35 * v.noise.next() * decay(since, 0.03) * rise(length - since, 0.004);
    }
    case 33: { // Hologram On
        const double hz = glide(220.0, 1760.0, t, 0.5);
        const double hum = v.tone[2].rich(110.0 + 0.6 * v.side, 8, 1.0) * (0.7 + 0.3 * v.tone[3].sine(23.0));
        return 0.6 * v.tone[0].sine(hz) * rise(t, 0.02) * decay(t, 1.0) + 0.4 * hum * rise(t, 0.4) * rise(seconds - t, 0.8) +
               0.15 * v.noise.next() * (chance(static_cast<int>(t / 0.03)) > 0.6 ? 1.0 : 0.0) * decay(t, 0.9);
    }
    case 34: { // Tape Stop: a chord that sinks
        const double slow = std::max(1.0 - x, 0.02);
        const double speed = slow * slow;
        v.filter[0].step(v.tone[0].rich(220.0 * speed, 10, 1.0) + v.tone[1].rich(277.18 * speed, 10, 1.0) + v.tone[2].rich(329.63 * speed, 10, 1.0), 300.0 + 5000.0 * speed, 0.7);
        return v.filter[0].low() * rise(t, 0.005) * rise(seconds - t, 0.15);
    }
    case 35: { // Steady Rain
        v.filter[0].step(v.noise.next(), 1200.0, 0.6);
        v.filter[1].step(v.noise.next(), 420.0, 0.6);
        return 0.45 * v.filter[0].high() + 0.35 * v.filter[1].low() + 0.5 * drops(v, t, 0.011, 1500.0, 7000.0, 0.02);
    }
    case 36: { // Rain on a Window: muffled, single drops near
        v.filter[0].step(v.noise.next(), 700.0, 0.6);
        return 0.5 * v.filter[0].low() + 0.9 * drops(v, t, 0.07, 500.0, 2400.0, 0.035);
    }
    case 37: // Open Field Wind
    case 38: { // Howling Wind: it whistles round the house
        v.filter[2].step(v.noise.next(), 0.35, 0.7);
        v.filter[3].step(v.noise.next(), 0.22, 0.7);
        const double gust = std::clamp(0.5 + 90.0 * v.filter[2].low(), 0.12, 1.0);
        v.filter[0].step(v.noise.next(), 180.0 + 420.0 * gust, 0.8);
        if (sound == 37) {
            return v.filter[0].low() * (0.3 + 0.7 * gust);
        }
        v.filter[1].step(v.noise.next(), 420.0 + 380.0 * std::clamp(0.5 + 110.0 * v.filter[3].low(), 0.0, 1.0), 18.0);
        return 0.7 * v.filter[0].low() * (0.3 + 0.7 * gust) + 0.55 * v.filter[1].band() * gust * gust;
    }
    case 39: // Quiet Room Tone: whole turns in the loop
        v.filter[0].step(v.noise.next(), 240.0, 0.6);
        v.filter[1].step(v.noise.next(), 2400.0, 0.6);
        v.steady = 0.025 * v.tone[0].sine(50.0) + 0.012 * v.tone[1].sine(100.0);
        return v.filter[0].low() + 0.05 * v.filter[1].low();
    case 40: // Server Room
        v.filter[0].step(v.noise.next(), 900.0, 0.6);
        v.filter[1].step(v.noise.next(), 2900.0, 5.0);
        v.steady = 0.10 * v.tone[0].rich(100.0, 6, 0.8) + 0.05 * v.tone[1].sine(437.0 + v.side) + 0.03 * v.tone[2].sine(1183.0 - v.side);
        return 0.7 * v.filter[0].low() + 0.06 * v.filter[1].band();
    case 41: { // Distant City: traffic that comes and goes
        v.filter[2].step(v.noise.next(), 0.25, 0.7);
        const double near = std::clamp(0.5 + 110.0 * v.filter[2].low(), 0.1, 1.0);
        v.filter[0].step(v.noise.next(), 140.0 + 260.0 * near, 0.7);
        v.filter[1].step(v.noise.next(), 1400.0, 0.6);
        return v.filter[0].low() * (0.5 + 0.5 * near) + 0.05 * v.filter[1].low();
    }
    case 42: { // Vinyl Crackle
        v.filter[0].step(v.noise.next(), 3500.0, 0.6);
        v.filter[1].step(v.noise.next(), 60.0, 0.7);
        return 0.02 * v.filter[0].high() + 0.35 * v.filter[1].low() + 0.6 * drops(v, t, 0.055, 1800.0, 6000.0, 0.004) + drops(v, t, 0.9, 500.0, 1500.0, 0.012);
    }
    default: { // Film Projector: 24 pictures a second, the shutter turns twice for each
        const double since = std::fmod(t, 1.0 / 24.0);
        const double half = std::fmod(t, 1.0 / 48.0);
        v.filter[0].step(v.noise.next(), 1500.0, 0.8);
        v.filter[1].step(v.noise.next(), 500.0, 0.6);
        v.steady = 0.5 * std::sin(Tau * 1150.0 * since) * decay(since, 0.018) * rise(since, 0.0004) + 0.25 * std::sin(Tau * 620.0 * half) * decay(half, 0.014) * rise(half, 0.0004) +
                   0.06 * v.tone[0].rich(48.0, 8, 0.8);
        return 0.25 * v.filter[0].band() * (0.4 + 0.6 * decay(since, 0.03)) + 0.12 * v.filter[1].low();
    }
    }
}

double sampleOf(std::size_t sound, Voice& v, double t, double seconds) {
    const double x = t / seconds;
    switch (sound) {
    case 0: { // Dark Tension Drone: a semitone rubs in the deep
        v.filter[0].step(v.noise.next(), 130.0 + 50.0 * std::sin(Tau * 0.13 * t + v.side), 1.2);
        const double body = v.tone[0].rich(36.71, 5, 1.6) + 0.45 * v.tone[1].rich(38.89, 4, 1.7) * (0.6 + 0.4 * std::sin(Tau * 0.17 * t)) +
                            0.35 * v.tone[2].rich(55.0 + 0.2 * v.side, 4, 1.4);
        return (body + 1.1 * v.filter[0].low()) * (0.8 + 0.2 * std::sin(Tau * 0.21 * t + 0.4 * v.side)) * rise(t, 1.5) * rise(seconds - t, 2.0);
    }
    case 1:
        return heartbeat(v, t);
    case 2: { // Creeping Low Rumble
        v.filter[0].step(v.noise.next(), 34.0 + 22.0 * x + 8.0 * std::sin(Tau * 0.31 * t), 1.6);
        v.filter[1].step(v.filter[0].low(), 95.0, 0.7);
        v.filter[2].step(v.noise.next(), 1.3, 0.7); // slow, uneven swelling
        return (6.0 * v.filter[1].low() + 0.25 * v.tone[0].sine(31.0)) * (0.55 + 0.9 * std::min(1.0, 60.0 * std::abs(v.filter[2].low()))) *
               (0.35 + 0.65 * x) * rise(t, 1.0) * rise(seconds - t, 1.2);
    }
    case 3: { // Eerie Sub Drop
        const double hz = glide(130.0, 26.0, t, 3.6) * (1.0 + 0.02 * std::sin(Tau * 5.3 * t) * (1.0 - x));
        return (v.tone[0].sine(hz) + 0.4 * v.tone[1].sine(hz * 1.0595) * decay(t, 4.0) + 0.12 * v.tone[2].sine(hz * 7.03) * decay(t, 2.5)) *
               rise(t, 0.05) * rise(seconds - t, 1.8);
    }
    case 4:
        return boom(v, t, 34.0, 3.6);
    case 5: { // Heavy Metal Slam: the modes of a plate on a deep hit
        constexpr std::array<double, 7> Modes{187.0, 263.0, 421.0, 618.0, 907.0, 1387.0, 2113.0};
        double ring = 0.0;
        for (std::size_t mode = 0; mode < Modes.size(); ++mode) {
            ring += v.tone[mode].sine(Modes[mode]) * decay(t, 1.9 / (1.0 + 0.35 * static_cast<double>(mode)));
        }
        v.filter[0].step(v.noise.next(), 5200.0, 0.7);
        return std::tanh(1.7 * v.thump.at(t, 46.0, 120.0, 0.02, 1.8)) + 0.17 * ring * rise(t, 0.0008) + 0.6 * v.filter[0].low() * decay(t, 0.16) * rise(t, 0.0005);
    }
    case 6: // 808 Sub Punch
        return std::tanh(1.9 * v.thump.at(t, 49.0, 130.0, 0.028, 1.9));
    case 7: { // Shockwave Sub Drop
        v.filter[0].step(v.noise.next(), glide(9000.0, 70.0, t, 1.1), 0.9);
        return std::tanh(1.8 * v.tone[0].sine(glide(95.0, 25.0, t, 1.8)) * rise(t, 0.004) * decay(t, 4.6)) +
               1.1 * v.filter[0].low() * rise(t, 0.001) * decay(t, 1.7);
    }
    case 8: { // Trailer Brass Sub Swell: opens until it is cut off
        const double open = rise(t, seconds - 0.9);
        const double cut = seconds - 0.7;
        return (brass(v, t, 36.71, 110.0 + 1500.0 * open * open, 24) + 1.3 * v.tone[0].sine(36.71)) * (0.06 + 0.94 * open * open) *
               (t < cut ? 1.0 : decay(t - cut, 0.8));
    }
    case 9: // Heroic Warm Low-End: root, fifth and octave
        return (v.tone[0].rich(36.71, 4, 1.7) + 0.7 * v.tone[1].rich(55.0 + 0.12 * v.side, 4, 1.8) + 0.55 * v.tone[2].rich(73.42 - 0.15 * v.side, 5, 1.7) +
                0.2 * v.tone[3].rich(110.0 + 0.2 * v.side, 4, 1.8)) * (0.9 + 0.1 * std::sin(Tau * 0.25 * t)) * rise(t, 1.0) * rise(seconds - t, 1.8);
    case 10: // Grand Finale Boom: a hit with a chord behind it
        return boom(v, t, 36.71, 5.2) + 0.32 * brass(v, t, 73.42, 200.0 + 1700.0 * decay(t, 3.0), 18) * rise(t, 0.03) * decay(t, 6.5);
    case 11: // Majestic Sub Sustain
        return (v.tone[0].rich(36.71, 3, 1.5) + 0.8 * v.tone[4].sine(73.42) + 0.4 * v.tone[5].sine(110.13) + 0.15 * v.tone[6].sine(146.84)) *
               (0.92 + 0.08 * std::sin(Tau * 0.5 * t)) * rise(t, 0.6) * rise(seconds - t, 1.5);
    case 12: { // Tension Sub Riser: beats faster and faster
        const double pulse = 0.5 + 0.5 * v.tone[1].sine(glide(2.0, 18.0, t, seconds));
        return std::tanh(1.5 * v.tone[0].rich(glide(30.0, 125.0, t, seconds), 3, 1.8)) * (1.0 - 0.6 * pulse) * (0.08 + 0.92 * x * x) *
               rise(t, 0.2) * rise(seconds - t, 0.03);
    }
    case 13: { // Action Pitch & Sub Riser
        const double hz = glide(41.2, 660.0, t, seconds);
        v.filter[0].step(v.tone[1].rich(hz * (1.0 + 0.004 * v.side), 12, 1.0), 180.0 + 5000.0 * x * x, 1.1);
        v.filter[1].step(v.noise.next(), glide(250.0, 7000.0, t, seconds), 2.0);
        return (0.7 * v.filter[0].low() + v.tone[0].sine(glide(32.0, 82.4, t, seconds)) + 0.5 * v.filter[1].band() * x) * (0.05 + 0.95 * std::pow(x, 1.7)) *
               rise(t, 0.3) * rise(seconds - t, 0.03);
    }
    case 14: // Reversed Impact Riser: turned round in synthesiseSound()
        return 0.9 * boom(v, t, 40.0, 3.2) + 0.12 * v.tone[2].rich(110.0, 9, 0.8) * decay(t, 3.4);
    case 15: { // Whoosh-to-Sub Hit
        constexpr double Hit = 1.6;
        const double way = std::clamp(t / Hit, 0.0, 1.0);
        v.filter[0].step(v.noise.next(), glide(160.0, 4200.0, t, Hit), 1.6);
        return 1.2 * v.filter[0].band() * way * way * way * (t < Hit ? 1.0 : decay(t - Hit, 0.25)) + (t >= Hit ? boom(v, t - Hit, 35.0, 2.3) : 0.0);
    }
    default:
        return newerSampleOf(sound, v, t, seconds);
    }
}

const Recipe* recipeOf(const CatalogSound& sound) {
    for (const auto* list : {&sciFiRecipes(), &destructionRecipes(), &thrillerRecipes(), &documentaryRecipes(), &transitionRecipes(), &natureRecipes()}) {
        for (const Recipe& recipe : *list) {
            if (std::strcmp(recipe.file, sound.file) == 0) {
                return &recipe;
            }
        }
    }
    return nullptr;
}

std::vector<float> staged(const CatalogSound& sound, const Recipe& recipe) {
    const auto seconds = static_cast<double>(sound.seconds);
    Stage stage(seconds, sound.loops);
    recipe.make(stage);
    const Biquad inaudible = Biquad::highPass(16.0, 0.7071, SynthesisRate);
    for (std::vector<float>* side : {&stage.left, &stage.right}) {
        BiquadState cut;
        for (int round = sound.loops ? 0 : 1; round < 2; ++round) { // a loop comes out of itself
            for (std::size_t frame = 0; frame < stage.frames(); ++frame) {
                const double value = cut.step(inaudible, static_cast<double>((*side)[frame]));
                if (round == 1) {
                    const double t = static_cast<double>(frame) * Step;
                    (*side)[frame] = static_cast<float>(sound.loops ? value : value * std::min(rise(t, 0.0005), rise(seconds - t - Step, 0.01)));
                }
            }
        }
    }
    const double gain = 0.89125 / stage.peak();
    std::vector<float> result(2 * stage.frames());
    for (std::size_t frame = 0; frame < stage.frames(); ++frame) {
        result[2 * frame] = static_cast<float>(gain * static_cast<double>(stage.left[frame]));
        result[2 * frame + 1] = static_cast<float>(gain * static_cast<double>(stage.right[frame]));
    }
    return result;
}

} // namespace

std::vector<float> synthesiseSound(std::size_t indexInCatalog) {
    const CatalogSound& sound = SoundCatalog[indexInCatalog];
    if (const Recipe* recipe = recipeOf(sound)) {
        return staged(sound, *recipe);
    }
    const auto channels = static_cast<std::size_t>(sound.channels);
    const auto seconds = static_cast<double>(sound.seconds);
    const auto frames = static_cast<std::size_t>(std::lround(seconds * SynthesisRate));
    const std::size_t over = sound.loops ? SynthesisRate : 0; // goes on behind the end and into the beginning
    constexpr std::size_t Reversed = 14;
    std::vector<double> samples(frames * channels);
    const Biquad inaudible = Biquad::highPass(16.0, 0.7071, SynthesisRate); // no DC on a subwoofer
    double peak = 0.0;
    for (std::size_t channel = 0; channel < channels; ++channel) {
        Voice voice(static_cast<int>(channel));
        BiquadState cut;
        if (sound.loops) { // the filters have settled when it begins
            for (int frame = 0; frame < 4 * SynthesisRate; ++frame) {
                cut.step(inaudible, sampleOf(indexInCatalog, voice, 0.0, seconds));
            }
            const Voice fresh(static_cast<int>(channel));
            voice.tone = fresh.tone; // whole turns are counted from the first frame
        }
        for (std::size_t frame = 0; frame < frames + over; ++frame) {
            const double t = static_cast<double>(frame) * Step;
            const double made = sampleOf(indexInCatalog, voice, t, seconds);
            double value = cut.step(inaudible, made);
            if (sound.loops) {
                // Two noises that know nothing of each other: even in power.
                const double turn = 0.25 * Tau * std::min(1.0, static_cast<double>(frame < over ? frame : frame < frames ? over : frames + over - frame) / static_cast<double>(over));
                value *= std::sin(turn);
                if (frame < frames) {
                    value += voice.steady;
                }
            } else {
                value *= std::min(rise(t, 0.0005), rise(seconds - t - Step, 0.02));
            }
            const std::size_t at = indexInCatalog == Reversed ? frames - 1 - frame : frame % frames;
            samples[at * channels + channel] += value;
        }
    }
    if (sound.loops) { // what ticks may lean to one side
        const double middle = std::accumulate(samples.begin(), samples.end(), 0.0) / static_cast<double>(samples.size());
        std::for_each(samples.begin(), samples.end(), [middle](double& value) { value -= middle; });
    }
    for (const double value : samples) {
        peak = std::max(peak, std::abs(value));
    }
    const double gain = 0.89125 / peak;
    std::vector<float> result(2 * frames);
    for (std::size_t at = 0; at < result.size(); ++at) {
        result[at] = static_cast<float>(gain * samples[channels == 1 ? at / 2 : at]);
    }
    return result;
}
