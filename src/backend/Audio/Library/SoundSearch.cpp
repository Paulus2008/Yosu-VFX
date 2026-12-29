#include "SoundSearch.h"

#include "backend/Search/WordMatch.h"

#include <QRegularExpression>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <limits>

using WordMatch::initialsOf;
using WordMatch::lettersInOrder;
using WordMatch::normalized;
using WordMatch::typos;
using WordMatch::wordStart;

namespace {

// Classes of a match; below Loose it is a guess.
constexpr int ExactName = 1000;
constexpr int NamePrefix = 850;
constexpr int NameWord = 700;
constexpr int Initials = 600;
constexpr int NameInside = 520;
constexpr int NameMeaning = 460;
constexpr int AboutWord = 420;
constexpr int GroupWord = 340;
constexpr int AboutInside = 320;
constexpr int AboutMeaning = 280;
constexpr int Loose = 200;
constexpr int NameTypo = 180;
constexpr int AboutTypo = 140;
constexpr int MeaningTypo = 100;
constexpr int NameLetters = 20;
constexpr int StemBelowMix = 5;
constexpr int StemAsked = 200;
constexpr int Precise = 20; // the fewer words mean the same, the more they do

constexpr double ShortSeconds = 3.0;
constexpr double LongSeconds = 20.0;

// Umlauts as they are typed without them: "tür", "tuer" and "tur" are the same.
QString folded(const QString& text, std::vector<int>* positions = nullptr) {
    std::vector<int> from;
    const QString plain = normalized(text, &from);
    QString result;
    if (positions) {
        positions->clear();
    }
    for (qsizetype i = 0; i < plain.size(); ++i) {
        const QChar c = plain[i];
        const QChar before = i > 0 ? plain[i - 1] : QChar();
        if (c == QLatin1Char('e') && (before == QLatin1Char('a') || before == QLatin1Char('o') || before == QLatin1Char('u'))) {
            continue;
        }
        const int count = c == QChar(0xDF) ? 2 : 1; // ß
        const QChar as = c == QChar(0xE4) ? QLatin1Char('a') : c == QChar(0xF6) ? QLatin1Char('o') : c == QChar(0xFC) ? QLatin1Char('u') : count == 2 ? QLatin1Char('s') : c;
        for (int each = 0; each < count; ++each) {
            result += as;
            if (positions) {
                positions->push_back(from[static_cast<std::size_t>(i)]);
            }
        }
    }
    return result;
}

const char* germanGroup(SoundGroup group) {
    switch (group) {
    case SoundGroup::SciFi: return "Science-Fiction Energie Weltraum";
    case SoundGroup::Destruction: return "Zerstörung Physik Action";
    case SoundGroup::Thriller: return "Thriller Horror Spannung Grusel";
    case SoundGroup::Documentary: return "Doku TerraX Dokumentation";
    case SoundGroup::Transition: return "Rap Kino Übergang Trailer Transition";
    case SoundGroup::Nature: return "Natur Raum Atmos Ambience Hintergrund";
    case SoundGroup::Music: break;
    }
    return "Musik Scoring Stems Soundtrack Score";
}

const char* germanPart(MusicPart part) {
    switch (part) {
    case MusicPart::Mix: break;
    case MusicPart::Drums: return "Drums Schlagzeug Trommeln Percussion Beat Stem";
    case MusicPart::Bass: return "Bass Sub Stem";
    case MusicPart::Synths: return "Synths Synthesizer Tasten Keys Stem";
    case MusicPart::Strings: return "Strings Streicher Geigen Orchester Stem";
    }
    return "";
}

// How far a word may be from what was typed.
int typosAllowed(const QString& word) { return word.size() < 4 ? 0 : word.size() < 8 ? 1 : 2; }

// "explosionen" also means "explosion".
bool isEnding(const QString& word, const QString& stem) {
    return stem.size() >= 4 && word.size() > stem.size() && word.size() - stem.size() <= 3 && word.startsWith(stem);
}

// A range of seconds or beats that was asked for.
struct Range {
    double from = 0.0;
    double to = std::numeric_limits<double>::max();
    double wish = 0.0; // the nearest first; 0: all the same
    bool holds(double value) const { return value >= from && value <= to; }
    int nearness(double value) const { return wish > 0.0 ? -static_cast<int>(std::lround(std::min(80.0, 200.0 * std::abs(value - wish) / wish))) : 0; }
};

// What stands in a query besides words.
struct Asked {
    std::optional<bool> loops;
    std::optional<Range> seconds;
    std::optional<Range> tempo;
    QStringList words;
    QStringList without;
};

Asked read(const QString& query) {
    static const QRegularExpression Apart(QStringLiteral("(\\d)\\s+(s|sek|sec|sekunden|seconds|min|bpm)\\b"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression OneShot(QStringLiteral("\\b(one|single)[\\s-]?shots?\\b"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression Size(QStringLiteral("^([<>]=?|~)?(\\d+(?:[.,]\\d+)?)(?:-(\\d+(?:[.,]\\d+)?))?(s|sek|sec|sekunden|seconds|min|bpm)$"), QRegularExpression::CaseInsensitiveOption);
    static const QStringList Fill{QStringLiteral("und"), QStringLiteral("mit"), QStringLiteral("fur"), QStringLiteral("der"), QStringLiteral("die"), QStringLiteral("das"), QStringLiteral("den"), QStringLiteral("dem"),
                                  QStringLiteral("ein"), QStringLiteral("eine"), QStringLiteral("einer"), QStringLiteral("einen"), QStringLiteral("im"), QStringLiteral("in"), QStringLiteral("am"), QStringLiteral("auf"), QStringLiteral("von"), QStringLiteral("zum"), QStringLiteral("zur"),
                                  QStringLiteral("the"), QStringLiteral("a"), QStringLiteral("an"), QStringLiteral("and"), QStringLiteral("of"), QStringLiteral("for"), QStringLiteral("with"), QStringLiteral("on"),
                                  QStringLiteral("sound"), QStringLiteral("sounds"), QStringLiteral("gerausch"), QStringLiteral("gerausche"), QStringLiteral("effekt"), QStringLiteral("effect"), QStringLiteral("sfx")};
    QString text = query;
    text.replace(Apart, QStringLiteral("\\1\\2")).replace(OneShot, QStringLiteral("oneshot"));
    Asked asked;
    QStringList fill;
    for (const QString& part : text.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts)) {
        if (const QRegularExpressionMatch size = Size.match(part); size.hasMatch()) {
            const auto number = [&size](int index) { return size.captured(index).replace(QLatin1Char(','), QLatin1Char('.')).toDouble(); };
            const QString unit = size.captured(4).toLower();
            const double scale = unit == QLatin1String("min") ? 60.0 : 1.0;
            const double value = scale * number(2);
            Range range;
            if (!size.captured(3).isEmpty()) {
                range.from = std::min(value, scale * number(3));
                range.to = std::max(value, scale * number(3));
            } else if (size.captured(1).startsWith(QLatin1Char('<'))) {
                range.to = value;
            } else if (size.captured(1).startsWith(QLatin1Char('>'))) {
                range.from = value;
            } else {
                const double near = unit == QLatin1String("bpm") ? 0.06 : 0.35;
                range = {value * (1.0 - near), value * (1.0 + near), value};
            }
            (unit == QLatin1String("bpm") ? asked.tempo : asked.seconds) = range;
            continue;
        }
        const bool without = part.size() > 1 && part.startsWith(QLatin1Char('-'));
        QString typed = folded(part);
        if (typed.size() > 2 && typed[1] == QLatin1Char(' ')) {
            typed.remove(1, 1); // u-bahn
        }
        for (const QString& word : typed.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
            if (without) {
                asked.without.push_back(word);
            } else if (word == QLatin1String("loop") || word == QLatin1String("loops") || word == QLatin1String("schleife")) {
                asked.loops = true;
            } else if (word == QLatin1String("oneshot") || word == QLatin1String("oneshots")) {
                asked.loops = false;
            } else if (word == QLatin1String("kurz") || word == QLatin1String("short")) {
                asked.seconds = Range{0.0, ShortSeconds, 0.0};
            } else if (word == QLatin1String("lang") || word == QLatin1String("long")) {
                asked.seconds = Range{LongSeconds, std::numeric_limits<double>::max(), 0.0};
            } else {
                (Fill.contains(word) ? fill : asked.words).push_back(word);
            }
        }
    }
    if (asked.words.isEmpty() && asked.without.isEmpty() && !asked.loops && !asked.seconds && !asked.tempo) {
        asked.words = fill; // nothing else was typed yet
    }
    return asked;
}

} // namespace

// A word of the query with those that mean the same.
struct SoundSearch::Word {
    explicit Word(const QString& typed) : text(typed) {
        const int most = typosAllowed(text);
        for (const QStringList& row : meanings()) {
            bool same = false;
            bool nearly = false;
            for (const QString& each : row) {
                same = same || each == text || (text.size() >= 4 && each.startsWith(text)) || isEnding(text, each);
                nearly = nearly || (most > 0 && typos(each, text, most) <= most);
            }
            if (same || nearly) {
                (same ? meant : guessed).push_back(row);
            }
        }
    }
    QString text;
    std::vector<QStringList> meant; // rows of meanings()
    std::vector<QStringList> guessed; // if it is a typing error
};

const std::vector<QStringList>& SoundSearch::meanings() {
    static const std::vector<QStringList> table = [] {
        constexpr const char* Rows[] = {
            "explosion detonation blast knall sprengung bombe bomb explodieren",
            "gewitter donner blitz thunder thunderbolt lightning storm unwetter",
            "regen rain regnen nieselregen schauer",
            "wind sturm storm gale blizzard böe orkan",
            "schnee snow eis arctic winter lawine avalanche",
            "wasser water welle wellen wave ocean meer see flut tsunami",
            "unterwasser underwater tauchen tiefsee abyss submerge",
            "feuer fire flamme flammen flame brand glut embers campfire lagerfeuer",
            "lagerfeuer campfire",
            "dach roof",
            "erdbeben earthquake beben rumble grollen",
            "stein geröll gestein gravel rock felsen debris trümmer concrete beton",
            "glas glass scheibe scherben shatter splitter fenster",
            "holz wood wooden baum balken dielen floorboard",
            "metall metal stahl steel eisen blech iron",
            "tür door tor gate",
            "auto car wagen motor engine fahrzeug exhaust auspuff verkehr traffic",
            "zug bahn train subway ubahn metro",
            "hubschrauber helikopter helicopter rotor",
            "raumschiff spaceship starfighter spacecraft weltraum space weltall orbit",
            "laser strahl beam plasma strahlenwaffe",
            "roboter robot mech cybernetic android servo",
            "alarm warnung siren sirene breach warnton",
            "schuss shot gun bullet kugel querschläger shrapnel pistole gewehr waffe",
            "herz herzschlag heartbeat puls pulse",
            "atmen atem breathing breath keuchen",
            "flüstern whisper whispering stimmen voices",
            "schritte footsteps gehen laufen steps",
            "uhr clock ticken tick zeit time",
            "messer knife klinge blade schwert sword",
            "kette ketten chain chains",
            "angst horror grusel creepy eerie unheimlich gruselig scary dread",
            "spannung tension suspense drone",
            "menge publikum crowd leute menschen stimmengewirr murmur",
            "computer digital daten data hacker hacking server",
            "störung glitch rauschen static interference noise fehler",
            "schreibmaschine typewriter tippen teletype",
            "papier paper karte map dokument akte",
            "foto kamera camera shutter fotoapparat blitzlicht flash",
            "film projektor projector kino cinema",
            "schallplatte vinyl plattenspieler platte scratch dj",
            "tonband tape kassette vhs rewind",
            "funk radio funkgerät squelch funkspruch",
            "geld money cash scheine geldscheine",
            "schmuck jewelry",
            "stift pen marker schreiben signature unterschrift",
            "klick click ticks button knopf",
            "ui interface hud menü einblenden pop",
            "übergang transition whoosh swish luftzug schnitt",
            "anstieg riser steigerung aufbau build anschwellen rise",
            "aufprall impact einschlag schlag hit slam",
            "bass sub tiefbass subwoofer lfe tief",
            "braam blechbläser brass horn trompete",
            "glocke bell chime klingeln gong",
            "geige violin violine streicher strings cello",
            "klavier piano flügel",
            "stille silence ruhe leise roomtone",
            "stadt city street straße urban verkehr",
            "wald forest bäume pine",
            "wüste desert sand",
            "höhle cave tropfen drops",
            "fabrik factory maschine machinery industrie",
            "strom elektrisch electrical funken spark kurzschluss short transformator",
            "schiff ship boot hull",
            "ende finale outro schluss end",
            "schnell fast rasant speed",
            "verfolgung chase pursuit jagd action",
            "hiphop rap trap beat",
            "traurig emotional ruhig calm sanft",
            "episch epic hero held heroic heldenhaft trailer",
            "doku documentary dokumentation reportage",
            "radioaktiv geiger strahlung radiation",
            "echo hall reverb nachhall",
        };
        std::vector<QStringList> result;
        for (const char* row : Rows) {
            result.push_back(folded(QString::fromUtf8(row)).split(QLatin1Char(' ')));
        }
        return result;
    }();
    return table;
}

const SoundSearch& SoundSearch::instance() {
    static const SoundSearch search;
    return search;
}

SoundSearch::SoundSearch() {
    entries_.reserve(SoundCatalog.size());
    for (const CatalogSound& sound : SoundCatalog) {
        Entry entry;
        entry.name = folded(QString::fromUtf8(sound.name), &entry.positions);
        entry.initials = initialsOf(entry.name);
        // Word by word, so that a match can be shown as it is written.
        for (const QString& written : normalized(QString::fromUtf8(sound.about) + QLatin1Char(' ') + QString::fromUtf8(sound.german) + QLatin1Char(' ') + QLatin1String(germanPart(sound.part))).split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
            entry.aboutWords.push_back(written);
            entry.about += (entry.about.isEmpty() ? QString() : QStringLiteral(" ")) + folded(written);
        }
        entry.group = folded(QString::fromLatin1(groupLabel(sound.group)) + QLatin1Char(' ') + QString::fromUtf8(germanGroup(sound.group)));
        entries_.push_back(std::move(entry));
    }
}

// The word as it was typed.
SoundSearch::Hit SoundSearch::exactly(const Entry& entry, const QString& word) {
    bool whole = false;
    if (entry.name == word) {
        return {ExactName, 0, word.size()};
    }
    if (const qsizetype at = wordStart(entry.name, word, &whole); at >= 0) {
        // Shorter names first: "Deep Braam" before "Deep Braam (Horror/Thriller)".
        return {(at == 0 ? NamePrefix : NameWord) + (whole ? 20 : 0) - static_cast<int>(std::min<qsizetype>(entry.name.size(), 40)) / 2, at, word.size()};
    }
    if (word.size() > 2 && entry.initials.startsWith(word)) {
        return {Initials};
    }
    if (word.size() > 3) {
        if (const qsizetype at = entry.name.indexOf(word); at >= 0) {
            return {NameInside, at, word.size()};
        }
    }
    if (const qsizetype at = wordStart(entry.about, word, &whole); at >= 0 && word.size() > 1) {
        return {AboutWord + (whole ? 20 : 0), -1, 0, at};
    }
    if (word.size() > 1 && wordStart(entry.group, word, &whole) >= 0) {
        return {GroupWord};
    }
    if (word.size() > 2) { // compounds: "Gefängnistür"; three letters only at the end of one
        for (qsizetype at = entry.about.indexOf(word); at >= 0; at = entry.about.indexOf(word, at + 1)) {
            const qsizetype end = at + word.size();
            if (word.size() > 3 || end == entry.about.size() || entry.about[end] == QLatin1Char(' ')) {
                return {AboutInside, -1, 0, at};
            }
        }
    }
    return {};
}

SoundSearch::Hit SoundSearch::hit(const Entry& entry, const Word& word) {
    Hit best = exactly(entry, word.text);
    const auto take = [&best](const Hit& other) { best = other.score > best.score ? other : best; };
    const auto meaning = [&](const std::vector<QStringList>& rows, int inName, int inAbout) {
        for (const QStringList& row : rows) {
            const int precise = std::max(0, Precise - 2 * static_cast<int>(row.size()));
            for (const QString& each : row) {
                bool whole = false;
                if (const qsizetype at = wordStart(entry.name, each, &whole); at >= 0 && (whole || each.size() > 3)) {
                    take({inName + precise, at, each.size()});
                } else if (const qsizetype in = each.size() > 3 ? entry.about.indexOf(each) : wordStart(entry.about, each, &whole); in >= 0 && (whole || each.size() > 3)) {
                    take({inAbout + precise, -1, 0, in});
                }
            }
        }
    };
    meaning(word.meant, NameMeaning, AboutMeaning);
    if (best.score >= Loose) {
        return best;
    }
    const int most = typosAllowed(word.text);
    const auto nearly = [&](const QString& text, int score, bool name) {
        qsizetype at = 0;
        for (const QString& each : text.split(QLatin1Char(' '))) {
            // As far as it is typed yet, or an ending more.
            const int wrong = most == 0 ? 1 : isEnding(word.text, each) ? 0 : std::min(typos(each, word.text, most), typos(each.left(word.text.size()), word.text, most));
            if (wrong <= most && most > 0) {
                const int points = score - 10 * wrong;
                take(name ? Hit{points, at, each.size()} : Hit{points, -1, 0, at});
            }
            at += each.size() + 1;
        }
    };
    nearly(entry.name, NameTypo, true);
    nearly(entry.about, AboutTypo, false);
    meaning(word.guessed, MeaningTypo, MeaningTypo - 10);
    if (const int letters = word.text.size() > 3 ? lettersInOrder(entry.name, word.text) : -1; best.score == 0 && letters >= 55) {
        best = {NameLetters + letters / 2};
    }
    return best;
}

std::vector<SoundSearch::Match> SoundSearch::find(const QString& query, const Filter& filter) const {
    const Asked asked = read(query);
    std::vector<Word> words;
    for (const QString& word : asked.words) {
        words.emplace_back(word);
    }
    std::vector<Match> matches;
    std::vector<int> found; // words, of each match
    for (std::size_t index = 0; index < entries_.size(); ++index) {
        const CatalogSound& sound = SoundCatalog[index];
        const Entry& entry = entries_[index];
        const auto seconds = static_cast<double>(sound.seconds);
        if ((filter.group && *filter.group != sound.group) || (filter.loops && *filter.loops != sound.loops) || (asked.loops && *asked.loops != sound.loops) ||
            (asked.seconds && !asked.seconds->holds(seconds)) || (asked.tempo && !asked.tempo->holds(sound.tempo)) ||
            std::any_of(asked.without.begin(), asked.without.end(), [&entry](const QString& word) { return exactly(entry, word).score > 0; })) {
            continue;
        }
        Match match;
        match.sound = index;
        int hits = 0;
        bool stem = sound.part == MusicPart::Mix || (words.empty() && query.trimmed().isEmpty());
        const QString part = folded(QString::fromUtf8(germanPart(sound.part)));
        for (const Word& word : words) {
            const Hit hit = SoundSearch::hit(entry, word);
            bool whole = false;
            const bool asks = word.text.size() > 2 && wordStart(part, word.text, &whole) >= 0;
            stem = stem || asks;
            if (asks && words.size() > 1) {
                match.score += StemAsked; // "event horizon streicher"
            }
            if (hit.score == 0) {
                continue;
            }
            ++hits;
            match.score += hit.score;
            match.loose = match.loose || hit.score < Loose;
            if (hit.at >= 0) {
                const auto last = static_cast<std::size_t>(hit.at + hit.size) - 1;
                for (int at = entry.positions[static_cast<std::size_t>(hit.at)]; at <= entry.positions[last]; ++at) {
                    match.letters.push_back(at);
                }
            } else if (hit.about >= 0) {
                match.word = entry.aboutWords[entry.about.left(hit.about).count(QLatin1Char(' '))];
            }
        }
        if (!stem || (!words.empty() && hits == 0)) {
            continue;
        }
        if (!words.empty()) {
            match.loose = match.loose || hits < static_cast<int>(words.size());
            match.score /= static_cast<int>(words.size());
        }
        match.score += (asked.seconds ? asked.seconds->nearness(seconds) : 0) + (asked.tempo ? asked.tempo->nearness(sound.tempo) : 0) - (sound.part == MusicPart::Mix || words.empty() ? 0 : StemBelowMix);
        std::sort(match.letters.begin(), match.letters.end());
        match.letters.erase(std::unique(match.letters.begin(), match.letters.end()), match.letters.end());
        matches.push_back(std::move(match));
        found.push_back(hits);
    }
    if (std::any_of(matches.begin(), matches.end(), [](const Match& match) { return !match.loose; })) {
        matches.erase(std::remove_if(matches.begin(), matches.end(), [](const Match& match) { return match.loose; }), matches.end());
    } else if (!found.empty()) { // as many of the words as there are
        const int most = *std::max_element(found.begin(), found.end());
        std::size_t kept = 0;
        for (std::size_t i = 0; i < matches.size(); ++i) {
            if (found[i] == most) {
                std::swap(matches[kept++], matches[i]);
            }
        }
        matches.resize(kept);
    }
    std::stable_sort(matches.begin(), matches.end(), [](const Match& a, const Match& b) { return a.score > b.score; });
    return matches;
}
