// The node graph's newer kernels on the GPU against their CPU reference:
// glow pyramid, merge options, Bézier masks, keyers, choker, pixel math,
// mask transform, media under a Transform, stored pictures (fan-out),
// masks before an effect, effects on the canvas and the mask cache.
//
// Exits with 0 and a "skipped" note when no Vulkan device is available.

#include "Support/GpuCheck.h"
#include "Support/GraphBuild.h"

#include "backend/Effects/Kernels/GlowBuilder.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/RenderCore/Device/VulkanContext.h"

#include <QGuiApplication>

#include <algorithm>
#include <cmath>
#include <cstdio>

using fxtest::add;
using fxtest::chainOf;
using fxtest::check;
using fxtest::contextOf;
using fxtest::GpuCheck;
using fxtest::require;
using fxtest::wire;

namespace {

// HDR highlights, negative values, alpha 0..1 and an odd size (pyramid).
QImage testPicture(int width, int height, float phase = 0.0F) {
    QImage image(width, height, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < height; ++y) {
        auto* p = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < width; ++x, p += 4) {
            const float u = static_cast<float>(x) / static_cast<float>(width);
            const float v = static_cast<float>(y) / static_cast<float>(height);
            p[0] = 0.6F + 0.7F * std::sin(9.0F * u + phase);
            p[1] = v;
            p[2] = u * v;
            p[3] = std::clamp(1.4F - 1.6F * u * v, 0.0F, 1.0F);
            if (x > width / 2 && x < width / 2 + 4 && y > height / 3 && y < height / 3 + 4) {
                p[0] = 12.0F;
                p[1] = 6.0F;
                p[2] = 2.0F;
                p[3] = 1.0F;
            }
        }
    }
    return image;
}

void testGlow(GpuCheck& gpu) {
    // Pass by pass, so a failure names the kernel.
    EffectChain steps;
    steps.append({EffectKernel::Push, {}});
    steps.append({EffectKernel::GlowDown, {}});
    steps.append({EffectKernel::GlowUp, {0.0F, 1.0F}});
    gpu.compare("glow down + up", steps);
    EffectChain two;
    for (int i = 0; i < 2; ++i) {
        two.append({EffectKernel::Push, {}});
        two.append({EffectKernel::GlowDown, {}});
    }
    two.append({EffectKernel::GlowUp, {0.4F, 0.6F}});
    two.append({EffectKernel::GlowUp, {0.0F, 1.0F}});
    gpu.compare("glow two levels", two);

    GlowSettings glow;
    glow.radius = 40.0F;
    glow.aspect = 3.0F;
    glow.aberration = 0.03F;
    glow.measure = GlowSettings::Measure::AcesCg;
    QString error;
    const auto curve = MathCurve::make(MathFunction::Custom, {2.0F, 0.0F, 0.0F}, QStringLiteral("x^a"),
                                       false, &error);
    require(curve.has_value(), error);
    glow.falloffCurve = curve->program();
    glow.kneeCurve = curve->program();
    EffectChain full;
    require(GlowBuilder::append(&full, glow), QStringLiteral("The glow passes were rejected."));
    gpu.compare("glow, all options", full);
    glow.spread = GlowSettings::Spread::Single;
    EffectChain single;
    require(GlowBuilder::append(&single, glow), QStringLiteral("The glow passes were rejected."));
    gpu.compare("glow, single, black border", single);
}

// A node of `id` with some values by parameter id (else defaults).
void testMerge(GpuCheck& gpu) {
    for (int mode = 0; mode < MergeModeCount; ++mode) {
        EffectStack stack;
        const int foreground = add(stack, "transform.transform", {{"rotation", 20.0F}, {"scaleX", 0.7F}});
        const int merge = add(stack, "composite.merge",
                              {{"mode", static_cast<float>(mode)}, {"mix", 0.8F}, {"translateX", 0.2F},
                               {"rotation", -35.0F}, {"scaleY", 1.4F}, {"channelG", 0.0F},
                               {"colorMath", static_cast<float>(mode % 2)}});
        wire(stack, EffectStack::MediaIn, foreground);
        wire(stack, EffectStack::MediaIn, merge);
        wire(stack, foreground, merge, EffectPorts::Second);
        wire(stack, merge, EffectStack::MediaOut);
        const EffectChain chain = chainOf(stack, gpu.picture().size());
        gpu.compare(qPrintable(QStringLiteral("merge mode %1").arg(mode)), chain);
        check(std::count_if(chain.passes().begin(), chain.passes().end(),
                            [](const EffectPass& pass) { return pass.kernel == EffectKernel::Transform; }) == 1,
              QStringLiteral("The merge's transform joins the one before it."));
    }
}

void testMasks(GpuCheck& gpu) {
    const QSize size = gpu.picture().size();
    BezierPath path = BezierPath::ellipse(0.4F, 0.5F, 0.35F, 0.3F);
    path.shapes.push_back(BezierPath::ellipse(0.5F, 0.5F, 0.1F, 0.1F).shapes.front());
    path.shapes.back().combine = ShapeCombine::Subtract;
    path.shapes.push_back({{{0.1F, 0.9F, 0, 0, 0.2F, -0.8F}, {0.9F, 0.8F, -0.1F, -0.5F, 0, 0}}, false,
                           ShapeCombine::Add});
    EffectStack bezier;
    const int mask = add(bezier, "mask.bezier", {{"feather", 0.0F}, {"strokeWidth", 5.0F}});
    bezier.setRoto(bezier.indexOfNode(mask), std::make_shared<const RotoDocument>(RotoDocument::ofPath(path)));
    wire(bezier, mask, EffectStack::MediaOut);
    gpu.compare("bezier mask", chainOf(bezier, size));

    // Ellipse -> moved, turned -> choked and softened: one chain of masks.
    EffectStack moved;
    const int ellipse = add(moved, "mask.ellipse", {{"width", 0.7F}, {"height", 0.2F}, {"rotation", 30.0F}});
    const int transform = add(moved, "mask.transform",
                              {{"offsetX", 11.0F}, {"offsetY", -4.5F}, {"shareX", 0.1F}, {"rotation", 15.0F}});
    const int choker = add(moved, "mask.choker", {{"amount", 3.4F}, {"softness", 4.0F}});
    wire(moved, ellipse, transform);
    wire(moved, transform, choker);
    wire(moved, choker, EffectStack::MediaOut);
    gpu.compare("ellipse, moved, choked", chainOf(moved, size));
    for (const char* id : {"mask.luma", "mask.chroma"}) {
        EffectStack key;
        wire(key, EffectStack::MediaIn, add(key, id));
        wire(key, key.instances().front().nodeId, EffectStack::MediaOut);
        gpu.compare(id, chainOf(key, size));
    }
}

void testGraph(GpuCheck& gpu) {
    const QSize size = gpu.picture().size();
    // One blurred picture feeds both inputs of the math node and its mask.
    EffectStack shared;
    const int blur = add(shared, "blur.gaussian", {{"radius", 6.0F}});
    const int math = add(shared, "composite.math", {{"operation", 8.0F}, {"channelA", 1.0F}, {"k1", 1.7F}});
    shared.setText(shared.indexOfNode(math), QStringLiteral("max(a*k1 - b*x, y) + sin(frame) * br - ag/2"));
    wire(shared, EffectStack::MediaIn, blur);
    wire(shared, blur, math);
    wire(shared, blur, math, EffectPorts::Second);
    wire(shared, blur, math, EffectPorts::Mask);
    wire(shared, math, EffectStack::MediaOut);
    const EffectChain chain = chainOf(shared, size);
    const auto count = [&chain](EffectKernel kernel) {
        return std::count_if(chain.passes().begin(), chain.passes().end(),
                             [kernel](const EffectPass& pass) { return pass.kernel == kernel; });
    };
    check(count(EffectKernel::BlurHorizontal) == 1 && count(EffectKernel::Store) == 1 &&
              count(EffectKernel::Load) == 2,
          QStringLiteral("A node feeding three inputs is computed once."));
    gpu.compare("pixel math, shared input", chain);

    // The mask before the effect.
    for (const char* id : {"blur.gaussian", "stylize.glow"}) {
        EffectStack before;
        const int effect = add(before, id, {{"radius", 12.0F}, {"maskStage", 1.0F}});
        const int mask = add(before, "mask.rectangle", {{"width", 0.4F}});
        wire(before, EffectStack::MediaIn, effect);
        wire(before, mask, effect, EffectPorts::Mask);
        wire(before, effect, EffectStack::MediaOut);
        gpu.compare(qPrintable(QStringLiteral("mask before %1").arg(QLatin1String(id))),
                    chainOf(before, size));
    }

    // Media of another size under a Transform: sampled once, not cropped.
    EffectChain media;
    media.appendMedia({QStringLiteral("a"), 0}, MediaFit::Fill);
    media.appendTransform(MotionMatrix::scaling(0.4, 0.5), 0, 1);
    check(media.size() == 1, QStringLiteral("The Transform is folded into the media pass."));
    gpu.compare("media + transform", media, {testPicture(150, 40, 1.0F)});

    // Effects on the canvas: letterboxed first, then the masked blur.
    EffectStack letterbox;
    const int soft = add(letterbox, "blur.gaussian", {{"radius", 9.0F}});
    const int area = add(letterbox, "mask.rectangle", {{"height", 0.9F}});
    wire(letterbox, EffectStack::MediaIn, soft);
    wire(letterbox, area, soft, EffectPorts::Mask);
    wire(letterbox, soft, EffectStack::MediaOut);
    FrameComposition canvas;
    canvas.effectsOnCanvas = true;
    canvas.primary.effects = chainOf(letterbox, QSize(120, 120));
    gpu.compare("effects on the canvas", canvas, QSize(120, 120));
}

void testMaskCache(GpuCheck& gpu) {
    const QSize size = gpu.picture().size();
    const auto chain = [&](float feather) {
        EffectStack stack;
        const int mono = add(stack, "color.blackWhite");
        const int mask = add(stack, "mask.bezier", {{"feather", feather}});
        wire(stack, EffectStack::MediaIn, mono);
        wire(stack, mask, mono, EffectPorts::Mask);
        wire(stack, mono, EffectStack::MediaOut);
        return chainOf(stack, size);
    };
    const auto statistics = [&] { return gpu.renderer().maskCacheStatistics(); };
    const VulkanMaskCache::Statistics start = statistics();
    for (int i = 0; i < 5; ++i) {
        gpu.compare("static mask", chain(7.0F));
    }
    check(statistics().stored == start.stored + 1 && statistics().hits == start.hits + 3,
          QStringLiteral("A static mask is stored on its second frame and read from then on."));
    for (int i = 0; i < 5; ++i) {
        gpu.compare("animated mask", chain(8.0F + static_cast<float>(i)));
    }
    check(statistics().stored == start.stored + 1, QStringLiteral("An animated mask is never stored."));
    // The mask itself as the picture: a copy leaves the cache, not its image.
    EffectStack alone;
    wire(alone, add(alone, "mask.bezier", {{"feather", 7.0F}}), EffectStack::MediaOut);
    const std::uint64_t hits = statistics().hits;
    gpu.compare("cached mask as the picture", chainOf(alone, size));
    check(statistics().hits == hits + 1, QStringLiteral("Another graph with the same mask reads it."));
    gpu.compare("static mask again", chain(7.0F));
}

} // namespace

int main(int argc, char* argv[]) {
    QGuiApplication application(argc, argv);
    QString error;
    if (!VulkanContext::shared(&error)) {
        std::printf("vulkan_node_tests skipped: %s\n", qPrintable(error));
        return 0;
    }
    GpuCheck gpu(testPicture(97, 61));
    testGlow(gpu);
    testMerge(gpu);
    testMasks(gpu);
    testGraph(gpu);
    testMaskCache(gpu);
    return fxtest::finish("vulkan_node_tests");
}
