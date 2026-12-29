#include "Instruments.h"

namespace Synthesis {

void bows(Ring& ring, double at, double seconds, double note, double gain, double attack, double bright, double spread) {
    for (int player = 0; player < 4; ++player) {
        const double detune = 1.0 + 0.0022 * (player - 1.5);
        const double pan = spread * (player - 1.5) / 1.5;
        ring.note(at, seconds + 0.6, 0.5 * gain, pan,
                  [saw = Saw(0.23 * player), filter = Sweep(), hz = pitch(note) * detune, player, attack, bright, seconds](double t) mutable {
                      const double vibrato = 1.0 + 0.004 * rise(t, 1.2) * std::sin(Tau * (4.9 + 0.23 * player) * t + player);
                      filter.step(saw.next(hz * vibrato), bright, 0.7);
                      return filter.low() * rise(t, attack) * (t < seconds ? 1.0 : 1.0 - rise(t - seconds, 0.6));
                  });
    }
}
void spiccato(Ring& ring, double at, double note, double gain, double pan, double length) {
    ring.note(at, length + 0.1, gain, pan, [a = Saw(), b = Saw(0.4), filter = Sweep(), hz = pitch(note), length](double t) mutable {
        filter.step(a.next(hz * 0.9985) + b.next(hz * 1.0015), 900.0 + 3200.0 * decay(t, length), 0.8);
        return 0.6 * filter.low() * rise(t, 0.006) * decay(t, 1.6 * length);
    });
}
void pad(Ring& ring, double at, double seconds, double note, double gain, double low, double high) {
    for (int side = -1; side <= 1; side += 2) {
        ring.note(at, seconds + 1.2, gain, 0.8 * side,
                  [a = Saw(0.1 + 0.3 * side), b = Saw(0.55), filter = Sweep(), hz = pitch(note), side, seconds, low, high](double t) mutable {
                      const double open = 0.5 - 0.5 * std::cos(Tau * 0.5 * std::min(t / seconds, 2.0));
                      filter.step(a.next(hz * (1.0 + 0.003 * side)) + b.next(hz * (1.0 - 0.0014 * side)), low + (high - low) * open, 0.9);
                      return 0.5 * filter.low() * rise(t, 0.8) * (t < seconds ? 1.0 : 1.0 - rise(t - seconds, 1.2));
                  });
    }
}
void pluck(Ring& ring, double at, double note, double gain, double pan, double bright, double length) {
    ring.note(at, 1.3 * length, gain, pan, [a = Saw(), b = Saw(0.3), filter = Sweep(), hz = pitch(note), bright, length](double t) mutable {
        filter.step(a.next(hz) + 0.6 * b.next(hz * 2.002), 180.0 + bright * decay(t, 0.7 * length), 2.2);
        return 0.6 * filter.low() * rise(t, 0.003) * decay(t, length);
    });
}
void marimba(Ring& ring, double at, double note, double gain, double pan) {
    ring.note(at, 1.1, gain, pan, [hz = pitch(note), noise = Noise(static_cast<std::uint32_t>(note))](double t) mutable {
        return std::sin(Tau * hz * t) * rise(t, 0.0015) * decay(t, 1.0) + 0.35 * std::sin(Tau * 3.98 * hz * t) * decay(t, 0.22) + 0.08 * std::sin(Tau * 9.9 * hz * t) * decay(t, 0.07) +
               0.12 * noise.next() * decay(t, 0.012);
    });
}
void piano(Ring& ring, double at, double note, double gain, double pan, double length) {
    ring.note(at, length, gain, pan, [hz = pitch(note), noise = Noise(static_cast<std::uint32_t>(note + 200.0)), knock = Sweep()](double t) mutable {
        double sum = 0.0;
        for (int n = 1; n <= 8; ++n) {
            const double partial = hz * n * std::sqrt(1.0 + 0.0004 * n * n);
            if (partial < 9000.0) {
                sum += std::sin(Tau * partial * t) * std::pow(n, -1.5) * decay(t, 5.0 / (1.0 + 0.55 * n));
            }
        }
        knock.step(noise.next(), 700.0, 0.7);
        return sum * rise(t, 0.004) + 0.25 * knock.low() * decay(t, 0.06);
    });
}
void bell(Ring& ring, double at, double note, double gain, double pan, double detune) {
    ring.note(at, 3.0, gain, pan, [hz = pitch(note + detune)](double t) {
        return (std::sin(Tau * hz * t + 1.4 * std::sin(Tau * 3.51 * hz * t) * decay(t, 0.9)) + 0.3 * std::sin(Tau * 2.0 * hz * t) * decay(t, 1.2)) * rise(t, 0.002) * decay(t, 3.0);
    });
}
void deep(Ring& ring, double at, double seconds, double note, double gain, double drive, double attack) {
    ring.note(at, seconds + 0.25, gain, 0.0, [tone = Oscillator(), hz = pitch(note), seconds, drive, attack](double t) mutable {
        return std::tanh(drive * tone.rich(hz, 3, 1.6)) / std::tanh(drive) * rise(t, attack) * (t < seconds ? 1.0 : 1.0 - rise(t - seconds, 0.25));
    });
}
void kick(Ring& ring, double at, double gain, double hz, double length) {
    ring.note(at, 1.3 * length, gain, 0.0, [hit = Thump(), noise = Noise(5), hz, length](double t) mutable {
        return std::tanh(1.8 * hit.at(t, hz, 150.0, 0.018, length)) + 0.10 * noise.next() * decay(t, 0.012);
    });
}
void taiko(Ring& ring, double at, double gain, double hz, double pan) {
    ring.note(at, 1.6, gain, pan, [hit = Thump(), skin = Oscillator(), noise = Noise(static_cast<std::uint32_t>(hz)), filter = Sweep(), hz](double t) mutable {
        filter.step(noise.next(), 1500.0, 0.7);
        return std::tanh(1.7 * hit.at(t, hz, 1.2 * hz, 0.03, 1.1)) + 0.35 * skin.sine(1.59 * hz) * decay(t, 0.5) + 0.7 * filter.low() * decay(t, 0.09) * rise(t, 0.0008);
    });
}
void snare(Ring& ring, double at, double gain, double pan) {
    ring.note(at, 0.4, gain, pan, [noise = Noise(11), filter = Sweep(), tone = Oscillator()](double t) mutable {
        filter.step(noise.next(), 1900.0, 0.8);
        return 0.8 * (filter.high() * 0.5 + filter.band()) * decay(t, 0.26) * rise(t, 0.001) + 0.6 * tone.sine(188.0) * decay(t, 0.12);
    });
}
void hat(Ring& ring, double at, double gain, double pan, double length) {
    ring.note(at, 2.0 * length, gain, pan, [noise = Noise(static_cast<std::uint32_t>(at * 1000.0) + 3U), filter = Sweep(), length](double t) mutable {
        filter.step(noise.next(), 7500.0, 0.8);
        return filter.high() * decay(t, length) * rise(t, 0.0006);
    });
}
void boomAt(Ring& ring, double at, double gain, double hz, double length) {
    ring.note(at, length, gain, 0.0, [hit = Thump(), noise = Noise(23), filter = Sweep(), hz, length](double t) mutable {
        filter.step(noise.next(), glide(2400.0, 60.0, t, 0.5), 0.7);
        return std::tanh(2.2 * hit.at(t, hz, 70.0, 0.05, length)) + 0.8 * filter.low() * decay(t, 0.4 * length) * rise(t, 0.001);
    });
}
void brassAt(Ring& ring, double at, double seconds, double note, double gain, double bright) {
    for (int side = -1; side <= 1; side += 2) {
        ring.note(at, seconds + 0.5, gain, 0.6 * side, [a = Saw(), b = Saw(0.5), filter = Sweep(), hz = pitch(note), side, seconds, bright](double t) mutable {
            filter.step(a.next(hz * (1.0 + 0.0018 * side)) + 0.6 * b.next(2.0 * hz), 160.0 + bright * decay(t, 1.4 * seconds), 0.9);
            return std::tanh(1.4 * filter.low()) * rise(t, 0.04) * (t < seconds ? 1.0 : 1.0 - rise(t - seconds, 0.5));
        });
    }
}
void metal(Ring& ring, double at, double gain, double pan, double hz, double length) {
    ring.note(at, length, gain, pan, [hz, length](double t) {
        double sum = 0.0;
        double each = 1.0;
        for (const double partial : {1.0, 1.483, 2.117, 2.893, 4.241, 5.609}) {
            sum += each * std::sin(Tau * hz * partial * t) * decay(t, length / (0.6 + 0.4 * partial));
            each *= 0.72;
        }
        return 0.5 * sum * rise(t, 0.0012);
    });
}
void riser(Ring& ring, double at, double seconds, double gain) {
    for (int side = -1; side <= 1; side += 2) {
        ring.note(at, seconds, gain, 0.8 * side, [noise = Noise(static_cast<std::uint32_t>(31 + side)), filter = Sweep(), seconds](double t) mutable {
            filter.step(noise.next(), glide(250.0, 8000.0, t, seconds), 2.2);
            const double x = t / seconds;
            return filter.band() * x * x;
        });
    }
}

void cello(Ring& ring, double at, double seconds, double note, double gain, double from) {
    ring.note(at, seconds + 0.5, gain, -0.1, [saw = Saw(), noise = Noise(static_cast<std::uint32_t>(note)), body = std::array<Sweep, 3>(), note, from, seconds](double t) mutable {
        const double vibrato = 0.22 * rise(t - 0.25, 0.8) * std::sin(Tau * 5.3 * t);
        const double source = saw.next(pitch(from + (note - from) * rise(t, 0.12) + vibrato)) + 0.05 * noise.next();
        body[0].step(source, 230.0, 1.6);
        body[1].step(source, 540.0, 2.2);
        body[2].step(source, 1500.0, 1.4);
        return (body[0].band() + 0.8 * body[1].band() + 0.45 * body[2].band()) * rise(t, 0.14) * (0.8 + 0.2 * std::sin(0.5 * Tau * std::min(t / seconds, 1.0))) * (t < seconds ? 1.0 : 1.0 - rise(t - seconds, 0.5));
    });
}
void choir(Ring& ring, double at, double seconds, double note, double gain, Vowel vowel) {
    for (int singer = 0; singer < 6; ++singer) {
        const int key = static_cast<int>(note) * 10 + singer;
        const double apart = 0.24 * (chance(key, 1) - 0.5);
        sing(ring, at + 0.06 * chance(key, 2), seconds + 0.7, 0.7 * gain, 0.34 * singer - 0.85, [=](double t) { return pitch(note + apart + 0.18 * rise(t, 0.8) * std::sin(Tau * (4.7 + 0.2 * singer) * t + singer)); },
             0.06, 0.0, key, [seconds](double t) { return rise(t, 0.45) * (t < seconds ? 1.0 : 1.0 - rise(t - seconds, 0.7)); }, vowel);
    }
}
void lead(Ring& ring, double at, double seconds, double note, double gain, double bright) {
    for (int side = -1; side <= 1; side += 2) {
        ring.note(at, seconds + 0.25, gain, 0.35 * side, [a = Saw(), b = Saw(0.37), filter = Sweep(), hz = pitch(note), side, seconds, bright](double t) mutable {
            const double vibrato = 1.0 + 0.005 * rise(t - 0.2, 0.5) * std::sin(Tau * 5.6 * t);
            filter.step(a.next(hz * vibrato * (1.0 + 0.0025 * side)) + 0.7 * b.next(hz * vibrato * 0.5), 400.0 + bright * (0.45 + 0.55 * decay(t, 1.2)), 1.3);
            return 0.6 * filter.low() * rise(t, 0.012) * (t < seconds ? 1.0 : 1.0 - rise(t - seconds, 0.25));
        });
    }
}
void bass808(Ring& ring, double at, double seconds, double note, double to, double gain) {
    ring.note(at, seconds, gain, 0.0, [tone = Oscillator(), note, to, seconds](double t) mutable {
        const double hz = pitch(note + (to - note) * rise(t - 0.45 * seconds, 0.35 * seconds)) + 120.0 * std::exp(-t / 0.018);
        return std::tanh(2.4 * tone.sine(hz)) * rise(t, 0.002) * decay(t, 3.2 * seconds) * rise(seconds - t, 0.06);
    });
}
void clap(Ring& ring, double at, double gain, double pan) {
    ring.note(at, 0.35, gain, pan, [noise = Noise(29), filter = Sweep()](double t) mutable {
        filter.step(noise.next(), 1350.0, 1.3);
        const double hands = t < 0.03 ? std::exp(-std::fmod(t, 0.01) / 0.003) : decay(t - 0.03, 0.22);
        return 1.4 * filter.band() * hands * rise(t, 0.0006);
    });
}
void tick(Ring& ring, double at, double hz, double gain, double pan) {
    ring.note(at, 0.06, gain, pan, [hz, noise = Noise(static_cast<std::uint32_t>(hz))](double t) mutable {
        return std::sin(Tau * hz * t) * decay(t, 0.04) * rise(t, 0.0006) + 0.4 * noise.next() * decay(t, 0.006) * rise(t, 0.0003);
    });
}

} // namespace Synthesis
