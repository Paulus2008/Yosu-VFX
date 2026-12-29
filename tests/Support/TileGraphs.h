#pragma once

// Compositions whose kernels read far and near, for the tests of the tiled
// evaluation (CompositionPlan).

#include "GraphBuild.h"
#include "KeyingGraph.h"

#include "backend/Effects/Composition/FrameComposition.h"
#include "backend/Effects/Warp/WarpProgram.h"

#include <QSize>
#include <QString>

#include <memory>
#include <vector>

struct TileGraph {
    QString name;
    FrameComposition composition;
};

// `nodes` nodes: a line of blurs, glows and per-pixel effects, then merges that
// take the pictures of the line back in reverse order, so all of them are
// held at the same time.
inline FrameComposition branchedGraph(int nodes, const QSize& size) {
    using fxtest::add;
    using fxtest::wire;
    EffectStack stack;
    std::vector<int> line{EffectStack::MediaIn};
    const int merges = nodes / 2 - 1;
    for (int i = 0; i < nodes - merges; ++i) {
        const float radius = 8.0F + static_cast<float>(i);
        const int node = i % 4 == 0   ? add(stack, "blur.gaussian", {{"radius", radius}})
                         : i % 4 == 1 ? add(stack, "stylize.vignette")
                         : i % 4 == 2 ? add(stack, "stylize.glow", {{"radius", 40.0F}})
                                      : add(stack, "stylize.filmGrain");
        wire(stack, line.back(), node);
        line.push_back(node);
    }
    int current = line.back();
    for (int i = 0; i < merges; ++i) {
        const int merge = add(stack, "composite.merge", {{"mix", 0.5F}});
        wire(stack, current, merge);
        wire(stack, line[line.size() - 2 - static_cast<std::size_t>(i)], merge, EffectPorts::Second);
        current = merge;
    }
    wire(stack, current, EffectStack::MediaOut);
    FrameComposition composition;
    composition.primary.effects = fxtest::chainOf(stack, size);
    return composition;
}

inline std::vector<TileGraph> tileGraphs(const QSize& size) {
    using fxtest::add;
    using fxtest::chainOf;
    using fxtest::wire;
    std::vector<TileGraph> graphs;
    const auto chain = [&graphs](const char* name, const EffectChain& effects) {
        TileGraph graph{QString::fromLatin1(name), {}};
        graph.composition.primary.effects = effects;
        graphs.push_back(graph);
    };
    const auto node = [&](const char* name, const char* id,
                          const std::vector<std::pair<const char*, float>>& values = {}) {
        EffectStack stack;
        const int effect = add(stack, id, values);
        wire(stack, EffectStack::MediaIn, effect);
        wire(stack, effect, EffectStack::MediaOut);
        chain(name, chainOf(stack, size));
    };
    node("small blur", "blur.gaussian", {{"radius", 5.0F}});
    node("wide blur", "blur.gaussian", {{"radius", 90.0F}});
    node("glow", "stylize.glow", {{"radius", 60.0F}, {"threshold", 0.2F}, {"aberration", 0.02F}});
    node("moved mask", "mask.luma", {{"offset", 37.0F}, {"edgeSoftness", 12.0F}});
    chain("full key", chainOf(fxtest::fullKey(), size));
    graphs.push_back({QStringLiteral("20 nodes"), branchedGraph(20, size)});

    const double slope = 0.3;
    EffectChain moved;
    moved.appendGaussian(4.0F);
    moved.appendTransform(MotionMatrix::scaling(0.6, 0.8), 0, 1);
    moved.appendGaussian(3.0F);
    moved.appendTransform(MotionMatrix::scaling(1.7, 1.3), 2, 0);
    moved.appendSampling({1.0, 0.1, 0.02, -0.1, 1.0, 0.0, slope, 0.1, 1.0}, 1, 0);
    chain("transforms", moved);
    EffectChain lens;
    lens.appendGaussian(3.0F);
    lens.appendLensDistortion({0.1F, 0.01F, 0.0F, 0.0F}, 0.6F, 0.4F, 1.1F, 1);
    chain("lens distortion", lens);
    WarpMesh mesh = WarpMesh::regular(6, 5);
    const WarpMesh still = mesh;
    mesh.points[13].x += 0.09F;
    mesh.points[14].y -= 0.07F;
    EffectChain bent;
    bent.appendGaussian(3.0F);
    bent.append({EffectKernel::GridWarp, GridProgram::build(still, mesh, {})});
    bent.appendGaussian(3.0F);
    chain("grid warp", bent);
    // Far away at one end (a coarse level), blurred along a movement.
    EffectStack pinned;
    const int pin = add(pinned, "transform.cornerpin",
                        {{"to0X", 0.1F}, {"to0Y", 0.05F}, {"to1X", 0.7F}, {"to1Y", 0.45F}, {"to2X", 0.7F}, {"to2Y", 0.48F},
                         {"to3X", 0.2F}, {"to3Y", 0.95F}, {"motionBlur", 1.0F}, {"shutter", 360.0F}});
    pinned.toggleKey(0, 0, 0);
    pinned.editValue(0, 0, 0.6F, 48, true);
    wire(pinned, EffectStack::MediaIn, pin);
    wire(pinned, pin, EffectStack::MediaOut);
    chain("corner pin", chainOf(pinned, size));
    // The picture blurred by its own blue as the depth.
    EffectStack focus;
    EffectInstance defocus = EffectStack::instanceOf(QStringLiteral("blur.zdefocus"));
    defocus.text = QStringLiteral("rgba.B");
    const int blur = focus.instances()[static_cast<std::size_t>(focus.addUnconnected(std::move(defocus)))].nodeId;
    focus.editValue(0, 3, 0.4F, 0, false); // focal plane
    wire(focus, EffectStack::MediaIn, blur);
    wire(focus, blur, EffectStack::MediaOut);
    chain("depth of field", chainOf(focus, size));
    // Strokes that paint and clone, and a shape with a long shutter.
    RotoDocument strokes;
    for (int i = 0; i < 12; ++i) {
        RotoStroke stroke;
        stroke.tool = i % 3 == 0 ? RotoStroke::Tool::Clone : RotoStroke::Tool::Paint;
        const float at = 0.05F + 0.075F * static_cast<float>(i);
        stroke.points = {{at, 0.1F}, {1.0F - at, 0.5F}, {at, 0.9F}};
        stroke.size = 0.02F + 0.01F * static_cast<float>(i);
        stroke.hardness = 0.4F;
        stroke.colour = {2.0F, at, 0.1F};
        stroke.offsetX = 0.06F;
        stroke.offsetY = -0.04F;
        strokes.strokes.push_back(std::move(stroke));
    }
    EffectStack painted;
    const int paint = add(painted, "composite.rotopaint");
    painted.setRoto(painted.indexOfNode(paint), std::make_shared<const RotoDocument>(std::move(strokes)));
    wire(painted, EffectStack::MediaIn, paint);
    wire(painted, paint, EffectStack::MediaOut);
    chain("paint", chainOf(painted, size));
    RotoDocument moving;
    moving.shapes.emplace_back(BezierPath::ellipse(0.4F, 0.5F, 0.2F, 0.3F).shapes[0]);
    moving.shapes[0].toggleKey(0);
    moving.shapes[0].set(BezierPath::ellipse(0.6F, 0.45F, 0.25F, 0.3F).shapes[0].points, 10, RotoShape::Edit::Key);
    EffectStack cut;
    const int roto = add(cut, "mask.bezier", {{"motionBlur", 1.0F}, {"feather", 6.0F}});
    cut.setRoto(cut.indexOfNode(roto), std::make_shared<const RotoDocument>(std::move(moving)));
    wire(cut, roto, EffectStack::MediaOut);
    chain("roto", chainOf(cut, size));
    EffectChain routed;
    routed.append({EffectKernel::Push, {}});
    routed.appendGaussian(9.0F);
    routed.append({EffectKernel::Shuffle, {4.0F, 0.0F, 9.0F, 3.0F}});
    chain("shuffle", routed);
    EffectChain media;
    media.appendGaussian(3.0F);
    media.append({EffectKernel::Push, {}});
    media.appendMedia({QStringLiteral("a"), 0}, MediaFit::Fill);
    media.appendTransform(MotionMatrix::scaling(0.4, 0.5), 0, 1);
    media.append({EffectKernel::Merge, {0.0F, 1.0F}});
    media.append({EffectKernel::Push, {}});
    media.appendMedia({QStringLiteral("a"), 0}, MediaFit::Fit);
    media.append({EffectKernel::Merge, {2.0F, 0.5F}});
    chain("media", media);

    EffectChain soft;
    soft.appendGaussian(4.0F);
    for (const TransitionKind kind : transitionKinds) {
        for (const float turn : {0.0F, 35.0F}) {
            TileGraph graph{QStringLiteral("transition %1 at %2").arg(static_cast<int>(kind)).arg(turn), {}};
            FrameComposition& composition = graph.composition;
            composition.primary.effects = soft;
            composition.secondary.effects = soft;
            composition.timeline = soft;
            composition.hasSecondary = true;
            composition.secondaryIncoming = turn > 0.0F;
            composition.secondaryWeight = 0.35F;
            composition.transition = TransitionStyle(kind, {turn, 9.0F, 4.0F, {3.0F, 1.0F, 0.2F}, 0.5F});
            composition.transitionStep = 0.08F;
            composition.canvas = size;
            composition.effectsOnCanvas = turn > 0.0F;
            graphs.push_back(graph);
        }
    }
    return graphs;
}
