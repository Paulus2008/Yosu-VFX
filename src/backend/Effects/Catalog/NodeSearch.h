#pragma once

#include <QHash>
#include <QList>
#include <QString>

#include <vector>

class EffectDefinition;

// Fuzzy search over the nodes of the catalog (Tab in the node graph): name,
// category, tags and abbreviations. No widgets, no state besides the index,
// which is built from the catalog when that has changed; one search is a scan over flat text.
class NodeSearch final {
public:
    // How often each effect id was created (App/Effects/NodeUsage.h).
    using Usage = QHash<QString, int>;

    struct Match {
        const EffectDefinition* effect = nullptr;
        int score = 0;
        bool loose = false; // a word is found only as scattered letters
    };

    // GUI thread.
    static const NodeSearch& instance();

    // Best match first: exact abbreviations and prefixes of the name, then
    // word starts, initials, tags, the category, then letters in order;
    // frequent use lifts a node within its class of match. Every word of the
    // query must match. Empty query: the most used nodes, then the catalog.
    std::vector<Match> find(const QString& query, const Usage& usage = {}, int limit = 12) const;

    // Why a node of find() matches, to be shown with it.
    struct Reason {
        QList<int> letters; // positions in the name of the node, ascending
        QString word;       // a tag that matched instead of the name, or empty
    };
    Reason reason(const EffectDefinition& effect, const QString& query) const;

    // The search words of a node besides its name; for tests.
    static const std::vector<std::pair<QString, QString>>& tags();

private:
    struct Entry {
        const EffectDefinition* effect = nullptr;
        QString name;     // lower case, words separated by one space
        QString initials; // "ibk" for Image-Based Keyer
        QString tags;     // lower case, separated by spaces
        QString category;
    };

    NodeSearch();
    static int score(const Entry& entry, const QString& word);

    std::vector<Entry> entries_;
    int revision_ = 0; // of the catalog
};
