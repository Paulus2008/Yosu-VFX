// Roto and RotoPaint: shapes between their keys, ripple edits, what a tracker
// moves, motion blur, feather per point; strokes, their ranges, clones from
// other places and frames; the CPU reference and (with a Vulkan device) the GPU
// against it, and what a frame costs there.

#include "Support/GpuCheck.h"
#include "Support/GraphBuild.h"

#include "backend/Effects/Roto/PaintProgram.h"
#include "backend/Effects/Roto/RotoParameters.h"
#include "backend/ImageIO/MediaAddress.h"
#include "backend/RenderCore/Device/VulkanContext.h"
#include "backend/Tracking/Model/PlanarParameters.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <random>

using fxtest::add;
using fxtest::check;
using fxtest::GpuCheck;
using fxtest::require;
using fxtest::wire;

namespace {

using Colour = std::array<float, 4>;
using Edit = RotoShape::Edit;

bool near(double a, double b, double tolerance = 1e-5) { return std::abs(a - b) <= tolerance; }

QImage pictureOf(const QSize& size, const std::function<Colour(int, int)>& colour) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < size.height(); ++y) {
        auto* p = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x, p += 4) {
            const Colour value = colour(x, y);
            std::copy(value.begin(), value.end(), p);
        }
    }
    return image;
}

const float* at(const QImage& image, int x, int y) { return reinterpret_cast<const float*>(image.constScanLine(y)) + x * 4; }

bool same(const QImage& a, const QImage& b) { return a.size() == b.size() && std::equal(a.constBits(), a.constBits() + a.sizeInBytes(), b.constBits()); }

RotoShape::Points box(float x, float y, float size = 0.1F) {
    return {{x, y}, {x + size, y}, {x + size, y + size}, {x, y + size}};
}

// --- Shapes over time -------------------------------------------------------------

void testKeys() {
    RotoShape shape(BezierShape{box(0.1F, 0.1F)});
    check(!shape.isAnimated() && !shape.hasKey(0) && shape.at(77).front().x == 0.1F, "a shape without keys is the same at all times");
    shape.toggleKey(10);
    check(shape.hasKey(10) && !shape.isAnimated(), "the first key holds the shape there is");
    RotoShape::Points moved = box(0.3F, 0.1F);
    moved[1].outX = 0.08F;
    moved[1].feather = 0.05F;
    shape.set(moved, 20, Edit::Key);
    require(shape.isAnimated() && shape.poses().size() == 2, "an edit elsewhere makes a key");
    shape.setInterpolation(10, KeyframeInterpolation::Linear);
    const RotoShape::Points half = shape.at(15);
    check(near(half[0].x, 0.2) && near(half[1].outX, 0.04) && near(half[1].feather, 0.025), "linear: points, tangents and feather half way");
    check(shape.at(5) == shape.poses()[0] && shape.at(99) == shape.poses()[1], "held before the first and after the last key");
    shape.setInterpolation(10, KeyframeInterpolation::Hold);
    check(shape.at(19.9).front().x == 0.1F && shape.at(20).front().x == 0.3F, "hold");

    // Smooth: through every pose, no jump of the speed, never beyond the poses.
    shape.set(box(0.3F, 0.5F), 40, Edit::Key);
    shape.setInterpolation(10, KeyframeInterpolation::EaseInOut);
    shape.setInterpolation(20, KeyframeInterpolation::EaseInOut);
    bool inside = true;
    float worst = 0.0F;
    for (double f = 10.0; f < 39.9; f += 0.1) {
        const BezierPoint a = shape.at(f)[0];
        const BezierPoint b = shape.at(f + 0.1)[0];
        const BezierPoint c = shape.at(std::min(40.0, f + 0.2))[0];
        inside = inside && a.x >= 0.1F - 1e-5F && a.x <= 0.3F + 1e-5F && a.y >= 0.1F - 1e-5F && a.y <= 0.5F + 1e-5F;
        worst = f < 39.7 ? std::max({worst, std::abs(c.x - 2.0F * b.x + a.x), std::abs(c.y - 2.0F * b.y + a.y)}) : worst;
    }
    check(inside && near(shape.at(20)[0].x, 0.3), "smooth goes through the keys and not past them");
    check(worst < 1e-3F, QStringLiteral("smooth has no corner in time (%1)").arg(worst));

    // The curve editor: another way between two poses, moved keys.
    KeyframeTrack timing = shape.timing();
    Keyframe key = *timing.at(10);
    key.interpolation = KeyframeInterpolation::Bezier;
    key.tangents = KeyframeTangents::Broken;
    key.outSlope = 0.0F;
    timing.set(key);
    shape.setTiming(timing);
    // Linear would be at 0.14 there, flat at both ends at 0.1208.
    check(shape.at(12)[0].x < 0.135F && shape.at(12)[0].x > 0.1F,
          QStringLiteral("a flat tangent starts slowly (%1)").arg(shape.at(12)[0].x));
    timing.move(20, 25);
    shape.setTiming(timing);
    check(shape.poses().size() == 3 && !shape.hasKey(20) && near(shape.at(25)[0].x, 0.3), "a moved key takes its shape along");

    // Points come and go at all keys, and the curve stays.
    BezierPath before;
    before.shapes.push_back(shape.shapeAt(30));
    const BezierPath::Vertex on = before.pointAt(0, 1, 0.75F);
    require(shape.insertPoint(1, 0.5F) == 2 && shape.pointCount() == 5, "insert");
    BezierPath after;
    after.shapes.push_back(shape.shapeAt(30));
    const BezierPath::Vertex still = after.pointAt(0, 2, 0.5F);
    check(near(on[0], still[0], 1e-4) && near(on[1], still[1], 1e-4), "a new point leaves the curve as it is, between keys too");
    check(shape.removePoint(2) && std::all_of(shape.poses().begin(), shape.poses().end(), [](const auto& p) { return p.size() == 4; }), "removed at all keys");
    const std::optional<RotoShape> read = RotoShape::fromJson(shape.toJson());
    check(read && *read == shape, "a shape survives saving");
    shape.toggleKey(25);
    shape.toggleKey(40);
    shape.toggleKey(10);
    check(!shape.isAnimated() && shape.timing().isEmpty(), "without keys it is a shape again");
}

void testRipple() {
    RotoShape shape(BezierShape{box(0.1F, 0.1F)});
    shape.toggleKey(0);
    shape.set(box(0.4F, 0.2F), 10, Edit::Key);
    shape.set(box(0.7F, 0.6F), 30, Edit::Key);
    const RotoShape before = shape;
    // One point moved, one handle pulled, between two keys.
    RotoShape::Points points = shape.at(17);
    points[2].x += 0.05F;
    points[2].y -= 0.03F;
    points[1].outX += 0.02F;
    points[0].feather += 0.01F;
    shape.set(points, 17, Edit::Ripple);
    check(shape.poses().size() == 3 && !shape.hasKey(17), "ripple makes no key");
    bool right = true;
    for (std::size_t k = 0; k < 3; ++k) {
        const RotoShape::Points& a = before.poses()[k];
        const RotoShape::Points& b = shape.poses()[k];
        right = right && near(b[2].x - a[2].x, 0.05) && near(b[2].y - a[2].y, -0.03) && near(b[1].outX - a[1].outX, 0.02) &&
                near(b[0].feather - a[0].feather, 0.01) && b[3] == a[3];
    }
    check(right, "every key moves by the same amount, other points stay");
}

// --- Trackers ------------------------------------------------------------------------

// A Planar Tracker whose matrix is keyed: moves right by 0.01 heights a frame
// and turns.
EffectStack tracked(const char* id, RotoDocument document, int* node) {
    EffectStack stack;
    const int tracker = add(stack, "transform.planartracker");
    const int index = stack.indexOfNode(tracker);
    stack.toggleKey(index, PlanarValues::Matrix + 2, 0);
    stack.editValue(index, PlanarValues::Matrix + 2, 0.4F, 40, true);
    stack.toggleKey(index, PlanarValues::Matrix + 5, 0);
    stack.editValue(index, PlanarValues::Matrix + 5, 0.2F, 40, true);
    *node = add(stack, id);
    stack.setRoto(stack.indexOfNode(*node), std::make_shared<const RotoDocument>(std::move(document)));
    wire(stack, tracker, *node, EffectPorts::Motion);
    if (QLatin1String(id) == RotoValues::Paint) {
        wire(stack, EffectStack::MediaIn, *node);
    }
    wire(stack, *node, EffectStack::MediaOut);
    return stack;
}

EffectContext contextAt(const QSize& size, int frame) {
    EffectContext context = fxtest::contextOf(size);
    context.frame = context.sourceFrame = frame;
    context.clip = QStringLiteral("C:/shots/a.%04d.exr");
    return context;
}

void testTracker() {
    const QSize size(200, 100);
    RotoDocument document;
    document.shapes.emplace_back(BezierShape{box(0.2F, 0.2F)});
    int node = 0;
    const EffectStack stack = tracked("mask.bezier", document, &node);
    const auto motionAt = [&](int frame) {
        return RotoMotion::at(stack.motionInto(stack.indexOfNode(node), contextAt(size, frame)), 2.0);
    };
    require(motionAt(20).moves(), "the tracker is wired");
    check(document.shown(20, motionAt(20)) == document.shown(0, motionAt(0)), "nothing is bound, nothing moves");

    // One point.
    document.bind([](RotoDocument& d) { d.shapes[0].change([](RotoShape::Points& p) { p[1].follow = true; }); }, motionAt(0));
    BezierPath shown = document.shown(20, motionAt(20));
    check(near(shown.shapes[0].points[1].x, 0.3 + 0.2 / 2.0) && near(shown.shapes[0].points[1].y, 0.2 + 0.1) &&
              near(shown.shapes[0].points[0].x, 0.2),
          "a bound point goes with the tracker, the others stay");
    // The layer, bound at another frame: no jump there.
    const BezierPath still = document.shown(20, motionAt(20));
    document.bind([](RotoDocument& d) { d.layers[0].follow = true; }, motionAt(20));
    shown = document.shown(20, motionAt(20));
    bool stays = true;
    for (std::size_t p = 0; p < 4; ++p) {
        stays = stays && near(shown.shapes[0].points[p].x, still.shapes[0].points[p].x) && near(shown.shapes[0].points[p].y, still.shapes[0].points[p].y);
    }
    check(stays, "binding a layer leaves it where it is seen");
    shown = document.shown(30, motionAt(30));
    check(near(shown.shapes[0].points[0].x, 0.2 + 0.05) && near(shown.shapes[0].points[0].y, 0.2 + 0.05), "then all of it moves");
    // An edit in the picture lands where the pointer is.
    RotoShape::Points edited = shown.shapes[0].points;
    edited[3].x = 0.77F;
    edited[3].outY = 0.1F;
    document.setShown(0, edited, 30, motionAt(30), Edit::Key);
    const BezierPoint there = document.shown(30, motionAt(30)).shapes[0].points[3];
    check(near(there.x, 0.77) && near(there.outY, 0.1), "an edit through the tracker");

    // In the graph: the mask lies where the shape is.
    RotoDocument whole;
    whole.shapes.emplace_back(BezierShape{box(0.1F, 0.1F, 0.2F)});
    whole.shapes[0].follow = true;
    const EffectStack graph = tracked("mask.bezier", whole, &node);
    const QImage blank = pictureOf(size, [](int, int) { return Colour{}; });
    const QImage first = graph.chain(contextAt(size, 0)).applyReference(blank);
    const QImage later = graph.chain(contextAt(size, 40)).applyReference(blank);
    check(at(first, 40, 20)[3] > 0.99F && at(later, 40, 20)[3] < 0.01F && at(later, 80, 40)[3] > 0.99F, "the mask follows");

    // Perspective: there and back, with the handles.
    MotionMatrix bent;
    bent.m = {1.1, 0.1, 0.05, -0.08, 0.95, -0.02, 0.2, -0.1, 1.0};
    const RotoMotion motion = RotoMotion::at(bent, 1.7);
    const BezierPoint point{0.3F, 0.6F, -0.1F, 0.02F, 0.12F, 0.05F};
    const BezierPoint back = motion.back(motion.moved(point));
    check(near(back.x, point.x, 1e-4) && near(back.inX, point.inX, 1e-4) && near(back.outY, point.outY, 1e-4), "there and back in perspective");
}

// --- The mask --------------------------------------------------------------------------

EffectChain maskOf(const RotoDocument& document, const QSize& size, int frame, const std::vector<std::pair<const char*, float>>& values) {
    EffectStack stack;
    const int node = add(stack, "mask.bezier", values);
    stack.setRoto(stack.indexOfNode(node), std::make_shared<const RotoDocument>(document));
    wire(stack, node, EffectStack::MediaOut);
    return stack.chain(contextAt(size, frame));
}

RotoDocument movingBox() {
    RotoDocument document;
    document.shapes.emplace_back(BezierShape{box(0.2F, 0.3F, 0.3F)});
    document.shapes[0].toggleKey(0);
    document.shapes[0].set(box(0.6F, 0.3F, 0.3F), 10, Edit::Key); // 8 px a frame on 200
    document.shapes[0].setInterpolation(0, KeyframeInterpolation::Linear);
    return document;
}

void testMask() {
    const QSize size(200, 100);
    const QImage blank = pictureOf(size, [](int, int) { return Colour{}; });
    // Feather of one point: soft there, sharp at the others.
    RotoDocument document;
    document.shapes.emplace_back(BezierShape{box(0.3F, 0.3F, 0.4F)});
    document.shapes[0].change([](RotoShape::Points& p) { p[1].feather = 0.2F; });
    const QImage soft = maskOf(document, size, 0, {{"feather", 0.0F}}).applyReference(blank);
    check(at(soft, 148, 31)[3] > 0.05F && at(soft, 148, 31)[3] < 0.95F && at(soft, 52, 69)[3] < 0.01F, "the feather of one point");
    check(at(soft, 100, 50)[3] > 0.99F, "the inside stays whole: it runs outward");

    // Motion blur: the edge covers the way of the open shutter.
    const auto edge = [&](float shutter) {
        const QImage mask = maskOf(movingBox(), size, 5, {{"feather", 0.0F}, {"motionBlur", 1.0F}, {"samples", 32.0F}, {"shutter", shutter}})
                                .applyReference(blank);
        int partly = 0;
        for (int x = 60; x < 100; ++x) {
            partly += at(mask, x, 45)[3] > 0.01F && at(mask, x, 45)[3] < 0.99F ? 1 : 0;
        }
        return partly;
    };
    check(edge(0.0F) <= 2 && std::abs(edge(180.0F) - 5) <= 1 && std::abs(edge(360.0F) - 9) <= 1,
          QStringLiteral("motion blur: %1, %2, %3 px").arg(edge(0.0F)).arg(edge(180.0F)).arg(edge(360.0F)));
    // Hidden shapes are not rendered; a mask of an older project still loads.
    document.shapes[0].visible = false;
    check(at(maskOf(document, size, 0, {}).applyReference(blank), 100, 50)[3] == 0.0F, "a hidden shape");
    const QJsonArray old{QJsonObject{{QStringLiteral("id"), QStringLiteral("mask.bezier")},
                                     {QStringLiteral("values"), QJsonArray{10.0, 0.0, 1.0, 1.0, 4.0}},
                                     {QStringLiteral("path"), QJsonArray{QJsonObject{
                                          {QStringLiteral("closed"), true}, {QStringLiteral("combine"), 1},
                                          {QStringLiteral("points"), QJsonArray{QJsonArray{0.1, 0.2, 0.0, 0.0, 0.1, 0.0, false},
                                                                                QJsonArray{0.5, 0.6, 0.0, 0.0, 0.0, 0.0, true}}}}}}}};
    const EffectStack loaded = EffectStack::fromJson(old);
    require(loaded.size() == 1 && loaded.instances()[0].roto && loaded.instances()[0].roto->shapes.size() == 1, "shapes of an older project");
    const RotoShape& shape = loaded.instances()[0].roto->shapes[0];
    check(shape.combine == ShapeCombine::Subtract && shape.at(0)[1].broken && near(shape.at(0)[1].x, 0.5), "as they were");
}

// --- Strokes -------------------------------------------------------------------------------

RotoStroke strokeOf(RotoStroke::Tool tool, std::vector<RotoStroke::Point> points, float size = 0.2F) {
    RotoStroke stroke;
    stroke.tool = tool;
    stroke.points = std::move(points);
    stroke.size = size;
    stroke.hardness = 1.0F;
    return stroke;
}

EffectStack paintGraph(const std::vector<RotoStroke>& strokes, bool background = false) {
    EffectStack stack;
    const int node = add(stack, "composite.rotopaint");
    RotoDocument document;
    document.strokes = strokes;
    stack.setRoto(stack.indexOfNode(node), std::make_shared<const RotoDocument>(document));
    wire(stack, EffectStack::MediaIn, node);
    if (background) {
        EffectInstance media = EffectStack::instanceOf(QStringLiteral("composite.media"));
        media.media = QStringLiteral("C:/shots/plate.exr");
        wire(stack, stack.instances()[static_cast<std::size_t>(stack.addUnconnected(std::move(media)))].nodeId, node, EffectPorts::Second);
    }
    wire(stack, node, EffectStack::MediaOut);
    return stack;
}

void testPaint() {
    const QSize size(200, 100);
    const QImage picture = pictureOf(size, [](int x, int y) { return Colour{0.004F * static_cast<float>(x), 0.01F * static_cast<float>(y), 0.3F, 1.0F}; });
    const auto painted = [&](const std::vector<RotoStroke>& strokes, int frame = 5) {
        return paintGraph(strokes).chain(contextAt(size, frame)).applyReference(picture);
    };
    check(same(painted({}), picture), "no strokes, no change");
    RotoStroke line = strokeOf(RotoStroke::Tool::Paint, {{0.2F, 0.5F}, {0.6F, 0.5F}});
    line.colour = {8.0F, -0.5F, 0.0F};
    QImage result = painted({line});
    check(at(result, 80, 50)[0] == 8.0F && at(result, 80, 50)[1] == -0.5F, "colours beyond 0 .. 1 as they are");
    check(at(result, 80, 58)[0] == 8.0F && std::equal(at(result, 80, 62), at(result, 80, 62) + 4, at(picture, 80, 62)),
          "as wide as it says, and to the bit outside");
    // Everything can be changed later.
    line.opacity = 0.5F;
    result = painted({line});
    check(near(at(result, 80, 50)[0], 0.5 * 8.0 + 0.5 * at(picture, 80, 50)[0], 1e-4), "opacity");
    line.opacity = 1.0F;
    line.hardness = 0.0F;
    result = painted({line});
    check(near(at(result, 80, 55)[2], 0.15, 0.03), "a soft brush is half at half its radius");
    line.hardness = 1.0F;
    line.blend = static_cast<int>(MergeMode::Add);
    check(near(at(painted({line}), 80, 50)[0], 8.0 + at(picture, 80, 50)[0], 1e-4), "blend mode");
    line.blend = 0;
    // Ranges.
    line.range = RotoStroke::Range::Single;
    line.first = 5;
    check(at(painted({line}, 5), 80, 50)[0] == 8.0F && same(painted({line}, 6), picture) && same(painted({line}, 4), picture), "a single frame");
    line.range = RotoStroke::Range::Custom;
    line.last = 9;
    check(!same(painted({line}, 9), picture) && same(painted({line}, 10), picture), "from a frame to a frame");
    line.range = RotoStroke::Range::All;
    // Erase: the picture as it came in, whatever lies on it.
    const RotoStroke erase = strokeOf(RotoStroke::Tool::Erase, {{0.4F, 0.4F}, {0.4F, 0.6F}}, 0.1F);
    result = painted({line, erase});
    check(std::equal(at(result, 80, 50), at(result, 80, 50) + 4, at(picture, 80, 50)) && at(result, 60, 50)[0] == 8.0F, "erased to the bit");
    // Clone from beside, of what was painted before it.
    RotoStroke clone = strokeOf(RotoStroke::Tool::Clone, {{0.8F, 0.5F}}, 0.1F);
    clone.offsetX = -0.4F;
    result = painted({line, clone});
    check(near(at(result, 160, 50)[0], 8.0, 1e-3), "a clone of the painting");
    clone.source = RotoStroke::Source::Input;
    result = painted({line, clone});
    check(near(at(result, 162, 48)[0], at(picture, 82, 48)[0], 1e-4) && near(at(result, 162, 48)[1], at(picture, 82, 48)[1], 1e-4), "a clone of the input");
    clone.rotation = 90.0F;
    clone.scale = 2.0F;
    result = painted({clone});
    // 4 px right of the anchor: twice as large and turned by a quarter, 2 px above its source.
    check(near(at(result, 164, 50)[1], 0.01 * (49.5 - 2.25) , 0.004) || near(at(result, 164, 50)[1], 0.01 * (49.5 + 2.25), 0.004),
          QStringLiteral("turned and scaled: %1").arg(at(result, 164, 50)[1]));
    // Many strokes in one pass, and all of them read back.
    RotoDocument document;
    document.layers.push_back({QStringLiteral("Wires"), true, true});
    document.strokes = {line, erase, clone};
    document.strokes[1].layer = 1;
    document.shapes.emplace_back(BezierShape{box(0.1F, 0.1F)});
    const std::shared_ptr<const RotoDocument> read = RotoDocument::fromJson(document.toJson());
    check(read && *read == document, "a document survives saving");
    document.removeLayer(0);
    check(document.layers.size() == 1 && document.strokes[1].layer == 0 && document.strokes[0].layer == 0, "a layer goes, its content stays");
}

// The wire is there at the frame, not at the one four frames on: revealed from there.
void testWireRemoval() {
    const QSize size(200, 100);
    const auto background = [](int x, int y) { return Colour{0.2F + 0.002F * static_cast<float>(x), 0.3F, 0.005F * static_cast<float>(y), 1.0F}; };
    const QImage clean = pictureOf(size, background);
    const QImage wire_ = pictureOf(size, [&](int x, int y) { return std::abs(y - 40 - x / 10) <= 1 ? Colour{0, 0, 0, 1} : background(x, y); });
    RotoStroke reveal = strokeOf(RotoStroke::Tool::Reveal, {{0.0F, 0.4F}, {1.0F, 0.6F}}, 0.1F);
    reveal.source = RotoStroke::Source::Input;
    reveal.frameOffset = 4;
    const EffectChain chain = paintGraph({reveal}).chain(contextAt(size, 7));
    require(chain.media().size() == 1 && chain.media()[0].frame == 11 && chain.media()[0].ofClip &&
                chain.media()[0].media == QLatin1String("C:/shots/a.%04d.exr"),
            "the clip four frames on");
    check(same(chain.applyReference(wire_, {clean}), clean), "the wire is gone, to the bit");
    // Before the first frame there is nothing: the first one.
    reveal.frameOffset = -50;
    check(paintGraph({reveal}).chain(contextAt(size, 7)).media()[0].frame == 0, "never before the clip");
    // From a clean plate on Bg2, and two sources are two passes.
    reveal.source = RotoStroke::Source::Background;
    reveal.frameOffset = 0;
    const EffectChain plate = paintGraph({reveal}, true).chain(contextAt(size, 7));
    require(plate.media().size() == 1 && plate.media()[0].media == QLatin1String("C:/shots/plate.exr"), "the plate");
    check(same(plate.applyReference(wire_, {clean}), clean), "revealed from the plate");
    check(!paintGraph({reveal}).chain(contextAt(size, 7)).passes().empty(), "an open Bg2 is no error");
    RotoStroke paint = strokeOf(RotoStroke::Tool::Paint, {{0.5F, 0.5F}});
    RotoStroke later = reveal;
    later.source = RotoStroke::Source::Input;
    later.frameOffset = 1;
    check(PaintProgram::passesOf({paint, reveal, paint, reveal, later, paint}).size() == 2, "strokes with one source share a pass");
}

void testStrokeTracking() {
    const QSize size(200, 100);
    RotoDocument document;
    document.strokes.push_back(strokeOf(RotoStroke::Tool::Paint, {{0.2F, 0.3F}}, 0.2F));
    document.strokes[0].follow = true;
    int node = 0;
    const EffectStack stack = tracked("composite.rotopaint", document, &node);
    const QImage black = pictureOf(size, [](int, int) { return Colour{0, 0, 0, 1}; });
    const QImage first = stack.chain(contextAt(size, 0)).applyReference(black);
    const QImage later = stack.chain(contextAt(size, 40)).applyReference(black);
    check(at(first, 40, 30)[0] == 1.0F && at(later, 40, 30)[0] == 0.0F && at(later, 80, 50)[0] == 1.0F, "a stroke goes with the planar tracker");
}

// A shot that moves, a scratch in one frame: what the tracker carries is revealed from the
// frame before where the surface was then.
void testTrackedReveal() {
    const QSize size(200, 100);
    const auto shot = [&](int frame, bool scratch) { // as the tracker says: 1 and 0.5 pixels a frame
        return pictureOf(size, [&, frame, scratch](int x, int y) {
            const float u = static_cast<float>(x) - static_cast<float>(frame);
            const float v = static_cast<float>(y) - 0.5F * static_cast<float>(frame);
            return scratch && std::abs(x - 100) <= 2 ? Colour{9, 9, 9, 1} : Colour{0.5F + 0.4F * std::sin(0.3F * u), 0.5F + 0.4F * std::sin(0.25F * v), 0.2F, 1.0F};
        });
    };
    const auto errorOf = [&](bool follow) {
        RotoStroke reveal = strokeOf(RotoStroke::Tool::Reveal, {{0.4F, 0.1F}, {0.4F, 0.7F}}, 0.1F); // carried onto the scratch
        reveal.follow = follow;
        if (!follow) {
            reveal.points = {{0.5F, 0.2F}, {0.5F, 0.8F}};
        }
        reveal.frameOffset = -4;
        RotoDocument document;
        document.strokes.push_back(reveal);
        int node = 0;
        const EffectChain chain = tracked("composite.rotopaint", document, &node).chain(contextAt(size, 20));
        require(chain.media().size() == 1 && chain.media()[0].frame == 16, "the clip four frames back");
        const QImage result = chain.applyReference(shot(20, true), {shot(16, false)});
        const QImage clean = shot(20, false);
        float worst = 0.0F;
        for (int y = 30; y < 70; ++y) {
            for (int x = 98; x <= 102; ++x) {
                worst = std::max({worst, std::abs(at(result, x, y)[0] - at(clean, x, y)[0]), std::abs(at(result, x, y)[1] - at(clean, x, y)[1])});
            }
        }
        return worst;
    };
    const float held = errorOf(false);
    const float carried = errorOf(true);
    std::printf("a scratch on a moving shot, revealed from four frames back: off by %.3f, with the tracker %.4f\n", held, carried);
    check(carried < 0.02F && held > 0.2F, "the tracker carries the frame it reveals");
}

// --- GPU -------------------------------------------------------------------------------------

std::vector<RotoStroke> scribbles(int count) {
    std::mt19937 random(7);
    std::uniform_real_distribution<float> share(0.0F, 1.0F);
    std::vector<RotoStroke> strokes;
    for (int i = 0; i < count; ++i) {
        RotoStroke stroke = strokeOf(static_cast<RotoStroke::Tool>(i % 4), {}, 0.01F + 0.05F * share(random));
        float x = share(random);
        float y = share(random);
        for (int p = 0; p < 40; ++p) {
            stroke.points.push_back({x, y, 0.3F + 0.7F * share(random)});
            x += 0.02F * (share(random) - 0.5F);
            y += 0.03F * (share(random) - 0.5F);
        }
        stroke.hardness = share(random);
        stroke.opacity = 0.3F + 0.7F * share(random);
        stroke.colour = {4.0F * share(random), share(random), share(random)};
        stroke.blend = i % 8 == 0 ? static_cast<int>(MergeMode::Overlay) : i % 12 == 0 ? static_cast<int>(MergeMode::Screen) : 0;
        stroke.source = RotoStroke::Source::Input;
        stroke.offsetX = 0.1F * share(random);
        stroke.offsetY = -0.1F * share(random);
        stroke.rotation = 40.0F * share(random);
        stroke.scale = 0.8F + share(random);
        strokes.push_back(std::move(stroke));
    }
    return strokes;
}

void testGpu() {
    const QSize size(257, 145);
    GpuCheck gpu(pictureOf(size, [](int x, int y) {
        return Colour{0.5F + 0.4F * std::sin(0.2F * static_cast<float>(x)), 0.5F + 0.4F * std::cos(0.17F * static_cast<float>(y)), 0.3F,
                      x > 200 ? 0.4F : 1.0F};
    }));
    std::vector<RotoStroke> strokes = scribbles(24);
    gpu.compare("strokes", paintGraph(strokes).chain(contextAt(size, 5)));
    strokes[6].source = RotoStroke::Source::Painting; // a pass of its own
    gpu.compare("a clone of the painting", paintGraph(strokes).chain(contextAt(size, 5)));
    RotoDocument document = movingBox();
    document.shapes[0].change([](RotoShape::Points& p) { p[2].feather = 0.15F; });
    document.shapes.emplace_back(BezierPath::ellipse(0.5F, 0.5F, 0.1F, 0.2F).shapes[0]);
    document.shapes[1].combine = ShapeCombine::Subtract;
    gpu.compare("roto with motion blur", maskOf(document, size, 5, {{"feather", 4.0F}, {"motionBlur", 1.0F}}));
}

// What a frame costs at UHD and 8K DCI.
void measure(const VulkanContext& context) {
    for (const QSize& size : {QSize(3840, 2160), QSize(8192, 4320)}) {
        if (context.availableDeviceMemory() < static_cast<std::uint64_t>(size.width()) * static_cast<std::uint64_t>(size.height()) * 16 * 8) {
            std::printf("%d x %d skipped: too little free device memory\n", size.width(), size.height());
            continue;
        }
        VulkanExportRenderer renderer;
        ExportRenderSettings settings;
        settings.outputSize = size;
        settings.outputBits = 8;
        QString error;
        require(renderer.configure(settings, &error), error);
        ExportComposition frame;
        frame.primary = {nullptr, pictureOf(size / 4, [](int x, int y) { return Colour{(x / 16 + y / 16) % 2 ? 0.9F : 0.1F, 0.4F, 0.2F, 1.0F}; })};
        frame.composition.canvas = size;
        frame.composition.effectsOnCanvas = true;
        const auto time = [&] {
            qint64 best = std::numeric_limits<qint64>::max();
            for (int i = 0; i < 3; ++i) {
                QImage image;
                QElapsedTimer timer;
                timer.start();
                require(renderer.render(frame, &image, &error), error);
                best = std::min(best, timer.elapsed());
            }
            return best;
        };
        const qint64 plain = time();
        QElapsedTimer build;
        build.start();
        frame.composition.primary.effects = paintGraph(scribbles(200)).chain(contextAt(size, 5));
        const double built = static_cast<double>(build.nsecsElapsed()) / 1e6;
        const qint64 paint = time();
        RotoDocument document = movingBox();
        frame.composition.primary.effects = maskOf(document, size, 5, {{"feather", 20.0F}, {"motionBlur", 1.0F}, {"samples", 16.0F}});
        std::printf("%d x %d: 200 strokes %lld ms, a blurred roto shape %lld ms (%lld ms without), strokes compiled in %.1f ms\n", size.width(),
                    size.height(), static_cast<long long>(paint), static_cast<long long>(time()), static_cast<long long>(plain), built);
    }
}

} // namespace

int main(int argc, char* argv[]) {
    QGuiApplication application(argc, argv);
    testKeys();
    testRipple();
    testTracker();
    testMask();
    testPaint();
    testWireRemoval();
    testStrokeTracking();
    testTrackedReveal();
    QString error;
    if (const std::shared_ptr<VulkanContext> context = VulkanContext::shared(&error)) {
        testGpu();
        measure(*context);
    } else {
        std::printf("the GPU part is skipped: %s\n", qPrintable(error));
    }
    return fxtest::finish("rotopaint_tests");
}
