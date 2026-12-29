// Sci-fi and energy.

#include "backend/Audio/Library/SoundStage.h"

namespace Synthesis {

namespace {

constexpr Pass Low = Pass::Low;
constexpr Pass Band = Pass::Band;
constexpr Pass High = Pass::High;

void reactor(Stage& s) { // 45 Hz and what swings along
    s.hum(1.0, 45.0, 5, 1.5, [&s](double t) { return 0.85 + 0.15 * s.wave(7, t); });
    s.hum(0.35, 90.3, 3, 1.4, [&s](double t) { return 0.7 + 0.3 * s.wave(11, t, 0.3); }, 0.2);
    s.hum(0.05, 361.0, 4, 1.0, [&s](double t) { return 0.5 + 0.5 * s.wave(5, t, 0.6); }, 0.35);
    s.bed(0.9, Low, 130.0, 0.9, [w = s.wander(4.0, 1)](double t) { return 0.5 + 0.5 * w(t); });
    s.bed(0.05, Band, 1400.0, 1.2, [w = s.wander(6.0, 2)](double t) { return w(t); });
}
void hyperdrive(Stage& s) { // 3.5 s up, 0.2 s nothing, then the vacuum tears
    constexpr double Charge = 3.5;
    const auto grow = [](double t) { return (0.05 + 0.95 * std::pow(t / Charge, 2.0)) * rise(Charge - t, 0.012); };
    s.tones(0.0, Charge, 0.6, [](double t) { return glide(55.0, 1650.0, t * t / Charge, Charge); }, 10, 1.1, grow, 0.012);
    s.tone(0.0, Charge, 0.7, 0.0, [](double t) { return glide(32.0, 110.0, t, Charge); }, 3, 1.5, grow);
    s.airs(0.0, Charge, 1.1, Band, [](double t) { return glide(220.0, 7500.0, t, Charge); }, 2.2, grow);
    s.boom(3.7, 1.3, 31.0, 0.8, 1.1, 3.0);
    s.airs(3.7, 0.8, 1.3, Band, [](double t) { return glide(9000.0, 160.0, t, 0.45); }, 1.2, [](double t) { return hit(t, 0.001, 0.7); });
    s.tones(3.7, 0.5, 0.5, [](double t) { return glide(2400.0, 45.0, t, 0.3); }, 6, 1.0, [](double t) { return hit(t, 0.001, 0.4); });
}
void flyBy(Stage& s) { // 220 m/s, 26 m beside the listener; the pitch falls as it passes
    constexpr double Near = 1.7;
    const auto way = [](double t) { return 220.0 * (t - Near); };
    const auto far = [way](double t) { return std::hypot(way(t), 26.0); };
    const auto shift = [way, far](double t) { return 1.0 / (1.0 + 0.62 * way(t) / far(t)); };
    const auto loud = [far, &s](double t) { return std::pow(26.0 / far(t), 0.75) * swell(t, s.seconds, 0.1, 0.25); };
    const auto pan = [way, far](double t) { return 0.95 * way(t) / far(t); };
    for (const double hz : {96.0, 97.3, 193.0}) {
        s.moving(0.0, s.seconds, 0.6, pan, [voice = Saw(), hz, shift, loud](double t) mutable { return voice.next(hz * shift(t)) * loud(t); });
    }
    s.moving(0.0, s.seconds, 2.0, pan, [noise = Noise(3), filter = Sweep(), shift, loud](double t) mutable {
        filter.step(noise.next(), 900.0 * shift(t) * shift(t) + 2500.0 * loud(t), 0.9);
        return filter.low() * loud(t);
    });
    s.moving(0.0, s.seconds, 0.35, pan, [scream = Oscillator(), shift, loud](double t) mutable { return scream.rich(1240.0 * shift(t), 4, 0.8) * loud(t); });
    s.boom(Near, 0.35, 38.0, 1.2, 0.2);
}
void plasma(Stage& s) {
    s.tones(0.0, 0.14, 1.0, [](double t) { return glide(5200.0, 260.0, t, 0.1); }, 5, 0.7, [](double t) { return hit(t, 0.0006, 0.2); });
    s.airs(0.0, 0.2, 0.9, High, 2500.0, 0.8, [](double t) { return hit(t, 0.0005, 0.12); });
    s.boom(0.03, 1.4, 36.0, 1.7, 0.6, 2.6);
    s.airs(0.05, 1.4, 0.35, Band, [](double t) { return glide(1800.0, 200.0, t, 1.0); }, 3.0, [](double t) { return hit(t, 0.02, 1.2) * (0.6 + 0.4 * std::sin(Tau * 31.0 * t)); });
}
void shield(Stage& s) { // sparks over something hollow
    for (const double hz : {58.0, 87.0, 131.0}) {
        s.tone(0.0, 2.1, 0.6, 0.0, [hz](double t) { return hz * (1.0 + 0.25 * std::exp(-t / 0.06)); }, 2, 1.2, [](double t) { return hit(t, 0.002, 1.9) * (0.7 + 0.3 * std::sin(Tau * 13.0 * t)); });
    }
    s.airs(0.0, 1.6, 1.0, Band, 210.0, 6.0, [](double t) { return hit(t, 0.004, 1.3); });
    s.events(0.0, 1.9, [](double t) { return 0.008 + 0.05 * t; }, [&s](double at, int i) {
        const double left = std::max(0.1, 1.0 - at / 2.0);
        s.air(at, 0.05, 0.9 * left * chance(i, 1), 1.8 * chance(i, 2) - 0.9, Band, 2500.0 + 7000.0 * chance(i, 3), 4.0, [](double t) { return hit(t, 0.0004, 0.03); });
    });
    s.tones(0.0, 1.2, 0.22, [](double t) { return 940.0 + 260.0 * std::sin(Tau * 9.0 * t); }, 6, 0.7, [](double t) { return hit(t, 0.003, 0.9); }, 0.02);
}
void hologram(Stage& s) {
    for (const double hz : {3130.0, 4710.0, 6290.0}) {
        s.hum(0.12, hz, 1, 1.0, [&s, hz](double t) { return 0.55 + 0.45 * s.wave(std::round(hz / 90.0), t, hz); }, 0.3);
    }
    s.hum(0.05, 120.0, 10, 0.9, [w = s.wander(1.5, 4)](double t) { return 0.4 + 0.6 * w(t); }, 0.1);
    s.bed(0.10, High, 6500.0, 0.8, [w = s.wander(0.8, 5)](double t) { return w(t); });
    s.events(0.1, s.seconds - 0.2, 0.16, [&s](double at, int i) { // it drops out and comes back
        const double hz = 1400.0 * std::pow(2.0, std::floor(3.0 * chance(i, 1)));
        s.tone(at, 0.02 + 0.06 * chance(i, 2), 0.35 * chance(i, 3), 1.6 * chance(i, 4) - 0.8, [hz](double t) { return hz * (std::fmod(t, 0.012) < 0.006 ? 1.0 : 1.5); }, 4, 0.6, 1.0);
    });
}
void servo(Stage& s) { // motor up, motor stops, air goes
    s.tones(0.0, 0.62, 0.5, [](double t) { return 95.0 + 230.0 * rise(t, 0.35) - 120.0 * rise(t - 0.42, 0.18); }, 14, 0.8, [](double t) { return swell(t, 0.62, 0.04, 0.05); }, 0.01);
    s.airs(0.0, 0.62, 0.4, Band, [](double t) { return 900.0 + 1700.0 * rise(t, 0.4); }, 3.0, [](double t) { return swell(t, 0.62, 0.05, 0.05) * (0.6 + 0.4 * std::sin(Tau * 48.0 * t)); });
    s.boom(0.6, 1.0, 52.0, 0.35, 0.5);
    s.metal(0.6, 0.5, -0.2, 310.0, 0.45);
    s.airs(0.64, 0.74, 1.3, High, [](double t) { return 2600.0 - 1300.0 * t; }, 0.7, [](double t) { return hit(t, 0.012, 0.75); });
}
void telemetry(Stage& s) {
    constexpr std::array<std::array<double, 2>, 4> Clicks{{{0.0, 2093.0}, {0.07, 3136.0}, {0.125, 4186.0}, {0.2, 2637.0}}};
    for (const auto& [at, hz] : Clicks) {
        s.tone(at, 0.09, 0.9, at < 0.1 ? -0.3 : 0.3, hz, 2, 2.0, [](double t) { return hit(t, 0.0012, 0.09); });
        s.air(at, 0.01, 0.35, 0.0, High, 6000.0, 0.7, [](double t) { return hit(t, 0.0003, 0.008); });
    }
}
void emp(Stage& s) { // from 12 kHz down to 25 Hz, and everything is off
    const auto fall = [](double t) { return glide(12000.0, 25.0, t, 2.4); };
    s.tones(0.0, s.seconds, 1.0, fall, 3, 1.5, [&s](double t) { return rise(t, 0.003) * (0.35 + 0.65 * rise(t, 1.6)) * rise(s.seconds - t, 1.3); }, 0.01);
    s.airs(0.0, 2.6, 1.3, Low, fall, 1.6, [](double t) { return swell(t, 2.6, 0.002, 0.8); });
    s.events(0.0, 1.3, 0.03, [&s](double at, int i) {
        s.air(at, 0.06, 0.5 * chance(i, 1), 1.8 * chance(i, 2) - 0.9, Band, 1500.0 + 6000.0 * chance(i, 3), 5.0, [](double t) { return hit(t, 0.0004, 0.04); });
    });
    s.boom(0.0, 0.8, 34.0, 1.6, 0.5);
}
void hullGroan(Stage& s) { // friction that jumps from one mode of the plate to the next
    for (int part = 0; part < 5; ++part) {
        const double at = 0.15 + 1.15 * part;
        const double base = 62.0 * std::pow(2.0, 0.9 * chance(part, 1));
        const double length = 1.5 + 0.5 * chance(part, 2);
        const auto bend = [base, part](double t) { return base * (1.0 + 0.22 * std::sin(1.7 * t + part) + 0.02 * std::sin(Tau * 6.3 * t)); };
        const double pan = 1.2 * chance(part, 3) - 0.6;
        s.note(at, length, 0.8, pan, [saw = Saw(), body = std::array<Sweep, 3>(), bend, length](double t) mutable {
            const double source = saw.next(bend(t)) * (0.6 + 0.4 * std::sin(Tau * 23.0 * t));
            double sum = 0.0;
            constexpr std::array<double, 3> Modes{233.0, 517.0, 981.0};
            for (std::size_t i = 0; i < 3; ++i) {
                body[i].step(source, Modes[i], 14.0);
                sum += body[i].band() / (1.0 + static_cast<double>(i));
            }
            return sum * swell(t, length, 0.35, 0.6);
        });
        s.metal(at + 0.6, 0.10, -pan, 141.0 + 40.0 * part, 2.2);
    }
    s.tone(0.0, s.seconds, 0.35, 0.0, [](double t) { return 41.0 + 3.0 * std::sin(0.9 * t); }, 3, 1.4, [&s](double t) { return swell(t, s.seconds, 1.0, 1.5); });
    s.reverb(4.5, 1.2);
    s.scale([](double x) { return rise(1.0 - x, 0.15); });
}
void laserBurn(Stage& s) {
    for (const double hz : {110.0, 110.9, 220.7}) {
        s.hum(0.5, hz, 28, 0.55, [&s, hz](double t) { return 0.8 + 0.2 * s.wave(std::round(hz * 1.7), t); }, 0.3);
    }
    s.bed(0.8, Band, [&s](double t) { return 3200.0 + 900.0 * s.wave(43, t); }, 1.6, [&s](double t) { return 0.7 + 0.3 * s.wave(310, t); });
    s.bed(0.35, High, 6000.0, 0.7, [w = s.wander(0.4, 3)](double t) { return 0.3 + 0.7 * w(t); });
    s.drive(2.2);
}
void alienPulse(Stage& s) { // something large and wet beats every second and a half
    for (int beat = 0; beat < 8; ++beat) {
        const double at = 1.5 * beat;
        s.boom(at, 1.0, 34.0, 0.7, 0.1, 1.8);
        s.boom(at + 0.38, 0.6, 41.0, 0.5, 0.1, 1.8);
        for (int drop = 0; drop < 7; ++drop) { // bubbles: short tones that rise
            const int key = 10 * beat + drop;
            const double hz = 180.0 + 420.0 * chance(key, 1);
            s.tone(at + 0.1 + 0.11 * drop, 0.12, 0.28 * chance(key, 2), 1.4 * chance(key, 3) - 0.7, [hz](double t) { return hz * (1.0 + 9.0 * t); }, 2, 1.8, [](double t) { return hit(t, 0.012, 0.11); });
        }
        s.airs(at + 0.05, 1.0, 0.5, Band, [](double t) { return 650.0 + 420.0 * std::sin(Tau * 0.8 * t); }, 5.0, [](double t) { return swell(t, 1.0, 0.25, 0.6) * (0.6 + 0.4 * std::sin(Tau * 17.0 * t)); });
    }
    s.hum(0.18, 33.0, 2, 1.0, [&s](double t) { return 0.7 + 0.3 * s.wave(8, t); });
    s.reverb(1.6, 0.4);
}
void breachAlarm(Stage& s) { // one call a second in a large room
    for (int call = 0; call < 8; ++call) {
        s.tones(call, 0.62, 1.0, [](double t) { return 415.0 + 210.0 * rise(t, 0.5); }, 9, 0.8, [](double t) { return swell(t, 0.62, 0.015, 0.08); }, 0.006);
        s.tone(call, 0.62, 0.4, 0.0, [](double t) { return 208.0 + 105.0 * rise(t, 0.5); }, 6, 1.0, [](double t) { return swell(t, 0.62, 0.015, 0.08); });
    }
    s.hum(0.12, 50.0, 6, 1.0, 1.0);
    s.reverb(3.2, 0.7);
}
void gravityWell(Stage& s) { // the wobble gets slower and slower
    const auto turn = [](double t) { return std::sin(Tau * (7.0 * t - 0.62 * t * t)); };
    s.tones(0.0, s.seconds, 1.0, [turn](double t) { return glide(74.0, 31.0, t, 4.6) * (1.0 + 0.22 * turn(t)); }, 5, 1.3, [&s](double t) { return swell(t, s.seconds, 0.15, 1.3); }, 0.02);
    s.airs(0.0, s.seconds, 1.6, Low, [turn](double t) { return 190.0 + 150.0 * turn(t); }, 3.5, [&s](double t) { return swell(t, s.seconds, 0.4, 1.4); });
    s.tone(0.0, s.seconds, 0.12, 0.0, [turn](double t) { return glide(420.0, 160.0, t, 4.6) * (1.0 + 0.3 * turn(t)); }, 3, 1.0, [&s](double t) { return swell(t, s.seconds, 0.5, 2.0); });
}
void swarm(Stage& s) { // each with a way of its own round the head
    for (int one = 0; one < 34; ++one) {
        const double hz = s.fitting(310.0 + 1500.0 * chance(one, 1) * chance(one, 1));
        const double turns = std::round(2.0 + 14.0 * chance(one, 2));
        const double shake = std::round(s.seconds * (5.0 + 9.0 * chance(one, 3)));
        const double phase = chance(one, 4);
        for (std::vector<float>* side : {&s.left, &s.right}) {
            const double place = side == &s.left ? 0.0 : 0.5;
            Oscillator voice(phase);
            for (std::size_t i = 0; i < s.frames(); ++i) {
                const double t = static_cast<double>(i) * Step;
                const double near = 0.5 + 0.5 * s.wave(turns, t, phase + place);
                (*side)[i] += static_cast<float>(0.10 * near * near * (0.6 + 0.4 * s.wave(2.0 * shake, t)) * voice.rich(hz * (1.0 + 0.03 * std::cos(Tau * (shake * t / s.seconds + phase))), 5, 0.6));
            }
        }
    }
    s.events(0.0, s.seconds, 0.006, [&s](double at, int i) { s.tone(at, 0.012, 0.2 * chance(i, 1), 1.8 * chance(i, 2) - 0.9, 5000.0 + 8000.0 * chance(i, 3), 1, 1.0, [](double t) { return hit(t, 0.0004, 0.01); }); });
}
void airlock(Stage& s) { // the air goes, then the bolts
    s.airs(0.0, 2.4, 1.0, High, [](double t) { return 3800.0 - 1100.0 * t; }, 0.7, [](double t) { return rise(t, 0.03) * (0.25 + 0.75 * decay(t, 3.4)) * rise(2.4 - t, 0.25); });
    s.airs(0.0, 2.4, 0.9, Low, [](double t) { return glide(700.0, 120.0, t, 2.2); }, 1.4, [](double t) { return swell(t, 2.4, 0.02, 0.5); });
    s.boom(2.42, 1.3, 44.0, 0.7, 0.6, 2.4);
    s.metal(2.42, 0.7, -0.2, 173.0, 0.75);
    s.metal(2.62, 0.4, 0.3, 392.0, 0.4);
    s.boom(2.62, 0.5, 60.0, 0.3, 0.6);
}
void ionThruster(Stage& s) {
    s.bed(1.0, Band, 620.0, 0.8, [w = s.wander(0.5, 1)](double t) { return 0.55 + 0.45 * w(t); });
    s.bed(0.7, Low, 160.0, 1.1, [w = s.wander(2.0, 2)](double t) { return 0.6 + 0.4 * w(t); });
    s.hum(0.10, 1760.0, 3, 0.8, [&s](double t) { return 0.7 + 0.3 * s.wave(90, t); }, 0.3);
    s.hum(0.25, 70.0, 5, 1.0, 1.0, 0.1);
    s.events(0.0, s.seconds, 0.012, [&s](double at, int i) {
        s.air(at, 0.03, 1.5 * std::pow(chance(i, 1), 3.0), 1.8 * chance(i, 2) - 0.9, Band, 1800.0 + 5000.0 * chance(i, 3), 3.0, [](double t) { return hit(t, 0.0004, 0.02); });
    });
}
void satellite(Stage& s) { // noise that fades, a carrier, packets of data
    s.bed(0.5, Band, [w = s.wander(3.0, 1)](double t) { return 1100.0 + 1400.0 * w(t); }, 1.1, [w = s.wander(1.7, 2)](double t) { return 0.25 + 0.75 * w(t); });
    s.hum(0.06, 1850.0, 1, 1.0, [&s](double t) { return 0.5 + 0.5 * s.wave(4, t); }, 0.1);
    for (int packet = 0; packet < 6; ++packet) {
        const double at = 0.6 + 2.4 * packet;
        for (int bit = 0; bit < 26; ++bit) {
            s.tone(at + 0.035 * bit, 0.035, 0.32, packet % 2 ? 0.4 : -0.4, chance(40 * packet + bit) > 0.5 ? 1200.0 : 2200.0, 2, 1.8, [](double t) { return swell(t, 0.035, 0.002, 0.002); });
        }
    }
    s.events(0.0, s.seconds, 0.09, [&s](double at, int i) { s.air(at, 0.02, 0.5 * chance(i, 1), 0.0, High, 3000.0, 0.8, [](double t) { return hit(t, 0.0004, 0.012); }); });
}
void orbitalStrike(Stage& s) { // the beam comes down, the ground answers
    constexpr double Impact = 1.5;
    s.tones(0.0, Impact, 0.6, [](double t) { return glide(3600.0, 420.0, t, Impact); }, 7, 0.8, [](double t) { return std::pow(t / Impact, 1.5) * rise(Impact - t, 0.01); }, 0.015);
    s.airs(0.0, Impact, 1.0, Band, [](double t) { return glide(7000.0, 900.0, t, Impact); }, 1.4, [](double t) { return std::pow(t / Impact, 2.0) * rise(Impact - t, 0.01); });
    s.boom(Impact, 1.7, 27.0, 4.4, 1.0, 3.2);
    s.airs(Impact, 4.4, 2.6, Low, [](double t) { return glide(900.0, 55.0, t, 2.0); }, 1.0, [w = s.wander(0.15, 6)](double t) { return hit(t, 0.004, 4.6) * (0.4 + 0.6 * w(t)); });
    s.events(Impact + 0.1, 5.6, [](double t) { return 0.02 + 0.03 * t; }, [&s](double at, int i) {
        s.air(at, 0.18, 0.7 * chance(i, 1) * decay(at - Impact, 6.0), 1.6 * chance(i, 2) - 0.8, Band, 250.0 + 1300.0 * chance(i, 3), 2.0, [](double t) { return hit(t, 0.001, 0.12); });
    });
    s.scale([](double x) { return rise(1.0 - x, 0.2); });
}
void debris(Stage& s) { // heard through the suit: no air, only the deep part
    constexpr std::array<double, 6> Hits{0.05, 0.62, 1.35, 1.72, 2.6, 3.1};
    for (std::size_t i = 0; i < Hits.size(); ++i) {
        const int key = static_cast<int>(i);
        s.boom(Hits[i], 0.9 - 0.09 * key, 48.0 + 26.0 * chance(key, 1), 0.7, 0.5, 1.5);
        s.metal(Hits[i], 0.5, 1.4 * chance(key, 2) - 0.7, 96.0 + 70.0 * chance(key, 3), 1.1);
    }
    s.filter(Low, [](double) { return 260.0; }, 0.8);
    s.reverb(2.0, 0.5);
    s.scale([](double x) { return rise(1.0 - x, 0.2); });
}

} // namespace

const std::vector<Recipe>& sciFiRecipes() {
    static const std::vector<Recipe> list{
        {"scifi/deep_space_reactor_hum", reactor}, {"scifi/hyperdrive_jump_charge_snap", hyperdrive}, {"scifi/starfighter_doppler_fly_by", flyBy},
        {"scifi/plasma_cannon_blast", plasma}, {"scifi/forcefield_energy_shield_impact", shield}, {"scifi/hologram_projector_flicker", hologram},
        {"scifi/cybernetic_servo_mech_hydraulic", servo}, {"scifi/ai_voice_hud_telemetry_beeps", telemetry}, {"scifi/emp_shockwave", emp},
        {"scifi/spaceship_hull_groan", hullGroan}, {"scifi/laser_beam_continuous_burn", laserBurn}, {"scifi/alien_biometric_pulse", alienPulse},
        {"scifi/warp_core_breach_alarm", breachAlarm}, {"scifi/gravity_well_distortion", gravityWell}, {"scifi/nanotech_swarm_buzz", swarm},
        {"scifi/airlock_depressurization", airlock}, {"scifi/ion_thruster_crackle", ionThruster}, {"scifi/satellite_telemetry_static", satellite},
        {"scifi/orbital_laser_strike", orbitalStrike}, {"scifi/zero_g_floating_debris", debris}};
    return list;
}

} // namespace Synthesis
