// Node tools without a GPU: expressions and parameter links, Bézier
// keyframes, Bézier shapes, true ellipse distance, mask transform
// and keyers, merge options, the glow pyramid with its Math curve, the
// canvas, undo / redo and saving. The kernels run on the CPU reference; the
// GPU is compared with it in vulkan_node_tests.
#include "Support/TestCheck.h"

#include "backend/Effects/Composition/FrameComposition.h"
#include "backend/Effects/History/GraphEditName.h"
#include "backend/Effects/Kernels/GlowBuilder.h"
#include "backend/Effects/Kernels/MaskKernels.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Tracking/Model/TrackerParameters.h"

#include <QCoreApplication>

#include <cmath>
#include <numeric>

using fxtest::check;
using fxtest::require;

namespace {

bool near(double a, double b, double tolerance = 1e-4) { return std::abs(a - b) <= tolerance; }

QString text(const char* message) { return QString::fromUtf8(message); }

QImage solid(float r, float g, float b, float a, int width, int height) {
    QImage image(width, height, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < height; ++y) {
        auto* p = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < width; ++x, p += 4) {
            p[0] = r;
            p[1] = g;
            p[2] = b;
            p[3] = a;
        }
    }
    return image;
}

const float* pixel(const QImage& image, int x, int y) {
    return reinterpret_cast<const float*>(image.constScanLine(y)) + x * 4;
}

float* pixel(QImage& image, int x, int y) { return reinterpret_cast<float*>(image.scanLine(y)) + x * 4; }

int indexOf(const char* effect, const char* parameter) {
    int index = 0;
    for (const EffectParameter& entry : EffectCatalog::instance().find(QString::fromLatin1(effect))->parameters()) {
        if (entry.id == QLatin1String(parameter)) {
            return index;
        }
        index += entry.floatCount();
    }
    require(false, QStringLiteral("%1 has no %2").arg(QLatin1String(effect), QLatin1String(parameter)));
    return -1;
}

using Values = std::vector<std::pair<const char*, float>>;

int add(EffectStack& stack, const char* id, const Values& values = {}) {
    EffectInstance instance = EffectStack::instanceOf(QString::fromLatin1(id));
    require(!instance.effectId.isEmpty(), QString::fromLatin1(id));
    for (const auto& [name, value] : values) {
        instance.values[static_cast<std::size_t>(indexOf(id, name))] = value;
    }
    return stack.instances()[static_cast<std::size_t>(stack.addUnconnected(std::move(instance)))].nodeId;
}

EffectContext contextOf(int width, int height, qint64 frame = 0) {
    EffectContext context{frame, 100};
    context.sourceFrame = frame;
    context.pictureSize = {width, height};
    context.pictureAspect = static_cast<float>(width) / static_cast<float>(height);
    return context;
}

QImage run(const EffectStack& stack, const QImage& picture, qint64 frame = 0) {
    bool complete = false;
    const EffectChain chain = stack.chain(contextOf(picture.width(), picture.height(), frame), &complete);
    require(stack.isConnected() && complete, text("The test graph is incomplete."));
    return chain.applyReference(picture);
}

// One generator / effect as the whole graph.
QImage alone(const char* id, const Values& values, const QImage& picture) {
    EffectStack stack;
    const int node = add(stack, id, values);
    if (EffectCatalog::instance().find(QString::fromLatin1(id))->hasPort(EffectPorts::Main)) {
        stack.connect(EffectStack::MediaIn, node);
    }
    stack.connect(node, EffectStack::MediaOut);
    return run(stack, picture);
}

// --- Expressions --------------------------------------------------------------

void testExpressions() {
    MathSymbols symbols = frameSymbols({48.0F, 2.0F, 1920.0F, 1080.0F});
    symbols.push_back({QStringLiteral("a"), 0.0F, 2});
    QString error;
    const auto program = MathCurve::compile(QStringLiteral("a*2 + frame/time - clamp(width, 0, height)"),
                                            symbols, &error);
    require(program.has_value(), error);
    const float variables[3] = {0.0F, 0.0F, 500.0F};
    check(near(MathCurve::evaluate(program->program().data(), variables, 3), 1000.0 + 24.0 - 1080.0),
          text("Variables, frame names and clamp."));
    check(!MathCurve::compile(QStringLiteral("nope + 1"), symbols, &error) && error.contains(QLatin1String("nope")),
          text("An unknown name is reported."));
    check(!MathCurve::compile(QStringLiteral("clamp(1, 2)"), symbols, &error), text("clamp needs three values."));
    check(MathCurve::usesTime(QStringLiteral("sin(Frame/3)")) && !MathCurve::usesTime(QStringLiteral("frames+x")),
          text("Only whole names make an expression time dependent."));
}

void testLinks() {
    EffectStack stack;
    const int mask = add(stack, "mask.transform", {{"offsetX", 3.0F}});
    const int shape = add(stack, "mask.rectangle");
    const int math = add(stack, "mask.math", {{"function", 0.0F}, {"normalize", 0.0F}, {"slope", 2.0F}, {"intercept", 1.0F}});
    stack.connect(shape, mask);
    stack.connect(mask, EffectStack::MediaOut);
    const int node = stack.indexOfNode(mask);
    const int offsetX = indexOf("mask.transform", "offsetX");
    check(!stack.isTimeDependent(), text("Nothing moves yet."));
    require(stack.setLink(node, {offsetX, QStringLiteral("value + frame*10"), math}), text("Link to a Math node."));
    check(stack.isTimeDependent(), text("A link with frame makes the graph time dependent."));
    const auto offsetAt = [&](qint64 frame) {
        return stack.valuesOf(stack.instances()[static_cast<std::size_t>(node)],
                              contextOf(100, 50, frame))[static_cast<std::size_t>(offsetX)];
    };
    // expression first, then f(v) = 2 v + 1.
    check(near(offsetAt(0), 7.0) && near(offsetAt(4), 87.0), text("expression, then the Math node's function"));
    stack.toggleKey(node, offsetX, 0);
    stack.editValue(node, offsetX, 13.0F, 10, true);
    check(near(offsetAt(5), 2.0 * (8.0 + 50.0) + 1.0), text("`value` is the keyframed value."));

    // Loops and wrong nodes are refused; deleting the node drops the link.
    check(!stack.setLink(node, {offsetX, {}, shape}), text("Only Math nodes can be linked."));
    check(!stack.setLink(stack.indexOfNode(math), {2, {}, math}), text("A Math node cannot drive itself."));
    check(EffectStack::fromJson(stack.toJson()) == stack, text("Links survive saving."));
    stack.remove(stack.indexOfNode(math));
    check(stack.instances()[static_cast<std::size_t>(stack.indexOfNode(mask))].links.isEmpty(),
          text("A link to a deleted node is gone."));
    // An invalid expression changes nothing.
    stack.setLink(stack.indexOfNode(mask), {offsetX, QStringLiteral("value +"), 0});
    check(near(stack.valuesOf(stack.instances()[static_cast<std::size_t>(stack.indexOfNode(mask))],
                              contextOf(100, 50, 0))[static_cast<std::size_t>(offsetX)], 3.0),
          text("An invalid expression leaves the value."));
}

// Every wire of the graph could be drawn by hand: right stream, no loop.
bool isSound(const EffectStack& stack) {
    std::vector<int> targets{EffectStack::MediaOut};
    for (const EffectInstance& node : stack.instances()) {
        targets.push_back(node.nodeId);
    }
    for (const int target : targets) {
        for (const EffectPort& port : stack.portsOf(target)) {
            const int source = stack.sourceOf(target, port.index);
            if (source != EffectStack::Unconnected && !stack.canConnect(source, target, port.index)) {
                return false;
            }
        }
    }
    return true;
}

// Deleting, moving and inserting nodes never makes a wire nobody could draw.
void testRewiring() {
    // The scene of a deleted Render 3D is no picture.
    EffectStack scene;
    const int mesh = add(scene, "scene3d.mesh");
    const int render = add(scene, "scene3d.render");
    const int blur = add(scene, "blur.gaussian");
    require(scene.connect(mesh, render) && scene.connect(render, blur) && scene.connect(blur, EffectStack::MediaOut) && isSound(scene),
            text("a scene, rendered and blurred"));
    EffectStack removed = scene;
    removed.remove(removed.indexOfNode(render));
    check(isSound(removed) && removed.sourceOf(blur) == EffectStack::Unconnected, text("A scene goes into a picture port."));
    removed = scene;
    removed.remove(removed.indexOfNode(blur));
    check(isSound(removed) && removed.sourceOf(EffectStack::MediaOut) == render, text("The picture before a deleted node goes on."));
    removed.remove(removed.indexOfNode(render));
    check(isSound(removed), text("A scene goes into Media Out."));

    // Nothing goes before a node that makes its picture from something else.
    EffectStack moved = scene;
    check(moved.moveAlongPath(moved.indexOfNode(blur), -1) == -1 && moved == scene, text("A blur is moved in front of a Render 3D."));

    // A side branch from the first node into the second would be a loop after the swap.
    EffectStack branched;
    const int first = add(branched, "blur.gaussian");
    const int key = add(branched, "color.blackWhite");
    const int merge = add(branched, "composite.merge");
    require(branched.connect(EffectStack::MediaIn, first) && branched.connect(first, merge) && branched.connect(first, key) &&
                branched.connect(key, merge, EffectPorts::Second) && branched.connect(merge, EffectStack::MediaOut) && isSound(branched),
            text("a merge fed twice by a blur"));
    EffectStack swapped = branched;
    swapped.moveAlongPath(swapped.indexOfNode(first), 1);
    check(isSound(swapped) && swapped.isConnected(), text("Moving a node on the path makes a loop."));
    EffectStack twice = branched;
    require(twice.connect(first, merge, EffectPorts::Second), text("both ports from one node"));
    twice.moveAlongPath(twice.indexOfNode(merge), -1);
    check(isSound(twice) && twice.isConnected(), text("Moving a node fed twice by the one before it makes a loop."));
}

void testKeyframes() {
    KeyframeTrack track;
    for (const auto& [frame, value] : {std::pair{0, 0.0F}, {10, 1.0F}, {20, 4.0F}, {30, 4.0F}}) {
        track.set({frame, value, KeyframeInterpolation::Bezier});
    }
    bool monotone = true;
    for (int frame = 1; frame <= 30; ++frame) {
        monotone = monotone && track.valueAt(frame) >= track.valueAt(frame - 1) - 1e-6F;
    }
    check(monotone && near(track.valueAt(10), 1.0) && near(track.valueAt(20), 4.0),
          text("Auto tangents pass the keys and never overshoot."));
    KeyframeTrack linear;
    linear.set({0, 0.0F, KeyframeInterpolation::Bezier, KeyframeTangents::Linear});
    linear.set({10, 5.0F, KeyframeInterpolation::Bezier, KeyframeTangents::Linear});
    check(near(linear.valueAt(3), 1.5), text("Linear tangents give a straight line."));
    KeyframeTrack flat;
    flat.set({0, 0.0F, KeyframeInterpolation::Bezier, KeyframeTangents::Flat});
    flat.set({10, 1.0F, KeyframeInterpolation::Bezier, KeyframeTangents::Flat});
    check(near(flat.valueAt(5), 0.5) && flat.valueAt(1) < 0.05F, text("Flat tangents ease in and out."));
    // Broken: the way in and the way out are independent.
    KeyframeTrack broken;
    broken.set({0, 0.0F, KeyframeInterpolation::Bezier, KeyframeTangents::Flat});
    broken.set({10, 1.0F, KeyframeInterpolation::Bezier, KeyframeTangents::Broken, 0.5F, -0.5F});
    broken.set({20, 1.0F, KeyframeInterpolation::Bezier, KeyframeTangents::Flat});
    check(near(broken.sample(10.01) - broken.sample(10.0), -0.005, 2e-4) &&
              near(broken.sample(10.0) - broken.sample(9.99), 0.005, 2e-4),
          text("Broken tangents keep both slopes."));
    check(KeyframeTrack::fromJson(broken.toJson()) == broken && KeyframeTrack::fromJson(track.toJson()) == track,
          text("Tangents survive saving."));
    KeyframeTrack faster = broken;
    faster.rescale({24, 1}, {48, 1});
    check(faster.keys()[1].frame == 20 && near(faster.keys()[1].inSlope, 0.25) &&
              near(faster.valueAt(10), broken.valueAt(5)),
          text("Another frame rate keeps the curve."));
}

// --- Masks ----------------------------------------------------------------------

void testBezierPath() {
    const QSize size(400, 200);
    BezierPath path = BezierPath::ellipse(0.5F, 0.5F, 0.25F, 0.5F); // a circle of 100 px
    const std::vector<BezierPath::Vertex> outline = path.flatten(0, size);
    float worst = 0.0F;
    for (const BezierPath::Vertex& v : outline) {
        worst = std::max(worst, std::abs(std::hypot((v[0] - 0.5F) * 400.0F, (v[1] - 0.5F) * 200.0F) - 100.0F));
    }
    check(worst < 0.1F, text("The outline follows the curve."));
    check(path.flatten(0, size * 8).size() > outline.size() && path.flatten(0, size / 8).size() < outline.size(),
          text("The subdivision adapts to the pixel size."));
    // Inserting a point keeps the curve; moving a handle turns the other one.
    const BezierPath::Vertex before = path.pointAt(0, 1, 0.75F);
    require(path.insertPoint(0, 1, 0.5F) == 2, text("Insert a point."));
    const BezierPath::Vertex after = path.pointAt(0, 2, 0.5F);
    check(near(before[0], after[0]) && near(before[1], after[1]), text("Splitting keeps the curve."));
    BezierPoint& p = path.shapes[0].points[0];
    const float length = std::hypot(p.inX * 400.0F, p.inY * 200.0F);
    path.setHandle(0, 0, true, 0.0F, 0.2F, size);
    check(near(p.inX, 0.0) && p.inY < 0.0F && near(std::hypot(p.inX * 400.0F, p.inY * 200.0F), length, 1e-2),
          text("A smooth point keeps its handles in line."));
    p.broken = true;
    path.setHandle(0, 0, true, 0.1F, 0.0F, size);
    check(near(p.inX, 0.0) && near(p.outX, 0.1), text("Broken handles move alone."));
    path.shapes[0].closed = false;
    path.shapes.push_back(BezierPath::ellipse().shapes.front());
    path.shapes.back().combine = ShapeCombine::Intersect;
    check(BezierPath::pointsFromJson(BezierPath::pointsToJson(path.shapes[0].points)) == path.shapes[0].points,
          text("Points survive saving."));
}

void testMasks() {
    // The feather of an ellipse is equally wide on the long and short axis.
    const auto widthAlong = [](const QImage& mask, bool horizontal) {
        double sum = 0.0;
        for (int i = 200; i < 400; ++i) {
            const float m = horizontal ? pixel(mask, i, 100)[3] : pixel(mask, 200, i / 2)[3];
            sum += m > 0.02F && m < 0.98F ? (horizontal ? 1.0 : 0.5) : 0.0;
        }
        return sum;
    };
    const QImage black = solid(0, 0, 0, 1, 400, 200);
    const Values flat{{"width", 0.8F}, {"height", 0.4F}, {"feather", 24.0F}};
    const QImage even = alone("mask.ellipse", flat, black);
    check(near(widthAlong(even, true), widthAlong(even, false), 2.0), text("True distance: an even feather."));
    Values approximate = flat;
    approximate.push_back({"distance", 0.0F});
    const QImage uneven = alone("mask.ellipse", approximate, black);
    check(widthAlong(uneven, true) > widthAlong(uneven, false) * 2.0, text("The old distance is uneven."));
    check(near(EffectKernels::ellipseDistance(160.0F, 0.0F, 150.0F, 20.0F), 10.0, 1e-2) &&
              near(EffectKernels::ellipseDistance(0.0F, 5.0F, 150.0F, 20.0F), -15.0, 1e-2),
          text("Distances on the axes are exact."));

    // Offset in pixels; what comes from outside is 0, not the edge value.
    EffectStack stack;
    const int full = add(stack, "mask.rectangle", {{"width", 2.0F}, {"height", 2.0F}, {"feather", 0.0F}});
    const int moved = add(stack, "mask.transform", {{"offsetX", 7.0F}, {"offsetY", -3.0F}});
    stack.connect(full, moved);
    stack.connect(moved, EffectStack::MediaOut);
    const QImage shifted = run(stack, solid(0, 0, 0, 1, 40, 20));
    check(near(pixel(shifted, 6, 5)[3], 0.0) && near(pixel(shifted, 7, 5)[3], 1.0) &&
              near(pixel(shifted, 20, 16)[3], 1.0) && near(pixel(shifted, 20, 17)[3], 0.0),
          text("The mask moves by whole pixels and is empty outside."));

    // Keyers.
    check(near(pixel(alone("mask.luma", {}, solid(0.2F, 0.2F, 0.2F, 1, 4, 4)), 1, 1)[3], 0.0) &&
              near(pixel(alone("mask.luma", {}, solid(5, 5, 5, 1, 4, 4)), 1, 1)[3], 1.0),
          text("Luma key: bright pixels, HDR included."));
    check(near(pixel(alone("mask.chroma", {}, solid(0.05F, 0.6F, 0.1F, 1, 4, 4)), 1, 1)[3], 0.0) &&
              near(pixel(alone("mask.chroma", {}, solid(0.0125F, 0.15F, 0.025F, 1, 4, 4)), 1, 1)[3], 0.0) &&
              near(pixel(alone("mask.chroma", {}, solid(0.8F, 0.5F, 0.4F, 1, 4, 4)), 1, 1)[3], 1.0),
          text("Chroma key: the key colour goes at any exposure, skin stays."));
}

// --- Merge and pixel math ----------------------------------------------------------

std::array<float, 4> merged(const Values& values, const std::array<float, 4>& a, const std::array<float, 4>& b) {
    EffectStack stack;
    const int foreground = add(stack, "composite.background", {{"opacity", a[3]}});
    std::vector<float> colour = stack.instances().front().values;
    std::copy(a.begin(), a.end(), colour.begin());
    stack.setValues(0, colour);
    const int merge = add(stack, "composite.merge", values);
    stack.connect(EffectStack::MediaIn, merge);
    stack.connect(foreground, merge, EffectPorts::Second);
    stack.connect(merge, EffectStack::MediaOut);
    const QImage result = run(stack, solid(b[0], b[1], b[2], b[3], 4, 4));
    const float* p = pixel(result, 1, 1);
    return {p[0], p[1], p[2], p[3]};
}

void testMerge() {
    const auto mode = [](MergeMode value) { return static_cast<float>(static_cast<int>(value)); };
    const std::array<float, 4> a{0.8F, 0.5F, 0.25F, 1.0F};
    const std::array<float, 4> b{0.25F, 0.5F, 0.5F, 1.0F};
    check(near(merged({{"mode", mode(MergeMode::Overlay)}}, a, b)[0], 2.0 * 0.25 * 0.8), text("Overlay"));
    check(near(merged({{"mode", mode(MergeMode::HardLight)}}, a, b)[0], 1.0 - 2.0 * 0.75 * 0.2), text("Hard Light"));
    check(near(merged({{"mode", mode(MergeMode::SoftLight)}}, a, b)[1], 0.5), text("Soft Light at 0.5 is neutral"));
    check(near(merged({{"mode", mode(MergeMode::Divide)}}, a, b)[0], 3.2), text("Divide is unbounded."));
    check(near(merged({{"mode", mode(MergeMode::Hypot)}}, a, b)[0], std::hypot(0.8, 0.25)), text("Hypot"));
    check(near(merged({{"mode", mode(MergeMode::Add)}}, {1, 1, 1, 1}, {4, 4, 4, 1})[0], 5.0), text("Add is unbounded."));
    const auto stencil = merged({{"mode", mode(MergeMode::Stencil)}}, {1, 1, 1, 0.25F}, b);
    const auto mask = merged({{"mode", mode(MergeMode::Mask)}}, {1, 1, 1, 0.25F}, b);
    check(near(stencil[3], 0.75) && near(stencil[0], 0.25) && near(mask[3], 0.25) && near(mask[0], 0.25),
          text("Mask and Stencil keep B's colour and split its alpha."));
    const auto channels = merged({{"channelR", 0.0F}, {"channelA", 0.0F}}, a, b);
    check(near(channels[0], 0.25) && near(channels[1], 0.5) && near(channels[2], 0.25),
          text("Channels switched off keep the background."));
    // Straight maths: adding two half transparent layers adds their colours.
    const auto straight = merged({{"mode", mode(MergeMode::Add)}, {"colorMath", 1.0F}}, {0.4F, 0, 0, 0.5F}, {0.2F, 0, 0, 1});
    const auto premultiplied = merged({{"mode", mode(MergeMode::Add)}}, {0.4F, 0, 0, 0.5F}, {0.2F, 0, 0, 1});
    check(near(straight[0], 0.1 + 0.5 * 0.6) && near(premultiplied[0], 0.4), text("Colour math premultiplied / straight"));
    // Colour under alpha 0.
    check(near(merged({}, {0, 0, 0, 0}, {0.7F, 0.6F, 0.5F, 0})[0], 0.7) &&
              near(merged({{"transparentRgb", 0.0F}}, {0, 0, 0, 0}, {0.7F, 0.6F, 0.5F, 0})[0], 0.0),
          text("RGB under alpha 0 is kept unless asked otherwise."));
    // Projects saved before these options existed keep their look.
    EffectStack old;
    const int merge = add(old, "composite.merge");
    old.setValues(old.indexOfNode(merge), {0.0F, 1.0F});
    const std::vector<float> values = old.instances().front().valuesAt(0);
    check(near(values[MergeValues::TransparentRgb], 0.0) && near(values[MergeValues::ChannelR], 1.0) &&
              near(values[MergeValues::ScaleX], 1.0),
          text("A short value list means the old behaviour."));
}

// Nodes with any number of pictures: what is wired is what is seen.
void testLists() {
    const QImage clip = solid(0, 0, 0, 1, 32, 32);
    const auto fill = [](EffectStack& stack, float r, float g, float b, float a) {
        const int id = add(stack, "composite.background", {{"opacity", a}});
        std::vector<float> values = stack.instances().back().values;
        values[0] = r;
        values[1] = g;
        values[2] = b;
        stack.setValues(stack.indexOfNode(id), values);
        return id;
    };
    const auto drop = [](EffectStack& stack, int source, int target) { // like a cable let go on the node
        const int port = stack.bestPort(source, target);
        require(port >= 0 && stack.connect(source, target, port), text("A picture finds a port."));
        return port;
    };
    // Merge: the third and fourth picture go on top, none replaces the background.
    EffectStack stack;
    const int merge = add(stack, "composite.merge", {{"mode", static_cast<float>(MergeMode::Add)}});
    const std::size_t plain = stack.portsOf(merge).size();
    drop(stack, EffectStack::MediaIn, merge);
    std::vector<int> fills;
    for (int i = 0; i < 40; ++i) {
        fills.push_back(fill(stack, 0.01F * static_cast<float>(i + 1), 0, 0, 1));
        check(drop(stack, fills.back(), merge) == (i == 0 ? EffectPorts::Second : EffectPorts::Count + i - 1), text("The next foreground"));
    }
    check(stack.portsOf(merge).size() == plain + 40 && stack.sourceOf(merge, EffectPorts::Main) == EffectStack::MediaIn,
          text("40 foregrounds and an open one, the background stays."));
    require(stack.connect(merge, EffectStack::MediaOut), text("Out"));
    check(near(pixel(run(stack, clip), 5, 5)[0], 8.2, 1e-3), text("All 40 are added: %1").arg(pixel(run(stack, clip), 5, 5)[0]));
    const EffectStack loaded = EffectStack::fromJson(stack.toJson());
    check(loaded == stack, text("A project keeps them."));
    stack.disconnect(merge, EffectPorts::Second);
    check(near(pixel(run(stack, clip), 5, 5)[0], 8.19, 1e-3), text("Without the first one the others stay."));
    for (int i = 1; i < 40; ++i) {
        stack.disconnect(merge, EffectPorts::Count + i - 1);
    }
    check(stack.portsOf(merge).size() == plain && !stack.isConnected(), text("Without any foreground it is open."));

    // Switch and Dissolve.
    for (const char* id : {"composite.switch", "composite.dissolve"}) {
        EffectStack choice;
        const int node = add(choice, id);
        drop(choice, fill(choice, 1, 0, 0, 1), node);
        drop(choice, fill(choice, 0, 1, 0, 0.5F), node);
        drop(choice, fill(choice, 0, 0, 1, 1), node);
        choice.connect(node, EffectStack::MediaOut);
        const auto at = [&](float which) {
            choice.setValues(choice.indexOfNode(node), {which});
            const QImage picture = run(choice, clip);
            const float* p = pixel(picture, 5, 5);
            return std::array<float, 4>{p[0], p[1], p[2], p[3]};
        };
        const bool blends = QLatin1String(id) == QLatin1String("composite.dissolve");
        check(at(1)[0] == 1.0F && at(3)[2] == 1.0F && near(at(2)[3], 0.5) && at(9)[3] == 0.0F, text("%1: whole numbers").arg(QLatin1String(id)));
        const auto half = at(1.5F);
        check(blends ? near(half[3], 0.75) && near(half[0] * half[3], 0.5) && near(half[1] * half[3], 0.25) : near(half[3], 0.5),
              text("%1 between two: %2 %3 %4 %5").arg(QLatin1String(id)).arg(half[0]).arg(half[1]).arg(half[2]).arg(half[3]));
    }

    // Contact Sheet: 2 x 2 with a gap, the fourth cell stays free.
    EffectStack sheet;
    const int node = add(sheet, "composite.contactsheet", {{"gap", 0.25F}});
    for (const auto& colour : {std::array<float, 3>{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}) {
        drop(sheet, fill(sheet, colour[0], colour[1], colour[2], 1), node);
    }
    sheet.connect(node, EffectStack::MediaOut);
    const QImage cells = run(sheet, clip);
    check(near(pixel(cells, 8, 8)[0], 1) && near(pixel(cells, 24, 8)[1], 1) && near(pixel(cells, 8, 24)[2], 1) && pixel(cells, 24, 24)[3] == 0.0F && pixel(cells, 0, 0)[3] == 0.0F,
          text("Row by row, with gaps"));
}

void testPixelMath() {
    EffectStack stack;
    const int math = add(stack, "composite.math", {{"operation", 1.0F}});
    const int other = add(stack, "composite.background");
    stack.setValues(stack.indexOfNode(other), {1.0F, 0.25F, 0.0F, 1.0F});
    stack.connect(EffectStack::MediaIn, math);
    stack.connect(math, EffectStack::MediaOut);
    const QImage picture = solid(0.5F, 2.0F, 0.1F, 0.6F, 8, 8);
    check(near(pixel(run(stack, picture), 2, 2)[1], 2.0), text("An open B is 0."));
    stack.connect(other, math, EffectPorts::Second);
    const QImage difference = run(stack, picture);
    check(near(pixel(difference, 2, 2)[0], -0.5) && near(pixel(difference, 2, 2)[1], 1.75) &&
              near(pixel(difference, 2, 2)[3], 0.6),
          text("A - B is unbounded, alpha stays A's."));
    std::vector<float> custom = stack.instances()[static_cast<std::size_t>(stack.indexOfNode(math))].values;
    custom[0] = 8.0F;
    stack.setValues(stack.indexOfNode(math), custom);
    stack.setText(stack.indexOfNode(math), QStringLiteral("ar*bg + x + frame"));
    check(near(pixel(run(stack, picture, 5), 2, 2)[2], 0.5 * 0.25 + 2.5 / 8.0 + 5.0) && stack.isTimeDependent(),
          text("Custom formula with other channels, position and frame."));
    // An invalid formula leaves A instead of a broken picture.
    stack.setText(stack.indexOfNode(math), QStringLiteral("a +* b"));
    bool complete = true;
    const QImage broken = stack.chain(contextOf(8, 8), &complete).applyReference(picture);
    check(!complete && near(pixel(broken, 2, 2)[1], 2.0), text("An invalid formula passes A on."));
}

// --- Glow -------------------------------------------------------------------------

void testGlow() {
    // The Math node shapes the falloff: level weights follow f(t).
    GlowSettings settings;
    settings.radius = 100.0F;
    settings.falloff = 3.0F;
    const std::vector<float> steep = GlowBuilder::levelWeights(settings);
    settings.falloffCurve = MathCurve::make(MathFunction::Linear, {0.0F, 1.0F, 0.0F}, {}, false)->program();
    const std::vector<float> constant = GlowBuilder::levelWeights(settings);
    check(near(std::accumulate(steep.begin(), steep.end(), 0.0), 1.0) && steep.front() > steep.back() * 5.0F,
          text("Exponential falloff: most light near the source."));
    check(near(constant.front(), constant.back()) && near(constant.front() * static_cast<double>(constant.size()), 1.0),
          text("A constant curve weighs every level the same."));
    // Continuous in the radius: a new level enters with weight 0.
    settings.falloffCurve.clear();
    settings.radius = 1.8F * 16.0F;
    const std::vector<float> four = GlowBuilder::levelWeights(settings);
    settings.radius *= 1.001F;
    const std::vector<float> five = GlowBuilder::levelWeights(settings);
    check(five.size() == four.size() + 1 && five.back() < 1e-3F && near(four.front(), five.front(), 1e-3),
          text("Levels fade in with the radius."));

    // A lamp in the middle of the picture.
    QImage lamp = solid(0, 0, 0, 1, 129, 129);
    for (int y = 62; y < 67; ++y) {
        for (int x = 62; x < 67; ++x) {
            pixel(lamp, x, y)[0] = pixel(lamp, x, y)[1] = pixel(lamp, x, y)[2] = 50.0F;
        }
    }
    const QImage glow = alone("stylize.glow", {{"radius", 40.0F}}, lamp);
    const float at10 = pixel(glow, 74, 64)[0];
    const float at30 = pixel(glow, 94, 64)[0];
    // 5 %: the ripple of a halving pyramid, depending on the pixel phase.
    check(at10 > at30 && at30 > 0.0F && near(at10, pixel(glow, 54, 64)[0], at10 * 0.05) &&
              near(at10, pixel(glow, 64, 74)[0], at10 * 0.05),
          text("The pyramid spreads evenly to all sides."));
    // No drift: the centre of gravity of the light stays on the lamp.
    double total = 0.0;
    double momentX = 0.0;
    double momentY = 0.0;
    for (int y = 0; y < 129; ++y) {
        for (int x = 0; x < 129; ++x) {
            total += pixel(glow, x, y)[0];
            momentX += pixel(glow, x, y)[0] * x;
            momentY += pixel(glow, x, y)[0] * y;
        }
    }
    check(near(momentX / total, 64.0, 0.02) && near(momentY / total, 64.0, 0.02),
          QStringLiteral("The glow is centred on its source (%1, %2).").arg(momentX / total).arg(momentY / total));
    const QImage wide = alone("stylize.glow", {{"radius", 40.0F}, {"aspect", 4.0F}}, lamp);
    check(pixel(wide, 94, 64)[0] > pixel(wide, 64, 94)[0] * 3.0F, text("Anamorphic: wider than tall."));
    const QImage fringe = alone("stylize.glow", {{"radius", 40.0F}, {"aberration", 0.1F}}, lamp);
    check(near(pixel(fringe, 64, 64)[1], pixel(glow, 64, 64)[1], 0.05), text("Aberration keeps green."));
    QImage even(128, 128, QImage::Format_RGBA32FPx4_Premultiplied);
    even.fill(Qt::white);
    const QImage edges = alone("stylize.aberration", {{"amount", 0.02F}}, even);
    check(near(pixel(edges, 0, 64)[2], 1.0, 0.01) && near(pixel(edges, 127, 127)[2], 1.0, 0.01), text("Aberration leaves no coloured rim at the frame."));
    // A lamp near the end of what a half float holds, two stops up: still bright, never infinite or empty.
    const QImage blinding = alone("color.correction", {{"exposure", 2.0F}}, solid(60000.0F, 60000.0F, 60000.0F, 1, 32, 32));
    check(std::isfinite(pixel(blinding, 16, 16)[0]) && pixel(blinding, 16, 16)[0] >= 60000.0F, text("Overflow stays a number."));

    // The Math curve in the graph: f = 0 below the end of the knee.
    EffectStack stack;
    const int node = add(stack, "stylize.glow", {{"threshold", 1.0F}, {"softness", 1.0F}, {"curveTarget", 1.0F}});
    const int math = add(stack, "mask.math", {{"function", 0.0F}, {"normalize", 0.0F}, {"slope", 0.0F}});
    stack.connect(EffectStack::MediaIn, node);
    stack.connect(node, EffectStack::MediaOut);
    const QImage grey = solid(0.9F, 0.9F, 0.9F, 1, 32, 32);
    const float without = pixel(run(stack, grey), 16, 16)[0];
    require(stack.bestPort(math, node) == EffectPorts::Second && stack.connect(math, node, EffectPorts::Second),
            text("A Math node snaps into the glow's Falloff port."));
    check(without > 0.95F && near(pixel(run(stack, grey), 16, 16)[0], 0.9),
          text("The Math node replaces the threshold knee."));

    // Threshold measure: pure blue is bright as a channel, dark as luminance.
    const QImage blue = solid(0, 0, 2.0F, 1, 16, 16);
    check(pixel(alone("stylize.glow", {{"measure", 0.0F}}, blue), 8, 8)[2] > 2.5F &&
              near(pixel(alone("stylize.glow", {{"measure", 1.0F}}, blue), 8, 8)[2], 2.0),
          text("Threshold on the brightest channel or on luminance."));
}

// --- Canvas and history -----------------------------------------------------------

void testCanvas() {
    // A 40 x 10 picture on a 40 x 40 canvas; a mask over the full canvas.
    FrameComposition composition;
    composition.canvas = {40, 40};
    composition.effectsOnCanvas = true;
    EffectStack stack;
    const int merge = add(stack, "composite.merge");
    const int fill = add(stack, "composite.background");
    const int mask = add(stack, "mask.rectangle", {{"width", 0.5F}, {"height", 1.0F}, {"feather", 0.0F}});
    stack.setValues(stack.indexOfNode(fill), {1.0F, 0.0F, 0.0F, 1.0F});
    stack.connect(EffectStack::MediaIn, merge);
    stack.connect(fill, merge, EffectPorts::Second);
    stack.connect(mask, merge, EffectPorts::Mask);
    stack.connect(merge, EffectStack::MediaOut);
    composition.primary.effects = stack.chain(contextOf(40, 40));
    const QImage picture = solid(0, 1, 0, 1, 40, 10);
    const QImage result = composition.composeReference(picture);
    check(result.size() == QSize(40, 40) && near(pixel(result, 20, 2)[3], 1.0) && near(pixel(result, 2, 2)[3], 0.0) &&
              near(pixel(result, 2, 20)[1], 1.0),
          text("With effects on the canvas a mask reaches the letterbox."));
    composition.effectsOnCanvas = false;
    check(composition.composeReference(picture).size() == picture.size(), text("Without it the clip keeps its size."));
    // Parameters in px follow the picture size.
    EffectContext half = contextOf(40, 40);
    half.pixelScale = 0.5F;
    EffectStack blur;
    blur.append(QStringLiteral("blur.gaussian"));
    blur.setValues(0, {20.0F});
    check(near(blur.chain(half).passes().front().parameters[1], 10.0), text("20 px are 10 px at half the size."));
}

// What the Edit menu calls an edit (undo itself: timeline_history_tests).
void testEditNames() {
    EffectStack shown;
    int blur = 0;
    const auto edit = [&](const char* name, const auto& change) {
        EffectStack next = shown;
        change(next);
        const QString got = graphEditName(shown, next);
        check(got == QLatin1String(name), QStringLiteral("%1 (got \"%2\")").arg(QLatin1String(name), got));
        shown = next;
    };
    edit("Add Node", [&](EffectStack& s) { blur = add(s, "blur.gaussian"); });
    edit("Connect", [&](EffectStack& s) { s.connect(EffectStack::MediaIn, blur); });
    edit("Reconnect", [&](EffectStack& s) { s.connect(blur, EffectStack::MediaOut); });
    edit("Move Node", [&](EffectStack& s) { s.setPosition(0, 5, 5); });
    edit("Disconnect", [&](EffectStack& s) { s.disconnect(EffectStack::MediaOut); });
    edit("Delete Node", [&](EffectStack& s) { s.remove(0); });
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication application(argc, argv);
    testExpressions();
    testLinks();
    testRewiring();
    testKeyframes();
    testBezierPath();
    testMasks();
    testMerge();
    testLists();
    testPixelMath();
    testGlow();
    testCanvas();
    testEditNames();
    return fxtest::finish("node_tools_tests");
}
