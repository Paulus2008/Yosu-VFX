#pragma once

#include "SynthesisParts.h"

#include <cstddef>
#include <functional>
#include <initializer_list>
#include <type_traits>
#include <vector>

// Where the bundled sounds and the music are put together: two channels, on which notes,
// noises and events are laid. Used by SoundSynthesis and MusicSynthesis only.
namespace Synthesis {

inline double pitch(double note) { return 440.0 * std::pow(2.0, (note - 69.0) / 12.0); } // MIDI
inline double level(double decibel) { return std::pow(10.0, decibel / 20.0); }
// Chance that is the same every time: 0 .. 1 for the `index`-th event.
inline double chance(int index, int kind = 0) {
    const double x = std::sin(12.9898 * index + 78.233 * kind + 4.1) * 43758.5453;
    return x - std::floor(x);
}

// A saw whose edges are rounded off where they would fold back (PolyBLEP).
class Saw {
public:
    explicit Saw(double turn = 0.0) : turn_(turn) {}
    double next(double hz) {
        const double step = hz * Step;
        turn_ += step;
        turn_ -= std::floor(turn_);
        double value = 2.0 * turn_ - 1.0;
        if (turn_ < step) {
            const double x = turn_ / step;
            value -= x + x - x * x - 1.0;
        } else if (turn_ > 1.0 - step) {
            const double x = (turn_ - 1.0) / step;
            value -= x * x + x + x + 1.0;
        }
        return value;
    }

private:
    double turn_;
};

// The two channels. As a loop it is a ring: what rings over the end goes on at the
// beginning, and echo, reverb and filters have run through once before.
class Ring {
public:
    explicit Ring(std::size_t frames, bool loops = true) : left(frames), right(frames), loops_(loops) {}
    std::size_t frames() const { return left.size(); }
    bool loops() const { return loops_; }

    // `voice` gives the sound `t` seconds after `at`; `panAt` its place, -1 .. 1.
    template <typename Voice, typename Pan>
    void moving(double at, double seconds, double gain, Pan panAt, Voice voice) {
        auto start = static_cast<std::size_t>(std::llround(std::max(at, 0.0) * Rate));
        auto count = static_cast<std::size_t>(seconds * Rate);
        if (loops_) {
            start %= frames();
        } else if (start >= frames()) {
            return;
        } else {
            count = std::min(count, frames() - start);
        }
        for (std::size_t i = 0; i < count; ++i) {
            const double t = static_cast<double>(i) * Step;
            const double value = gain * voice(t) * rise(seconds - t, 0.01);
            const double pan = panAt(t);
            const std::size_t to = (start + i) % frames();
            left[to] += static_cast<float>(std::sqrt(0.5 * (1.0 - pan)) * value);
            right[to] += static_cast<float>(std::sqrt(0.5 * (1.0 + pan)) * value);
        }
    }
    template <typename Voice>
    void note(double at, double seconds, double gain, double pan, Voice voice) {
        moving(at, seconds, gain, [pan](double) { return pan; }, voice);
    }
    // Each repeat `seconds` later, `back` as loud, on the other side.
    void echo(double seconds, double back, double wet);
    // A hall of `seconds`: eight delays that feed each other, dull with time.
    void reverb(double seconds, double wet);
    // Backwards: reverb that swells into its note.
    void reverse();
    void add(const Ring& other);
    void scale(const std::function<double(double)>& gainAt); // over the length, 0 .. 1
    double power() const;
    double peak() const;

    std::vector<float> left;
    std::vector<float> right;

private:
    bool loops_;
};

enum class Pass : std::uint8_t { Low, Band, High };

template <typename Value>
double valueAt(Value& value, double t) {
    if constexpr (std::is_arithmetic_v<Value>) {
        return static_cast<double>(value);
    } else {
        return value(t);
    }
}

// Attack and fall of one event; swelling in and out of a longer one.
inline double hit(double t, double attack, double length) { return rise(t, attack) * decay(t, length); }
inline double swell(double t, double seconds, double in, double out) { return rise(t, in) * rise(seconds - t, out); }

// A slow, uneven movement 0 .. 1 of about `period` seconds that fits into a loop.
class Wander {
public:
    Wander(double length, double period, int key) {
        for (std::size_t i = 0; i < turns_.size(); ++i) {
            turns_[i] = std::max(1.0, std::round(length / period * (0.5 + 0.55 * static_cast<double>(i)))) / length;
            phase_[i] = chance(key, 7 + static_cast<int>(i));
        }
    }
    double operator()(double t) const {
        double sum = 0.0;
        for (std::size_t i = 0; i < turns_.size(); ++i) {
            sum += std::sin(Tau * (turns_[i] * t + phase_[i]));
        }
        return std::clamp(0.5 + 0.22 * sum, 0.0, 1.0);
    }

private:
    std::array<double, 4> turns_{};
    std::array<double, 4> phase_{};
};

// The stage of one sound of the catalogue. Gains are relative: what comes out is brought
// to one level.
class Stage : public Ring {
public:
    Stage(double length, bool loops) : Ring(static_cast<std::size_t>(std::llround(length * Rate)), loops), seconds(length) {}

    const double seconds;

    // Whole turns in the sound, so that a loop closes.
    double wave(double turns, double t, double phase = 0.0) const { return std::sin(Tau * (turns * t / seconds + phase)); }
    double fitting(double hz) const { return loops() ? std::max(1.0, std::round(hz * seconds)) / seconds : hz; }
    Wander wander(double period, int key) const { return {seconds, period, key}; }

    // Noise through a filter: `hz` and `amp` are numbers or change with the time.
    template <typename Hz, typename Amp>
    void air(double at, double length, double gain, double pan, Pass pass, Hz hz, double q, Amp amp) {
        note(at, length, gain, pan, noiseVoice(pass, hz, q, amp));
    }
    // The same from both sides, each with a noise of its own.
    template <typename Hz, typename Amp>
    void airs(double at, double length, double gain, Pass pass, Hz hz, double q, Amp amp) {
        air(at, length, 0.8 * gain, -0.9, pass, hz, q, amp);
        air(at, length, 0.8 * gain, 0.9, pass, hz, q, amp);
    }
    // Noise as long as the sound; a loop joins without a hole.
    template <typename Hz, typename Amp>
    void bed(double gain, Pass pass, Hz hz, double q, Amp amp) {
        for (std::vector<float>* side : {&left, &right}) {
            auto voice = noiseVoice(pass, hz, q, [](double) { return 1.0; });
            for (int i = 0; loops() && i < Rate; ++i) {
                voice(0.0);
            }
            const std::size_t over = loops() ? std::min<std::size_t>(Rate, frames() / 4) : 0;
            for (std::size_t i = 0; i < frames() + over; ++i) {
                const std::size_t to = i % frames();
                const double t = static_cast<double>(to) * Step;
                double turn = 1.0; // two noises that know nothing of each other: even in power
                if (i < over) {
                    turn = std::sin(0.25 * Tau * static_cast<double>(i) / static_cast<double>(over));
                } else if (i >= frames()) {
                    turn = std::cos(0.25 * Tau * static_cast<double>(to) / static_cast<double>(over));
                }
                (*side)[to] += static_cast<float>(gain * turn * voice(t) * valueAt(amp, t));
            }
        }
    }
    // A tone with `partials` overtones that fall as 1/n^tilt.
    template <typename Hz, typename Amp>
    void tone(double at, double length, double gain, double pan, Hz hz, int partials, double tilt, Amp amp) {
        note(at, length, gain, pan, [voice = Oscillator(), hz, partials, tilt, amp](double t) mutable {
            const double loud = valueAt(amp, t);
            return (partials == 1 ? voice.sine(valueAt(hz, t)) : voice.rich(valueAt(hz, t), partials, tilt)) * loud;
        });
    }
    // Two of them, a little apart in pitch and place.
    template <typename Hz, typename Amp>
    void tones(double at, double length, double gain, Hz hz, int partials, double tilt, Amp amp, double apart = 0.004) {
        for (const double side : {-1.0, 1.0}) {
            tone(at, length, 0.7 * gain, 0.7 * side, [hz, side, apart](double t) mutable { return valueAt(hz, t) * (1.0 + 0.5 * apart * side); }, partials, tilt, amp);
        }
    }
    // A tone as long as the sound, in whole turns; `amp` must close by itself.
    template <typename Amp>
    void hum(double gain, double hz, int partials, double tilt, Amp amp, double apart = 0.0) {
        for (std::vector<float>* side : {&left, &right}) {
            Oscillator voice(side == &left ? 0.0 : apart);
            const double fits = fitting(hz);
            for (std::size_t i = 0; i < frames(); ++i) {
                const double t = static_cast<double>(i) * Step;
                (*side)[i] += static_cast<float>(gain * voice.rich(fits, partials, tilt) * valueAt(amp, t));
            }
        }
    }
    // Something struck: partials at `ratios`, the high ones gone first.
    void struck(double at, double gain, double pan, double hz, double length, std::initializer_list<double> ratios, double tilt = 0.7) {
        note(at, length, gain, pan, [hz, length, tilt, ratios = std::vector<double>(ratios)](double t) {
            double sum = 0.0;
            double each = 1.0;
            for (const double ratio : ratios) {
                if (hz * ratio < 18000.0) {
                    sum += each * std::sin(Tau * hz * ratio * t) * decay(t, length / (0.6 + 0.4 * ratio));
                }
                each *= tilt;
            }
            return sum * rise(t, 0.0008);
        });
    }
    void metal(double at, double gain, double pan, double hz, double length) { struck(at, gain, pan, hz, length, {1.0, 1.483, 2.117, 2.893, 4.241, 5.609}); }
    void wood(double at, double gain, double pan, double hz, double length) { struck(at, gain, pan, hz, length, {1.0, 1.71, 2.42, 3.55}, 0.55); }
    void glass(double at, double gain, double pan, double hz, double length) { struck(at, gain, pan, hz, length, {1.0, 2.32, 4.25, 6.63}, 0.6); }
    // Something heavy: a pitch that falls to `hz`, and the noise of the hit.
    void boom(double at, double gain, double hz, double length, double noisy = 0.7, double drive = 2.0) {
        note(at, length, gain, 0.0, [body = Thump(), hz, length, drive](double t) mutable { return std::tanh(drive * body.at(t, hz, 1.8 * hz, 0.045, length)); });
        airs(at, 0.6 * length, noisy * gain, Pass::Low, [](double t) { return glide(3000.0, 70.0, t, 0.5); }, 0.7, [length](double t) { return hit(t, 0.001, 0.4 * length); });
    }
    // Events at uneven distances of `gap` seconds on average (it may change with the time):
    // make(time, number).
    template <typename Gap, typename Make>
    void events(double from, double to, Gap gap, Make make) {
        const int key = next_++;
        double at = from;
        for (int number = 0;; ++number) {
            at -= valueAt(gap, at - from) * std::log(std::max(chance(number, 100 + key), 1e-6));
            if (at >= to) {
                return;
            }
            make(at, 1000 * key + number);
        }
    }
    // Rough or closed: the whole stage through a filter or over the edge.
    void filter(Pass pass, const std::function<double(double)>& hz, double q);
    void drive(double amount);

private:
    template <typename Hz, typename Amp>
    auto noiseVoice(Pass pass, Hz hz, double q, Amp amp) {
        return [noise = Noise(static_cast<std::uint32_t>(101 + next_++)), filter = Sweep(), pass, hz, q, amp](double t) mutable {
            filter.step(noise.next(), valueAt(hz, t), q);
            const double value = pass == Pass::Low ? filter.low() : pass == Pass::Band ? filter.band() : filter.high();
            return value * valueAt(amp, t);
        };
    }

    int next_ = 0;
};

// --- Voices ---------------------------------------------------------------------------

enum class Vowel : std::uint8_t { Ah, Oh, Ee, Uh, Oo, Eh };

// A throat: tone and breath through three formants that go from vowel to vowel, `rate`
// syllables a second (0: it stays with `vowel`).
template <typename Hz, typename Amp>
void sing(Ring& stage, double at, double length, double gain, double pan, Hz hz, double breath, double rate, int key, Amp amp, Vowel vowel = Vowel::Ah) {
    constexpr std::array<std::array<double, 3>, 6> Formants{{{730, 1090, 2440}, {570, 840, 2410}, {270, 2290, 3010}, {640, 1190, 2390}, {300, 870, 2240}, {530, 1840, 2480}}};
    stage.note(at, length, gain, pan, [=, throat = Saw(chance(key)), noise = Noise(static_cast<std::uint32_t>(key + 900)), mouth = std::array<Sweep, 3>()](double t) mutable {
        const double source = (1.0 - breath) * throat.next(valueAt(hz, t)) + breath * noise.next();
        const int syllable = static_cast<int>(t * rate);
        const double within = t * rate - syllable;
        const auto vowelOf = [&](int index) { return rate > 0.0 ? static_cast<std::size_t>(5.99 * chance(key + index, 3)) : static_cast<std::size_t>(vowel); };
        const auto& from = Formants[vowelOf(syllable)];
        const auto& to = Formants[vowelOf(syllable + 1)];
        double sum = 0.0;
        for (std::size_t i = 0; i < 3; ++i) {
            mouth[i].step(source, from[i] + (to[i] - from[i]) * rise(within - 0.6, 0.4), 7.0);
            sum += mouth[i].band() * (i == 0 ? 1.0 : i == 1 ? 0.6 : 0.3);
        }
        const double spoken = rate > 0.0 ? (chance(key + syllable, 5) > 0.18 ? 1.0 : 0.05) * (0.25 + 0.75 * std::pow(std::sin(0.5 * Tau * within), 0.7)) : 1.0;
        return sum * spoken * valueAt(amp, t);
    });
}

// A recipe for each sound of the catalogue that is made on a stage, by group.
struct Recipe {
    const char* file; // CatalogSound::file
    void (*make)(Stage& s);
};
const std::vector<Recipe>& sciFiRecipes();
const std::vector<Recipe>& destructionRecipes();
const std::vector<Recipe>& thrillerRecipes();
const std::vector<Recipe>& documentaryRecipes();
const std::vector<Recipe>& transitionRecipes();
const std::vector<Recipe>& natureRecipes();

} // namespace Synthesis
