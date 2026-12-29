// Rap and cinema transitions.

#include "backend/Audio/Library/SoundStage.h"

namespace Synthesis {

namespace {

constexpr Pass Low = Pass::Low;
constexpr Pass Band = Pass::Band;
constexpr Pass High = Pass::High;

void glide808(Stage& s) { // the kick, then a long slide down
    s.note(0.0, s.seconds, 1.2, 0.0, [&s, body = Oscillator()](double t) mutable {
        const double hz = glide(65.4, 32.7, std::max(0.0, t - 0.7), 1.6) + 190.0 * std::exp(-t / 0.022);
        return std::tanh(2.8 * body.sine(hz)) * rise(t, 0.0015) * decay(t, 6.5) * rise(s.seconds - t, 0.9);
    });
    s.airs(0.0, 0.05, 0.6, High, 2500.0, 0.8, [](double t) { return hit(t, 0.0004, 0.018); });
}
void whipPan(Stage& s) {
    s.moving(0.0, s.seconds, 1.5, [](double t) { return 1.9 * rise(t - 0.05, 0.33) - 0.95; }, [noise = Noise(2), filter = Sweep()](double t) mutable {
        const double near = std::pow(std::sin(0.5 * Tau * std::min(t / 0.44, 1.0)), 4.0);
        filter.step(noise.next(), 600.0 + 5600.0 * near, 1.3);
        return filter.band() * near;
    });
}
void tapeStop(Stage& s) { // a beat that is braked by hand
    const auto turn = [](double t) { const double x = std::min(t / 1.42, 1.0); return 1.42 * (x - x * x * x / 3.0); };
    const auto speed = [](double t) { const double x = std::min(t / 1.42, 1.0); return std::max(1.0 - x * x, 0.001); };
    s.note(0.0, 1.46, 0.8, -0.25, [&s, turn, speed, voice = std::array<Saw, 3>{Saw(0.0), Saw(0.3), Saw(0.6)}, filter = Sweep()](double t) mutable {
        double chord = 0.0;
        constexpr std::array<double, 3> Notes{57.0, 60.0, 64.0};
        for (std::size_t i = 0; i < 3; ++i) {
            chord += voice[i].next(pitch(Notes[i]) * speed(t));
        }
        filter.step(chord, 200.0 + 5200.0 * speed(t), 0.8);
        const double beat = std::fmod(turn(t), 0.25);
        return filter.low() * (0.6 + 0.4 * std::exp(-beat / 0.1)) * rise(1.46 - t, 0.12);
    });
    s.note(0.0, 1.46, 1.0, 0.25, [turn, speed, noise = Noise(7), filter = Sweep()](double t) mutable {
        const double beat = std::fmod(turn(t), 0.25);
        filter.step(noise.next(), 300.0 + 6000.0 * speed(t), 0.8);
        return (std::sin(Tau * 55.0 * turn(t)) + 0.5 * filter.band() * std::exp(-beat / 0.03)) * rise(1.46 - t, 0.12);
    });
    s.airs(0.0, 1.46, 0.10, High, 3000.0, 0.7, speed);
}
void digitalTear(Stage& s) {
    for (int block = 0; block < 15; ++block) {
        if (chance(block, 1) < 0.2) {
            continue; // a hole
        }
        const double hz = 70.0 * std::pow(2.0, std::floor(6.0 * chance(block, 2)));
        const double pan = block % 3 == 0 ? -0.9 : block % 3 == 1 ? 0.9 : 0.0; // red, green, blue
        s.note(0.038 * block, 0.036, 0.7, pan, [hz, block, held = 0.0, noise = Noise(static_cast<std::uint32_t>(block + 1)), clock = 0](double t) mutable {
            if (clock++ % (4 + block % 9) == 0) { // fewer samples
                held = chance(block, 3) > 0.5 ? noise.next() : std::sin(Tau * hz * t) > 0.0 ? 1.0 : -1.0;
            }
            return held * swell(t, 0.036, 0.0008, 0.0008);
        });
    }
    s.airs(0.0, 0.57, 0.5, Band, [](double t) { return glide(800.0, 9000.0, std::fmod(3.0 * t, 0.5), 0.5); }, 2.0, [](double t) { return swell(t, 0.57, 0.002, 0.05); });
    s.boom(0.0, 0.7, 55.0, 0.25, 0.4);
}
void moneyRiffle(Stage& s) { // notes under the thumb, faster, then the bundle on the table
    double at = 0.05;
    for (int note = 0; at < 2.1; ++note) {
        s.air(at, 0.03, 0.7 + 0.5 * chance(note, 1), 0.5 * chance(note, 2) - 0.25, Band, 2700.0 + 900.0 * chance(note, 3) + 700.0 * at, 1.3, [](double t) { return hit(t, 0.0008, 0.018); });
        s.wood(at, 0.12, 0.0, 900.0, 0.012);
        at += 0.045 - 0.014 * at + 0.006 * chance(note, 4);
    }
    s.airs(0.0, 2.1, 0.10, Band, 1800.0, 0.8, [](double t) { return swell(t, 2.1, 0.2, 0.1); });
    s.boom(2.2, 0.8, 95.0, 0.16, 1.0);
}
void jewelry(Stage& s) {
    constexpr std::array<double, 11> Links{0.0, 0.03, 0.05, 0.10, 0.13, 0.19, 0.24, 0.31, 0.36, 0.45, 0.56};
    for (std::size_t i = 0; i < Links.size(); ++i) {
        const int key = static_cast<int>(i);
        s.struck(Links[i], (0.9 - 0.06 * key) * (0.4 + 0.6 * chance(key, 1)), 1.2 * chance(key, 2) - 0.6, 3300.0 + 3100.0 * chance(key, 3), 0.12 + 0.18 * chance(key, 4), {1.0, 1.47, 2.09, 2.56}, 0.8);
    }
}
void sportsCar(Stage& s) { // V8: eight strokes in two turns, uneven; then it pops off the throttle
    const auto speed = [](double t) { return t < 0.5 ? 900.0 + 300.0 * t : t < 1.7 ? 1050.0 + 5200.0 * rise(t - 0.5, 1.1) : 6250.0 - 5000.0 * rise(t - 1.75, 1.7); };
    const auto load = [](double t) { return t < 0.5 ? 0.4 : t < 1.75 ? 0.5 + 0.5 * rise(t - 0.5, 0.6) : 0.35 * rise(3.7 - t, 0.8); };
    for (const double side : {-1.0, 1.0}) {
        s.note(0.0, 3.75, 1.0, 0.5 * side, [speed, load, side, turn = 0.0, noise = Noise(side > 0.0 ? 5U : 6U), pipe = std::array<Sweep, 3>()](double t) mutable {
            turn += speed(t) / 60.0 * 4.0 * Step; // strokes
            const double within = turn - std::floor(turn);
            const int stroke = static_cast<int>(turn) % 8;
            const double strong = 0.55 + 0.45 * chance(stroke, side > 0.0 ? 1 : 2);
            const double pulse = strong * std::exp(-within * 5.0) * (1.0 + 0.5 * noise.next());
            pipe[0].step(pulse, 95.0 + 0.012 * speed(t), 2.0);
            pipe[1].step(pulse, 310.0 + 0.03 * speed(t), 2.5);
            pipe[2].step(pulse, 1300.0, 1.0);
            return std::tanh(3.0 * load(t) * (1.2 * pipe[0].band() + 0.9 * pipe[1].band() + 0.5 * pipe[2].band())) * rise(t, 0.05);
        });
    }
    for (const double at : {1.95, 2.08, 2.3, 2.36, 2.75}) {
        s.boom(at, 0.7, 75.0, 0.16, 1.4, 3.0);
        s.airs(at, 0.08, 1.0, Band, 1500.0, 0.9, [](double t) { return hit(t, 0.0004, 0.035); });
    }
    s.reverb(1.0, 0.2);
    s.scale([](double x) { return rise(1.0 - x, 0.1); });
}
void sprayCan(Stage& s) { // the ball in the can, twice ten strokes a second; then it sprays
    for (int shake = 0; shake < 11; ++shake) {
        const double at = 0.105 * shake + 0.012 * chance(shake, 1);
        s.struck(at, 0.8, shake % 2 ? 0.35 : -0.35, 1450.0 + (shake % 2 ? 260.0 : 0.0), 0.09, {1.0, 1.62, 2.71, 4.3}, 0.75);
        s.air(at, 0.06, 0.25, 0.0, Band, 700.0, 2.0, [](double t) { return hit(t, 0.004, 0.05); });
    }
    s.airs(1.32, 1.04, 0.9, High, 3600.0, 0.7, [](double t) { return rise(t, 0.02) * rise(1.04 - t, 0.06) * (0.9 + 0.1 * std::sin(Tau * 11.0 * t)); });
    s.airs(1.32, 1.04, 0.5, Band, 1900.0, 1.4, [](double t) { return swell(t, 1.04, 0.02, 0.06); });
    s.wood(1.30, 0.4, 0.0, 1700.0, 0.02);
}
void vinyl(Stage& s) { // there, back, there, and the record flies backwards
    const auto hand = [](double t) { return t < 0.45 ? std::sin(Tau * 3.4 * t) : -1.6 * std::exp(-(t - 0.45) / 0.3) * rise(t - 0.45, 0.04); };
    for (const double side : {-1.0, 1.0}) {
        s.note(0.0, 1.08, 1.0, 0.4 * side, [hand, saw = Saw(), noise = Noise(side > 0.0 ? 1U : 2U), mouth = Sweep(), hiss = Sweep()](double t) mutable {
            const double speed = std::abs(hand(t));
            mouth.step(saw.next(40.0 + 420.0 * speed) + 0.6 * noise.next(), 250.0 + 2300.0 * speed, 2.2);
            hiss.step(noise.next(), 2500.0, 0.7);
            return (mouth.band() * std::min(1.0, 2.0 * speed) + 0.12 * hiss.high() * speed) * rise(1.08 - t, 0.12);
        });
    }
}
void lighter(Stage& s) { // the lid, the wheel, the flame
    s.struck(0.0, 0.7, -0.1, 3150.0, 0.28, {1.0, 1.58, 2.44, 3.9}, 0.75);
    s.wood(0.0, 0.5, 0.0, 1300.0, 0.03);
    s.airs(0.33, 0.12, 1.2, Band, 4800.0, 1.2, [](double t) { return swell(t, 0.12, 0.005, 0.03) * (std::sin(Tau * 95.0 * t) > 0.0 ? 1.0 : 0.3); });
    s.airs(0.43, 0.84, 1.2, Low, [](double t) { return 380.0 + 900.0 * decay(t, 0.4); }, 0.8, [w = s.wander(0.08, 1)](double t) { return rise(t, 0.05) * (0.35 + 0.65 * decay(t, 0.7)) * rise(0.84 - t, 0.3) * (0.6 + 0.4 * w(t)); });
}
void crowdHype(Stage& s) { // "hey!" out of many throats, and the hall gives it back
    for (int person = 0; person < 46; ++person) {
        const double hz = chance(person, 1) > 0.45 ? 185.0 + 60.0 * chance(person, 2) : 280.0 + 90.0 * chance(person, 2);
        const double length = 0.42 + 0.18 * chance(person, 3);
        sing(s, 0.05 * chance(person, 4), length, 0.3, 1.9 * chance(person, 5) - 0.95, [hz](double t) { return hz * (1.12 - 0.25 * t); }, 0.22, 0.0, 700 + person, [length](double t) { return swell(t, length, 0.03, 0.22); }, person % 3 ? Vowel::Eh : Vowel::Ah);
    }
    s.airs(0.0, 3.4, 0.25, Band, 1300.0, 0.7, [](double t) { return swell(t, 3.4, 0.4, 2.8); });
    s.echo(0.42, 0.55, 0.6);
    s.reverb(3.6, 0.8);
    s.scale([](double x) { return rise(1.0 - x, 0.3); });
}
void clubDrop(Stage& s) {
    s.boom(0.0, 1.5, 41.2, 3.0, 0.5, 3.4);
    s.airs(0.0, 1.8, 0.6, High, 3500.0, 0.7, [](double t) { return hit(t, 0.001, 1.3); });
    s.tones(0.0, 2.6, 0.4, 41.2, 18, 0.8, [](double t) { return hit(t, 0.003, 2.2) * (0.6 + 0.4 * std::cos(Tau * 4.0 * t)); }, 0.012);
    s.airs(0.0, 0.12, 0.9, Band, 1800.0, 0.8, [](double t) { return hit(t, 0.0004, 0.07); });
    s.reverb(1.6, 0.25);
    s.scale([](double x) { return rise(1.0 - x, 0.25); });
}
void filmBurn(Stage& s) {
    s.airs(0.0, 1.35, 0.9, Low, [](double t) { return 300.0 + 700.0 * std::sin(0.5 * Tau * std::min(t / 1.35, 1.0)); }, 1.0, [](double t) { return std::pow(std::sin(0.5 * Tau * std::min(t / 1.35, 1.0)), 1.5); });
    s.events(0.0, 1.3, 0.009, [&s](double at, int i) {
        const double near = std::sin(0.5 * Tau * at / 1.35);
        s.air(at, 0.03, 0.9 * near * std::pow(chance(i, 1), 2.0), 1.6 * chance(i, 2) - 0.8, Band, 1500.0 + 4200.0 * chance(i, 3), 2.0, [](double t) { return hit(t, 0.0004, 0.014); });
    });
    s.tones(0.0, 1.35, 0.12, [](double t) { return 98.0 + 20.0 * t; }, 6, 1.0, [](double t) { return swell(t, 1.35, 0.4, 0.5); }, 0.01);
}
void speedRamp(Stage& s) { // clicks and pitch run away
    const auto grow = [&s](double t) { return (0.08 + 0.92 * std::pow(t / s.seconds, 1.8)) * rise(s.seconds - t, 0.015); };
    s.tones(0.0, s.seconds, 0.7, [&s](double t) { return glide(82.0, 1320.0, t * t / s.seconds, s.seconds); }, 10, 1.0, grow, 0.015);
    s.airs(0.0, s.seconds, 0.9, Band, [&s](double t) { return glide(300.0, 9500.0, t, s.seconds); }, 2.0, grow);
    double at = 0.0;
    for (double gap = 0.2; at < s.seconds - 0.03; gap = std::max(0.012, gap * 0.88)) {
        s.wood(at, 0.25 + 0.6 * at / s.seconds, 0.0, 500.0 + 900.0 * at, 0.03);
        at += gap;
    }
}
void squelch(Stage& s) { // the channel opens, someone says something, it closes
    s.airs(0.0, 0.09, 1.2, High, 1200.0, 0.8, [](double t) { return swell(t, 0.09, 0.002, 0.01); });
    s.tone(0.09, 0.10, 0.7, 0.0, 1300.0, 3, 1.3, [](double t) { return swell(t, 0.10, 0.003, 0.006); });
    sing(s, 0.26, 1.12, 2.4, 0.0, [](double t) { return 118.0 + 16.0 * std::sin(4.0 * t); }, 0.15, 5.5, 41, [](double t) { return swell(t, 1.12, 0.03, 0.06); });
    s.airs(0.2, 1.25, 0.12, Band, 1700.0, 0.8, 1.0);
    s.airs(1.45, 0.3, 1.3, High, 1000.0, 0.8, [](double t) { return rise(t, 0.002) * (t < 0.2 ? 1.0 : 0.0) * (0.8 + 0.2 * std::sin(Tau * 60.0 * t)); });
    s.filter(Band, [](double) { return 1350.0; }, 0.8); // a small speaker
    s.drive(2.6);
}
void rotor(Stage& s) { // 13 strokes a second; the blade slaps on the way down
    constexpr int Strokes = 260;
    for (int stroke = 0; stroke < Strokes; ++stroke) {
        const double at = s.seconds / Strokes * stroke;
        const double loud = 0.75 + 0.25 * s.wave(3.0, at);
        s.boom(at, loud, 58.0, 0.10, 0.0, 2.4);
        s.air(at, 0.09, 1.3 * loud, stroke % 2 ? 0.45 : -0.45, Band, 420.0 + 120.0 * s.wave(2.0, at), 1.0, [](double t) { return hit(t, 0.006, 0.08); });
    }
    s.hum(0.08, 395.0, 6, 0.8, [&s](double t) { return 0.7 + 0.3 * s.wave(4, t); }, 0.2); // the turbine
    s.bed(0.30, Band, 1500.0, 0.6, [&s](double t) { return 0.6 + 0.4 * s.wave(260, t); });
}
void wobble(Stage& s) { // the filter turns in triplets, then in sixteenths
    for (const double side : {-1.0, 1.0}) {
        s.note(0.0, 1.55, 0.7, 0.5 * side, [side, a = Saw(), b = Saw(0.4), filter = Sweep()](double t) mutable {
            const double rate = t < 0.75 ? 4.0 : 8.0;
            const double open = 0.5 - 0.5 * std::cos(Tau * rate * t);
            const double hz = 43.65 * (1.0 + 0.004 * side);
            filter.step(a.next(hz) + b.next(2.0 * hz * 1.003), 110.0 + 2700.0 * open * open, 3.5);
            return std::tanh(1.6 * filter.low()) * rise(t, 0.004) * rise(1.55 - t, 0.12);
        });
    }
    s.tone(0.0, 1.55, 0.7, 0.0, 43.65, 1, 1.0, [](double t) { return swell(t, 1.55, 0.004, 0.12); });
}
void flashBulb(Stage& s) { // it pops, the glass rings, the next charge whistles
    s.airs(0.0, 0.12, 1.4, Band, 1900.0, 0.7, [](double t) { return hit(t, 0.0003, 0.05); });
    s.boom(0.0, 0.8, 88.0, 0.16, 0.6);
    s.glass(0.004, 0.25, 0.2, 3700.0, 0.25);
    s.tone(0.12, 0.75, 0.16, -0.1, [](double t) { return glide(2600.0, 8800.0, t, 0.75); }, 2, 1.4, [](double t) { return swell(t, 0.75, 0.15, 0.3); });
}
void endHit(Stage& s) { // the last one, on the logo
    s.boom(0.0, 1.6, 29.0, 6.0, 0.9, 3.4);
    s.boom(0.0, 0.8, 58.0, 1.4, 0.8, 2.6);
    for (const double note : {26.0, 38.0, 45.0, 50.0, 57.0}) {
        s.tones(0.0, s.seconds, note < 30.0 ? 0.5 : 0.22, pitch(note), 12, 1.1, [&s](double t) { return hit(t, 0.012, 6.5) * rise(s.seconds - t, 2.0); }, 0.006);
    }
    s.metal(0.0, 0.22, 0.3, 220.0, 3.6);
    s.airs(0.0, 3.0, 0.4, High, 4500.0, 0.7, [](double t) { return hit(t, 0.002, 1.8); });
    s.reverb(6.0, 0.7);
    s.scale([](double x) { return rise(1.0 - x, 0.35); });
}
void flareShimmer(Stage& s) { // light as crystals
    s.events(0.0, 2.3, 0.022, [&s](double at, int i) {
        constexpr std::array<double, 6> Notes{88, 91, 95, 98, 100, 103};
        const double near = std::sin(0.5 * Tau * std::min(1.0, at / 2.4));
        s.struck(at, 0.35 * near * (0.3 + chance(i, 1)), 1.8 * chance(i, 2) - 0.9, pitch(Notes[static_cast<std::size_t>(5.99 * chance(i, 3))]), 0.5, {1.0, 2.76}, 0.3);
    });
    s.airs(0.0, 2.6, 0.12, High, 7000.0, 0.8, [](double t) { return swell(t, 2.6, 1.2, 1.3); });
    s.tones(0.0, 2.8, 0.10, [](double t) { return 1318.5 * (1.0 + 0.002 * std::sin(Tau * 6.0 * t)); }, 3, 1.2, [](double t) { return swell(t, 2.8, 1.2, 1.5); }, 0.008);
    s.reverb(3.2, 0.8);
    s.scale([](double x) { return rise(1.0 - x, 0.3); });
}

} // namespace

const std::vector<Recipe>& transitionRecipes() {
    static const std::vector<Recipe> list{
        {"transition/808_sub_bass_glide_boom", glide808}, {"transition/whip_pan_air_swish", whipPan}, {"transition/vhs_tape_stop_slowdown", tapeStop},
        {"transition/rgb_glitch_digital_tear", digitalTear}, {"transition/cash_counter_money_riffle", moneyRiffle}, {"transition/jewelry_chain_clink", jewelry},
        {"transition/sports_car_exhaust_rev_pop", sportsCar}, {"transition/spray_paint_can_shake_hiss", sprayCan}, {"transition/vinyl_scratch_backspin", vinyl},
        {"transition/lighter_flick_flame", lighter}, {"transition/crowd_hype_ad_lib_echo", crowdHype}, {"transition/bass_drop_impact", clubDrop},
        {"transition/film_burn_light_leak_sizzle", filmBurn}, {"transition/speed_ramp_riser", speedRamp}, {"transition/police_radio_squelch", squelch},
        {"transition/helicopter_rotor_chop", rotor}, {"transition/heavy_bass_wobble_transition", wobble}, {"transition/camera_flash_bulb_pop", flashBulb},
        {"transition/signature_studio_end_hit", endHit}, {"transition/anamorphic_lens_flare_shimmer", flareShimmer}};
    return list;
}

} // namespace Synthesis
