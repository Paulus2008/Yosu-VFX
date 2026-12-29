#pragma once

#include "TextSetting.h"

#include <QImage>
#include <QRectF>
#include <QString>

#include <memory>
#include <vector>

// A text set in a font of the system: where its glyphs lie, in em, and one
// picture with the distance fields of those it uses (GlyphField). Neither
// depends on the size it is drawn in, so an animated title is set once.
struct TextLayout {
    struct Glyph {
        QRectF area;       // of its field, in em; the block is centred on y = 0
        QPointF atlas;     // its first texel
        int word = 0;      // counted through all lines
        float size = 1.0F; // times that of the text (headings of credits)
        bool aside = false; // in the left one of two columns
    };
    std::vector<Glyph> glyphs;       // that show anything, as they are read
    std::vector<std::size_t> lines;  // first glyph of each line
    double height = 0.0;          // of the block, em
    std::vector<double> pictures; // the middles of the places for a picture, em
    std::shared_ptr<const QImage> atlas; // RGBA32F
    QString name; // tells atlases apart

    // Never null. From a cache; safe on any thread.
    static std::shared_ptr<const TextLayout> of(const TextStyle& style);
    // Fields made since the start (tests: none when only the size changes).
    static int fieldsMade();
};
