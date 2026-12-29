// Documentary: archives, maps, graphics.

#include "backend/Audio/Library/SoundStage.h"

namespace Synthesis {

namespace {

constexpr Pass Low = Pass::Low;
constexpr Pass Band = Pass::Band;
constexpr Pass High = Pass::High;

void typewriter(Stage& s) { // fast, but a person: no two strokes alike
    double at = 0.0;
    for (int key = 0; at < 3.55; ++key) {
        const double pan = 0.5 * (at / 3.6) - 0.25;
        s.metal(at, 0.55 + 0.35 * chance(key, 1), pan, 1450.0 + 500.0 * chance(key, 2), 0.05);
        s.air(at, 0.04, 1.0, pan, Band, 2300.0, 0.9, [](double t) { return hit(t, 0.0004, 0.018); });
        s.wood(at, 0.6, pan, 230.0, 0.05);
        s.wood(at + 0.035, 0.18, pan, 900.0, 0.02); // the key comes back
        at += (key % 7 == 6 ? 0.19 : 0.085) + 0.045 * chance(key, 3);
    }
    s.struck(3.62, 0.35, 0.3, 2650.0, 0.3, {1.0, 2.7, 5.2}, 0.5); // the bell at the margin
    s.reverb(0.5, 0.15);
}
void paper(Stage& s) {
    s.events(0.0, 0.95, 0.007, [&s](double at, int i) { // creases that open
        s.air(at, 0.03, (0.3 + chance(i, 1)) * swell(at, 0.95, 0.1, 0.25), 1.4 * chance(i, 2) - 0.7, Band, 2200.0 + 5000.0 * chance(i, 3), 1.6, [](double t) { return hit(t, 0.0005, 0.018); });
    });
    s.airs(0.0, 0.95, 0.3, Band, [](double t) { return 1700.0 + 1600.0 * std::sin(6.0 * t); }, 1.0, [](double t) { return swell(t, 0.95, 0.15, 0.2); });
    s.moving(1.0, 0.52, 1.0, [](double t) { return 1.6 * t - 0.4; }, [noise = Noise(4), filter = Sweep()](double t) mutable { // over the table
        filter.step(noise.next(), 2600.0 + 1500.0 * t, 0.9);
        return 0.7 * filter.band() * swell(t, 0.52, 0.08, 0.2);
    });
    s.boom(1.0, 0.15, 120.0, 0.12, 0.6);
}
void marker(Stage& s) { // felt on paper; it squeaks at the end
    s.moving(0.0, 0.76, 1.0, [](double t) { return 1.4 * t - 0.5; }, [noise = Noise(6), filter = Sweep()](double t) mutable {
        filter.step(noise.next(), 1900.0 + 1300.0 * std::sin(4.0 * t), 1.3);
        return filter.band() * rise(t, 0.03) * rise(0.76 - t, 0.12) * (0.75 + 0.25 * std::sin(Tau * 38.0 * t));
    });
    s.tone(0.42, 0.3, 0.12, 0.3, [](double t) { return 1650.0 + 900.0 * t; }, 4, 1.2, [](double t) { return swell(t, 0.3, 0.08, 0.1); });
}
void shutter(Stage& s) { // mirror up, curtain, mirror down
    for (const auto& [at, hz, loud] : {std::array{0.0, 900.0, 0.8}, std::array{0.055, 2400.0, 1.0}, std::array{0.13, 1100.0, 0.75}}) {
        s.air(at, 0.03, 1.2 * loud, 0.0, Band, 2.0 * hz, 1.0, [](double t) { return hit(t, 0.0003, 0.016); });
        s.metal(at, 0.4 * loud, 0.1, hz, 0.05);
        s.wood(at, 0.4 * loud, -0.1, 0.4 * hz, 0.03);
    }
}
void reel(Stage& s) { // 24 pictures a second; the reel is not quite round
    constexpr int Pictures = 480;
    for (int picture = 0; picture < Pictures; ++picture) {
        const double at = picture / 24.0;
        const double round = 0.8 + 0.2 * std::sin(Tau * picture / 40.0);
        s.wood(at, 0.7 * round, -0.1, 1150.0 + 80.0 * chance(picture, 1), 0.018);
        s.wood(at + 0.0208, 0.35 * round, 0.1, 620.0, 0.014);
        s.air(at, 0.03, 0.35 * round, 0.0, Band, 3100.0, 1.2, [](double t) { return hit(t, 0.001, 0.02); });
    }
    s.hum(0.10, 48.0, 10, 0.8, [&s](double t) { return 0.8 + 0.2 * s.wave(12, t); });
    s.bed(0.16, Band, 1500.0, 0.7, [&s](double t) { return 0.7 + 0.3 * s.wave(12, t, 0.25); });
}
void counter(Stage& s) { // 24 steps a second, every sixth a little louder
    for (int step = 0; step < 72; ++step) {
        const double at = step / 24.0;
        s.tone(at, 0.022, step % 6 == 0 ? 1.0 : 0.6, step % 2 ? 0.25 : -0.25, step % 6 == 0 ? 2350.0 : 1760.0, 2, 1.6, [](double t) { return hit(t, 0.0008, 0.02); });
        s.air(at, 0.008, 0.4, 0.0, High, 5000.0, 0.8, [](double t) { return hit(t, 0.0003, 0.005); });
    }
}
void mapZoom(Stage& s) {
    const auto near = [](double t) { return std::pow(std::sin(0.5 * Tau * std::min(t / 1.15, 1.0)), 2.0); };
    s.airs(0.0, 1.15, 1.2, Band, [near](double t) { return 350.0 + 3300.0 * near(t); }, 1.1, near);
    s.tone(0.0, 1.15, 0.45, 0.0, [](double t) { return glide(150.0, 58.0, t, 1.0); }, 2, 1.5, near);
    s.tones(0.55, 0.6, 0.06, 1760.0, 2, 1.5, [](double t) { return hit(t, 0.02, 0.5); });
}
void lowerThird(Stage& s) {
    s.tone(0.0, 0.16, 1.0, -0.2, [](double t) { return 520.0 + 380.0 * rise(t, 0.05); }, 2, 2.0, [](double t) { return hit(t, 0.003, 0.14); });
    s.airs(0.05, 0.42, 0.6, Band, [](double t) { return glide(1400.0, 5200.0, t, 0.35); }, 1.2, [](double t) { return swell(t, 0.42, 0.1, 0.25); });
    s.tone(0.34, 0.33, 0.35, 0.2, 1318.5, 2, 2.0, [](double t) { return hit(t, 0.004, 0.3); });
}
void sonar(Stage& s) {
    s.tones(0.0, 1.4, 1.0, [](double t) { return 1480.0 - 25.0 * rise(t, 0.6); }, 2, 2.4, [](double t) { return hit(t, 0.004, 1.1); }, 0.001);
    s.echo(0.62, 0.45, 0.35);
    s.reverb(5.5, 1.3);
    s.scale([](double x) { return rise(1.0 - x, 0.3); });
}
void geiger(Stage& s) { // chance, sometimes much of it
    s.events(0.0, s.seconds - 0.02, [w = s.wander(3.0, 1)](double t) { return 0.02 + 0.28 * std::pow(1.0 - w(t), 2.0); }, [&s](double at, int i) {
        s.air(at, 0.012, 0.9 + 0.3 * chance(i, 1), 0.0, Band, 3400.0, 1.4, [](double t) { return hit(t, 0.0002, 0.005); });
        s.tone(at, 0.012, 0.6, 0.0, 1900.0, 2, 1.0, [](double t) { return hit(t, 0.0003, 0.007); });
    });
    s.bed(0.008, Band, 1200.0, 0.7, 1.0);
}
void morse(Stage& s) { // CQ CQ DE YOSU: 1 = dot, 3 = dash, 0 = letter, 9 = word
    constexpr const char* Signs = "31310331309313103313093110109313303330111011309";
    double units = 0.0;
    for (const char* sign = Signs; *sign; ++sign) {
        units += *sign == '0' ? 2.0 : *sign == '9' ? 6.0 : *sign - '0' + 1.0;
    }
    const double unit = (s.seconds - 0.3) / units;
    double at = 0.1;
    for (const char* sign = Signs; *sign; ++sign) {
        if (*sign == '0' || *sign == '9') {
            at += (*sign == '0' ? 2.0 : 6.0) * unit;
            continue;
        }
        const double length = (*sign - '0') * unit;
        s.tone(at, length, 1.0, 0.0, 690.0, 3, 1.6, [length](double t) { return swell(t, length, 0.004, 0.004); });
        at += length + unit;
    }
    s.bed(0.12, Band, 900.0, 0.9, [w = s.wander(1.4, 1)](double t) { return 0.4 + 0.6 * w(t); });
    s.events(0.0, s.seconds, 0.2, [&s](double at2, int i) { s.air(at2, 0.02, 0.3 * chance(i, 1), 0.0, Band, 1800.0, 1.0, [](double t) { return hit(t, 0.0004, 0.01); }); });
}
void tapeRewind(Stage& s) { // the reels run up, chatter of voices far too fast, a stop
    const auto speed = [](double t) { return rise(t, 0.7) * (1.0 - rise(t - 1.9, 0.22)); };
    s.tones(0.0, 2.12, 0.45, [speed](double t) { return 180.0 + 1250.0 * speed(t); }, 8, 0.9, [speed](double t) { return 0.2 + 0.8 * speed(t); }, 0.02);
    s.airs(0.0, 2.12, 0.6, Band, [speed](double t) { return 700.0 + 3800.0 * speed(t); }, 1.3, speed);
    s.events(0.15, 1.95, 0.035, [&s](double at, int i) {
        const double hz = 1400.0 + 2600.0 * chance(i, 1);
        s.tone(at, 0.05, 0.5 * chance(i, 2), chance(i, 3) - 0.5, [hz, i](double t) { return hz * (1.0 + (chance(i, 4) - 0.5) * 12.0 * t); }, 3, 1.0, [](double t) { return swell(t, 0.05, 0.01, 0.02); });
    });
    s.wood(2.1, 0.9, 0.0, 420.0, 0.06);
    s.boom(2.1, 0.5, 90.0, 0.08, 0.6);
}
void signature(Stage& s) { // strokes: the nib scratches with its speed
    constexpr std::array<std::array<double, 2>, 6> Strokes{{{0.0, 0.17}, {0.2, 0.11}, {0.34, 0.24}, {0.62, 0.13}, {0.79, 0.12}, {0.95, 0.38}}};
    for (std::size_t i = 0; i < Strokes.size(); ++i) {
        const double length = Strokes[i][1];
        const double turns = 2.0 + static_cast<double>(i % 3);
        s.moving(Strokes[i][0], length, 1.0, [i](double t) { return -0.5 + 0.17 * static_cast<double>(i) + 0.3 * t; }, [noise = Noise(static_cast<std::uint32_t>(40 + i)), filter = Sweep(), length, turns](double t) mutable {
            const double quick = 0.35 + 0.65 * std::abs(std::sin(0.5 * Tau * turns * t / length));
            filter.step(noise.next(), 2200.0 + 3600.0 * quick, 2.4);
            return filter.band() * quick * swell(t, length, 0.015, 0.03);
        });
        s.wood(Strokes[i][0], 0.12, 0.0, 700.0, 0.02);
    }
}
void editorialPulse(Stage& s) { // 120 a minute, and nobody notices
    for (int beat = 0; beat < 32; ++beat) {
        s.boom(0.5 * beat, beat % 4 == 0 ? 1.0 : 0.6, 49.0, 0.32, 0.05, 1.3);
        s.tone(0.5 * beat + 0.25, 0.06, 0.10, beat % 2 ? 0.4 : -0.4, 1100.0, 2, 1.8, [](double t) { return hit(t, 0.002, 0.05); });
        if (beat % 8 == 0) {
            const double note = beat % 16 == 0 ? 45.0 : 41.0;
            s.tones(0.5 * beat, 3.9, 0.12, pitch(note), 5, 1.4, [](double t) { return swell(t, 3.9, 0.8, 1.4); }, 0.006);
        }
    }
}
void globe(Stage& s) {
    const auto near = [](double t) { return std::pow(std::sin(0.5 * Tau * std::min(t / 1.75, 1.0)), 2.0); };
    s.moving(0.0, 1.75, 1.6, [](double t) { return 1.3 * rise(t, 1.7) - 0.65; }, [noise = Noise(9), filter = Sweep(), near](double t) mutable {
        filter.step(noise.next(), 220.0 + 1100.0 * near(t), 0.8);
        return filter.low() * near(t);
    });
    s.airs(0.2, 1.4, 0.18, High, 4200.0, 0.7, [](double t) { return swell(t, 1.4, 0.7, 0.7); });
    s.tone(0.0, 1.75, 0.4, 0.0, [near](double t) { return 48.0 + 14.0 * near(t); }, 2, 1.4, near);
}
void focusWhir(Stage& s) {
    s.tones(0.03, 0.72, 0.6, [](double t) { return 640.0 + 420.0 * rise(t, 0.12) - 260.0 * rise(t - 0.55, 0.15); }, 6, 0.9, [](double t) { return swell(t, 0.72, 0.05, 0.08) * (0.8 + 0.2 * std::sin(Tau * 74.0 * t)); }, 0.01);
    s.airs(0.03, 0.72, 0.5, Band, 3100.0, 2.5, [](double t) { return swell(t, 0.72, 0.05, 0.08); });
    s.wood(0.0, 0.25, -0.1, 1500.0, 0.02);
    s.wood(0.78, 0.4, 0.1, 1250.0, 0.025);
}
void stamp(Stage& s) { // rubber on paper on a desk
    s.boom(0.0, 1.2, 78.0, 0.35, 0.8, 2.6);
    s.wood(0.0, 0.9, 0.0, 245.0, 0.2);
    s.air(0.0, 0.05, 0.9, 0.0, Band, 1500.0, 0.9, [](double t) { return hit(t, 0.0004, 0.025); });
    s.metal(0.012, 0.15, 0.2, 960.0, 0.15);
    s.air(0.30, 0.12, 0.16, 0.0, Band, 2400.0, 1.0, [](double t) { return swell(t, 0.12, 0.02, 0.08); }); // it comes off again
    s.reverb(0.8, 0.25);
    s.scale([](double x) { return rise(1.0 - x, 0.2); });
}
void newsroom(Stage& s) { // thirty people, keyboards, now and then a telephone
    for (int person = 0; person < 30; ++person) {
        const double length = 3.0 + 5.0 * chance(person, 1);
        const double hz = chance(person, 2) > 0.5 ? 175.0 + 50.0 * chance(person, 3) : 95.0 + 40.0 * chance(person, 3);
        for (int turn = 0; turn < 3; ++turn) {
            sing(s, s.seconds * std::fmod(chance(person, 4) + 0.34 * turn, 1.0), length, 0.16 + 0.12 * chance(person, 5), 1.8 * chance(person, 6) - 0.9,
                 [hz, person](double t) { return hz * (1.0 + 0.12 * std::sin(2.1 * t + person) + 0.05 * std::sin(5.3 * t)); }, 0.18, 4.0 + 1.5 * chance(person, 7), 300 + 40 * person + 7 * turn, [length](double t) { return swell(t, length, 0.3, 0.5); });
        }
    }
    s.filter(Low, [](double) { return 1700.0; }, 0.6);
    s.events(0.0, s.seconds, 0.09, [&s](double at, int i) { s.wood(at, 0.03 * chance(i, 1), 1.8 * chance(i, 2) - 0.9, 1500.0 + 1200.0 * chance(i, 3), 0.015); });
    for (const double at : {7.0, 26.0}) {
        for (int ring = 0; ring < 2; ++ring) {
            s.tone(at + 2.0 * ring, 0.8, 0.25, at < 10.0 ? -0.6 : 0.7, [](double t) { return std::fmod(t, 0.08) < 0.04 ? 1050.0 : 1320.0; }, 3, 1.2, [](double t) { return swell(t, 0.8, 0.01, 0.05); });
        }
    }
    s.reverb(1.1, 0.4);
    s.bed(0.05, Low, 420.0, 0.7, 1.0);
}
void chime(Stage& s) {
    for (const auto& [at, hz] : {std::array{0.0, 1318.5}, std::array{0.09, 1975.5}, std::array{0.18, 2637.0}}) {
        s.struck(at, 0.8, 3.0 * at - 0.3, hz, 2.0, {1.0, 2.0, 2.76, 5.4}, 0.4);
    }
    s.reverb(2.6, 0.5);
    s.scale([](double x) { return rise(1.0 - x, 0.3); });
}
void scrubClick(Stage& s) {
    s.wood(0.0, 0.9, 0.0, 1850.0, 0.018);
    s.tone(0.0, 0.03, 0.5, 0.0, 3100.0, 1, 1.0, [](double t) { return hit(t, 0.0004, 0.012); });
    s.wood(0.022, 0.3, 0.0, 2600.0, 0.012);
}

} // namespace

const std::vector<Recipe>& documentaryRecipes() {
    static const std::vector<Recipe> list{
        {"documentary/typewriter_teletype_clatter", typewriter}, {"documentary/paper_map_unfold_slide", paper}, {"documentary/highlighter_marker_swipe", marker},
        {"documentary/camera_shutter_click", shutter}, {"documentary/film_projector_reel_spin", reel}, {"documentary/digital_data_counter_tick", counter},
        {"documentary/map_zoom_whoosh", mapZoom}, {"documentary/lower_third_pop_slide", lowerThird}, {"documentary/sonar_radar_ping", sonar},
        {"documentary/geiger_counter_clicks", geiger}, {"documentary/morse_code_transmission", morse}, {"documentary/archival_tape_rewind", tapeRewind},
        {"documentary/pen_signature_scratch", signature}, {"documentary/subtle_editorial_bass_pulse", editorialPulse}, {"documentary/globe_satellite_whoosh", globe},
        {"documentary/microfilm_lens_focus_whir", focusWhir}, {"documentary/gavel_stamp_impact", stamp}, {"documentary/newsroom_ambience", newsroom},
        {"documentary/clean_glass_chime", chime}, {"documentary/timeline_scrub_click", scrubClick}};
    return list;
}

} // namespace Synthesis
