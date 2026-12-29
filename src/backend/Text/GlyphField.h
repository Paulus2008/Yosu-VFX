#pragma once

#include <QPainterPath>
#include <QSize>

#include <vector>

// The distance field of one glyph, from its vector outline: what the GPU
// draws text of any size with. Four floats per texel, distances in texels,
// negative inside:
//   r, g, b  multi-channel distance: every edge between two corners is seen by
//            two of the three channels, so their median keeps corners sharp
//            that a single distance would round off (Chlumsky, "Shape
//            Decomposition for Multi-channel Distance Fields")
//   a        the true distance: for soft edges and outlines, and to tell where
//            the median went wrong
struct GlyphField {
    static constexpr double TexelsPerEm = 48.0;
    // Texels around the outline: how far outlines and soft edges reach.
    static constexpr int Margin = 12;

    // Em; no letter is larger. Beyond that nothing is drawn.
    static constexpr double LargestOutline = 64.0;

    QSize size;            // empty: nothing to draw (a space)
    QPointF origin;        // of the first texel, in texels from the glyph's origin
    std::vector<float> texels;

    // `outline`: in em, y down, origin on the base line.
    static GlyphField of(const QPainterPath& outline);
};
