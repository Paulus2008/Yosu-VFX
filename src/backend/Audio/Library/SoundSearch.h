#pragma once

#include "SoundCatalog.h"

#include <QList>
#include <QString>

#include <optional>
#include <vector>

// Search over the sounds and the music of the catalogue, in German and English: names,
// descriptions, groups and words that mean the same ("gewitter" finds the thunderbolt),
// parts of compounds, typing errors. Besides words a query may hold
//   loop, oneshot             only those
//   <3s  >10s  5-10s  30s     length; also kurz / short, lang / long
//   120bpm  100-130bpm        tempo
//   -regen                    without these
// Every word must match; if no sound has them all, the closest come instead. No widgets,
// no state besides the index; one search is a scan over a few hundred short texts.
class SoundSearch final {
public:
    struct Filter {
        std::optional<SoundGroup> group;
        std::optional<bool> loops;
    };
    struct Match {
        std::size_t sound = 0; // index into SoundCatalog
        int score = 0;
        bool loose = false;  // by a typing error, by scattered letters or not by all words
        QList<int> letters;  // positions in the name that matched, ascending
        QString word;        // of the description, where the name did not match
    };

    // GUI thread.
    static const SoundSearch& instance();

    // Best match first. Stems come only when they are asked for (drums, streicher ...):
    // otherwise their mix stands for them. An empty query gives all in their order.
    // Loose matches are left out where there are better ones.
    std::vector<Match> find(const QString& query, const Filter& filter = {}) const;

    // Rows of words that mean the same, for tests.
    static const std::vector<QStringList>& meanings();

private:
    struct Entry {
        QString name;               // folded: lower case, no umlauts
        std::vector<int> positions; // of its letters in the name
        QString initials;
        QString about;              // folded
        QStringList aboutWords;     // as written, one for each word of `about`
        QString group;              // folded, in both languages
    };
    struct Hit {
        int score = 0;
        qsizetype at = -1; // in Entry::name
        qsizetype size = 0;
        qsizetype about = -1; // in Entry::about
    };
    struct Word;

    SoundSearch();
    static Hit hit(const Entry& entry, const Word& word);
    static Hit exactly(const Entry& entry, const QString& word);

    std::vector<Entry> entries_;
};
