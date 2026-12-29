#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// The outlines of a set text as plain data: what the text engine (Text/
// TextOutlines.h) hands to the 3D module. In em, y up, the block centred on
// y = 0. Letters that look alike share their contours.
struct TextShape {
    struct Glyph {
        std::uint32_t firstContour = 0;
        std::uint32_t contours = 0;
        float x = 0.0F; // of its origin
        float y = 0.0F;
    };
    std::vector<float> points;             // x, y; relative to the origin of the glyph
    std::vector<std::uint32_t> contourEnds; // in points (exclusive), by contour; closed; inside: what they wind around
    std::vector<Glyph> glyphs;             // as they are read
    float left = 0.0F;                     // the box around all outlines
    float bottom = 0.0F;
    float right = 0.0F;
    float top = 0.0F;
    std::uint64_t hash = 0;                // of all above

    std::size_t contourStart(std::uint32_t contour) const noexcept { return contour == 0 ? 0 : contourEnds[contour - 1]; }
};
