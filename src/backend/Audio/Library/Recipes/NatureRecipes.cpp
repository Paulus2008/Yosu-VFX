// Nature, places and room tones: loops that may lie under a whole scene.

#include "backend/Audio/Library/SoundStage.h"

namespace Synthesis {

namespace {

constexpr Pass Low = Pass::Low;
constexpr Pass Band = Pass::Band;
constexpr Pass High = Pass::High;

// Drops on something: `gap` seconds apart, `low` .. `high` Hz.
void drops(Stage& s, double gap, double gain, double low, double high, double length) {
    s.events(0.0, s.seconds, gap, [&s, gain, low, high, length](double at, int i) {
        s.tone(at, 2.0 * length, gain * chance(i, 1) * chance(i, 2), 1.9 * chance(i, 3) - 0.95, low + (high - low) * chance(i, 4), 1, 1.0, [length](double t) { return hit(t, 0.0005, length); });
    });
}
// People far away: `count` voices that come and go.
void murmur(Stage& s, int count, double gain, double breath) {
    for (int person = 0; person < count; ++person) {
        const double length = 4.0 + 5.0 * chance(person, 1);
        const double hz = chance(person, 2) > 0.5 ? 180.0 + 55.0 * chance(person, 3) : 92.0 + 45.0 * chance(person, 3);
        for (int turn = 0; turn < 3; ++turn) {
            sing(s, s.seconds * std::fmod(chance(person, 4) + 0.333 * turn, 1.0), length, gain * (0.5 + 0.5 * chance(person, 5)), 1.9 * chance(person, 6) - 0.95,
                 [hz, person](double t) { return hz * (1.0 + 0.14 * std::sin(1.9 * t + person) + 0.04 * std::sin(6.1 * t)); }, breath, 3.6 + 1.8 * chance(person, 7), 2000 + 50 * person + 9 * turn, [length](double t) { return swell(t, length, 0.8, 1.2); });
        }
    }
}

void blizzard(Stage& s) {
    const Wander gust = s.wander(6.0, 1);
    s.bed(1.6, Low, [gust](double t) { return 220.0 + 620.0 * gust(t); }, 0.8, [gust](double t) { return 0.35 + 0.65 * gust(t); });
    s.bed(0.9, Band, [w = s.wander(3.5, 2)](double t) { return 420.0 + 520.0 * w(t); }, 14.0, [gust](double t) { return gust(t) * gust(t); }); // it howls
    s.bed(0.5, Band, [w = s.wander(2.6, 3)](double t) { return 900.0 + 700.0 * w(t); }, 18.0, [w = s.wander(4.0, 4)](double t) { return w(t) * w(t); });
    s.bed(0.35, High, 4200.0, 0.7, [w = s.wander(0.6, 5), gust](double t) { return gust(t) * (0.3 + 0.7 * w(t)); }); // crystals
}
void pineForest(Stage& s) { // the wind goes through the needles, not round anything
    s.bed(0.8, Band, [w = s.wander(7.0, 1)](double t) { return 900.0 + 900.0 * w(t); }, 0.6, [w = s.wander(9.0, 2)](double t) { return 0.2 + 0.8 * w(t); });
    s.bed(0.5, Low, 240.0, 0.7, [w = s.wander(11.0, 3)](double t) { return 0.4 + 0.6 * w(t); });
    for (int call = 0; call < 5; ++call) { // an owl, far off
        const double at = 5.0 + 11.0 * call;
        for (const double after : {0.0, 0.75, 1.0}) {
            s.tone(at + after, 0.42, 0.10, call % 2 ? 0.7 : -0.6, [](double t) { return 370.0 - 30.0 * t; }, 2, 2.2, [](double t) { return swell(t, 0.42, 0.08, 0.2); });
        }
    }
    s.events(1.0, s.seconds - 1.0, 4.0, [&s](double at, int i) { s.wood(at, 0.12 * chance(i, 1), 1.8 * chance(i, 2) - 0.9, 500.0 + 700.0 * chance(i, 3), 0.05); });
    s.reverb(2.4, 0.3);
}
void oceanStorm(Stage& s) { // a wave every ten seconds, each from another side
    s.bed(1.3, Low, 110.0, 0.9, [w = s.wander(5.0, 1)](double t) { return 0.5 + 0.5 * w(t); });
    s.bed(0.6, Low, 650.0, 0.6, [w = s.wander(4.0, 2)](double t) { return 0.3 + 0.7 * w(t); });
    for (int wave = 0; wave < 6; ++wave) {
        const double from = wave % 2 ? 0.8 : -0.8;
        s.moving(10.0 * wave + 1.5 * chance(wave, 1), 9.0, 1.9, [from](double t) { return from * (1.0 - 2.0 * rise(t, 9.0)); }, [noise = Noise(static_cast<std::uint32_t>(60 + wave)), filter = Sweep()](double t) mutable {
            const double stands = rise(t, 3.6) * decay(std::max(0.0, t - 3.6), 5.5);
            filter.step(noise.next(), 160.0 + 2600.0 * stands * stands, 0.7);
            return filter.low() * stands * rise(9.0 - t, 1.5);
        });
    }
    s.bed(0.4, Band, [w = s.wander(5.0, 3)](double t) { return 380.0 + 260.0 * w(t); }, 5.0, [w = s.wander(6.0, 4)](double t) { return w(t) * w(t); });
}
void concreteHall(Stage& s) {
    s.bed(1.0, Low, 170.0, 0.9, [w = s.wander(8.0, 1)](double t) { return 0.7 + 0.3 * w(t); });
    for (const double hz : {61.0, 97.0, 143.0}) { // the hall answers at its own pitches
        s.bed(0.7, Band, hz, 22.0, [w = s.wander(9.0, static_cast<int>(hz))](double t) { return 0.4 + 0.6 * w(t); });
    }
    s.bed(0.05, Band, 2100.0, 0.6, 1.0);
    for (const auto& [at, hz] : {std::array{6.0, 320.0}, std::array{17.5, 210.0}, std::array{31.0, 410.0}}) {
        s.metal(at, 0.12, at < 20.0 ? 0.5 : -0.6, hz, 0.8);
    }
    s.reverb(7.0, 1.0);
}
void metalRoof(Stage& s) { // dense: for the speakers above
    s.bed(0.45, High, 1700.0, 0.6, [w = s.wander(5.0, 1)](double t) { return 0.75 + 0.25 * w(t); });
    s.bed(0.35, Low, 420.0, 0.7, 1.0);
    s.events(0.0, s.seconds, 0.006, [&s](double at, int i) {
        s.struck(at, 0.5 * std::pow(chance(i, 1), 2.5), 1.9 * chance(i, 2) - 0.95, 620.0 + 2700.0 * chance(i, 3), 0.045, {1.0, 1.59, 2.63}, 0.7);
    });
}
void nightCity(Stage& s) {
    s.bed(0.40, High, 1500.0, 0.6, [w = s.wander(9.0, 1)](double t) { return 0.7 + 0.3 * w(t); });
    drops(s, 0.012, 0.5, 1400.0, 5600.0, 0.02);
    s.bed(1.0, Low, 150.0, 0.8, [w = s.wander(8.0, 2)](double t) { return 0.4 + 0.6 * w(t); });
    for (int car = 0; car < 6; ++car) { // tyres on a wet street
        const double way = car % 2 ? 1.0 : -1.0;
        s.moving(3.0 + 9.4 * car + 2.0 * chance(car, 1), 5.0, 0.8, [way](double t) { return 0.9 * way * (0.4 * t - 1.0); }, [noise = Noise(static_cast<std::uint32_t>(80 + car)), filter = Sweep()](double t) mutable {
            const double near = std::exp(-1.1 * (t - 2.5) * (t - 2.5));
            filter.step(noise.next(), 500.0 + 1500.0 * near, 0.8);
            return filter.band() * near;
        });
    }
    s.tones(23.0, 0.8, 0.06, 392.0, 6, 1.0, [](double t) { return swell(t, 0.8, 0.03, 0.1); }, 0.01); // a horn, streets away
    s.reverb(2.0, 0.25);
}
void subway(Stage& s) { // it comes, is under the street from 5 to 10 s, and goes
    const auto near = [](double t) { return rise(t, 6.0) * (1.0 - rise(t - 9.0, 5.8)); };
    s.airs(0.0, s.seconds, 3.4, Low, [near](double t) { return 55.0 + 190.0 * near(t); }, 1.0, [near, w = s.wander(0.25, 1)](double t) { return near(t) * (0.6 + 0.4 * w(t)); });
    s.tone(0.0, s.seconds, 0.7, 0.0, [near](double t) { return 34.0 + 9.0 * near(t); }, 3, 1.2, near);
    for (int wheel = 0; wheel < 22; ++wheel) { // joints in the rail, two axles each
        const double at = 1.6 + 0.55 * wheel;
        for (const double after : {0.0, 0.13}) {
            s.boom(at + after, 0.5 * near(at), 62.0, 0.14, 0.8);
        }
    }
    s.tones(5.5, 4.0, 0.07, [](double t) { return 1150.0 + 60.0 * std::sin(1.7 * t); }, 5, 0.8, [](double t) { return swell(t, 4.0, 1.2, 1.6); }, 0.02); // a curve
    s.reverb(3.0, 0.5);
    s.scale([](double x) { return rise(1.0 - x, 0.1); });
}
void sandstorm(Stage& s) {
    const Wander gust = s.wander(4.0, 1);
    s.bed(1.0, Low, [gust](double t) { return 180.0 + 420.0 * gust(t); }, 0.7, [gust](double t) { return 0.4 + 0.6 * gust(t); });
    s.bed(0.8, High, [gust](double t) { return 3000.0 + 2500.0 * gust(t); }, 0.7, [gust, w = s.wander(0.35, 2)](double t) { return (0.2 + 0.8 * gust(t)) * (0.4 + 0.6 * w(t)); });
    s.events(0.0, s.seconds, 0.004, [&s, gust](double at, int i) { // grains
        s.tone(at, 0.006, 0.35 * gust(at) * chance(i, 1), 1.9 * chance(i, 2) - 0.95, 5000.0 + 8000.0 * chance(i, 3), 1, 1.0, [](double t) { return hit(t, 0.0003, 0.004); });
    });
}
void serverFans(Stage& s) { // even: nothing in it may catch the ear
    s.bed(1.0, Low, 1100.0, 0.6, 1.0);
    s.bed(0.25, Band, 2700.0, 1.0, 1.0);
    for (const double hz : {116.0, 232.7, 348.0, 581.0}) {
        s.hum(7.0 / hz, hz, 3, 1.0, 1.0, 0.3);
    }
    s.hum(0.012, 4120.0, 1, 1.0, 1.0, 0.25);
}
void campfire(Stage& s) {
    s.bed(1.2, Low, [w = s.wander(0.5, 1)](double t) { return 160.0 + 300.0 * w(t); }, 0.8, [w = s.wander(0.35, 2)](double t) { return 0.3 + 0.7 * w(t); });
    s.bed(0.10, Band, 1700.0, 0.7, [w = s.wander(1.0, 3)](double t) { return w(t); });
    s.events(0.0, s.seconds - 0.1, 0.05, [&s](double at, int i) {
        const double size = std::pow(chance(i, 1), 4.0);
        const double pan = 1.4 * chance(i, 2) - 0.7;
        s.air(at, 0.08, 0.35 + 2.4 * size, pan, Band, 4200.0 - 2900.0 * size + 1200.0 * chance(i, 3), 1.8, [size](double t) { return hit(t, 0.0004, 0.008 + 0.05 * size); });
        if (size > 0.5) {
            s.wood(at, 0.7 * size, pan, 380.0 + 300.0 * chance(i, 4), 0.06);
        }
    });
    s.events(2.0, s.seconds - 1.0, 5.0, [&s](double at, int i) { s.metal(at, 0.12 * chance(i, 1), 0.5, 260.0 + 200.0 * chance(i, 2), 0.7); }); // the wreck cools
}
void caveDrops(Stage& s) {
    s.events(0.3, s.seconds - 0.3, 1.1, [&s](double at, int i) {
        const double hz = 780.0 + 1500.0 * chance(i, 1);
        s.tone(at, 0.12, 0.5 + 0.5 * chance(i, 2), 1.8 * chance(i, 3) - 0.9, [hz](double t) { return hz * (1.0 + 3.5 * t); }, 2, 2.2, [](double t) { return hit(t, 0.0015, 0.08); });
    });
    s.echo(0.37, 0.4, 0.25);
    s.reverb(6.5, 1.3);
    s.bed(0.05, Low, 190.0, 0.8, 1.0);
}
void factory(Stage& s) { // one stroke of the pump in 1.5 s
    for (int stroke = 0; stroke < 30; ++stroke) {
        const double at = 1.5 * stroke;
        s.boom(at, 1.0, 46.0, 0.45, 0.6, 2.4);
        s.metal(at, 0.4, -0.4, 164.0, 0.6);
        s.boom(at + 0.75, 0.6, 58.0, 0.3, 0.5, 2.2);
        s.metal(at + 0.75, 0.25, 0.4, 247.0, 0.4);
        s.tones(at + 0.1, 0.6, 0.12, [](double t) { return 210.0 + 90.0 * std::sin(5.2 * t); }, 9, 0.7, [](double t) { return swell(t, 0.6, 0.15, 0.2); }, 0.01);
        if (stroke % 4 == 3) {
            s.airs(at + 0.8, 1.1, 0.8, High, 2700.0, 0.7, [](double t) { return hit(t, 0.02, 1.1); }); // steam
        }
    }
    s.hum(0.22, 50.0, 8, 0.8, 1.0, 0.1);
    s.bed(0.35, Low, 700.0, 0.7, [&s](double t) { return 0.8 + 0.2 * s.wave(30, t); });
    s.reverb(2.4, 0.4);
}
void cockpit(Stage& s) { // the same strokes from inside: only what goes through the walls
    constexpr int Strokes = 390;
    for (int stroke = 0; stroke < Strokes; ++stroke) {
        s.boom(s.seconds / Strokes * stroke, 0.9, 44.0, 0.11, 0.15, 1.8);
    }
    s.filter(Low, [](double) { return 210.0; }, 0.8);
    s.hum(0.10, 415.0, 3, 1.2, 1.0, 0.2);
    s.hum(0.04, 1240.0, 2, 1.2, [&s](double t) { return 0.8 + 0.2 * s.wave(9, t); }, 0.3);
    s.bed(0.7, Low, 480.0, 0.7, [&s](double t) { return 0.85 + 0.15 * s.wave(390, t); });
}
void abyss(Stage& s) {
    s.bed(2.4, Low, [w = s.wander(8.0, 1)](double t) { return 60.0 + 70.0 * w(t); }, 1.2, [w = s.wander(6.0, 2)](double t) { return 0.45 + 0.55 * w(t); });
    s.hum(0.30, 36.0, 2, 1.2, [&s](double t) { return 0.7 + 0.3 * s.wave(5, t); }, 0.1);
    for (const double at : {4.0, 19.0, 33.0}) { // something large, very far away
        s.tones(at, 5.0, 0.16, [](double t) { return 145.0 + 55.0 * std::sin(0.9 * t); }, 3, 1.6, [](double t) { return swell(t, 5.0, 1.8, 2.2); }, 0.01);
    }
    s.events(0.5, s.seconds - 0.5, 0.7, [&s](double at, int i) {
        const double hz = 170.0 + 260.0 * chance(i, 1);
        s.tone(at, 0.14, 0.12 * chance(i, 2), 1.8 * chance(i, 3) - 0.9, [hz](double t) { return hz * (1.0 + 5.0 * t); }, 1, 1.0, [](double t) { return hit(t, 0.015, 0.12); });
    });
    s.reverb(6.0, 0.9);
}
void crowd(Stage& s) { // a full house that waits
    murmur(s, 56, 0.22, 0.25);
    s.filter(Low, [](double) { return 1500.0; }, 0.6);
    s.events(1.0, s.seconds - 1.0, 3.5, [&s](double at, int i) { // a cough, a seat
        s.air(at, 0.2, 0.3 * chance(i, 1), 1.8 * chance(i, 2) - 0.9, Band, 700.0 + 500.0 * chance(i, 3), 2.0, [](double t) { return hit(t, 0.008, 0.14); });
    });
    s.reverb(3.2, 0.9);
    s.bed(0.12, Low, 380.0, 0.7, 1.0);
}
void windChimes(Stage& s) {
    constexpr std::array<double, 6> Tubes{84, 86, 89, 91, 93, 96};
    const Wander wind = s.wander(4.5, 1);
    s.events(0.2, s.seconds - 0.2, [wind](double t) { return 0.10 + 1.6 * std::pow(1.0 - wind(t), 2.0); }, [&s, &Tubes](double at, int i) {
        const auto tube = static_cast<std::size_t>(5.99 * chance(i, 1));
        s.struck(at, 0.25 + 0.6 * chance(i, 2), 0.3 * static_cast<double>(tube) - 0.75, pitch(Tubes[tube]) * (1.0 + 0.004 * chance(i, 3)), 2.6, {1.0, 2.76, 5.4}, 0.35);
    });
    s.reverb(2.6, 0.35);
    s.bed(0.10, Low, [wind](double t) { return 260.0 + 420.0 * wind(t); }, 0.8, [wind](double t) { return 0.3 + 0.7 * wind(t); });
}
void shipHull(Stage& s) { // it leans over and back, five times
    s.bed(1.0, Low, 170.0, 0.8, [&s](double t) { return 0.6 + 0.4 * s.wave(5, t); });
    s.bed(0.25, Band, 700.0, 0.6, [&s](double t) { return 0.4 + 0.4 * s.wave(5, t, 0.3); });
    for (int lean = 0; lean < 10; ++lean) {
        const double from = 3.0 * lean + 0.4 + 0.5 * chance(lean, 1);
        const double base = 170.0 + 210.0 * chance(lean, 2);
        const double pan = lean % 2 ? 0.6 : -0.6;
        double at = 0.0;
        for (int jerk = 0; at < 1.5; ++jerk) { // timber on timber
            s.wood(from + at, 0.7 * std::sin(0.5 * Tau * at / 1.5) * (0.5 + 0.5 * chance(100 * lean + jerk)), pan, base * (1.0 + 0.25 * std::sin(2.0 * at)), 0.07);
            at += 0.012 + 0.05 * std::pow(std::abs(at / 1.5 - 0.5), 1.3) + 0.006 * chance(100 * lean + jerk, 1);
        }
        s.boom(from + 1.7, 0.3, 56.0, 0.5, 0.4);
    }
    s.reverb(1.2, 0.35);
}
void substation(Stage& s) { // the iron moves twice in each turn of the mains
    s.hum(0.45, 50.0, 1, 1.0, 1.0);
    s.hum(1.0, 100.0, 9, 1.0, [&s](double t) { return 0.92 + 0.08 * s.wave(6, t); }, 0.04);
    s.hum(0.04, 100.0, 60, 0.3, [w = s.wander(1.2, 1)](double t) { return w(t); }, 0.1); // corona
    s.bed(0.04, High, 3500.0, 0.7, [w = s.wander(0.8, 2)](double t) { return w(t); });
}
void studioSilence(Stage& s) { // neutral: soft noise, nothing that hums
    s.bed(1.0, Low, 480.0, 0.55, 1.0);
    s.bed(0.10, Low, 5200.0, 0.55, 1.0);
}
void airPressure(Stage& s) {
    const auto grow = [&s](double t) { return std::pow(t / s.seconds, 2.0) * rise(s.seconds - t, 0.03); };
    s.airs(0.0, s.seconds, 2.4, Low, [&s](double t) { return glide(70.0, 1500.0, t, s.seconds); }, 1.4, grow);
    s.tone(0.0, s.seconds, 0.8, 0.0, [&s](double t) { return glide(28.0, 62.0, t, s.seconds); }, 3, 1.4, grow);
    s.airs(1.5, 2.5, 0.25, High, 5000.0, 0.7, [](double t) { return std::pow(t / 2.5, 2.0) * rise(2.5 - t, 0.03); });
}

} // namespace

const std::vector<Recipe>& natureRecipes() {
    static const std::vector<Recipe> list{
        {"nature/arctic_blizzard_gale_wind", blizzard}, {"nature/deep_pine_forest_twilight", pineForest}, {"nature/open_ocean_storm_swell", oceanStorm},
        {"nature/abandoned_concrete_hall", concreteHall}, {"nature/heavy_rain_on_metal_roof", metalRoof}, {"nature/night_city_rain_distant_traffic", nightCity},
        {"nature/subway_tunnel_rumble", subway}, {"nature/desert_sandstorm_hiss", sandstorm}, {"nature/server_room_cooling_fans", serverFans},
        {"nature/campfire_wreckage_crackle", campfire}, {"nature/cave_water_drops_echo", caveDrops}, {"nature/industrial_factory_machinery", factory},
        {"nature/helicopter_cockpit_interior", cockpit}, {"nature/underwater_deep_abyss", abyss}, {"nature/crowd_murmur", crowd},
        {"nature/wind_chimes_in_cold_breeze", windChimes}, {"nature/creaking_wooden_ship_hull", shipHull}, {"nature/electrical_substation_hum", substation},
        {"nature/studio_silence_room_tone", studioSilence}, {"nature/cinematic_air_pressure_rise", airPressure}};
    return list;
}

} // namespace Synthesis
