// Five genres of eight bars each, which repeat for as long as a scene needs.

#include "Track.h"

namespace Synthesis {

namespace {

// Wide pads, an arpeggio with echo, a sub drone.
void sciFi(Track& track) {
    constexpr std::array<Chord, 4> Chords{{{38, 57, 60, 64}, {34, 57, 62, 65}, {41, 57, 60, 67}, {36, 55, 62, 64}}}; // Dm9, Bbmaj7, Fadd9, Cadd9
    for (int bar = 0; bar < 8; ++bar) {
        const Chord& chord = Chords[static_cast<std::size_t>(bar / 2)];
        const double at = bar * track.bar;
        if (bar % 2 == 0) {
            for (std::size_t voice = 1; voice < 4; ++voice) {
                pad(track.synths, at, 2.0 * track.bar - 0.3, chord[voice], 0.55, 250.0, 2300.0);
                bows(track.strings, at, 2.0 * track.bar - 0.3, chord[voice] + (voice == 3 ? 12.0 : 0.0), 0.5, 1.3, 1500.0);
            }
            deep(track.bass, at, 2.0 * track.bar - 0.2, chord[0] - 12.0, 0.8, 1.1, 0.5);
        }
        constexpr std::array<int, 16> Steps{1, 2, 3, 2, 1, 3, 2, 3, 1, 2, 3, 1, 2, 3, 1, 3};
        for (int step = 0; step < 16; ++step) {
            const double note = chord[static_cast<std::size_t>(Steps[static_cast<std::size_t>(step)])] + (step % 4 == 2 ? 24.0 : 12.0);
            const double open = 0.5 - 0.5 * std::cos(Tau * (at + step * 0.25 * track.beat) / track.length);
            pluck(track.synths, at + step * 0.25 * track.beat, note, 0.32 * (step % 4 == 0 ? 1.0 : 0.7), step % 2 ? 0.55 : -0.55, 700.0 + 3000.0 * open, 0.35);
        }
        deep(track.bass, at + 2.5 * track.beat, 0.4 * track.beat, chord[0], 0.5, 1.6, 0.01);
        kick(track.drums, at, 0.9, 43.0, 0.7);
        kick(track.drums, at + 2.5 * track.beat, 0.55, 43.0, 0.5);
        for (int step = 0; step < 8; ++step) {
            hat(track.drums, at + (step + 0.5) * 0.5 * track.beat, step % 2 ? 0.10 : 0.06, step % 2 ? 0.4 : -0.4, 0.04);
        }
        snare(track.drums, at + 2.0 * track.beat, 0.22);
    }
    track.synths.echo(0.75 * track.beat, 0.55, 0.5);
    track.synths.reverb(3.6, 0.7);
    track.strings.reverb(4.0, 0.9);
    track.drums.reverb(1.6, 0.35);
    track.balance(-24.0, -21.0, -21.0, -25.0);
}

// Drums, hits and strings that press on until the last bar; then the loop falls back.
void trailer(Track& track) {
    constexpr std::array<Chord, 4> Chords{{{36, 60, 63, 67}, {32, 60, 63, 68}, {39, 58, 63, 67}, {34, 58, 62, 65}}}; // Cm Ab Eb Bb
    for (int bar = 0; bar < 8; ++bar) {
        const Chord& chord = Chords[static_cast<std::size_t>(bar % 4)];
        const double at = bar * track.bar;
        const double press = bar / 7.0;
        for (int step = 0; step < 16; ++step) { // the ostinato
            constexpr std::array<int, 8> Steps{1, 2, 1, 3, 1, 2, 3, 2};
            const double loud = (step % 4 == 0 ? 1.0 : 0.65) * (0.45 + 0.55 * press);
            const double note = chord[static_cast<std::size_t>(Steps[static_cast<std::size_t>(step % 8)])];
            spiccato(track.strings, at + step * 0.25 * track.beat, note, 0.55 * loud, -0.35);
            if (bar >= 4) {
                spiccato(track.strings, at + step * 0.25 * track.beat, note + 12.0, 0.4 * loud, 0.4);
            }
        }
        bows(track.strings, at, track.bar - 0.1, chord[1 + static_cast<std::size_t>(bar % 3)] + 12.0, 0.25 + 0.45 * press, 0.25, 1200.0 + 2200.0 * press);
        for (int step = 0; step < 8; ++step) {
            deep(track.bass, at + 0.5 * step * track.beat, 0.36 * track.beat, chord[0], step % 4 == 0 ? 0.9 : 0.6, 2.2, 0.008);
        }
        deep(track.bass, at, track.bar - 0.2, chord[0] - 12.0, 0.6, 1.0, 0.05);
        constexpr std::array<double, 7> Beats{0.0, 0.75, 1.5, 2.0, 2.75, 3.0, 3.5};
        for (std::size_t hit = 0; hit < Beats.size(); ++hit) {
            if (bar >= 2 || hit % 3 == 0) {
                taiko(track.drums, at + Beats[hit] * track.beat, (hit % 3 == 0 ? 0.9 : 0.5) * (0.6 + 0.4 * press), hit % 2 ? 78.0 : 58.0, hit % 2 ? 0.35 : -0.3);
            }
        }
        if (bar >= 6) {
            for (int step = 0; step < 16; ++step) { // the run into the end
                taiko(track.drums, at + 0.25 * step * track.beat, 0.12 + 0.018 * step * (bar - 5), 105.0, step % 2 ? 0.6 : -0.6);
            }
        }
        if (bar % 4 == 0) {
            boomAt(track.drums, at, 1.1, 36.0, 3.2);
            metal(track.drums, at, 0.18, 0.0, 311.0, 2.4);
        }
        if (bar % 2 == 0) { // the orchestra hits
            for (std::size_t voice = 0; voice < 4; ++voice) {
                brassAt(track.synths, at, 1.6 * track.beat, chord[voice] + (voice == 0 ? 12.0 : 0.0), 0.5 + 0.3 * press, 1500.0 + 2500.0 * press);
            }
        } else {
            brassAt(track.synths, at + 2.0 * track.beat, 1.8 * track.beat, chord[0] + 12.0, 0.5 + 0.4 * press, 900.0 + 2000.0 * press);
        }
    }
    riser(track.synths, 4.0 * track.bar, 4.0 * track.bar, 0.9);
    track.strings.reverb(2.6, 0.6);
    track.drums.reverb(2.2, 0.5);
    track.synths.reverb(2.8, 0.6);
    track.balance(-19.0, -21.0, -22.0, -22.0);
}

// Marimba and piano count along; nothing hurries.
void documentary(Track& track) {
    constexpr std::array<Chord, 4> Chords{{{45, 57, 60, 64}, {41, 57, 60, 65}, {36, 55, 60, 64}, {43, 55, 59, 62}}}; // Am F C G
    for (int bar = 0; bar < 8; ++bar) {
        const Chord& chord = Chords[static_cast<std::size_t>(bar / 2)];
        const double at = bar * track.bar;
        for (int step = 0; step < 8; ++step) {
            constexpr std::array<int, 8> Steps{1, 3, 2, 3, 1, 3, 2, 1};
            const double loud = step % 4 == 0 ? 0.6 : step % 2 ? 0.32 : 0.42;
            marimba(track.synths, at + 0.5 * step * track.beat, chord[static_cast<std::size_t>(Steps[static_cast<std::size_t>(step)])] + 12.0, loud, step % 2 ? 0.35 : -0.35);
        }
        constexpr std::array<double, 8> Melody{76, 74, 72, 69, 67, 72, 74, 71};
        piano(track.synths, at + (bar % 2 ? 1.5 : 0.0) * track.beat, Melody[static_cast<std::size_t>(bar)], 0.55, 0.15);
        piano(track.synths, at + 3.0 * track.beat, chord[2] + 12.0, 0.25, -0.2);
        if (bar % 2 == 0) {
            piano(track.synths, at, chord[0], 0.4, -0.1, 4.0);
            deep(track.bass, at, 1.9 * track.bar, chord[0] - (chord[0] > 40.0 ? 12.0 : 0.0), 0.6, 0.8, 0.12);
            for (std::size_t voice = 1; voice < 4; ++voice) {
                bows(track.strings, at, 2.0 * track.bar - 0.4, chord[voice], 0.45, 1.6, 1000.0);
            }
        }
        deep(track.bass, at + 3.5 * track.beat, 0.4 * track.beat, chord[0], 0.25, 0.8, 0.02);
        for (int step = 0; step < 16; ++step) {
            hat(track.drums, at + 0.25 * step * track.beat, step % 4 == 2 ? 0.20 : 0.07, step % 2 ? 0.3 : -0.3, step % 4 == 2 ? 0.07 : 0.03);
        }
        kick(track.drums, at, 0.4, 52.0, 0.3);
        kick(track.drums, at + 2.5 * track.beat, 0.25, 52.0, 0.3);
    }
    track.synths.echo(1.5 * track.beat, 0.4, 0.22);
    track.synths.reverb(2.2, 0.45);
    track.strings.reverb(3.0, 0.7);
    track.drums.reverb(1.2, 0.3);
    track.balance(-30.0, -24.0, -21.0, -27.0);
}

// A bass that does not stop, beats in the dark, metal.
void thriller(Track& track) {
    constexpr std::array<double, 4> Roots{28, 28, 31, 27}; // E E G Eb
    for (int bar = 0; bar < 8; ++bar) {
        const double root = Roots[static_cast<std::size_t>(bar / 2)];
        const double at = bar * track.bar;
        for (int step = 0; step < 16; ++step) {
            constexpr std::array<int, 16> Steps{0, 0, 12, 0, 0, 7, 0, 0, 0, 12, 0, 0, 1, 0, 10, 0};
            const double open = 260.0 + 900.0 * (0.5 - 0.5 * std::cos(Tau * (bar + step / 16.0) / 4.0));
            pluck(track.bass, at + 0.25 * step * track.beat, root + 12.0 + Steps[static_cast<std::size_t>(step)], step % 4 == 0 ? 0.9 : 0.65, 0.0, open, 0.2);
        }
        deep(track.bass, at, track.bar - 0.05, root, 0.45, 1.2, 0.02);
        for (int beat = 0; beat < 4; ++beat) {
            kick(track.drums, at + beat * track.beat, 0.9, 47.0, 0.32);
            hat(track.drums, at + (beat + 0.5) * track.beat, 0.22, 0.2, 0.06);
            for (int step = 0; step < 4; ++step) {
                hat(track.drums, at + (beat + 0.25 * step) * track.beat, 0.07, -0.4, 0.02);
            }
        }
        snare(track.drums, at + 1.0 * track.beat, 0.4);
        snare(track.drums, at + 3.0 * track.beat, 0.45);
        if (bar % 4 == 3) {
            for (int step = 0; step < 4; ++step) {
                snare(track.drums, at + (3.0 + 0.25 * step) * track.beat, 0.15 + 0.07 * step, 0.3);
            }
        }
        metal(track.synths, at + (bar % 2 ? 2.75 : 1.5) * track.beat, 0.5, bar % 2 ? 0.6 : -0.6, bar % 2 ? 233.0 : 175.0, 2.2);
        for (int step = 0; step < 8; ++step) { // the pulse
            pluck(track.synths, at + 0.5 * step * track.beat, root + 36.0 + (step == 6 ? 1.0 : 0.0), 0.35, step % 2 ? 0.5 : -0.5, 900.0, 0.25);
        }
        if (bar % 2 == 0) {
            pad(track.synths, at, 2.0 * track.bar - 0.2, root + 24.0, 0.45, 160.0, 900.0);
            for (const double above : {48.0, 49.0, 55.0}) { // a tremolo that rubs
                for (int step = 0; step < 32; ++step) {
                    spiccato(track.strings, at + 0.25 * step * track.beat, root + above, 0.10 + 0.012 * step, above > 50.0 ? 0.5 : -0.4, 0.14);
                }
            }
        }
        bows(track.strings, at, track.bar - 0.1, root + 36.0 + (bar % 2 ? 1.0 : 0.0), 0.5, 0.5, 900.0);
    }
    track.synths.echo(0.75 * track.beat, 0.5, 0.4);
    track.synths.reverb(2.4, 0.5);
    track.strings.reverb(2.2, 0.6);
    track.drums.reverb(0.9, 0.25);
    track.balance(-20.0, -19.0, -24.0, -26.0);
}

// Strings a hair beside each other, a heart, sounds that run backwards.
void psychoThriller(Track& track) {
    for (int beat = 0; beat < 32; ++beat) { // the heart: beats faster from the middle on, then calms down
        const double at = beat * track.beat;
        if (beat % 2 == 0 || (beat >= 16 && beat < 28)) {
            kick(track.drums, at, 0.9, 41.0, 0.32);
            kick(track.drums, at + 0.3, 0.6, 47.0, 0.24);
        }
    }
    for (int bar = 0; bar < 8; ++bar) {
        const double at = bar * track.bar;
        if (bar % 2 == 0) {
            boomAt(track.bass, at + 3.0 * track.beat, 0.8, 30.0, 3.0);
            deep(track.bass, at, 2.0 * track.bar - 0.4, bar % 4 == 0 ? 26.0 : 25.0, 0.55, 1.1, 1.2);
        }
        metal(track.drums, at + 2.0 * track.beat, 0.06, bar % 2 ? 0.7 : -0.7, 830.0 + 60.0 * bar, 1.6);
    }
    // Clusters that slide towards each other and apart.
    constexpr std::array<double, 5> Cluster{61, 62, 63.5, 67, 68};
    for (int part = 0; part < 4; ++part) {
        for (std::size_t voice = 0; voice < Cluster.size(); ++voice) {
            const double at = part * 2.0 * track.bar + 0.35 * static_cast<double>(voice);
            const double seconds = 2.0 * track.bar - 0.6;
            const double bend = (part % 2 ? -1.0 : 1.0) * (static_cast<double>(voice) - 2.0) * 0.7;
            const double from = Cluster[voice] + (part == 2 ? 12.0 : 0.0);
            for (int side = -1; side <= 1; side += 2) {
                track.strings.note(at, seconds + 1.0, 0.3, side * (0.3 + 0.12 * static_cast<double>(voice)),
                                   [saw = Saw(0.2 * static_cast<double>(voice)), filter = Sweep(), from, bend, seconds, side](double t) mutable {
                                       const double shiver = 1.0 + 0.35 * std::sin(Tau * 11.0 * t + side) * rise(t - 0.4 * seconds, 0.4 * seconds);
                                       filter.step(saw.next(pitch(from + bend * rise(t, seconds)) * (1.0 + 0.002 * side)), 700.0 + 2600.0 * rise(t, seconds), 1.0);
                                       return filter.low() * shiver * rise(t, 0.5 * seconds) * (t < seconds ? 1.0 : 1.0 - rise(t - seconds, 1.0));
                                   });
            }
        }
    }
    // A music box out of tune, and its echoes before it sounds.
    constexpr std::array<double, 8> Box{86, 85, 81, 80, 86, 87, 81, 78};
    Ring back(track.frames());
    for (std::size_t note = 0; note < Box.size(); ++note) {
        const double at = (static_cast<double>(note) * 4.0 + (note % 2 ? 1.5 : 0.5)) * track.beat;
        bell(track.synths, at, Box[note], 0.32, note % 2 ? 0.4 : -0.4, note % 3 == 1 ? 0.3 : -0.15);
        bell(back, track.length - at, Box[note], 0.8, note % 2 ? -0.5 : 0.5);
    }
    back.reverb(5.0, 1.6);
    back.reverse();
    track.synths.add(back);
    track.synths.reverb(3.5, 0.6);
    track.strings.reverb(3.5, 0.8);
    track.drums.reverb(2.0, 0.35);
    track.balance(-23.0, -21.0, -26.0, -23.0);
}

} // namespace

const std::vector<Score>& loopScores() {
    static const std::vector<Score> list{{"scifi", sciFi}, {"trailer", trailer}, {"documentary", documentary}, {"thriller", thriller}, {"psycho", psychoThriller}};
    return list;
}

} // namespace Synthesis
