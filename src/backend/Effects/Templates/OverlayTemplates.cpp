// Lower thirds and callouts.

#include "TemplateParts.h"

namespace {

using namespace TemplateParts;

float leftOf(const GraphWriter& w) { return -0.5F * w.width() + 0.05F * w.width(); }

int bar(GraphWriter& w) {
    const float left = leftOf(w);
    const Box panel{left + 340.0F, 360.0F, 680.0F, 150.0F};
    const Box edge{left + 6.0F, 360.0F, 12.0F, 150.0F};
    const int dark = w.rectangle(panel);
    openRight(w, dark, panel, 0.15, 0.7);
    const int accent = w.rectangle(edge);
    w.key(accent, "height", 0.0, 0.0F);
    w.key(accent, "height", 0.35, edge.height / 1080.0F);
    int out = w.over(Picture, w.solid({0.015F, 0.018F, 0.025F}, 0.82F), dark);
    out = w.over(out, w.solid(Accent), accent);
    out = written(w, out, tr("First Last"), 60.0F, left + 44.0F, 330.0F, 0.4, {{"bold", 1.0F}});
    return written(w, out, tr("Role or place"), 36.0F, left + 44.0F, 396.0F, 0.6, {{"tracking", 0.03F}});
}

int line(GraphWriter& w) {
    const float left = leftOf(w);
    const Box rule{left + 300.0F, 372.0F, 600.0F, 4.0F};
    const int mask = w.rectangle(rule);
    openRight(w, mask, rule, 0.0, 0.6);
    int out = w.over(Picture, w.solid(Accent), mask);
    out = written(w, out, tr("First Last"), 64.0F, left, 328.0F, 0.3, {{"bold", 1.0F}, {"shadowOpacity", 0.5F}});
    return written(w, out, tr("Role or place"), 38.0F, left, 408.0F, 0.5, {{"shadowOpacity", 0.5F}});
}

int badge(GraphWriter& w) {
    const float left = leftOf(w);
    const Box above{left + 290.0F, 326.0F, 580.0F, 92.0F};
    const Box below{left + 220.0F, 404.0F, 440.0F, 60.0F};
    const int first = w.rectangle(above);
    openRight(w, first, above, 0.0, 0.5);
    const int second = w.rectangle(below);
    openRight(w, second, below, 0.2, 0.7);
    int out = w.over(Picture, w.solid(Accent), first);
    out = w.over(out, w.solid({0.9F, 0.9F, 0.9F}), second);
    out = written(w, out, tr("First Last"), 58.0F, left + 24.0F, 326.0F, 0.3, {{"bold", 1.0F}});
    out = written(w, out, tr("Role or place"), 34.0F, left + 24.0F, 404.0F, 0.5);
    w.colour(out, "fill", {0.03F, 0.03F, 0.04F});
    return out;
}

// A dot with a ring that pulses, a line to the label.
int pin(GraphWriter& w) {
    const float x = -160.0F;
    const float y = 60.0F;
    const Box ring{x, y, 74.0F, 74.0F};
    const Box hole{x, y, 60.0F, 60.0F};
    // Drawn in the middle: what scales it scales about the middle.
    const int circle = w.shapes({w.round({0.0F, 0.0F, ring.width, ring.height}), w.round({0.0F, 0.0F, hole.width, hole.height}, ShapeCombine::Subtract)});
    const int pulse = w.node("mask.transform", {{"offsetX", w.pixels(x)}, {"offsetY", w.pixels(y)}});
    w.wire(circle, pulse);
    for (int beat = 0; beat < 4; ++beat) {
        for (const char* scale : {"scaleX", "scaleY"}) {
            w.key(pulse, scale, 0.8 * beat, 0.7F);
            w.key(pulse, scale, 0.8 * beat + 0.4, 1.15F);
        }
    }
    const int dot = w.ellipse({x, y, 26.0F, 26.0F});
    w.key(dot, "width", 0.0, 0.0F);
    w.key(dot, "width", 0.25, 26.0F / w.width());
    w.key(dot, "height", 0.0, 0.0F);
    w.key(dot, "height", 0.25, 26.0F / 1080.0F);
    // Up to the right, then along below the label.
    BezierShape way;
    way.closed = false;
    for (const auto& [px, py] : {std::pair(x + 28.0F, y - 28.0F), std::pair(x + 140.0F, y - 140.0F), std::pair(x + 560.0F, y - 140.0F)}) {
        BezierPoint point;
        point.x = w.shareX(px);
        point.y = w.shareY(py);
        way.points.push_back(point);
    }
    const int leader = w.shapes({way}, {{"strokeWidth", w.pixels(4.0F)}});
    w.key(leader, "opacity", 0.2, 0.0F);
    w.key(leader, "opacity", 0.5, 1.0F);
    const int colour = w.solid(Accent);
    int out = w.over(Picture, colour, pulse);
    out = w.over(out, colour, dot);
    out = w.over(out, w.solid({1.0F, 1.0F, 1.0F}), leader);
    return written(w, out, tr("Point of interest"), 46.0F, x + 150.0F, y - 178.0F, 0.4, {{"bold", 1.0F}, {"shadowOpacity", 0.6F}});
}

// A frame around the thing, its name on a tab above.
int frame(GraphWriter& w) {
    const Box outside{0.0F, 40.0F, 620.0F, 420.0F};
    const Box inside{0.0F, 40.0F, 608.0F, 408.0F};
    const int border = w.shapes({w.roundedBox(outside, 18.0F), w.roundedBox(inside, 13.0F, ShapeCombine::Subtract)});
    w.key(border, "opacity", 0.0, 0.0F);
    w.key(border, "opacity", 0.3, 1.0F);
    const Box tab{-160.0F, -206.0F, 300.0F, 60.0F};
    const int label = w.rectangle(tab);
    openRight(w, label, tab, 0.2, 0.6);
    const int colour = w.solid(Accent);
    int out = w.over(Picture, colour, border);
    out = w.over(out, colour, label);
    return written(w, out, tr("Label"), 38.0F, -294.0F, -206.0F, 0.4, {{"bold", 1.0F}});
}

} // namespace

const std::vector<TemplateGraphs::Template>& TemplateGraphs::lowerThirds() {
    static const std::vector<Template> list{
        {"template.lowerThird.glass", QT_TRANSLATE_NOOP("Templates", "Lower Third, Frosted Glass"), QT_TRANSLATE_NOOP("Templates", "Place, name and role on a pane that blurs the picture. Sound: Fast Whoosh"), glassLowerThird, false, true},
        {"template.lowerThird.bar", QT_TRANSLATE_NOOP("Templates", "Lower Third, Panel"), QT_TRANSLATE_NOOP("Templates", "A dark panel opens beside a colored edge"), bar},
        {"template.lowerThird.line", QT_TRANSLATE_NOOP("Templates", "Lower Third, Clean Editorial"), QT_TRANSLATE_NOOP("Templates", "Name and role rise from a line"), line},
        {"template.lowerThird.badge", QT_TRANSLATE_NOOP("Templates", "Lower Third, Badge"), QT_TRANSLATE_NOOP("Templates", "Two colored fields, one after the other"), badge}};
    return list;
}

const std::vector<TemplateGraphs::Template>& TemplateGraphs::callouts() {
    static const std::vector<Template> list{
        {"template.callout.pin", QT_TRANSLATE_NOOP("Templates", "Callout Pin"), QT_TRANSLATE_NOOP("Templates", "A pulsing pin with a line to its label"), pin},
        {"template.callout.frame", QT_TRANSLATE_NOOP("Templates", "Callout Frame"), QT_TRANSLATE_NOOP("Templates", "A frame around a thing, its name on a tab"), frame}};
    return list;
}
