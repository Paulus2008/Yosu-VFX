#pragma once

#include "TextLayout.h"

#include "backend/Tracking/Model/MotionMatrix.h"

#include <QImage>
#include <QPointF>
#include <QSize>

#include <array>
#include <vector>

// Parameters of kernel Text and its CPU reference (GPU: Shaders/Effects/
// text.glsl). The pass draws a TextLayout with its atlas onto nothing, in the
// working space, unclamped:
//
//   header (see Header)
//   runs    per run of up to RunGlyphs neighbours of a line: area x0 y0 x1 y1
//           in em, first glyph (index of its first float), glyphs
//   glyphs  area x0 y0 x1 y1 in em, first texel u v in the atlas, size, opacity
//
// A pixel only looks at the runs it lies in, and there at the glyphs.
namespace TextProgram {

enum Header : int {
    Slot = 0,    // media slot of the atlas
    Filled = 1,  // the current picture fills the letters
    Matrix = 2,  // 3 x 3, row major: pixel (its middle, from that of the picture) -> em
    Scale = 11,  // px per texel of a field where the third coordinate z is 1; times z^1.5 elsewhere
    Fill = 12,   // r g b, opacity
    Outline = 16, // r g b, opacity
    Width = 20,  // of the outline, texels
    Softness = 21, // of its edge, texels
    Uv = 22,     // 2 x 2: pixel -> pixel of the filling picture, both from the middle; shift in pictures
    Runs = 28,
    HeaderFloats = 29
};
inline constexpr int RunFloats = 6;
inline constexpr int GlyphFloats = 8;
inline constexpr int RunGlyphs = 8;

// How the text comes in while Settings::reveal goes from 0 to 1.
enum class RevealStyle : int {
    Type = 0,  // letter by letter, at once
    Fade = 1,  // letters
    Rise = 2,  // letters, from below
    Pop = 3    // words, growing a little beyond their size
};

struct Settings {
    float size = 100.0F; // of an em, px
    QPointF position;    // of the block's origin, px from the middle of the picture
    QPointF anchor;      // what it turns and scales about, px from its origin
    float rotation = 0.0F; // degrees, clockwise
    float scale = 1.0F;
    // Where a tracked surface takes the text (motion space of a picture of
    // `pictureHeight` px), and what it is moved by after that, px.
    MotionMatrix motion;
    double pictureHeight = 1080.0;
    QPointF motionOffset;
    float reveal = 1.0F; // share of the text that is there
    RevealStyle style = RevealStyle::Type;
    float overlap = 3.0F; // letters or words on their way at a time
    // Glyphs wholly outside of these lines of the text (em) are left out: a long
    // roll only costs what is seen of it.
    double shownFrom = -1e30;
    double shownTo = 1e30;
    float asideOpacity = 1.0F; // of the left one of two columns
    std::array<float, 4> fill{1.0F, 1.0F, 1.0F, 1.0F};
    std::array<float, 4> outline{0.0F, 0.0F, 0.0F, 0.0F};
    float outlineWidth = 0.0F;
    float outlineSoftness = 0.0F;
    bool filled = false;
    float uvScale = 1.0F;
    QPointF uvOffset; // in pictures
    float uvRotation = 0.0F;
};

std::vector<float> build(const TextLayout& layout, const Settings& settings);
bool isValid(const std::vector<float>& parameters) noexcept;
// The text on a picture of `raster` pixels of which it only knows a part of
// `format` pixels; `shift`: from the middle of the one to that of the other.
void place(std::vector<float>* parameters, const QPointF& shift, const QSize& raster, const QSize& format);

// `atlas`: RGBA32F. `picture`: RGBA32F, the size of the output; its pixels
// are only read with Filled.
std::array<float, 4> shade(const std::vector<float>& parameters, const QImage& atlas, const QImage& picture, int x, int y);

} // namespace TextProgram
