// Split screens, safe zones, letterbox and film frame.

#include "TemplateGraphs.h"

#include <algorithm>
#include <vector>

namespace {

using TemplateGraphs::tr;
using Box = GraphWriter::Box;

constexpr int Picture = EffectStack::MediaIn;

// --- Split screens: a media node per cell ----------------------------------

int split(GraphWriter& w, int columns, int rows) {
    constexpr float Gap = 8.0F;
    const float cellWidth = w.width() / static_cast<float>(columns);
    const float cellHeight = 1080.0F / static_cast<float>(rows);
    // Every picture fills its cell; what does not fit is cut off.
    const float scale = std::max(cellWidth / w.width(), cellHeight / 1080.0F);
    int out = w.over(Picture, w.solid({0.0F, 0.0F, 0.0F}));
    for (int cell = 0; cell < columns * rows; ++cell) {
        const float x = (static_cast<float>(cell % columns) + 0.5F) * cellWidth - w.width() / 2.0F;
        const float y = (static_cast<float>(cell / columns) + 0.5F) * cellHeight - 540.0F;
        const int mask = w.rectangle({x, y, cellWidth - Gap, cellHeight - Gap});
        // Seen as long as the cell is empty.
        const float shade = 0.06F + 0.03F * static_cast<float>(cell % 2 == cell / columns % 2);
        out = w.over(out, w.solid({shade, shade, 1.3F * shade}), mask);
        out = w.over(out, w.node("composite.media", {{"fit", 1.0F}}), mask,
                     {{"translateX", x / 1080.0F}, {"translateY", y / 1080.0F}, {"scaleX", scale}, {"scaleY", scale}});
        const double from = 0.12 * cell;
        const bool across = rows > 1;
        w.key(out, across ? "translateX" : "translateY", from, across ? (x + (x < 0.0F ? -cellWidth : cellWidth)) / 1080.0F : (cell % 2 == 0 ? 1.0F : -1.0F));
        w.key(out, across ? "translateX" : "translateY", from + 0.6, across ? x / 1080.0F : y / 1080.0F);
    }
    return out;
}
int two(GraphWriter& w) { return split(w, 2, 1); }
int three(GraphWriter& w) { return split(w, 3, 1); }
int four(GraphWriter& w) { return split(w, 2, 2); }

// --- Safe zones ------------------------------------------------------------

// The largest box of `aspect` in the picture.
Box fitted(const GraphWriter& w, float aspect) {
    return aspect * 1080.0F <= w.width() ? Box{0.0F, 0.0F, aspect * 1080.0F, 1080.0F} : Box{0.0F, 0.0F, w.width(), w.width() / aspect};
}

Box inset(const Box& box, float left, float top, float right, float bottom) {
    return {box.x + box.width * (left - right) / 2.0F, box.y + box.height * (top - bottom) / 2.0F, box.width * (1.0F - left - right),
            box.height * (1.0F - top - bottom)};
}

// Lines around `boxes`; the picture outside of `kept` darker.
int guides(GraphWriter& w, const Box& kept, const std::vector<Box>& boxes, const GraphWriter::Rgb& colour) {
    int out = Picture;
    if (kept.width < w.width() - 1.0F || kept.height < 1079.0F) {
        out = w.over(out, w.solid({0.0F, 0.0F, 0.0F}, 0.6F), w.rectangle(kept, {{"invert", 1.0F}}));
    }
    std::vector<BezierShape> lines;
    for (const Box& box : boxes) {
        BezierShape line = w.roundedBox(box, 0.0F);
        line.points.push_back(line.points.front());
        line.closed = false; // a stroke
        lines.push_back(std::move(line));
    }
    return w.over(out, w.solid(colour, 0.9F), w.shapes(std::move(lines), {{"strokeWidth", w.pixels(3.0F)}}));
}

// EBU R 95 / SMPTE ST 2046-1: 93 % of the picture for action, 90 % for titles.
int broadcast(GraphWriter& w) {
    const Box all{0.0F, 0.0F, w.width(), 1080.0F};
    return guides(w, all, {inset(all, 0.035F, 0.035F, 0.035F, 0.035F), inset(all, 0.05F, 0.05F, 0.05F, 0.05F)}, {0.1F, 0.9F, 1.0F});
}
// Upright video: what the names and buttons of the apps leave free.
int upright(GraphWriter& w) {
    const Box screen = fitted(w, 9.0F / 16.0F);
    return guides(w, screen, {inset(screen, 0.0F, 0.0F, 0.0F, 0.0F), inset(screen, 0.06F, 0.13F, 0.13F, 0.2F)}, {1.0F, 0.25F, 0.5F});
}
int portrait(GraphWriter& w) {
    const Box screen = fitted(w, 4.0F / 5.0F);
    return guides(w, screen, {screen, inset(screen, 0.05F, 0.05F, 0.05F, 0.05F)}, {1.0F, 0.6F, 0.1F});
}
int square(GraphWriter& w) {
    const Box screen = fitted(w, 1.0F);
    return guides(w, screen, {screen, inset(screen, 0.05F, 0.05F, 0.05F, 0.05F)}, {0.3F, 1.0F, 0.4F});
}

// --- Frames ----------------------------------------------------------------

int letterbox(GraphWriter& w, float aspect) {
    const Box kept = fitted(w, aspect);
    const int mask = w.rectangle(kept, {{"invert", 1.0F}});
    const bool bars = kept.width >= w.width() - 0.5F; // above and below, else at the sides
    w.key(mask, bars ? "height" : "width", 0.0, 1.0F);
    w.key(mask, bars ? "height" : "width", 0.8, bars ? kept.height / 1080.0F : kept.width / w.width());
    return w.over(Picture, w.solid({0.0F, 0.0F, 0.0F}), mask);
}
int scope(GraphWriter& w) { return letterbox(w, 2.39F); }
int univisium(GraphWriter& w) { return letterbox(w, 2.0F); }
int flat(GraphWriter& w) { return letterbox(w, 1.85F); }

// A strip of film: perforation at both sides, a round gate, grain.
int film(GraphWriter& w) {
    const float strip = 0.09F * w.width();
    std::vector<BezierShape> base{w.roundedBox({0.0F, 0.0F, w.width() + 40.0F, 1120.0F}, 0.0F),
                                  w.roundedBox({0.0F, 0.0F, w.width() - 2.0F * strip, 1000.0F}, 34.0F, ShapeCombine::Subtract)};
    std::vector<BezierShape> holes;
    constexpr int Holes = 8;
    for (int hole = 0; hole < Holes; ++hole) {
        const float y = (static_cast<float>(hole) + 0.5F) * 1080.0F / static_cast<float>(Holes) - 540.0F;
        for (const float side : {-1.0F, 1.0F}) {
            holes.push_back(w.roundedBox({side * (w.width() - strip) / 2.0F, y, 0.48F * strip, 76.0F}, 14.0F));
        }
    }
    const int grain = w.node("stylize.filmGrain");
    w.wire(Picture, grain);
    const int black = w.over(grain, w.solid({0.012F, 0.009F, 0.007F}), w.shapes(std::move(base)));
    return w.over(black, w.solid({0.86F, 0.84F, 0.78F}), w.shapes(std::move(holes)));
}

} // namespace

const std::vector<TemplateGraphs::Template>& TemplateGraphs::splitScreens() {
    static const std::vector<Template> list{
        {"template.split.2", QT_TRANSLATE_NOOP("Templates", "Split Screen 2x"), QT_TRANSLATE_NOOP("Templates", "Two pictures side by side: put one on each media node"), two},
        {"template.split.3", QT_TRANSLATE_NOOP("Templates", "Split Screen 3x"), QT_TRANSLATE_NOOP("Templates", "Three pictures side by side: put one on each media node"), three},
        {"template.split.4", QT_TRANSLATE_NOOP("Templates", "Split Screen 4x"), QT_TRANSLATE_NOOP("Templates", "Two by two pictures: put one on each media node"), four}};
    return list;
}

const std::vector<TemplateGraphs::Template>& TemplateGraphs::safeZones() {
    static const std::vector<Template> list{
        {"template.safe.broadcast", QT_TRANSLATE_NOOP("Templates", "Title & Action Safe"), QT_TRANSLATE_NOOP("Templates", "93 % and 90 % of the picture; disable the clip for the export"), broadcast},
        {"template.safe.vertical", QT_TRANSLATE_NOOP("Templates", "Vertical 9:16 Safe Zone"), QT_TRANSLATE_NOOP("Templates", "What reels, shorts and stories leave free; disable the clip for the export"), upright},
        {"template.safe.portrait", QT_TRANSLATE_NOOP("Templates", "Portrait 4:5 Safe Zone"), QT_TRANSLATE_NOOP("Templates", "A feed post; disable the clip for the export"), portrait},
        {"template.safe.square", QT_TRANSLATE_NOOP("Templates", "Square 1:1 Safe Zone"), QT_TRANSLATE_NOOP("Templates", "A square post; disable the clip for the export"), square}};
    return list;
}

const std::vector<TemplateGraphs::Template>& TemplateGraphs::frames() {
    static const std::vector<Template> list{
        {"template.frame.scope", QT_TRANSLATE_NOOP("Templates", "Letterbox 2.39:1"), QT_TRANSLATE_NOOP("Templates", "Scope; the bars close in"), scope},
        {"template.frame.univisium", QT_TRANSLATE_NOOP("Templates", "Letterbox 2.00:1"), QT_TRANSLATE_NOOP("Templates", "Univisium; the bars close in"), univisium},
        {"template.frame.flat", QT_TRANSLATE_NOOP("Templates", "Letterbox 1.85:1"), QT_TRANSLATE_NOOP("Templates", "Flat; the bars close in"), flat},
        {"template.frame.film", QT_TRANSLATE_NOOP("Templates", "Film Frame"), QT_TRANSLATE_NOOP("Templates", "Perforation, a round gate and grain"), film}};
    return list;
}
