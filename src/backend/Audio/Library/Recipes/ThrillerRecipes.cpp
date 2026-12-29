// Thriller and horror.

#include "backend/Audio/Library/SoundStage.h"

namespace Synthesis {

namespace {

constexpr Pass Low = Pass::Low;
constexpr Pass Band = Pass::Band;
constexpr Pass High = Pass::High;

void heartbeat(Stage& s) { // from 60 to 100 beats a minute; the loop begins slow again
    double at = 0.0;
    while (at < s.seconds - 0.45) {
        const double x = at / s.seconds;
        const double every = 1.0 - 0.4 * x;
        s.boom(at, 0.85 + 0.15 * x, 41.0, 0.34, 0.12, 2.0);
        s.boom(at + 0.3 * every, 0.6 + 0.1 * x, 49.0, 0.26, 0.1, 2.0);
        at += every;
    }
}
void bowScrape(Stage& s) { // too much pressure: the string tears and slides
    for (const double note : {76.0, 77.0, 82.4}) {
        s.note(0.0, s.seconds, 0.6, note > 80.0 ? 0.6 : note > 76.5 ? -0.6 : 0.0, [&s, saw = Saw(), noise = Noise(static_cast<std::uint32_t>(note)), filter = Sweep(), note](double t) mutable {
            const double grip = 1.0 + 0.012 * noise.next() + 0.05 * std::sin(1.9 * t);
            filter.step(saw.next(pitch(note + 1.2 * t) * grip), 3200.0 + 1500.0 * std::sin(2.3 * t), 1.6);
            return (filter.band() + 0.4 * filter.high()) * swell(t, s.seconds, 0.05, 0.5) * (0.6 + 0.4 * std::sin(Tau * (17.0 + 5.0 * t) * t));
        });
    }
    s.airs(0.0, s.seconds, 0.5, Band, [](double t) { return 2600.0 + 900.0 * std::sin(3.1 * t); }, 4.0, [&s](double t) { return swell(t, s.seconds, 0.05, 0.6); });
    s.reverb(1.8, 0.4);
    s.scale([](double x) { return rise(1.0 - x, 0.1); });
}
void reverseSuction(Stage& s) { // made forwards, turned round: it ends on the last frame
    s.airs(0.0, s.seconds, 1.0, High, [](double t) { return 2500.0 + 3500.0 * decay(t, 2.0); }, 0.7, [](double t) { return hit(t, 0.001, 2.6); });
    for (const double note : {36.0, 48.0, 55.0, 60.0, 61.0}) {
        s.tones(0.0, s.seconds, 0.25, pitch(note), 9, 1.2, [](double t) { return hit(t, 0.001, 2.8); }, 0.004);
    }
    s.metal(0.0, 0.25, 0.0, 410.0, 2.4);
    s.reverb(3.0, 0.6);
    s.scale([](double x) { return rise(1.0 - x, 0.3); });
    s.reverse();
}
void tinnitus(Stage& s) {
    const auto fade = [&s](double t) { return rise(t, 0.02) * decay(t, 11.0) * rise(s.seconds - t, 2.0); };
    s.tone(0.0, s.seconds, 1.0, 0.0, 7000.0, 1, 1.0, fade);
    s.tone(0.0, s.seconds, 0.25, -0.5, 7043.0, 1, 1.0, fade);
    s.tone(0.0, s.seconds, 0.15, 0.5, 5210.0, 1, 1.0, fade);
    s.airs(0.0, s.seconds, 0.20, Low, 200.0, 0.8, [&s](double t) { return swell(t, s.seconds, 0.3, 3.0); });
}
void floorboard(Stage& s) { // stick and slip: single jerks that become a tone
    double at = 0.05;
    for (int jerk = 0; at < 1.3; ++jerk) {
        const double x = at / 1.3;
        s.wood(at, 0.5 * std::sin(0.5 * Tau * x) * (0.6 + 0.4 * chance(jerk)), 0.1, 340.0 + 190.0 * std::sin(3.4 * at), 0.045);
        at += 0.006 + 0.022 * std::pow(std::abs(x - 0.55), 1.2) + 0.004 * chance(jerk, 1);
    }
    s.boom(0.04, 0.12, 85.0, 0.25, 0.4);
    s.reverb(0.9, 0.35);
    s.scale([](double x) { return rise(1.0 - x, 0.1); });
}
void breathing(Stage& s) { // five breaths, close by
    for (int breath = 0; breath < 5; ++breath) {
        const double at = 3.0 * breath + 0.1;
        const double loud = 0.8 + 0.2 * chance(breath, 1);
        for (const double pan : {-0.35, 0.35}) {
            const int key = 2 * breath + (pan > 0.0 ? 1 : 0);
            sing(s, at, 1.15, 0.7 * loud, pan, 90.0, 1.0, 0.0, 70 + key, [](double t) { return swell(t, 1.15, 0.6, 0.2) * 0.8; }, Vowel::Ee);
            sing(s, at + 1.3, 1.45, loud, pan, 85.0, 0.97, 0.0, 90 + key, [](double t) { return rise(t, 0.12) * rise(1.45 - t, 1.2) * (0.85 + 0.15 * std::sin(Tau * 21.0 * t)); }, Vowel::Uh);
        }
    }
    s.bed(0.02, Low, 260.0, 0.7, 1.0);
}
void clockTicking(Stage& s) { // tick, tock: one a second
    for (int second = 0; second < 30; ++second) {
        const double hz = second % 2 ? 1750.0 : 2150.0;
        s.wood(second, 0.9, second % 2 ? 0.15 : -0.15, hz, 0.035);
        s.metal(second, 0.35, 0.0, 1.6 * hz, 0.06);
        s.wood(second + 0.045, 0.25, 0.0, 0.6 * hz, 0.03);
    }
    s.reverb(2.8, 0.55);
}
void cellDoor(Stage& s) {
    s.tones(0.0, 0.42, 0.25, [](double t) { return 390.0 + 240.0 * t + 25.0 * std::sin(Tau * 19.0 * t); }, 9, 0.6, [](double t) { return swell(t, 0.42, 0.1, 0.05); }, 0.03);
    s.boom(0.42, 1.2, 55.0, 0.8, 0.8, 2.8);
    s.struck(0.42, 0.8, -0.2, 138.0, 1.9, {1.0, 1.41, 2.03, 2.75, 3.61, 5.1, 7.2}, 0.84);
    s.airs(0.42, 0.2, 0.8, Band, 2700.0, 0.8, [](double t) { return hit(t, 0.0004, 0.08); });
    s.metal(0.60, 0.4, 0.3, 720.0, 0.25); // the bolt
    s.metal(0.68, 0.35, 0.3, 540.0, 0.25);
    s.reverb(4.0, 1.0);
    s.scale([](double x) { return rise(1.0 - x, 0.25); });
}
void bladeDraw(Stage& s) {
    s.airs(0.0, 0.42, 1.0, Band, [](double t) { return glide(2300.0, 8200.0, t, 0.4); }, 3.0, [](double t) { return std::pow(t / 0.42, 1.4) * rise(0.42 - t, 0.02); });
    s.struck(0.36, 0.7, 0.2, 2480.0, 0.95, {1.0, 1.51, 2.27, 3.13, 4.4}, 0.8);
    s.struck(0.02, 0.18, -0.2, 1900.0, 0.4, {1.0, 1.7, 2.9}, 0.8);
}
void whispers(Stage& s) { // from the left to the right
    for (int voice = 0; voice < 4; ++voice) {
        Ring one(s.frames(), false);
        sing(one, 0.25 * voice, 5.6 - 0.25 * voice, 1.0, 0.0, 100.0, 1.0, 5.0 + 0.7 * voice, 200 + 31 * voice, [voice](double t) { return swell(t, 5.6 - 0.25 * voice, 0.5, 0.9); });
        for (std::size_t i = 0; i < s.frames(); ++i) {
            const double x = std::clamp((static_cast<double>(i) * Step - 0.2 * voice) / 5.2, 0.0, 1.0);
            const double pan = 1.9 * rise(x, 1.0) - 0.95;
            const double value = 1.4 * static_cast<double>(one.left[i]);
            s.left[i] += static_cast<float>(value * std::sqrt(0.5 * (1.0 - pan)));
            s.right[i] += static_cast<float>(value * std::sqrt(0.5 * (1.0 + pan)));
        }
    }
    s.filter(High, [](double) { return 900.0; }, 0.7);
    s.reverb(1.2, 0.18);
    s.scale([](double x) { return rise(1.0 - x, 0.08); });
}
void dreadBoom(Stage& s) {
    s.tone(0.0, s.seconds, 1.0, 0.0, [](double t) { return glide(98.0, 23.0, t, 1.5); }, 3, 1.5, [&s](double t) { return rise(t, 0.003) * decay(t, 6.0) * rise(s.seconds - t, 1.2); });
    s.boom(0.0, 1.0, 37.0, 1.6, 0.9, 3.0);
    s.airs(0.1, 4.0, 0.5, Low, [](double t) { return glide(420.0, 80.0, t, 2.5); }, 2.0, [](double t) { return swell(t, 4.0, 0.3, 2.8); });
    s.tones(0.0, 3.6, 0.16, [](double t) { return glide(311.0, 262.0, t, 3.0); }, 6, 1.0, [](double t) { return swell(t, 3.6, 0.02, 2.8); }, 0.03);
}
void waterphone(Stage& s) { // rods round a pan of water: the pitch bends as it moves
    constexpr std::array<std::array<double, 2>, 7> Rods{{{0.0, 523.0}, {0.45, 698.0}, {1.1, 587.0}, {1.6, 932.0}, {2.3, 740.0}, {2.9, 1245.0}, {3.5, 622.0}}};
    for (std::size_t i = 0; i < Rods.size(); ++i) {
        const double hz = Rods[i][1];
        const double phase = static_cast<double>(i);
        for (const double ratio : {1.0, 2.41, 3.87}) {
            s.tones(Rods[i][0], s.seconds - Rods[i][0], 0.4 / ratio, [hz, ratio, phase](double t) { return hz * ratio * (1.0 + 0.035 * std::sin(1.8 * t + phase) * rise(t, 0.6)); }, 1, 1.0,
                    [ratio](double t) { return rise(t, 0.09) * decay(t, 4.4 / ratio) * (0.75 + 0.25 * std::sin(Tau * 3.3 * t)); }, 0.012);
        }
        s.air(Rods[i][0], 0.4, 0.12, i % 2 ? 0.5 : -0.5, Band, 4.0 * hz, 9.0, [](double t) { return hit(t, 0.05, 0.3); });
    }
    s.reverb(4.0, 0.9);
    s.scale([](double x) { return rise(1.0 - x, 0.25); });
}
void staticTv(Stage& s) {
    s.bed(1.0, High, 900.0, 0.6, [w = s.wander(0.25, 1)](double t) { return 0.6 + 0.4 * w(t); });
    s.hum(0.18, 100.0, 24, 0.7, [w = s.wander(0.9, 2)](double t) { return w(t); });
    s.hum(0.05, 7812.0, 1, 1.0, 1.0); // half the line rate
    s.events(0.2, s.seconds - 0.4, 0.6, [&s](double at, int i) { // a station that is almost there
        const double hz = 300.0 + 1700.0 * chance(i, 1);
        s.tones(at, 0.3, 0.5 * chance(i, 2), [hz](double t) { return hz * (1.0 + 1.5 * t); }, 5, 0.7, [](double t) { return swell(t, 0.3, 0.02, 0.05) * (std::sin(Tau * 27.0 * t) > 0.0 ? 1.0 : 0.2); }, 0.02);
        s.airs(at, 0.08, 1.2 * chance(i, 3), Band, 1400.0, 1.0, [](double t) { return hit(t, 0.0005, 0.05); });
    });
}
void siren(Stage& s) { // two tones, blocks away: what is high stays in the fog
    for (std::vector<float>* side : {&s.left, &s.right}) {
        Oscillator voice;
        const double late = side == &s.left ? 0.0 : 0.3;
        for (std::size_t i = 0; i < s.frames(); ++i) {
            const double t = static_cast<double>(i) * Step;
            const double turn = std::sin(Tau * 9.0 * t / s.seconds);              // nine pairs of tones
            const double hz = 445.0 + 72.0 * std::tanh(9.0 * turn);
            const double near = 0.45 + 0.4 * s.wave(1.0, t, 0.75) + 0.12 * s.wave(5.0, t, late);
            (*side)[i] += static_cast<float>(near * std::tanh(1.6 * voice.rich(hz, 6, 1.1)) * (1.0 - std::exp(-60.0 * turn * turn)));
        }
    }
    s.filter(Low, [](double) { return 750.0; }, 0.7);
    s.bed(0.35, Low, 190.0, 0.8, [w = s.wander(4.0, 3)](double t) { return 0.5 + 0.5 * w(t); });
    s.reverb(5.0, 1.0);
}
void wetSteps(Stage& s) { // one in a good second: heel, sole, water
    for (int step = 0; step < 14; ++step) {
        const double at = s.seconds / 14.0 * step + 0.02 + 0.05 * chance(step, 1);
        const double pan = step % 2 ? 0.18 : -0.18;
        s.boom(at, 0.55, 82.0 + 8.0 * chance(step, 2), 0.12, 0.8);
        s.wood(at, 0.5, pan, 640.0 + 90.0 * chance(step, 3), 0.04);
        s.air(at + 0.09, 0.14, 0.7, pan, Band, 1900.0, 1.0, [](double t) { return hit(t, 0.006, 0.09); });
        for (int drop = 0; drop < 5; ++drop) {
            const int key = 10 * step + drop;
            const double hz = 1100.0 + 1900.0 * chance(key, 4);
            s.tone(at + 0.10 + 0.03 * drop, 0.04, 0.12 * chance(key, 5), pan + 0.5 * chance(key, 6) - 0.25, [hz](double t) { return hz * (1.0 + 8.0 * t); }, 1, 1.0, [](double t) { return hit(t, 0.002, 0.03); });
        }
    }
    s.reverb(2.6, 0.5);
    s.bed(0.05, Band, 1800.0, 0.6, [w = s.wander(5.0, 5)](double t) { return 0.6 + 0.4 * w(t); });
}
void neonSign(Stage& s) { // the tube catches and fails, rain on it
    const auto lit = [w = s.wander(0.5, 1), v = s.wander(0.13, 2)](double t) { return std::clamp(3.0 * (w(t) + 0.5 * v(t)) - 0.9, 0.12, 1.0); };
    s.hum(0.7, 100.0, 34, 0.55, lit, 0.05);
    s.hum(0.08, 3300.0, 2, 1.0, lit, 0.2);
    s.bed(0.10, High, 2600.0, 0.6, 1.0);
    s.events(0.0, s.seconds, 0.35, [&s](double at, int i) { s.airs(at, 0.04, 1.2 * chance(i, 1), Band, 2600.0, 1.2, [](double t) { return hit(t, 0.0004, 0.02); }); });
    s.events(0.0, s.seconds, 0.05, [&s](double at, int i) { s.tone(at, 0.03, 0.16 * chance(i, 1), 1.8 * chance(i, 2) - 0.9, 1800.0 + 3500.0 * chance(i, 3), 1, 1.0, [](double t) { return hit(t, 0.0006, 0.02); }); });
}
void vacuum(Stage& s) { // the air is taken away
    s.airs(0.0, 0.17, 1.0, Low, [](double t) { return glide(6000.0, 90.0, t, 0.16); }, 1.2, [](double t) { return rise(t, 0.004) * rise(0.17 - t, 0.03); });
    s.tone(0.0, 0.2, 1.0, 0.0, [](double t) { return glide(160.0, 24.0, t, 0.16); }, 2, 1.4, [](double t) { return swell(t, 0.2, 0.004, 0.05); });
}
void chains(Stage& s) {
    s.airs(0.0, s.seconds, 0.6, Band, [w = s.wander(0.4, 1)](double t) { return 500.0 + 700.0 * w(t); }, 1.0, [&s, w = s.wander(0.8, 2)](double t) { return swell(t, s.seconds, 0.4, 0.8) * w(t); });
    s.events(0.05, 6.5, [w = s.wander(0.8, 2)](double t) { return 0.012 + 0.07 * (1.0 - w(t)); }, [&s](double at, int i) { // the links
        s.struck(at, 0.5 * (0.2 + chance(i, 1)) * swell(at, 7.0, 0.3, 1.0), 1.2 * chance(i, 2) - 0.6 + 0.05 * at, 820.0 + 1700.0 * chance(i, 3), 0.09 + 0.16 * chance(i, 4), {1.0, 1.52, 2.41, 3.77}, 0.8);
    });
    s.events(0.1, 6.4, 0.3, [&s](double at, int i) { s.boom(at, 0.25 * chance(i, 1), 85.0, 0.15, 0.5); });
    s.reverb(1.8, 0.35);
    s.scale([](double x) { return rise(1.0 - x, 0.12); });
}
void hairline(Stage& s) { // it runs on in jumps
    constexpr std::array<double, 9> Jumps{0.0, 0.05, 0.08, 0.19, 0.22, 0.24, 0.41, 0.46, 0.62};
    for (std::size_t i = 0; i < Jumps.size(); ++i) {
        const int key = static_cast<int>(i);
        s.glass(Jumps[i], 0.4 + 0.5 * chance(key, 1), 0.2 * key - 0.8, 3100.0 + 2900.0 * chance(key, 2), 0.05 + 0.1 * chance(key, 3));
        s.air(Jumps[i], 0.02, 0.8, 0.2 * key - 0.8, High, 5000.0, 0.8, [](double t) { return hit(t, 0.0003, 0.008); });
    }
}
void horrorBraam(Stage& s) { // low brass over the edge, a quarter tone beside itself
    for (const double note : {24.0, 24.5, 31.0, 36.0, 37.0}) {
        for (const double side : {-1.0, 1.0}) {
            s.note(0.0, s.seconds, note < 30.0 ? 0.6 : 0.35, 0.7 * side, [&s, saw = Saw(0.2 * note), filter = Sweep(), note, side](double t) mutable {
                filter.step(saw.next(pitch(note) * (1.0 + 0.003 * side + 0.03 * std::exp(-t / 0.12))), 170.0 + 2700.0 * hit(t, 0.12, 3.2), 1.1);
                return std::tanh(2.2 * filter.low()) * rise(t, 0.05) * (0.8 + 0.2 * std::sin(Tau * 24.0 * t)) * rise(s.seconds - t, 2.6);
            });
        }
    }
    s.boom(0.0, 1.0, 32.7, 2.4, 0.6, 2.6);
    s.drive(1.8);
    s.reverb(3.6, 0.5);
    s.scale([](double x) { return rise(1.0 - x, 0.2); });
}

} // namespace

const std::vector<Recipe>& thrillerRecipes() {
    static const std::vector<Recipe> list{
        {"thriller/heartbeat_sub_thump", heartbeat}, {"thriller/dissonant_violin_bow_scrape", bowScrape}, {"thriller/reverse_cymbal_piano_suction", reverseSuction},
        {"thriller/tinnitus_high_pitch_ring", tinnitus}, {"thriller/creaking_floorboard_behind", floorboard}, {"thriller/heavy_breathing_in_dark", breathing},
        {"thriller/clock_ticking_echo", clockTicking}, {"thriller/metal_cell_door_slam", cellDoor}, {"thriller/knife_blade_metallic_draw", bladeDraw},
        {"thriller/whispering_voices", whispers}, {"thriller/sub_drop_dread_boom", dreadBoom}, {"thriller/waterphone_eerie_resonance", waterphone},
        {"thriller/static_tv_radio_interference", staticTv}, {"thriller/distant_siren_in_fog", siren}, {"thriller/footsteps_on_wet_asphalt", wetSteps},
        {"thriller/neon_sign_buzzing", neonSign}, {"thriller/sudden_silence_vacuum", vacuum}, {"thriller/chains_dragging_on_concrete", chains},
        {"thriller/glass_crack_hairline", hairline}, {"thriller/deep_braam", horrorBraam}};
    return list;
}

} // namespace Synthesis
