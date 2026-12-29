// Ten whole pieces with sections: each begins and ends quietly enough to start again.

#include "Track.h"

#include <initializer_list>

namespace Synthesis {

namespace {

// Straight lines between points {bar, value}.
class Course {
public:
    Course(std::initializer_list<std::pair<double, double>> points) : points_(points) {}
    double operator()(double bar) const {
        for (std::size_t i = 1; i < points_.size(); ++i) {
            if (bar < points_[i].first) {
                const auto& [from, low] = points_[i - 1];
                const auto& [to, high] = points_[i];
                return low + (high - low) * std::clamp((bar - from) / (to - from), 0.0, 1.0);
            }
        }
        return points_.back().second;
    }

private:
    std::vector<std::pair<double, double>> points_;
};

template <std::size_t N>
const Chord& chordOf(const std::array<Chord, N>& chords, int bar, int bars = 1) {
    return chords[static_cast<std::size_t>(bar / bars) % N];
}
template <typename Value, std::size_t N>
Value in(const std::array<Value, N>& values, int index) {
    return values[static_cast<std::size_t>(index) % N];
}

// Epic science fiction, 110: pulse, strings that climb, everything, a hit that rings out.
void eventHorizon(Track& track) {
    constexpr std::array<Chord, 4> Chords{{{38, 62, 65, 69}, {34, 62, 65, 70}, {41, 60, 65, 69}, {36, 60, 64, 67}}}; // Dm Bb F C
    constexpr std::array<double, 8> Theme{74, 77, 81, 79, 77, 76, 74, 72};
    const Course press{{0, 0.15}, {14, 0.35}, {33, 0.9}, {34, 0.2}, {36, 1.0}, {60, 1.0}};
    constexpr int Build = 14, Break = 34, Blast = 36, Last = 60;
    for (int bar = 0; bar < Last; ++bar) {
        const double at = bar * track.bar;
        const double x = press(bar);
        const Chord& chord = chordOf(Chords, bar, bar < Blast ? 2 : 1);
        const bool pause = bar >= Break && bar < Blast;
        for (int step = 0; step < 8 && !pause; ++step) { // the pulse goes through the whole piece
            pluck(track.synths, at + 0.5 * step * track.beat, chord[0] + (step % 4 == 3 ? 24.0 : 12.0), 0.7, step % 2 ? 0.4 : -0.4, 300.0 + 2600.0 * x, 0.3);
        }
        if (bar % 2 == 0) {
            deep(track.bass, at, 2.0 * track.bar - 0.1, chord[0] - 12.0, 0.7, 1.2, 0.3);
            pad(track.synths, at, 2.0 * track.bar - 0.3, chord[2], 0.3, 200.0, 700.0 + 1500.0 * x);
        }
        if (bar < Build) {
            kick(track.drums, at, 0.5, 42.0, 0.6);
            continue;
        }
        if (bar == Break) {
            riser(track.synths, at, 2.0 * track.bar, 1.6);
            bows(track.strings, at, 2.0 * track.bar - 0.4, 69.0, 0.5, 0.5, 2600.0);
        }
        if (pause) {
            continue;
        }
        for (int step = 0; step < 16; ++step) { // strings: one voice, then two
            const double loud = (step % 4 == 0 ? 1.0 : 0.6) * x;
            const double note = chord[static_cast<std::size_t>(1 + (step * 2 + step / 4) % 3)];
            spiccato(track.strings, at + 0.25 * step * track.beat, note, 0.5 * loud, -0.4);
            if (bar >= Build + 10) {
                spiccato(track.strings, at + 0.25 * step * track.beat, note + 12.0, 0.4 * loud, 0.4);
            }
        }
        for (std::size_t voice = 1; voice < 4; ++voice) {
            bows(track.strings, at, track.bar - 0.1, chord[voice] + (bar >= Build + 10 ? 12.0 : 0.0), 0.35 * x, 0.25, 900.0 + 2800.0 * x);
        }
        for (const double beat : {0.0, 1.5, 2.0, 3.5}) {
            taiko(track.drums, at + beat * track.beat, (beat == 0.0 ? 0.9 : 0.5) * x, beat == 0.0 ? 56.0 : 76.0, beat == 0.0 ? -0.2 : 0.35);
        }
        if (bar < Blast) {
            continue;
        }
        for (int step = 0; step < 8; ++step) {
            deep(track.bass, at + 0.5 * step * track.beat, 0.35 * track.beat, chord[0], step % 4 ? 0.6 : 0.95, 2.4, 0.008);
            taiko(track.drums, at + 0.5 * step * track.beat, 0.35, 102.0, step % 2 ? 0.6 : -0.6);
        }
        snare(track.drums, at + track.beat, 0.5);
        snare(track.drums, at + 3.0 * track.beat, 0.55);
        brassAt(track.synths, at, 1.8 * track.beat, chord[0] + 12.0, 0.7, 2600.0);
        brassAt(track.synths, at, 3.6 * track.beat, in(Theme, bar - Blast), 0.55, 3000.0);
        choir(track.strings, at, track.bar - 0.2, chord[3], 0.5, Vowel::Ah);
        if ((bar - Blast) % 8 == 0) {
            boomAt(track.drums, at, 1.3, 34.0, 3.5);
        }
    }
    const double end = Last * track.bar; // the hit; the rest is room
    boomAt(track.drums, end, 1.7, 30.0, 7.0);
    metal(track.drums, end, 0.25, 0.0, 220.0, 5.0);
    deep(track.bass, end, 6.0, 26.0, 0.8, 1.6, 0.01);
    for (const double note : {38.0, 50.0, 57.0, 62.0}) {
        brassAt(track.synths, end, 4.0, note, 0.6, 2400.0);
        bows(track.strings, end, 6.0, note + 12.0, 0.4, 0.05, 1500.0);
    }
    track.synths.echo(0.75 * track.beat, 0.45, 0.3);
    track.synths.reverb(3.2, 0.6);
    track.strings.reverb(3.4, 0.7);
    track.drums.reverb(2.8, 0.5);
    track.balance(-20.0, -21.0, -22.0, -22.0);
    track.shape(Course{{0, 0.7}, {2, 1}, {62, 1}, {68.4, 0.05}});
}

// A cold case, 92: a few keys, then what does not let go; it stays open.
void coldCase(Track& track) {
    constexpr std::array<Chord, 4> Chords{{{45, 57, 60, 64}, {41, 57, 60, 65}, {38, 57, 62, 65}, {40, 56, 59, 64}}}; // Am F Dm E
    constexpr std::array<double, 8> Keys{76, 72, 77, 74, 81, 77, 80, 71};
    constexpr int Count = 16, Peak = 40, Open = 56, Last = 66;
    const Course press{{0, 0}, {Count, 0.1}, {Peak, 0.6}, {Open - 1, 1.0}, {Open, 0.15}, {Last, 0}};
    for (int bar = 0; bar < Last; ++bar) {
        const double at = bar * track.bar;
        const double x = press(bar);
        const Chord& chord = chordOf(Chords, bar, 2);
        piano(track.synths, at + (bar % 2 ? 1.5 : 0.0) * track.beat, in(Keys, bar), 0.6, 0.15, 4.5);
        if (bar % 2 == 0) {
            piano(track.synths, at, chord[0], 0.5, -0.15, 4.5);
            piano(track.synths, at + 2.5 * track.beat, chord[2], 0.25, -0.2);
            deep(track.bass, at, 2.0 * track.bar - 0.3, chord[0] - 12.0, 0.4 + 0.3 * x, 0.9, 0.5);
        }
        if (bar >= Count - 8 && bar % 2 == 0) {
            for (std::size_t voice = 1; voice < 4; ++voice) {
                bows(track.strings, at, 2.0 * track.bar - 0.3, chord[voice], 0.3 + 0.4 * x, 1.4, 800.0 + 1800.0 * x);
            }
        }
        if (bar < Count || bar >= Open) {
            continue;
        }
        for (int step = 0; step < 16; ++step) {
            constexpr std::array<int, 8> Steps{1, 0, 3, 2, 0, 1, 2, 0};
            const int voice = in(Steps, step + (bar % 2) * 3);
            if (voice > 0) {
                marimba(track.synths, at + 0.25 * step * track.beat, chord[static_cast<std::size_t>(voice)] + 12.0, (step % 4 ? 0.3 : 0.45) * (0.7 + 0.5 * x), step % 2 ? 0.4 : -0.4);
            }
            hat(track.drums, at + 0.25 * step * track.beat, (step % 4 == 2 ? 0.16 : 0.06) * (0.5 + x), step % 2 ? 0.3 : -0.3, 0.03);
        }
        for (int step = 0; step < 4; ++step) {
            deep(track.bass, at + step * track.beat, 0.3 * track.beat, chord[0], 0.45 + 0.4 * x, 1.5, 0.01);
        }
        kick(track.drums, at, 0.6, 48.0, 0.35);
        kick(track.drums, at + 2.5 * track.beat, 0.4, 48.0, 0.3);
        if (bar >= Peak) {
            for (int step = 0; step < 16; ++step) {
                spiccato(track.strings, at + 0.25 * step * track.beat, chord[static_cast<std::size_t>(1 + step % 3)] + 12.0, 0.35 * x * (step % 4 ? 0.6 : 1.0), step % 2 ? 0.5 : -0.5);
            }
            snare(track.drums, at + 2.0 * track.beat, 0.3 * x);
            taiko(track.drums, at + 3.5 * track.beat, 0.5 * x, 62.0, 0.0);
        }
    }
    riser(track.synths, (Open - 4) * track.bar, 4.0 * track.bar, 1.0);
    boomAt(track.drums, Open * track.bar, 1.0, 34.0, 4.0);
    track.synths.echo(0.75 * track.beat, 0.4, 0.25);
    track.synths.reverb(2.8, 0.5);
    track.strings.reverb(3.2, 0.7);
    track.drums.reverb(1.6, 0.35);
    track.balance(-27.0, -23.0, -21.0, -25.0);
}

// The earth from above, 100: a pad like air, strings and arpeggios, it glides away.
void terraNova(Track& track) {
    constexpr std::array<Chord, 6> Chords{{{36, 60, 64, 67}, {43, 59, 62, 67}, {45, 60, 64, 69}, {41, 60, 65, 69}, {36, 60, 64, 72}, {43, 62, 67, 71}}}; // C G Am F C G
    constexpr std::array<double, 12> Theme{79, 76, 74, 71, 72, 76, 81, 77, 79, 84, 83, 79};
    constexpr int Wide = 16, High = 36, Rest = 60, Last = 72;
    const Course press{{0, 0.1}, {Wide, 0.35}, {High, 0.75}, {54, 1.0}, {Rest, 0.5}, {Last, 0.0}};
    for (int bar = 0; bar < Last; ++bar) {
        const double at = bar * track.bar;
        const double x = press(bar);
        const Chord& chord = chordOf(Chords, bar, 2);
        if (bar % 2 == 0) {
            for (std::size_t voice = 1; voice < 4; ++voice) {
                pad(track.synths, at, 2.0 * track.bar - 0.2, chord[voice], 0.55, 260.0, 1200.0 + 1700.0 * x);
                if (bar >= Wide - 4) {
                    bows(track.strings, at, 2.0 * track.bar - 0.2, chord[voice] + (voice == 1 ? 12.0 : 0.0), 0.25 + 0.4 * x, 1.2, 900.0 + 2000.0 * x);
                }
            }
            deep(track.bass, at, 2.0 * track.bar - 0.2, chord[0], 0.7, 0.9, 0.6);
            bell(track.synths, at + 3.0 * track.beat, chord[3] + 24.0, 0.12, bar % 4 ? 0.6 : -0.6);
        }
        if (bar < Wide || bar >= Rest) {
            continue;
        }
        for (int step = 0; step < 16; ++step) { // up and down through the chord
            const int turn = step % 8 < 4 ? step % 8 : 7 - step % 8;
            const double note = turn == 3 ? chord[1] + 24.0 : chord[static_cast<std::size_t>(1 + turn)] + 12.0;
            pluck(track.synths, at + 0.25 * step * track.beat, note, 0.28 * (step % 4 ? 0.7 : 1.0), step % 2 ? 0.6 : -0.6, 800.0 + 3000.0 * x, 0.4);
        }
        kick(track.drums, at, 0.5 + 0.3 * x, 45.0, 0.5);
        for (int step = 0; step < 8; ++step) {
            hat(track.drums, at + 0.5 * step * track.beat, step % 2 ? 0.12 * x : 0.05, step % 2 ? 0.4 : -0.4, 0.05);
        }
        if (bar >= High) {
            bows(track.strings, at, track.bar - 0.05, in(Theme, bar - High), 0.75 * x, 0.35, 2800.0);
            taiko(track.drums, at, 0.55 * x, 58.0, -0.2);
            taiko(track.drums, at + 2.5 * track.beat, 0.35 * x, 72.0, 0.3);
            deep(track.bass, at + 2.5 * track.beat, 0.8 * track.beat, chord[0], 0.4, 1.4, 0.03);
        }
    }
    boomAt(track.drums, Rest * track.bar, 0.8, 34.0, 4.5);
    track.synths.echo(0.75 * track.beat, 0.5, 0.4);
    track.synths.reverb(4.0, 0.8);
    track.strings.reverb(4.0, 0.9);
    track.drums.reverb(2.4, 0.45);
    track.balance(-26.0, -23.0, -22.0, -22.0);
}

// A hunt at night, 132: a cold bass, it runs, it gets worse, it is cut off.
void nightfall(Track& track) {
    constexpr std::array<double, 4> Roots{29, 29, 32, 28}; // F F Ab E
    constexpr int Chase = 16, Worse = 48, Cut = 72;
    const Course press{{0, 0.1}, {Chase, 0.45}, {Worse, 0.7}, {Cut, 1.0}};
    for (int bar = 0; bar < Cut; ++bar) {
        const double at = bar * track.bar;
        const double x = press(bar);
        const double root = in(Roots, bar / 2);
        for (int step = 0; step < 16; ++step) {
            constexpr std::array<int, 16> Steps{0, 0, 12, 0, 7, 0, 0, 10, 0, 0, 12, 0, 1, 0, 13, 0};
            pluck(track.bass, at + 0.25 * step * track.beat, root + 12.0 + in(Steps, step), step % 4 ? 0.65 : 0.95, 0.0, 180.0 + 1500.0 * x * (0.6 + 0.4 * std::sin(Tau * (bar + step / 16.0) / 8.0)), 0.18);
        }
        deep(track.bass, at, track.bar - 0.05, root, 0.45, 1.3, 0.02);
        metal(track.synths, at + (bar % 2 ? 2.75 : 1.5) * track.beat, 0.35, bar % 2 ? 0.6 : -0.6, bar % 2 ? 247.0 : 185.0, 2.0);
        if (bar % 2 == 0) {
            pad(track.synths, at, 2.0 * track.bar - 0.1, root + 24.0, 0.5, 150.0, 500.0 + 1200.0 * x);
            bows(track.strings, at, 2.0 * track.bar - 0.1, root + 36.0, 0.3, 1.0, 700.0 + 1000.0 * x);
        }
        for (int step = 0; step < 8; ++step) {
            hat(track.drums, at + 0.5 * step * track.beat, bar < Chase ? 0.05 : 0.10, step % 2 ? 0.4 : -0.4, step % 2 ? 0.06 : 0.025);
        }
        if (bar < Chase) {
            kick(track.drums, at, 0.6, 45.0, 0.5);
            continue;
        }
        for (int beat = 0; beat < 4; ++beat) {
            kick(track.drums, at + beat * track.beat, 0.95, 48.0, 0.3);
        }
        kick(track.drums, at + 2.75 * track.beat, 0.6, 48.0, 0.25);
        snare(track.drums, at + track.beat, 0.5);
        snare(track.drums, at + 3.0 * track.beat, 0.55);
        for (int step = 0; step < 16; ++step) { // strings that run
            constexpr std::array<int, 8> Run{0, 3, 7, 3, 8, 7, 3, 1};
            spiccato(track.strings, at + 0.25 * step * track.beat, root + 36.0 + in(Run, step), (step % 4 ? 0.3 : 0.5) * x, -0.35, 0.16);
            if (bar >= Worse) {
                spiccato(track.strings, at + 0.25 * step * track.beat, root + 48.0 + in(Run, step + 3), (step % 4 ? 0.3 : 0.45) * x, 0.4, 0.16);
            }
        }
        if (bar >= Worse) {
            brassAt(track.synths, at, 1.5 * track.beat, root + 12.0 + (bar % 2 ? 1.0 : 0.0), 0.5 + 0.4 * x, 1200.0 + 2600.0 * x);
            for (int step = 0; step < 8; ++step) {
                taiko(track.drums, at + 0.5 * step * track.beat, 0.2 + 0.3 * x, step % 3 ? 88.0 : 62.0, step % 2 ? 0.5 : -0.5);
            }
        }
        if (bar % 8 == 7) {
            for (int step = 0; step < 8; ++step) {
                snare(track.drums, at + (2.0 + 0.25 * step) * track.beat, 0.15 + 0.06 * step, 0.2);
            }
        }
    }
    riser(track.synths, (Chase - 4) * track.bar, 4.0 * track.bar, 0.8);
    riser(track.synths, (Cut - 8) * track.bar, 8.0 * track.bar, 1.4);
    track.synths.echo(0.75 * track.beat, 0.5, 0.35);
    track.synths.reverb(2.2, 0.45);
    track.strings.reverb(1.8, 0.45);
    track.drums.reverb(0.9, 0.25);
    track.balance(-20.0, -19.5, -23.0, -23.0);
    track.shape([&track](double bar) { return bar < Cut ? 1.0 : rise(Cut * track.bar + 0.03 - bar * track.bar, 0.03); }); // hard
}

// Inside a head, 76: strings that rub, a heart, a shock, nothing.
void insideTheMind(Track& track) {
    constexpr int Heart = 18, Shock = 44;
    const Course press{{0, 0.25}, {Heart, 0.5}, {Shock, 1.0}};
    constexpr std::array<double, 6> Cluster{59, 60, 61.5, 66, 67, 72.5};
    for (int bar = 0; bar < Shock; bar += 4) {
        const double x = press(bar);
        const double seconds = 4.0 * track.bar - 0.5;
        for (std::size_t voice = 0; voice < Cluster.size(); ++voice) {
            const double at = bar * track.bar + 0.5 * chance(bar, static_cast<int>(voice));
            const double bend = 3.0 * (chance(bar + 1, static_cast<int>(voice)) - 0.5) * (0.5 + x);
            const double from = Cluster[voice] + (bar % 8 == 4 ? 12.0 : 0.0) - 2.0 * chance(bar, 9);
            for (int side = -1; side <= 1; side += 2) {
                track.strings.note(at, seconds + 0.9, 0.3, side * (0.25 + 0.12 * static_cast<double>(voice)),
                                   [saw = Saw(0.17 * static_cast<double>(voice)), filter = Sweep(), from, bend, seconds, side, x](double t) mutable {
                                       const double shiver = 1.0 + 0.4 * x * std::sin(Tau * (9.0 + 3.0 * x) * t + side);
                                       filter.step(saw.next(pitch(from + bend * rise(t, seconds)) * (1.0 + 0.0025 * side)), 500.0 + 2800.0 * x * rise(t, seconds), 1.0);
                                       return filter.low() * shiver * rise(t, 0.4 * seconds) * (t < seconds ? 1.0 : 1.0 - rise(t - seconds, 0.9));
                                   });
            }
        }
        deep(track.bass, bar * track.bar, 4.0 * track.bar - 0.4, bar % 8 ? 25.0 : 26.0, 0.5 + 0.3 * x, 1.1, 1.5);
        boomAt(track.bass, (bar + 2.75) * track.bar, 0.7, 30.0, 3.5);
        riser(track.synths, (bar + 2) * track.bar, 2.0 * track.bar, 0.25 + 0.5 * x);
    }
    for (int beat = 0; beat < 4 * Shock; ++beat) { // the heart: every second beat, then every one
        const double bar = beat / 4.0;
        if (bar < Heart ? beat % 8 == 0 : bar < 32 ? beat % 2 == 0 : true) {
            const double x = press(bar);
            kick(track.drums, beat * track.beat, 0.5 + 0.5 * x, 41.0, 0.32);
            kick(track.drums, beat * track.beat + 0.28, 0.3 + 0.35 * x, 47.0, 0.24);
        }
    }
    constexpr std::array<double, 7> Box{86, 85, 80, 87, 81, 79, 74};
    for (int note = 0; note < 40; ++note) { // the music box, out of tune
        const double at = (1.1 * note + 0.5 * chance(note, 2)) * track.bar;
        if (at < (Shock - 1) * track.bar) {
            bell(track.synths, at, in(Box, note), 0.25, 1.6 * chance(note, 3) - 0.8, 0.6 * (chance(note, 4) - 0.5));
            metal(track.synths, at + 1.7 * track.beat, 0.10, 0.8 - 1.6 * chance(note, 5), 400.0 + 700.0 * chance(note, 6), 2.5);
        }
    }
    track.synths.reverb(4.0, 0.8);
    track.strings.reverb(3.6, 0.8);
    track.drums.reverb(1.8, 0.3);
    track.balance(-22.0, -21.0, -26.0, -22.0);
    const double shock = Shock * track.bar;
    // Everything stops in the strike itself; what is left is a ringing in the ears.
    track.shape([](double bar) { return bar < Shock ? 1.0 : 1.0 - rise(bar - Shock, 0.02); });
    boomAt(track.drums, shock, 0.55, 31.0, 5.0);
    boomAt(track.bass, shock, 0.25, 26.0, 5.0);
    for (const double note : {71.0, 72.0, 77.4, 84.0}) {
        bows(track.strings, shock, 0.25, note, 0.12, 0.003, 7000.0);
    }
    track.synths.note(shock, track.length - shock - 1.0, 0.02, 0.0, [&track, shock](double t) { return std::sin(Tau * 6200.0 * t) * swell(t, track.length - shock - 1.0, 0.8, 7.0); });
}

// Trap, 144: dark bells, the drop, a break, the hook, out.
void empire808(Track& track) {
    constexpr std::array<double, 4> Roots{37, 37, 33, 36}; // C# C# A C
    constexpr std::array<double, 16> Tune{73, 0, 76, 0, 80, 0, 79, 76, 73, 0, 72, 0, 73, 0, 68, 0};
    constexpr int Drop = 16, Break = 48, Hook = 56, Out = 80;
    for (int bar = 0; bar < 88; ++bar) {
        const double at = bar * track.bar;
        const double root = in(Roots, bar / 2);
        const bool beats = (bar >= Drop && bar < Break) || (bar >= Hook && bar < Out);
        const bool hook = bar >= Hook && bar < Out;
        for (int step = 0; step < 8; ++step) { // one tune over two bars
            if (const double note = in(Tune, step + 8 * (bar % 2)); note > 0.0) {
                bell(track.synths, at + 0.5 * step * track.beat, note + (bar / 2 % 4 == 2 ? 1.0 : 0.0), bar >= Out ? 0.3 : 0.45, step % 2 ? 0.4 : -0.4);
            }
        }
        if (bar % 2 == 0) {
            pad(track.synths, at, 2.0 * track.bar - 0.1, root + 24.0, 0.35, 150.0, 700.0);
            if (hook || bar < Drop || (bar >= Break && bar < Hook)) {
                for (const double above : {24.0, 31.0, 36.0}) {
                    bows(track.strings, at, 2.0 * track.bar - 0.2, root + above, hook ? 0.6 : 0.3, 0.6, hook ? 2400.0 : 900.0);
                }
            }
        }
        if (!beats) {
            if (bar % 4 == 0) {
                bass808(track.bass, at, 3.0 * track.beat, root - 12.0, root - 12.0, 0.4);
                kick(track.drums, at, 0.4, 44.0, 0.5);
            }
            hat(track.drums, at + 2.0 * track.beat, 0.10, 0.3, 0.06);
            continue;
        }
        const int kind = bar % 4;
        constexpr std::array<std::array<double, 4>, 4> Kicks{{{0.0, 1.5, 2.5, -1.0}, {0.0, 0.75, 2.75, -1.0}, {0.0, 1.5, 3.0, 3.5}, {0.0, 1.0, 2.75, 3.25}}};
        for (const double beat : Kicks[static_cast<std::size_t>(kind)]) {
            if (beat >= 0.0) {
                kick(track.drums, at + beat * track.beat, 0.9, 50.0, 0.28);
                bass808(track.bass, at + beat * track.beat, (beat == 0.0 ? 1.45 : 0.9) * track.beat, root - 12.0, kind == 3 && beat > 3.0 ? root : root - 12.0, 0.95);
            }
        }
        clap(track.drums, at + 2.0 * track.beat, 0.8); // half time
        snare(track.drums, at + 2.0 * track.beat, 0.4);
        for (int step = 0; step < 8; ++step) {
            const double from = at + 0.5 * step * track.beat;
            const int rolls = kind == 1 && step == 6 ? 4 : kind == 3 && step >= 6 ? 3 : 1; // the rolls
            for (int roll = 0; roll < rolls; ++roll) {
                hat(track.drums, from + 0.5 * roll / rolls * track.beat, 0.24 - 0.03 * roll, step % 2 ? 0.25 : -0.25, 0.035);
            }
        }
        if (hook) {
            brassAt(track.synths, at, 0.8 * track.beat, root + 12.0, 0.5, 2200.0);
            for (int step = 0; step < 8; ++step) {
                pluck(track.synths, at + 0.5 * step * track.beat, root + 36.0 + (step % 3 == 2 ? 7.0 : 0.0), 0.3, step % 2 ? 0.6 : -0.6, 2600.0, 0.25);
            }
        }
    }
    for (const int from : {Drop, Hook}) {
        riser(track.synths, (from - 2) * track.bar, 2.0 * track.bar, 1.1);
        boomAt(track.drums, from * track.bar, 0.9, 38.0, 2.5);
    }
    track.synths.echo(0.75 * track.beat, 0.4, 0.3);
    track.synths.reverb(2.6, 0.5);
    track.strings.reverb(2.6, 0.6);
    track.drums.reverb(0.6, 0.15);
    track.balance(-20.0, -18.0, -23.0, -28.0);
    track.shape(Course{{0, 1}, {82, 1}, {89.6, 0.1}});
}

// A city in the rain, 118: pads and rain, a lead from another decade, out of sight.
void cyberpunkRain(Track& track) {
    constexpr std::array<Chord, 4> Chords{{{33, 57, 60, 64}, {29, 57, 60, 65}, {36, 55, 60, 64}, {31, 55, 59, 62}}}; // Am F C G
    constexpr std::array<double, 16> Lead{76, 0, 79, 81, 0, 79, 76, 74, 72, 0, 74, 76, 0, 71, 69, 0};
    constexpr int Drive = 16, Fade = 62;
    { // the rain is heard from the first to the last bar
        Stage rain(track.length, true);
        rain.bed(0.35, Pass::High, 1800.0, 0.6, [w = rain.wander(9.0, 1)](double t) { return 0.7 + 0.3 * w(t); });
        rain.events(0.0, track.length, 0.012, [&rain](double at, int i) {
            rain.tone(at, 0.04, 0.4 * chance(i, 1) * chance(i, 2), 1.9 * chance(i, 3) - 0.95, 1500.0 + 4200.0 * chance(i, 4), 1, 1.0, [](double t) { return hit(t, 0.0005, 0.02); });
        });
        rain.scale([](double) { return 0.10; });
        track.synths.add(rain);
    }
    for (int bar = 0; bar < 76; ++bar) {
        const double at = bar * track.bar;
        const Chord& chord = chordOf(Chords, bar, 2);
        if (bar % 2 == 0) {
            for (std::size_t voice = 1; voice < 4; ++voice) {
                pad(track.synths, at, 2.0 * track.bar - 0.1, chord[voice], 0.5, 300.0, bar < Drive ? 1500.0 : 2300.0);
                bows(track.strings, at, 2.0 * track.bar - 0.1, chord[voice] + 12.0, 0.4, 1.0, 1300.0);
            }
        }
        if (bar < Drive) {
            deep(track.bass, at, track.bar - 0.1, chord[0], 0.5, 1.2, 0.2);
            if (bar >= 8) {
                kick(track.drums, at, 0.5, 46.0, 0.4);
                hat(track.drums, at + 2.0 * track.beat, 0.12, 0.3, 0.06);
            }
            continue;
        }
        for (int step = 0; step < 16; ++step) {
            pluck(track.bass, at + 0.25 * step * track.beat, chord[0] + (step % 4 == 2 ? 12.0 : 0.0), step % 4 ? 0.7 : 0.95, 0.0, 900.0, 0.2);
        }
        for (int beat = 0; beat < 4; ++beat) {
            kick(track.drums, at + beat * track.beat, 0.9, 49.0, 0.32);
            hat(track.drums, at + (beat + 0.5) * track.beat, 0.22, 0.2, 0.09);
            hat(track.drums, at + (beat + 0.25) * track.beat, 0.08, -0.4, 0.03);
        }
        snare(track.drums, at + track.beat, 0.7);
        clap(track.drums, at + track.beat, 0.4);
        snare(track.drums, at + 3.0 * track.beat, 0.7);
        clap(track.drums, at + 3.0 * track.beat, 0.4);
        if ((bar - Drive) % 16 >= 4) { // the lead leaves room now and then
            for (int step = 0; step < 8; ++step) {
                if (const double note = in(Lead, step + 8 * (bar % 2)); note > 0.0) {
                    lead(track.synths, at + 0.5 * step * track.beat, 0.55 * track.beat, note, 0.5, 2800.0);
                }
            }
        } else {
            for (int step = 0; step < 16; ++step) {
                pluck(track.synths, at + 0.25 * step * track.beat, chord[static_cast<std::size_t>(1 + step % 3)] + 12.0, 0.35, step % 2 ? 0.6 : -0.6, 2200.0, 0.2);
            }
        }
        if (bar % 8 == 7) {
            for (int step = 0; step < 6; ++step) {
                taiko(track.drums, at + (2.5 + 0.25 * step) * track.beat, 0.5, 150.0 - 14.0 * step, 0.6 - 0.24 * step);
            }
        }
    }
    track.synths.echo(0.75 * track.beat, 0.45, 0.3);
    track.synths.reverb(3.0, 0.55);
    track.strings.reverb(3.0, 0.7);
    track.drums.reverb(1.2, 0.3);
    track.balance(-20.0, -20.0, -22.0, -27.0);
    track.shape(Course{{0, 0.6}, {3, 1}, {Fade, 1}, {70, 0.4}, {78.4, 0.03}});
}

// The hero comes home, 84: a cello and a piano, the whole orchestra, one last chord.
void beyondTheHorizon(Track& track) {
    constexpr std::array<Chord, 8> Chords{{{38, 57, 62, 66}, {45, 57, 61, 64}, {47, 59, 62, 66}, {43, 59, 62, 67}, {38, 57, 62, 69}, {43, 59, 62, 67}, {40, 59, 64, 67}, {45, 57, 61, 64}}}; // D A Bm G D G Em A
    constexpr std::array<std::array<double, 2>, 8> Song{{{66, 69}, {64, 61}, {62, 66}, {67, 71}, {69, 74}, {71, 67}, {64, 67}, {69, 73}}};
    constexpr int Orchestra = 14, Chorale = 24, Final = 36;
    const Course press{{0, 0.2}, {Orchestra, 0.45}, {Chorale, 0.8}, {Final, 1.0}};
    double before = 66.0;
    for (int bar = 0; bar < Final; ++bar) {
        const double at = bar * track.bar;
        const double x = press(bar);
        const Chord& chord = chordOf(Chords, bar);
        const auto& song = in(Song, bar);
        for (int step = 0; step < 8; ++step) { // the piano rolls the chord
            constexpr std::array<int, 8> Steps{0, 1, 2, 3, 2, 3, 1, 2};
            const auto voice = static_cast<std::size_t>(in(Steps, step));
            piano(track.synths, at + 0.5 * step * track.beat, chord[voice] + (voice > 0 && step >= 4 ? 12.0 : 0.0), step == 0 ? 0.55 : 0.32, 0.1 * step - 0.35, 3.0);
        }
        if (bar >= 2 && bar < Orchestra) {
            cello(track.strings, at, 2.4 * track.beat, song[0] - 12.0, 0.9, before - 12.0);
            cello(track.strings, at + 2.5 * track.beat, 1.4 * track.beat, song[1] - 12.0, 0.8, song[0] - 12.0);
        }
        before = song[1];
        deep(track.bass, at, track.bar - 0.1, chord[0] - (chord[0] > 40.0 ? 12.0 : 0.0), 0.4 + 0.4 * x, 0.9, 0.15);
        if (bar < 8) {
            taiko(track.drums, at, 0.12, 48.0, 0.0);
            continue;
        }
        for (std::size_t voice = 1; voice < 4; ++voice) {
            bows(track.strings, at, track.bar - 0.05, chord[voice], 0.35 * x, 0.5, 900.0 + 1800.0 * x);
        }
        if (bar < Orchestra) {
            taiko(track.drums, at, 0.2, 52.0, 0.0);
            continue;
        }
        for (const double octave : {0.0, 12.0}) {
            bows(track.strings, at, 2.4 * track.beat, song[0] + octave, 0.6 * x, 0.18, 3000.0);
            bows(track.strings, at + 2.5 * track.beat, 1.4 * track.beat, song[1] + octave, 0.6 * x, 0.15, 3000.0);
        }
        for (const double beat : {0.0, 2.0, 2.5, 3.5}) {
            taiko(track.drums, at + beat * track.beat, (beat == 0.0 ? 0.9 : 0.45) * x, beat == 0.0 ? 54.0 : 74.0, beat == 0.0 ? 0.0 : 0.3);
        }
        brassAt(track.synths, at, 3.4 * track.beat, chord[0] + 12.0, 0.45 * x, 1600.0);
        if (bar >= Chorale) {
            for (std::size_t voice = 1; voice < 4; ++voice) {
                choir(track.strings, at, track.bar - 0.1, chord[voice] + (voice == 3 ? 0.0 : 12.0), 0.45, Vowel::Ah);
            }
            brassAt(track.synths, at, 2.2 * track.beat, song[0], 0.4, 2600.0);
            brassAt(track.synths, at + 2.5 * track.beat, 1.2 * track.beat, song[1], 0.4, 2600.0);
            if (bar % 4 == 0) {
                boomAt(track.drums, at, 0.9, 36.0, 3.0);
                metal(track.drums, at, 0.12, 0.3, 370.0, 3.0);
            }
        }
    }
    const double end = Final * track.bar;
    boomAt(track.drums, end, 1.3, 32.0, 6.0);
    for (int step = 0; step < 24; ++step) { // the roll under the chord
        taiko(track.drums, end + 0.09 * step, 0.35 * (1.0 - step / 26.0), 60.0, step % 2 ? 0.3 : -0.3);
    }
    deep(track.bass, end, 8.0, 26.0, 0.8, 1.0, 0.03);
    for (const double note : {50.0, 57.0, 62.0, 66.0, 69.0, 74.0}) {
        bows(track.strings, end, 8.5, note, 0.5, 0.1, 2600.0);
        choir(track.strings, end, 7.5, note, 0.3, Vowel::Ah);
        brassAt(track.synths, end, 6.0, note, 0.35, 2200.0);
        piano(track.synths, end, note, 0.5, 0.0, 9.0);
    }
    track.synths.reverb(3.6, 0.55);
    track.strings.reverb(3.8, 0.75);
    track.drums.reverb(3.0, 0.5);
    track.balance(-24.0, -23.0, -23.0, -20.0);
    track.shape(Course{{0, 1}, {38, 1}, {41.8, 0.05}});
}

// Interfaces, 124: exact clicks, a garage beat, a clean end.
void chronos(Track& track) {
    constexpr std::array<Chord, 4> Chords{{{41, 60, 63, 68}, {37, 60, 65, 68}, {44, 58, 63, 67}, {39, 58, 62, 67}}}; // Fm7 Db Ab Eb
    constexpr int Beat = 8, Clean = 40, Last = 44;
    for (int bar = 0; bar < Last; ++bar) {
        const double at = bar * track.bar;
        const Chord& chord = chordOf(Chords, bar, 2);
        for (int step = 0; step < 16; ++step) { // no two clicks at the same place in the room
            const int key = step + 16 * (bar % 2);
            if (chance(key, 1) > (bar < Beat ? 0.35 : 0.55)) {
                tick(track.drums, at + 0.25 * step * track.beat, 1400.0 + 3600.0 * std::floor(4.0 * chance(key, 2)) / 4.0, 0.35 + 0.2 * chance(key, 3), 1.6 * chance(key, 4) - 0.8);
            }
        }
        if (bar % 2 == 0) {
            for (std::size_t voice = 1; voice < 4; ++voice) {
                pad(track.synths, at, 2.0 * track.bar - 0.1, chord[voice], 0.4, 250.0, 1700.0);
                if (bar >= 4) {
                    bows(track.strings, at, 2.0 * track.bar - 0.1, chord[voice] + 12.0, 0.35, 1.0, 1500.0);
                }
            }
            deep(track.bass, at, (bar < Beat || bar >= Clean ? 1.8 : 0.6) * track.bar, chord[0] - 12.0, 0.6, 1.2, 0.05);
        }
        for (const double beat : {0.75, 1.5, 2.75, 3.5}) {
            pluck(track.synths, at + beat * track.beat, chord[static_cast<std::size_t>(1 + static_cast<int>(beat * 4.0) % 3)] + 24.0, 0.35, beat > 2.0 ? 0.5 : -0.5, 2600.0, 0.3);
        }
        if (bar < Beat || bar >= Clean) {
            continue;
        }
        const double late = 0.09 * track.beat; // the swing
        kick(track.drums, at, 0.9, 49.0, 0.3);
        kick(track.drums, at + 1.75 * track.beat + late, 0.6, 49.0, 0.25);
        kick(track.drums, at + 2.5 * track.beat, 0.8, 49.0, 0.28);
        clap(track.drums, at + track.beat, 0.55);
        clap(track.drums, at + 3.0 * track.beat, 0.6);
        for (int step = 0; step < 8; ++step) {
            hat(track.drums, at + 0.5 * step * track.beat + (step % 2 ? late : 0.0), step % 2 ? 0.2 : 0.08, step % 2 ? 0.3 : -0.3, step % 2 ? 0.05 : 0.025);
        }
        deep(track.bass, at + 1.75 * track.beat + late, 0.6 * track.beat, chord[0] - 12.0, 0.7, 2.2, 0.01);
        deep(track.bass, at + 2.5 * track.beat, 1.1 * track.beat, chord[0] - (bar % 2 ? 5.0 : 12.0), 0.7, 2.2, 0.01);
        if (bar >= 24) { // a voice, cut to pieces
            const double note = chord[static_cast<std::size_t>(1 + bar % 3)] + 12.0;
            for (const double beat : {0.5, 1.25, 3.25}) {
                sing(track.synths, at + beat * track.beat, 0.3, 0.7, beat - 1.5 > 0.0 ? 0.4 : -0.4, pitch(note), 0.05, 0.0, bar, [](double t) { return swell(t, 0.3, 0.02, 0.12); }, beat > 1.0 ? Vowel::Oo : Vowel::Ah);
            }
        }
    }
    const double end = Last * track.bar;
    kick(track.drums, end, 0.9, 46.0, 0.6);
    deep(track.bass, end, 2.5, 29.0, 0.6, 1.0, 0.02);
    for (const double note : {77.0, 80.0, 84.0, 89.0}) {
        bell(track.synths, end + 0.02 * (note - 77.0), note, 0.35, 0.1 * (note - 83.0));
    }
    track.synths.echo(0.75 * track.beat, 0.45, 0.35);
    track.synths.reverb(2.4, 0.5);
    track.strings.reverb(2.8, 0.7);
    track.drums.reverb(0.7, 0.15);
    track.balance(-20.0, -20.0, -22.0, -28.0);
    track.shape(Course{{0, 1}, {44.5, 1}, {46.4, 0.05}});
}

// The deep, 70: a bed that never begins and never ends; everything takes its time.
void abyssalTrench(Track& track) {
    constexpr int Beds = 12; // even parts of the piece, whatever its bars are
    constexpr std::array<Chord, 6> Chords{{{33, 57, 64, 67}, {29, 57, 60, 64}, {36, 55, 62, 64}, {28, 55, 59, 66}, {33, 60, 64, 71}, {26, 57, 62, 65}}};
    const double part = track.length / Beds;
    for (int bed = 0; bed < Beds; ++bed) {
        const double at = bed * part;
        const Chord& chord = chordOf(Chords, bed);
        for (std::size_t voice = 1; voice < 4; ++voice) {
            pad(track.synths, at + 1.5 * static_cast<double>(voice), part + 1.0, chord[voice], 0.5, 160.0, 900.0);
            bows(track.strings, at + 2.0 * static_cast<double>(voice), part - 1.0, chord[voice], 0.35, 5.0, 750.0);
        }
        deep(track.bass, at, part + 0.5, chord[0], 0.7, 0.8, 4.0);
        for (int drop = 0; drop < 5; ++drop) {
            const int key = 10 * bed + drop;
            bell(track.synths, at + part * (drop + 0.7 * chance(key, 1)) / 5.0, chord[static_cast<std::size_t>(1 + drop % 3)] + 24.0, 0.05 + 0.07 * chance(key, 2), 1.7 * chance(key, 3) - 0.85);
        }
    }
    const int pulses = static_cast<int>(std::lround(track.length / track.bar * 2.0)); // slower than a resting heart
    for (int pulse = 0; pulse < pulses; ++pulse) {
        const double at = track.length * pulse / pulses;
        kick(track.drums, at, pulse % 4 ? 0.35 : 0.6, 38.0, 0.8);
        if (pulse % 8 == 4) {
            taiko(track.drums, at, 0.2, 47.0, pulse % 16 == 4 ? 0.5 : -0.5);
        }
    }
    track.synths.echo(1.5 * track.beat, 0.55, 0.5);
    track.synths.reverb(6.0, 1.1);
    track.strings.reverb(6.0, 1.1);
    track.drums.reverb(5.0, 0.8);
    track.balance(-29.0, -22.0, -22.0, -26.0);
}

} // namespace

const std::vector<Score>& sceneScores() {
    static const std::vector<Score> list{{"event_horizon", eventHorizon}, {"cold_case_files", coldCase},     {"terra_nova", terraNova},
                                         {"nightfall_protocol", nightfall}, {"inside_the_mind", insideTheMind}, {"808_empire", empire808},
                                         {"cyberpunk_rain", cyberpunkRain}, {"beyond_the_horizon", beyondTheHorizon}, {"chronos", chronos},
                                         {"abyssal_trench", abyssalTrench}};
    return list;
}

} // namespace Synthesis
