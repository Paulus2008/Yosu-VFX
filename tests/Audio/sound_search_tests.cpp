// The search of the sound library: every sound is found by its name, words in German and
// English, compounds, typing errors, lengths, tempo, stems, what is left out, the order,
// what is marked, and the time it takes.

#include "Support/TestCheck.h"

#include "backend/Audio/Library/SoundSearch.h"
#include "backend/Search/WordMatch.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QSet>

#include <algorithm>

using fxtest::check;

namespace {

using Matches = std::vector<SoundSearch::Match>;

Matches find(const char* query, const SoundSearch::Filter& filter = {}) { return SoundSearch::instance().find(QString::fromUtf8(query), filter); }
const CatalogSound& of(const SoundSearch::Match& match) { return SoundCatalog[match.sound]; }
// The place of `file` among the matches, -1: not found.
int place(const Matches& matches, const char* file) {
    const auto at = std::find_if(matches.begin(), matches.end(), [file](const SoundSearch::Match& match) { return qstrcmp(of(match).file, file) == 0; });
    return at == matches.end() ? -1 : static_cast<int>(at - matches.begin());
}

void testNames() {
    std::printf("== names\n");
    for (const CatalogSound& sound : SoundCatalog) {
        const Matches matches = find(sound.name);
        check(!matches.empty() && qstrcmp(of(matches.front()).file, sound.file) == 0,
              QStringLiteral("\"%1\" finds %2").arg(QString::fromUtf8(sound.name), matches.empty() ? QStringLiteral("nothing") : QString::fromUtf8(of(matches.front()).name)));
    }
    check(find("").size() == SoundCatalog.size(), "an empty query gives all");
    check(find("zzqxv").empty() && find("  ").size() == SoundCatalog.size(), "nonsense finds nothing");
}

void testMeaning() {
    std::printf("== what is meant\n");
    struct Case {
        const char* query;
        const char* file;
        int within; // of the first results
    };
    const Case cases[] = {
        // German for an English name
        {"gewitter", "destruction/thunderbolt_crack_roll", 3},
        {"Hubschrauber", "transition/helicopter_rotor_chop", 3},
        {"herzschlag", "thriller/heartbeat_sub_thump", 3},
        {"schreibmaschine", "documentary/typewriter_teletype_clatter", 2},
        {"u-bahn", "nature/subway_tunnel_rumble", 3},
        {"flüstern", "thriller/whispering_voices", 2},
        {"schritte", "thriller/footsteps_on_wet_asphalt", 2},
        {"uhr", "thriller/clock_ticking_echo", 3},
        {"geldscheine", "transition/cash_counter_money_riffle", 2},
        {"lagerfeuer", "nature/campfire_wreckage_crackle", 3},
        {"wüste", "nature/desert_sandstorm_hiss", 2},
        {"unterwasser", "nature/underwater_deep_abyss", 3},
        // umlauts, as anyone types them
        {"fluestern", "thriller/whispering_voices", 2},
        {"flustern", "thriller/whispering_voices", 2},
        {"tür", "thriller/metal_cell_door_slam", 2},
        {"tuer", "thriller/metal_cell_door_slam", 2},
        // several words, and small ones between them
        {"rain city", "nature/night_city_rain_distant_traffic", 1},
        {"regen auf dem dach", "nature/heavy_rain_on_metal_roof", 3},
        {"explosion mit druckwelle", "destruction/3_stage_mega_explosion", 2},
        {"horror braam", "thriller/deep_braam", 1},
        {"glas zerbricht", "destruction/glass_skyscraper_shatter", 6},
        // typing errors
        {"explosoin", "destruction/3_stage_mega_explosion", 3},
        {"helicoptre", "transition/helicopter_rotor_chop", 3},
        {"gewiter", "destruction/thunderbolt_crack_roll", 4},
        {"typewritter", "documentary/typewriter_teletype_clatter", 2},
        // as far as it is typed yet, and with an ending
        {"typew", "documentary/typewriter_teletype_clatter", 1},
        {"explosionen", "destruction/3_stage_mega_explosion", 4},
        // music
        {"doku musik", "music/quiet_evidence", 0},
        {"synthwave", "music/cyberpunk_rain/cyberpunk_rain_mix", 1},
        {"trap", "music/808_empire/808_empire_mix", 2},
        {"verfolgungsjagd", "music/nightfall_protocol/nightfall_protocol_mix", 2},
    };
    for (const Case& each : cases) {
        const Matches matches = find(each.query);
        if (each.within == 0) { // any track
            check(!matches.empty() && isMusic(of(matches.front()).group), QStringLiteral("\"%1\" finds music").arg(QString::fromUtf8(each.query)));
            continue;
        }
        const int at = place(matches, each.file);
        check(at >= 0 && at < each.within, QStringLiteral("\"%1\": %2 is number %3, first is %4").arg(QString::fromUtf8(each.query), QLatin1String(each.file)).arg(at + 1).arg(matches.empty() ? QStringLiteral("nothing") : QString::fromUtf8(of(matches.front()).name)));
    }
    // Each row means the same in both directions, and stays within reason.
    for (const QStringList& row : SoundSearch::meanings()) {
        for (const QString& word : row) {
            check(!SoundSearch::instance().find(word).empty(), QStringLiteral("\"%1\" finds something").arg(word));
        }
    }
    const Matches rain = find("regen");
    check(rain.size() >= 4 && rain.size() < 20, QStringLiteral("%1 sounds for rain").arg(rain.size()));
}

void testFacts() {
    std::printf("== length, kind, tempo, without\n");
    const auto all = [](const Matches& matches, auto holds) { return !matches.empty() && std::all_of(matches.begin(), matches.end(), [&](const SoundSearch::Match& match) { return holds(of(match)); }); };
    check(all(find("impact <3s"), [](const CatalogSound& s) { return s.seconds <= 3.0F; }), "<3s");
    check(all(find("> 40 s"), [](const CatalogSound& s) { return s.seconds > 0.0F; }), "a lone sign does not break it");
    check(all(find(">40s"), [](const CatalogSound& s) { return s.seconds >= 40.0F; }), ">40s");
    check(all(find("5-10s"), [](const CatalogSound& s) { return s.seconds >= 5.0F && s.seconds <= 10.0F; }), "5-10s");
    check(all(find("2 min"), [](const CatalogSound& s) { return s.seconds > 75.0F; }), "2 min");
    check(all(find("wind loop"), [](const CatalogSound& s) { return s.loops; }), "loop");
    check(all(find("one-shot metal"), [](const CatalogSound& s) { return !s.loops; }) && find("one shot").size() == find("oneshot").size(), "one-shot in three ways");
    check(all(find("kurz whoosh"), [](const CatalogSound& s) { return s.seconds <= 3.0F; }), "kurz");
    const Matches tempo = find("120bpm");
    check(all(tempo, [](const CatalogSound& s) { return s.tempo > 110 && s.tempo < 130; }) && of(tempo.front()).tempo == 120, "120bpm, the nearest first");
    check(all(find("130-150 bpm"), [](const CatalogSound& s) { return s.tempo >= 130 && s.tempo <= 150; }), "130-150 bpm");
    const Matches dry = find("regen -stadt");
    check(place(dry, "nature/heavy_rain_on_metal_roof") >= 0 && place(dry, "nature/night_city_rain_distant_traffic") < 0 && dry.size() < find("regen").size(), "-stadt leaves the city out");
    const Matches thriller = find("metal", {SoundGroup::Thriller, false});
    check(all(thriller, [](const CatalogSound& s) { return s.group == SoundGroup::Thriller && !s.loops; }), "the filters of the browser hold as well");
    check(find("", {SoundGroup::Music, {}}).size() == 15 * MusicParts, "a filter alone");

    // Stems only for those who ask for them.
    check(all(find("event horizon"), [](const CatalogSound& s) { return s.part == MusicPart::Mix; }), "a mix stands for its stems");
    check(of(find("event horizon drums").front()).part == MusicPart::Drums && of(find("event horizon streicher").front()).part == MusicPart::Strings, "stems by name, in German too");
}

void testMarks() {
    std::printf("== what is marked, what is loose\n");
    for (const char* query : {"rain", "gewitter", "explosoin", "metal door", "tür", "zero-g", "14m", "ui hud"}) {
        for (const SoundSearch::Match& match : find(query)) {
            const QString name = QString::fromUtf8(of(match).name);
            check(std::is_sorted(match.letters.begin(), match.letters.end()) && QSet<int>(match.letters.begin(), match.letters.end()).size() == match.letters.size() &&
                      (match.letters.isEmpty() || (match.letters.front() >= 0 && match.letters.back() < name.size())),
                  QStringLiteral("\"%1\" marks letters of %2").arg(QString::fromUtf8(query), name));
        }
    }
    const SoundSearch::Match rain = find("metal roof").front();
    QString marked;
    for (const int at : rain.letters) {
        marked += QString::fromUtf8(of(rain).name)[at];
    }
    check(marked == QStringLiteral("MetalRoof"), marked);
    const Matches prison = find("gefängnis");
    check(!prison.empty() && prison.front().word == QStringLiteral("gefängnistür"), "a word of the description is shown as it is written");
    check(!find("rain").front().loose && find("explosoin").front().loose, "a typing error is a guess");
    const Matches most = find("regen xylophonkonzert");
    check(!most.empty() && most.front().loose, "if no sound has every word, the closest come");
    check(WordMatch::typos(QStringLiteral("abcd"), QStringLiteral("abdc"), 2) == 1 && WordMatch::typos(QStringLiteral("abcd"), QStringLiteral("abd"), 2) == 1 &&
              WordMatch::typos(QStringLiteral("abc"), QStringLiteral("xyz"), 1) == 2,
          "typing errors are counted");
}

void testTime() {
    QElapsedTimer clock;
    clock.start();
    int searches = 0;
    for (const char* query : {"r", "re", "reg", "rege", "regen", "regen stadt nacht", "unheimliches flüstern im dunkeln", "explosoin"}) {
        for (int round = 0; round < 5; ++round, ++searches) {
            find(query);
        }
    }
    const double each = static_cast<double>(clock.nsecsElapsed()) / 1e6 / searches;
    std::printf("== %.2f ms a search\n", each);
    check(each < 30.0, "a search keeps up with typing");
}

} // namespace

int main(int argc, char* argv[]) {
    const QCoreApplication application(argc, argv);
    testNames();
    testMeaning();
    testFacts();
    testMarks();
    testTime();
    return fxtest::finish("sound_search_tests");
}
