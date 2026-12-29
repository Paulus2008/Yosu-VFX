// Destruction and physics.

#include "backend/Audio/Library/SoundStage.h"

namespace Synthesis {

namespace {

constexpr Pass Low = Pass::Low;
constexpr Pass Band = Pass::Band;
constexpr Pass High = Pass::High;

// Pieces that break off and land: fewer and fewer, `low` .. `high` Hz.
void rubble(Stage& s, double from, double to, double dense, double thin, double gain, double low, double high, double length) {
    s.events(from, to, [=](double t) { return dense + (thin - dense) * std::min(1.0, t / (to - from)); }, [&, gain, low, high, length](double at, int i) {
        const double size = chance(i, 1);
        const double left = 1.0 - 0.75 * (at - from) / (to - from);
        s.air(at, 1.5 * length, gain * left * (0.25 + size * size), 1.7 * chance(i, 2) - 0.85, Band, low + (high - low) * std::pow(1.0 - size, 2.0), 2.2, [=](double t) { return hit(t, 0.0008, length * (0.4 + size)); });
    });
}

void megaExplosion(Stage& s) { // crack, ball of fire, pressure wave
    s.airs(0.0, 0.3, 1.6, High, 1200.0, 0.7, [](double t) { return hit(t, 0.0004, 0.16); });
    s.boom(0.0, 1.3, 38.0, 1.4, 1.0, 3.5);
    s.airs(0.2, 3.6, 5.5, Low, [](double t) { return 420.0 + 1100.0 * hit(t, 0.35, 3.5); }, 0.9, [w = s.wander(0.12, 2)](double t) { return rise(t, 0.25) * decay(t, 4.2) * (0.45 + 0.55 * w(t)); });
    s.boom(1.7, 1.2, 25.0, 5.6, 0.5, 2.6);
    s.airs(1.7, 5.6, 2.6, Low, [](double t) { return glide(260.0, 48.0, t, 3.5); }, 1.1, [w = s.wander(0.3, 3)](double t) { return rise(t, 0.12) * decay(t, 6.5) * (0.5 + 0.5 * w(t)); });
    rubble(s, 1.2, 6.8, 0.02, 0.2, 0.45, 250.0, 3200.0, 0.10);
    s.reverb(3.5, 0.4);
    s.scale([](double x) { return rise(1.0 - x, 0.15); });
}
void earthquake(Stage& s) { // for the LFE: nothing but 25 to 40 Hz
    s.hum(0.5, 27.0, 1, 1.0, [w = s.wander(1.3, 1)](double t) { return 0.3 + 0.7 * w(t); });
    s.hum(0.5, 32.5, 1, 1.0, [w = s.wander(0.9, 2)](double t) { return 0.2 + 0.8 * w(t); });
    s.hum(0.4, 38.0, 1, 1.0, [w = s.wander(0.7, 3)](double t) { return w(t); });
    s.bed(9.0, Band, 31.0, 3.0, [w = s.wander(0.5, 4)](double t) { return 0.3 + 0.7 * w(t); });
    s.filter(Low, [](double) { return 44.0; }, 0.8);
    s.filter(Low, [](double) { return 48.0; }, 0.8);
}
void viaduct(Stage& s) {
    s.airs(0.0, 0.5, 1.2, Band, 1500.0, 0.8, [](double t) { return hit(t, 0.0006, 0.25); });
    s.metal(0.02, 0.5, -0.4, 118.0, 2.2); // the steel in it gives way
    s.tones(0.05, 0.9, 0.3, [](double t) { return 260.0 - 110.0 * t; }, 9, 0.7, [](double t) { return swell(t, 0.9, 0.05, 0.5); }, 0.03);
    constexpr std::array<double, 7> Blocks{0.5, 0.95, 1.3, 1.75, 2.3, 2.9, 3.7};
    for (std::size_t i = 0; i < Blocks.size(); ++i) {
        const int key = static_cast<int>(i);
        s.boom(Blocks[i], 1.2 - 0.1 * key, 33.0 + 20.0 * chance(key, 2), 1.3, 0.9, 2.8);
    }
    s.airs(0.3, 5.2, 1.7, Low, 520.0, 0.8, [w = s.wander(0.2, 3)](double t) { return rise(t, 0.6) * decay(t, 6.0) * (0.4 + 0.6 * w(t)); });
    rubble(s, 0.4, 5.6, 0.008, 0.12, 0.8, 180.0, 2600.0, 0.10);
    s.reverb(2.4, 0.4);
    s.scale([](double x) { return rise(1.0 - x, 0.15); });
}
void skyscraperGlass(Stage& s) { // it bursts for a third of a second, then it trickles
    s.airs(0.0, 0.35, 1.5, High, 2200.0, 0.8, [](double t) { return hit(t, 0.0005, 0.3); });
    s.boom(0.0, 0.5, 70.0, 0.4, 0.5);
    s.events(0.0, 0.3, 0.004, [&s](double at, int i) { s.glass(at, 0.35 * chance(i, 1), 1.8 * chance(i, 2) - 0.9, 1400.0 + 3600.0 * chance(i, 3), 0.35); });
    s.events(0.3, 3.6, [](double t) { return 0.006 + 0.02 * t; }, [&s](double at, int i) {
        s.glass(at, 0.65 * chance(i, 1) * decay(at - 0.3, 8.0), 1.8 * chance(i, 2) - 0.9, 2400.0 + 5200.0 * chance(i, 3), 0.12 + 0.25 * chance(i, 4));
    });
    s.reverb(1.4, 0.3);
    s.scale([](double x) { return rise(1.0 - x, 0.1); });
}
void splintering(Stage& s) {
    for (const double at : {0.0, 0.16, 0.27, 0.6}) {
        s.airs(at, 0.12, 1.3 - at, Band, 1700.0, 0.9, [](double t) { return hit(t, 0.0004, 0.05); });
        s.wood(at, 0.9 - 0.7 * at, at < 0.2 ? -0.3 : 0.3, 210.0 + 260.0 * at, 0.22);
    }
    s.boom(0.0, 0.6, 62.0, 0.35, 0.4);
    s.events(0.0, 2.2, [](double t) { return 0.007 + 0.035 * t; }, [&s](double at, int i) {
        const double left = decay(at, 4.5);
        s.wood(at, 0.7 * left * chance(i, 1), 1.7 * chance(i, 2) - 0.85, 420.0 + 1500.0 * chance(i, 3), 0.05 + 0.05 * chance(i, 4));
        s.air(at, 0.03, 0.8 * left * chance(i, 5), 1.7 * chance(i, 2) - 0.85, Band, 2200.0 + 3000.0 * chance(i, 6), 1.5, [](double t) { return hit(t, 0.0003, 0.015); });
    });
}
void fireball(Stage& s) {
    s.airs(0.0, s.seconds, 2.4, Low, [](double t) { return 160.0 + 1500.0 * hit(t, 0.6, 3.2); }, 1.0, [w = s.wander(0.07, 1)](double t) { return rise(t, 0.45) * decay(t - 0.5 > 0.0 ? t - 0.5 : 0.0, 2.6) * (0.55 + 0.45 * w(t)); });
    s.airs(0.1, 2.0, 0.6, Band, [](double t) { return 700.0 + 2600.0 * hit(t, 0.4, 2.0); }, 1.2, [w = s.wander(0.05, 2)](double t) { return swell(t, 2.0, 0.4, 1.3) * w(t); });
    s.tone(0.0, s.seconds, 0.22, 0.0, [](double t) { return 46.0 + 14.0 * hit(t, 0.4, 2.0); }, 3, 1.3, [&s](double t) { return swell(t, s.seconds, 0.4, 1.8); });
}
void embers(Stage& s) { // fine and high: for the speakers in the ceiling
    s.bed(0.05, Band, 900.0, 0.7, [w = s.wander(2.0, 1)](double t) { return 0.4 + 0.6 * w(t); });
    s.events(0.0, s.seconds, 0.035, [&s](double at, int i) {
        const double size = std::pow(chance(i, 1), 5.0);
        s.air(at, 0.05, 0.15 + 1.6 * size, 1.9 * chance(i, 2) - 0.95, Band, 7500.0 - 5200.0 * size + 1500.0 * chance(i, 3), 2.5, [size](double t) { return hit(t, 0.0003, 0.006 + 0.03 * size); });
    });
}
void tsunami(Stage& s) { // it comes, stands, breaks at 2.4 s and runs out for 4 s
    constexpr double Break = 2.3;
    s.airs(0.0, Break + 0.3, 1.8, Low, [](double t) { return glide(70.0, 900.0, t, Break); }, 0.9, [](double t) { return std::pow(rise(t, Break), 1.4) * rise(Break + 0.3 - t, 0.3); });
    s.boom(Break, 1.5, 28.0, 3.4, 0.7, 2.6);
    s.airs(Break, 4.2, 2.0, Low, [](double t) { return glide(4200.0, 350.0, t, 3.0); }, 0.7, [w = s.wander(0.25, 1)](double t) { return hit(t, 0.03, 5.0) * (0.6 + 0.4 * w(t)); });
    s.airs(Break + 0.2, 4.0, 0.7, High, 3200.0, 0.7, [w = s.wander(0.4, 2)](double t) { return swell(t, 4.0, 0.3, 3.0) * (0.4 + 0.6 * w(t)); });
    s.events(Break + 0.8, 6.2, 0.02, [&s](double at, int i) {
        const double hz = 500.0 + 1600.0 * chance(i, 1);
        s.tone(at, 0.05, 0.10 * chance(i, 2) * (6.5 - at) / 4.0, 1.8 * chance(i, 3) - 0.9, [hz](double t) { return hz * (1.0 + 6.0 * t); }, 1, 1.0, [](double t) { return hit(t, 0.004, 0.05); });
    });
    s.reverb(2.2, 0.3);
    s.scale([](double x) { return rise(1.0 - x, 0.25); });
}
void submerge(Stage& s) { // the world closes over the head
    s.airs(0.0, 0.5, 1.2, High, 1500.0, 0.7, [](double t) { return hit(t, 0.004, 0.35); });
    s.boom(0.02, 0.9, 52.0, 0.8, 0.4);
    s.airs(0.0, s.seconds, 2.0, Low, [](double t) { return glide(7000.0, 130.0, t, 0.9); }, 1.6, [&s](double t) { return swell(t, s.seconds, 0.01, 1.2); });
    s.tone(0.0, s.seconds, 0.6, 0.0, [](double t) { return glide(120.0, 44.0, t, 1.6); }, 2, 1.4, [&s](double t) { return swell(t, s.seconds, 0.3, 1.2); });
    s.events(0.25, 2.5, [](double t) { return 0.03 + 0.06 * t; }, [&s](double at, int i) {
        const double hz = 240.0 + 520.0 * chance(i, 1);
        s.tone(at, 0.10, 0.4 * chance(i, 2) * (3.0 - at) / 3.0, 1.6 * chance(i, 3) - 0.8, [hz](double t) { return hz * (1.0 + 7.0 * t); }, 1, 1.0, [](double t) { return hit(t, 0.008, 0.09); });
    });
}
void containerSlam(Stage& s) { // a large hollow box of sheet steel
    s.boom(0.0, 1.1, 47.0, 1.4, 0.7, 2.6);
    s.struck(0.0, 0.9, -0.3, 92.0, 2.4, {1.0, 1.37, 1.91, 2.44, 3.18, 4.02, 5.55, 7.3}, 0.82);
    s.struck(0.0, 0.7, 0.3, 121.0, 2.1, {1.0, 1.52, 2.21, 2.86, 3.7, 4.9, 6.4}, 0.82);
    s.airs(0.0, 0.3, 0.9, Band, 2400.0, 0.8, [](double t) { return hit(t, 0.0005, 0.12); });
    s.struck(0.21, 0.35, 0.1, 109.0, 1.2, {1.0, 1.6, 2.7, 4.1}, 0.8); // it settles
    s.reverb(1.8, 0.4);
    s.scale([](double x) { return rise(1.0 - x, 0.15); });
}
void avalancheOfStone(Stage& s) {
    s.airs(0.0, s.seconds, 1.0, Band, [](double t) { return 900.0 + 700.0 * std::sin(0.35 * t); }, 0.7, [&s](double t) { return swell(t, s.seconds, 3.0, 4.0); });
    s.airs(0.0, s.seconds, 1.2, Low, 140.0, 1.0, [&s, w = s.wander(0.3, 2)](double t) { return swell(t, s.seconds, 3.0, 3.5) * (0.4 + 0.6 * w(t)); });
    s.events(0.0, 8.6, [](double t) { return 0.04 / (0.4 + 4.0 * std::sin(0.35 * std::min(t, 8.9))); }, [&s](double at, int i) {
        const double size = std::pow(chance(i, 1), 3.0);
        const double loud = swell(at, 9.0, 2.0, 3.0);
        s.wood(at, loud * (0.12 + 0.9 * size), 1.8 * chance(i, 2) - 0.9, 2600.0 - 2150.0 * size + 500.0 * chance(i, 3), 0.03 + 0.12 * size);
    });
}
void steelCable(Stage& s) { // it sings higher the harder it is pulled, strands snap
    const auto pull = [](double t) { return glide(188.0, 330.0, t, 5.2) * (1.0 + 0.004 * std::sin(Tau * 5.5 * t)); };
    for (const double ratio : {1.0, 2.004, 3.013, 4.03, 5.06, 7.13}) {
        s.tones(0.0, s.seconds, 0.6 / ratio, [pull, ratio](double t) { return ratio * pull(t); }, 1, 1.0, [&s, ratio](double t) { return swell(t, s.seconds, 1.2, 0.5) * (0.65 + 0.35 * std::sin(Tau * 0.6 * ratio * t)); }, 0.006);
    }
    s.airs(0.0, s.seconds, 0.5, Band, [pull](double t) { return 6.0 * pull(t); }, 14.0, [&s](double t) { return swell(t, s.seconds, 1.5, 0.4) * t / 5.5; });
    s.tone(0.0, s.seconds, 0.25, 0.0, 47.0, 3, 1.2, [&s](double t) { return swell(t, s.seconds, 1.0, 0.8); });
    for (const double at : {1.9, 3.3, 4.2, 4.75}) {
        s.struck(at, 0.45, at < 4.0 ? -0.4 : 0.4, 740.0 + 90.0 * at, 0.7, {1.0, 2.76, 5.4, 8.9}, 0.7);
    }
    s.reverb(2.2, 0.5);
    s.scale([](double x) { return rise(1.0 - x, 0.08); });
}
void clothRip(Stage& s) { // threads that part one after the other, faster and faster
    double at = 0.0;
    for (int thread = 0; at < 1.0; ++thread) {
        s.air(at, 0.03, 0.7 + 0.6 * chance(thread, 1), -0.8 + 1.6 * at, Band, 1500.0 + 2600.0 * at + 900.0 * chance(thread, 2), 1.1, [](double t) { return hit(t, 0.0004, 0.016); });
        at += 0.004 + 0.013 * (1.0 - at) * chance(thread, 3);
    }
    s.airs(0.0, 1.05, 0.8, Band, [](double t) { return 900.0 + 2400.0 * t; }, 0.9, [](double t) { return swell(t, 1.05, 0.08, 0.06); });
    s.boom(0.98, 0.5, 95.0, 0.18, 1.2);
}
void thunder(Stage& s) { // the strike is here, the rolling is everywhere
    s.airs(0.0, 0.4, 2.2, High, 700.0, 0.7, [](double t) { return hit(t, 0.0004, 0.2) * (t < 0.05 || std::fmod(t, 0.06) < 0.03 ? 1.0 : 0.3); });
    s.boom(0.0, 1.0, 45.0, 0.9, 1.0, 3.0);
    constexpr std::array<double, 7> Rolls{0.4, 1.1, 1.7, 2.7, 3.6, 4.9, 6.2};
    for (std::size_t i = 0; i < Rolls.size(); ++i) {
        const int key = static_cast<int>(i);
        const double left = 1.0 - 0.12 * key;
        const double pan = 1.4 * chance(key, 2) - 0.7;
        s.air(Rolls[i], 2.6, 3.0 * left, pan, Low, [key](double t) { return glide(330.0 - 30.0 * key, 60.0, t, 1.6); }, 1.0, [w = s.wander(0.11, key)](double t) { return hit(t, 0.12, 2.6) * (0.35 + 0.65 * w(t)); });
    }
    s.tone(0.3, 8.0, 0.5, 0.0, [](double t) { return 34.0 + 5.0 * std::sin(1.3 * t); }, 2, 1.2, [w = s.wander(0.7, 9)](double t) { return swell(t, 8.0, 0.4, 5.5) * w(t); });
    s.reverb(5.0, 0.6);
    s.scale([](double x) { return rise(1.0 - x, 0.25); });
}
void lava(Stage& s) {
    s.bed(0.8, Low, 95.0, 1.1, [w = s.wander(1.6, 1)](double t) { return 0.5 + 0.5 * w(t); });
    s.bed(0.10, High, 3800.0, 0.7, [w = s.wander(1.1, 2)](double t) { return w(t) * w(t); });
    s.events(0.0, s.seconds - 0.6, 0.16, [&s](double at, int i) { // thick: slow bubbles that rise and burst
        const double hz = 62.0 + 130.0 * chance(i, 1);
        const double length = 0.16 + 0.2 * chance(i, 2);
        s.tone(at, 1.5 * length, 0.7 * (0.3 + chance(i, 3)), 1.5 * chance(i, 4) - 0.75, [hz, length](double t) { return hz * (1.0 + 1.6 * t / length); }, 2, 1.5, [length](double t) { return hit(t, 0.3 * length, length); });
        if (chance(i, 5) > 0.8) {
            s.airs(at + length, 0.6, 0.35, High, 3000.0, 0.8, [](double t) { return hit(t, 0.05, 0.5); });
        }
    });
}
void whizBy(Stage& s) { // past the ear
    const auto pan = [](double t) { return std::clamp((t - 0.22) / 0.06, -0.97, 0.97); };
    s.moving(0.0, s.seconds, 1.4, pan, [noise = Noise(8), filter = Sweep()](double t) mutable {
        filter.step(noise.next(), t < 0.22 ? 5200.0 : glide(5200.0, 1300.0, t - 0.22, 0.35), 5.0);
        return filter.band() * (std::exp(-std::abs(t - 0.22) / 0.05) + 0.12 * decay(t - 0.22, 0.5));
    });
    s.moving(0.2, 0.48, 0.6, pan, [whistle = Oscillator()](double t) mutable { return whistle.rich(glide(3300.0, 1500.0, t, 0.42) * (1.0 + 0.02 * std::sin(Tau * 60.0 * t)), 3, 1.2) * hit(t, 0.004, 0.42); });
    s.airs(0.2, 0.05, 0.9, High, 3000.0, 0.8, [](double t) { return hit(t, 0.0003, 0.02); });
}
void carCrash(Stage& s) {
    s.boom(0.0, 1.3, 50.0, 0.7, 1.0, 3.0);
    s.airs(0.0, 0.7, 1.4, Band, 1300.0, 0.8, [](double t) { return hit(t, 0.0006, 0.4); });
    s.events(0.0, 1.1, [](double t) { return 0.012 + 0.05 * t; }, [&s](double at, int i) { // sheet metal folds
        s.struck(at, 0.5 * chance(i, 1) * decay(at, 2.6), 1.6 * chance(i, 2) - 0.8, 160.0 + 900.0 * chance(i, 3), 0.12 + 0.2 * chance(i, 4), {1.0, 1.43, 2.3, 3.9, 5.2}, 0.85);
    });
    s.tones(0.1, 0.9, 0.35, [](double t) { return 520.0 - 260.0 * t + 40.0 * std::sin(Tau * 31.0 * t); }, 9, 0.6, [](double t) { return swell(t, 0.9, 0.05, 0.5); }, 0.03);
    s.events(0.12, 2.7, [](double t) { return 0.008 + 0.04 * t; }, [&s](double at, int i) { s.glass(at, 0.22 * chance(i, 1) * decay(at, 4.5), 1.8 * chance(i, 2) - 0.9, 2300.0 + 4200.0 * chance(i, 3), 0.18); });
    s.moving(1.2, 1.9, 0.3, [](double t) { return 0.8 * t - 0.6; }, [](double t) { // a hubcap rolls away
        const double turn = std::fmod(t * (3.0 + 2.0 * t), 1.0);
        return std::sin(Tau * 870.0 * t) * std::exp(-turn * 7.0) * decay(t, 2.6);
    });
    s.reverb(1.3, 0.3);
    s.scale([](double x) { return rise(1.0 - x, 0.12); });
}
void snowRoar(Stage& s) { // a crack in the slab, then it presses past
    s.airs(0.0, 0.25, 0.7, Band, 900.0, 1.0, [](double t) { return hit(t, 0.0008, 0.12); });
    s.boom(0.05, 0.7, 40.0, 1.0, 0.4);
    s.airs(0.2, 11.8, 3.2, Low, [](double t) { return 110.0 + 260.0 * std::pow(std::sin(0.5 * Tau * std::min(t / 11.8, 1.0)), 2.0); }, 0.9, [w = s.wander(0.35, 1)](double t) { return swell(t, 11.8, 4.5, 5.5) * (0.55 + 0.45 * w(t)); });
    s.airs(0.5, 11.4, 0.35, Band, 2100.0, 0.7, [](double t) { return swell(t, 11.4, 5.0, 5.0); });
    s.tone(0.2, 11.8, 0.7, 0.0, [](double t) { return 31.0 + 4.0 * std::sin(0.8 * t); }, 2, 1.3, [w = s.wander(0.5, 2)](double t) { return swell(t, 11.8, 4.0, 5.0) * (0.4 + 0.6 * w(t)); });
}
void wreckingBall(Stage& s) { // three tonnes push the air aside
    const auto swing = [](double t) { return std::pow(std::sin(0.5 * Tau * std::min(t / 2.5, 1.0)), 3.0); };
    s.moving(0.0, 2.5, 3.0, [](double t) { return 1.8 * rise(t - 0.6, 1.3) - 0.9; }, [noise = Noise(12), filter = Sweep(), swing](double t) mutable {
        filter.step(noise.next(), 80.0 + 420.0 * swing(t), 1.5);
        return filter.low() * swing(t);
    });
    s.tone(0.0, 2.5, 0.9, 0.0, [swing](double t) { return 36.0 + 20.0 * swing(t); }, 2, 1.3, swing);
    s.tones(0.1, 0.8, 0.10, [](double t) { return 310.0 + 60.0 * std::sin(5.0 * t); }, 8, 0.6, [](double t) { return swell(t, 0.8, 0.3, 0.4); }, 0.02); // the chain
}
void sparks(Stage& s) {
    for (const double at : {0.0, 0.34, 0.52, 0.95}) {
        s.airs(at, 0.24, 1.2, High, 1800.0, 0.8, [](double t) { return hit(t, 0.0004, 0.12) * (std::sin(Tau * 100.0 * t) > 0.0 ? 1.0 : 0.25); });
        s.tones(at, 0.2, 0.7, 100.0, 40, 0.35, [](double t) { return hit(t, 0.0008, 0.16); }, 0.01);
    }
    s.events(0.0, 1.45, 0.007, [&s](double at, int i) {
        s.air(at, 0.03, 0.7 * chance(i, 1) * (1.6 - at), 1.8 * chance(i, 2) - 0.9, Band, 3500.0 + 7000.0 * chance(i, 3), 3.5, [](double t) { return hit(t, 0.0003, 0.012); });
    });
}

} // namespace

const std::vector<Recipe>& destructionRecipes() {
    static const std::vector<Recipe> list{
        {"destruction/3_stage_mega_explosion", megaExplosion}, {"destruction/sub_bass_earthquake_rumble", earthquake}, {"destruction/concrete_viaduct_collapse", viaduct},
        {"destruction/glass_skyscraper_shatter", skyscraperGlass}, {"destruction/voronoi_wood_splintering", splintering}, {"destruction/pyro_fireball_whoosh", fireball},
        {"destruction/crackling_embers_ash", embers}, {"destruction/14m_tsunami_wave_crash", tsunami}, {"destruction/underwater_submerge_sweep", submerge},
        {"destruction/steel_cargo_container_slam", containerSlam}, {"destruction/mpm_sand_gravel_avalanche", avalancheOfStone}, {"destruction/xpbd_steel_cable_tension", steelCable},
        {"destruction/cloth_tarp_violent_rip", clothRip}, {"destruction/thunderbolt_crack_roll", thunder}, {"destruction/volcanic_lava_bubble_hiss", lava},
        {"destruction/bullet_shrapnel_whiz_by", whizBy}, {"destruction/car_crash_metal_crumple", carCrash}, {"destruction/avalanche_snow_roar", snowRoar},
        {"destruction/heavy_wrecking_ball_swing", wreckingBall}, {"destruction/spark_shower_short_circuit", sparks}};
    return list;
}

} // namespace Synthesis
