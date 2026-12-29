#pragma once

#include <QPointF>
#include <QRawFont>
#include <QString>

#include <cstddef>
#include <vector>

// How a text is set, for distance fields (TextLayout) and outlines (TextOutlines).
struct TextStyle {
    QString text; // lines apart by '\n'
    QString family; // empty: the one of the system
    bool bold = false;
    bool italic = false;
    int alignment = 1;       // 0 left, 1 centred, 2 right, seen from the origin
    float tracking = 0.0F;   // more room between letters, em
    float lineSpacing = 1.0F; // of the font's own
    float wordSpacing = 0.0F; // more room between words, em
    // Credits (columns >= 0): "a | b" (or a tab) is two columns that end and begin
    // this far apart, em; "# a" a bold heading so many times as large; "[logo]" a
    // place for a picture this high, em. `alignment` is that of all other lines.
    float columns = -1.0F;
    float heading = 1.5F;
    float picture = 0.0F;

    bool operator==(const TextStyle& other) const {
        return text == other.text && family == other.family && bold == other.bold && italic == other.italic &&
               alignment == other.alignment && tracking == other.tracking && lineSpacing == other.lineSpacing &&
               wordSpacing == other.wordSpacing && columns == other.columns && heading == other.heading &&
               picture == other.picture;
    }
};

// The glyphs of a text as they are read, in em, y down, the block centred on
// y = 0. Also those that show nothing (spaces).
struct TextSetting {
    struct Glyph {
        QRawFont font; // of a fallback, where the family lacks the letter
        quint32 index = 0;
        QPointF position; // of its origin
        std::size_t line = 0;
        float size = 1.0F;  // times that of the text
        bool aside = false; // in the left one of two columns
    };
    std::vector<Glyph> glyphs;
    std::size_t lines = 0;
    double height = 0.0;          // of the block
    std::vector<double> pictures; // the middles of the places for one

    static TextSetting of(const TextStyle& style);
};
