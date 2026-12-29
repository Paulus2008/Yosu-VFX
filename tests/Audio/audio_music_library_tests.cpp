// The bundled library: every file is what the synthesis gives, 48 kHz, at an even level and
// as long as the catalogue says; loops have no seam, stems add up to their mix, music keeps
// its tempo and its sections, sounds do what their description says; a project finds its
// sounds in another installation.

#include "Support/MediaFixtures.h"
#include "Support/TestCheck.h"

#include "backend/Audio/Dsp/Biquad.h"
#include "backend/Audio/Library/MusicSynthesis.h"
#include "backend/Audio/Library/SoundCatalog.h"
#include "backend/Audio/Library/SoundSynthesis.h"

#include <QCoreApplication>
#include <QStringList>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <map>
#include <set>
#include <thread>

using namespace fxtest;

namespace {

constexpr int Rate = SynthesisRate;

struct Sound { // a file, read once
    std::vector<float> samples;
    int channels = 0;
    int rate = 0;
    std::size_t frames() const { return channels > 0 ? samples.size() / static_cast<std::size_t>(channels) : 0; }
    double at(std::size_t frame, int channel = 0) const { return static_cast<double>(samples[frame * static_cast<std::size_t>(channels) + static_cast<std::size_t>(channel)]); }
    double power(std::size_t from, std::size_t to) const {
        double sum = 0.0;
        for (std::size_t i = from * static_cast<std::size_t>(channels); i < to * static_cast<std::size_t>(channels); ++i) {
            sum += static_cast<double>(samples[i]) * static_cast<double>(samples[i]);
        }
        return sum / static_cast<double>((to - from) * static_cast<std::size_t>(channels));
    }
    // Share of the energy below / above `hz`.
    double share(double hz, bool below) const {
        const Biquad filter = below ? Biquad::lowPass(hz, 0.7071, Rate) : Biquad::highPass(hz, 0.7071, Rate);
        double all = 0.0;
        double part = 0.0;
        for (int channel = 0; channel < channels; ++channel) {
            BiquadState state;
            for (std::size_t frame = 0; frame < frames(); ++frame) {
                const double value = at(frame, channel);
                const double left = state.step(filter, value);
                all += value * value;
                part += left * left;
            }
        }
        return part / all;
    }
};

double decibel(double power) { return 10.0 * std::log10(std::max(power, 1e-20)); }

Sound read(const CatalogSound& sound) {
    Sound file;
    file.samples = decodeAudioReference(soundPath(sound), &file.rate, &file.channels);
    return file;
}
Sound read(const char* name) { return read(SoundCatalog[static_cast<std::size_t>(soundIndex(name))]); }

// What is wrong, found on many threads.
struct Findings {
    QStringList wrong;
    void need(bool right, const QString& message) {
        if (!right) {
            wrong.push_back(message);
        }
    }
};

void compare(Findings& found, const CatalogSound& sound, const Sound& file, const std::vector<float>& made) {
    const QString name = QString::fromUtf8(sound.name);
    if (file.rate != Rate || file.channels != 2 || file.samples.size() != made.size() || file.frames() != static_cast<std::size_t>(std::llround(static_cast<double>(sound.seconds) * Rate))) {
        found.need(false, QStringLiteral("%1: %2 frames, %3 channels").arg(name).arg(file.frames()).arg(file.channels));
        return;
    }
    double wrong = 0.0;
    double peak = 0.0;
    double sum = 0.0;
    for (std::size_t at = 0; at < made.size(); ++at) {
        const auto value = static_cast<double>(file.samples[at]);
        wrong = std::max(wrong, std::abs(value - static_cast<double>(made[at])));
        peak = std::max(peak, std::abs(value));
        sum += value;
    }
    const double middle = sum / static_cast<double>(made.size());
    found.need(wrong < (libraryBits(sound) == 16 ? 2e-5 : 1e-6), name + QStringLiteral(": synthesis and file differ by %1").arg(wrong));
    found.need((sound.part != MusicPart::Mix ? peak > 0.02 && peak < 0.999 : peak > 0.88 && peak < 0.9) && std::abs(middle) < 2e-3, name + QStringLiteral(": level %1, middle %2").arg(peak).arg(middle));
    if (!sound.loops) {
        found.need(std::abs(file.at(0)) < 1e-3 && std::abs(file.at(file.frames() - 1)) < 1e-3, name + QStringLiteral(": a step at an end"));
        return;
    }
    // The step over the seam is one as they are everywhere, in the slope too.
    const std::size_t frames = file.frames();
    for (int channel = 0; channel < 2; ++channel) {
        const auto bend = [&](std::size_t frame) { return std::abs(file.at((frame + 1) % frames, channel) - 2.0 * file.at(frame % frames, channel) + file.at((frame + frames - 1) % frames, channel)); };
        std::vector<double> usual;
        double sharpest = 0.0;
        for (std::size_t frame = 1; frame + 1 < frames; ++frame) {
            const double each = bend(frame);
            sharpest = std::max(sharpest, each);
            if (frame % 7 == 0) {
                usual.push_back(each);
            }
        }
        const auto high = usual.begin() + static_cast<std::ptrdiff_t>(usual.size() * 999 / 1000);
        std::nth_element(usual.begin(), high, usual.end());
        // It may begin with a hit, which is as sharp as the others in it.
        found.need(std::max(bend(0), bend(frames - 1)) <= std::max(1.5 * *high, sharpest) + 4e-5, name + QStringLiteral(": a click at the seam"));
    }
}

void compareTrack(Findings& found, std::size_t index) {
    const CatalogSound& sound = SoundCatalog[index];
    const QString name = QString::fromUtf8(sound.name);
    const auto made = synthesiseTrack(index);
    std::array<Sound, MusicParts> files;
    for (std::size_t part = 0; part < MusicParts; ++part) {
        const CatalogSound& each = SoundCatalog[index + part];
        found.need(isMusic(each.group) && static_cast<std::size_t>(each.part) == part && QString::fromUtf8(each.name).startsWith(name), name + QStringLiteral(": its stems follow it"));
        files[part] = read(each);
        compare(found, each, files[part], made[part]);
        if (files[part].samples.size() != made[part].size()) {
            return;
        }
        found.need(decibel(files[part].power(0, files[part].frames())) > -48.0, name + QStringLiteral(": a stem is silent"));
    }
    double wrong = 0.0;
    for (std::size_t at = 0; at < files[0].samples.size(); ++at) {
        double sum = 0.0;
        for (std::size_t part = 1; part < MusicParts; ++part) {
            sum += static_cast<double>(files[part].samples[at]);
        }
        wrong = std::max(wrong, std::abs(sum - static_cast<double>(files[0].samples[at])));
    }
    found.need(wrong < 1e-4, name + QStringLiteral(": the stems are %1 away from the mix").arg(wrong));
    found.need(files[static_cast<std::size_t>(MusicPart::Bass)].share(400.0, true) > 0.7, name + QStringLiteral(": the bass is not deep"));
    if (qstrcmp(sound.name, "Abyssal Trench") == 0) {
        return; // a bed without a beat
    }
    // The drums begin where the grid says: more happens in the 30 ms after a bar line than
    // before it.
    const double bar = 240.0 * Rate / sound.tempo;
    const Sound& drums = files[static_cast<std::size_t>(MusicPart::Drums)];
    double before = 0.0;
    double after = 0.0;
    for (int line = 1; (line + 1) * bar < static_cast<double>(drums.frames()); ++line) {
        const auto at = static_cast<std::size_t>(std::llround(line * bar));
        before += drums.power(at - Rate / 33, at);
        after += drums.power(at, at + Rate / 33);
    }
    found.need(after > 2.5 * before, name + QStringLiteral(": the drums miss the bar (%1)").arg(after / before));
}

void testFiles() {
    std::printf("== files, loops, stems\n");
    std::vector<Findings> found(SoundCatalog.size());
    // A track holds some hundred megabytes: only a few of them at once.
    const auto work = [&](bool music, unsigned threads) {
        std::atomic<std::size_t> next{0};
        std::vector<std::thread> all;
        for (unsigned thread = 0; thread < threads; ++thread) {
            all.emplace_back([&] {
                for (std::size_t index = next++; index < SoundCatalog.size(); index = next++) {
                    const CatalogSound& sound = SoundCatalog[index];
                    if (isMusic(sound.group) != music || sound.part != MusicPart::Mix) {
                        continue;
                    }
                    if (music) {
                        compareTrack(found[index], index);
                    } else {
                        compare(found[index], sound, read(sound), synthesiseSound(index));
                    }
                }
            });
        }
        for (std::thread& each : all) {
            each.join();
        }
    };
    const unsigned threads = std::max(2U, std::thread::hardware_concurrency() / 2U);
    work(false, threads);
    work(true, std::min(5U, threads));
    for (const Findings& each : found) {
        check(each.wrong.isEmpty(), each.wrong.join(QStringLiteral("; ")));
    }
}

void testCatalogue() {
    std::printf("== catalogue\n");
    std::set<QString> names;
    std::set<QString> places;
    std::map<SoundGroup, int> count;
    for (const CatalogSound& sound : SoundCatalog) {
        names.insert(QString::fromUtf8(sound.name));
        places.insert(QString::fromUtf8(sound.file));
        ++count[sound.group];
        check(sound.about[0] != 0 && sound.german[0] != 0 && sound.seconds > 0.0F && (sound.tempo > 0) == isMusic(sound.group), QString::fromUtf8(sound.name) + QStringLiteral(": is described"));
    }
    check(names.size() == SoundCatalog.size() && places.size() == SoundCatalog.size(), "every sound has a name and a file of its own");
    for (const SoundGroup group : {SoundGroup::SciFi, SoundGroup::Destruction, SoundGroup::Thriller, SoundGroup::Documentary, SoundGroup::Transition, SoundGroup::Nature}) {
        check(count[group] >= 20, QStringLiteral("%1 has %2 sounds").arg(QLatin1String(groupLabel(group))).arg(count[group]));
    }
    check(count[SoundGroup::Music] == 15 * MusicParts, "fifteen tracks");
}

std::size_t frame(double seconds) { return static_cast<std::size_t>(std::llround(seconds * Rate)); }

void testSounds() {
    std::printf("== what the names promise\n");
    for (const CatalogSound& sound : SoundCatalog) {
        const QString folder = QString::fromUtf8(sound.file).section(QLatin1Char('/'), 0, 0);
        const QString name = QString::fromUtf8(sound.name);
        if (folder == QLatin1String("suspense") || folder == QLatin1String("impact") || folder == QLatin1String("hero") || folder == QLatin1String("braam")) {
            check(read(sound).share(120.0, true) > 0.15, name + QStringLiteral(": is deep"));
        } else if (folder == QLatin1String("interface")) {
            check(sound.seconds <= 2.0F && read(sound).share(200.0, true) < 0.8, name + QStringLiteral(": short and clear"));
        } else if (name.contains(QStringLiteral("Riser"))) {
            const Sound file = read(sound);
            check(file.power(file.frames() / 2, file.frames()) > 2.0 * file.power(0, file.frames() / 2), name + QStringLiteral(": rises"));
        } else if (folder == QLatin1String("foley") || (folder == QLatin1String("nature") && sound.loops)) { // no hole where it was joined
            const Sound file = read(sound);
            const double around = 0.5 * (file.power(0, 2 * Rate) + file.power(file.frames() - 2 * Rate, file.frames()));
            check(sound.seconds >= 5.0F && std::abs(decibel(around) - decibel(file.power(0, file.frames()))) < 20.0, name + QStringLiteral(": it breathes at the seam"));
        }
    }
    for (const char* passing : {"riser/fast_whoosh", "riser/heavy_fly_by", "riser/airy_transition_sweep", "scifi/starfighter_doppler_fly_by", "thriller/whispering_voices", "transition/whip_pan_air_swish"}) {
        const Sound file = read(passing);
        double sides[2][2]{};
        for (std::size_t at = 0; at < file.frames(); ++at) {
            for (int channel = 0; channel < 2; ++channel) {
                sides[2 * at / file.frames()][channel] += file.at(at, channel) * file.at(at, channel);
            }
        }
        check(sides[0][0] > 1.2 * sides[0][1] && sides[1][1] > 1.2 * sides[1][0], QStringLiteral("%1 passes from left to right").arg(QLatin1String(passing)));
    }
    const Sound jump = read("scifi/hyperdrive_jump_charge_snap");
    check(decibel(jump.power(frame(3.52), frame(3.68))) < -55.0 && decibel(jump.power(frame(3.7), frame(3.9))) > -20.0,
          QStringLiteral("the hyperdrive holds its breath before it jumps (%1, %2)").arg(decibel(jump.power(frame(3.52), frame(3.68)))).arg(decibel(jump.power(frame(3.7), frame(3.9)))));
    check(read("destruction/sub_bass_earthquake_rumble").share(50.0, true) > 0.85, "the earthquake is for the LFE alone");
    check(read("thriller/tinnitus_high_pitch_ring").share(2000.0, false) > 0.9, "the tinnitus is high");
    const Sound suction = read("thriller/reverse_cymbal_piano_suction");
    check(suction.power(suction.frames() - Rate / 10, suction.frames()) > 4.0 * suction.power(0, suction.frames()), "the suction ends on the last frame");
    const Sound clock = read("thriller/clock_ticking_echo");
    int ticks = 0;
    for (std::size_t second = 0; second < 30; ++second) {
        ticks += clock.power(second * Rate, second * Rate + Rate / 20) > 10.0 * clock.power(second * Rate + Rate / 2, (second + 1) * Rate) ? 1 : 0;
    }
    check(ticks == 30, "the clock ticks once a second");
    const Sound thunder = read("destruction/thunderbolt_crack_roll");
    check(thunder.power(0, frame(0.4)) > 3.0 * thunder.power(frame(1.0), frame(4.0)) && decibel(thunder.power(frame(5.0), frame(6.5))) > -55.0, QStringLiteral("thunder strikes, then rolls (%1, %2, %3)").arg(decibel(thunder.power(0, frame(0.4)))).arg(decibel(thunder.power(frame(1.0), frame(4.0)))).arg(decibel(thunder.power(frame(5.0), frame(6.5)))));
}

void testSections() {
    std::printf("== sections of the music\n");
    const auto part = [](const Sound& file, double from, double to) { return decibel(file.power(frame(from), frame(to))); };
    const Sound horizon = read("music/event_horizon/event_horizon_mix");
    check(part(horizon, 85.0, 130.0) > part(horizon, 5.0, 30.0) + 5.0 && part(horizon, 145.0, 150.0) < part(horizon, 85.0, 130.0) - 20.0, "Event Horizon: a finale louder than its beginning, then it rings out");
    const Sound night = read("music/nightfall_protocol/nightfall_protocol_mix");
    check(part(night, 128.0, 130.8) > -25.0 && part(night, 131.2, 135.0) < -85.0, "Nightfall Protocol is cut off");
    const Sound mind = read("music/inside_the_mind/inside_the_mind_mix");
    check(part(mind, 150.0, 163.0) < part(mind, 110.0, 138.0) - 25.0, "Inside the Mind: silence after the shock");
    const Sound empire = read("music/808_empire/808_empire_mix");
    check(part(empire, 30.0, 78.0) > part(empire, 3.0, 23.0) + 5.0 && part(empire, 81.0, 92.0) < part(empire, 30.0, 78.0) - 5.0, "808 Empire: a drop and a break");
    const Sound rain = read("music/cyberpunk_rain/cyberpunk_rain_mix");
    check(part(rain, 150.0, 158.0) < part(rain, 60.0, 120.0) - 12.0, "Cyberpunk Rain fades out");
    const Sound trench = read("music/abyssal_trench/abyssal_trench_mix");
    for (int tenth = 0; tenth < 10; ++tenth) {
        check(std::abs(part(trench, 21.0 * tenth, 21.0 * tenth + 21.0) - part(trench, 0.0, 210.0)) < 4.0, QStringLiteral("Abyssal Trench stays as it is (%1)").arg(tenth));
    }
}

void testMovedProject() {
    const CatalogSound& boom = SoundCatalog[static_cast<std::size_t>(soundIndex("impact/808_sub_punch"))];
    const CatalogSound& bass = SoundCatalog[static_cast<std::size_t>(soundIndex("music/thriller/thriller_bass"))];
    const QString now = soundPath(boom);
    check(now.endsWith(QStringLiteral(".flac")), "the library is FLAC");
    check(installedSound(QStringLiteral("D:/Old/YosuVFX/resources/audio/library/impact/808_sub_punch.flac")) == now, "a sound of another installation");
    check(installedSound(QStringLiteral("D:/Old/YosuVFX/resources/audio/library/impact/808_sub_punch.wav")) == now, "a sound that was a WAV");
    check(installedSound(QStringLiteral("D:/Old/YosuVFX/resources/audio/library/music/thriller/thriller_bass.wav")) == soundPath(bass), "a stem that was a WAV");
    check(installedSound(QStringLiteral("D:/Old/YosuVFX/resources/audio/sub_samples/action_808_sub_punch.wav")) == now, "a sound of an earlier version");
    check(installedSound(QStringLiteral("D:/My/808_sub_punch.wav")).isEmpty() && installedSound(QStringLiteral("D:/x/resources/audio/library/impact/other.wav")).isEmpty(),
          "a file of the user stays what it is");
}

} // namespace

int main(int argc, char* argv[]) {
    const QCoreApplication application(argc, argv);
    testCatalogue();
    testFiles();
    testSounds();
    testSections();
    testMovedProject();
    return finish("audio_music_library_tests");
}
