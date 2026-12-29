// The keying kernels and graphs on the GPU against their CPU reference, on a
// green-screen shot, and their time at UHD.
//
// Exits with 0 and a "skipped" note when no Vulkan device is available.

#include "Support/GpuCheck.h"
#include "Support/GraphBuild.h"
#include "Support/KeyingGraph.h"
#include "Support/ScreenShot.h"

#include "backend/Profiling/PerfProbe.h"
#include "backend/RenderCore/Device/VulkanContext.h"

#include <QGuiApplication>

using fxtest::add;
using fxtest::chainOf;
using fxtest::check;
using fxtest::fullKey;
using fxtest::GpuCheck;
using fxtest::wire;

namespace {

constexpr int In = EffectStack::MediaIn;
constexpr int Out = EffectStack::MediaOut;

EffectStack single(const char* id, const std::vector<std::pair<const char*, float>>& values = {}) {
    EffectStack stack;
    const int node = add(stack, id, values);
    wire(stack, In, node);
    if (qstrcmp(id, "key.additive") == 0 || qstrcmp(id, "key.lightwrap") == 0) {
        wire(stack, In, node, EffectPorts::Second);
    }
    wire(stack, node, Out);
    return stack;
}

void testGraphs(GpuCheck& gpu) {
    const QSize size = gpu.picture().size();
    gpu.compare("clean plate", chainOf(single("key.plate"), size));
    gpu.compare("clean plate, smooth", chainOf(single("key.plate", {{"blur", 9.0F}, {"erode", 2.5F}}), size));
    gpu.compare("clean plate, grain", chainOf(single("key.plate", {{"grain", 1.0F}}), size));
    {
        // PlateJoin: known pixels against a plate that is cleaner in places.
        EffectChain join;
        join.append({EffectKernel::Push, {}});
        join.append({EffectKernel::ScreenMatte, {0.0F, 0.3F, 0.3F}});
        join.append({EffectKernel::MaskApply, {}});
        join.append({EffectKernel::Push, {}});
        join.appendGaussian(6.0F);
        check(join.append({EffectKernel::PlateJoin, {0.0F, 0.05F}}), QStringLiteral("PlateJoin"));
        gpu.compare("plate join", join);
    }
    for (const float mode : {0.0F, 1.0F}) {
        // On a cut-out, or there is no edge.
        EffectStack wrap;
        const int key = add(wrap, "key.ibk");
        const int light = add(wrap, "key.lightwrap", {{"width", 5.0F}, {"diffuse", 7.0F}, {"amount", 0.8F}, {"threshold", 0.15F}, {"mode", mode}});
        const int soft = add(wrap, "key.edgeblur", {{"size", 4.0F}, {"amount", 0.7F}});
        wire(wrap, In, key);
        wire(wrap, key, light);
        wire(wrap, In, light, EffectPorts::Second);
        wire(wrap, light, soft);
        wire(wrap, soft, Out);
        gpu.compare("light wrap, edge blur", chainOf(wrap, size));
    }
    gpu.compare("image-based key", chainOf(single("key.ibk"), size));
    gpu.compare("additive key", chainOf(single("key.additive", {{"saturation", 0.5F}}), size));
    // Something for the matte nodes to work on.
    for (const float radius : {3.0F, 12.0F, 90.0F}) {
        for (const float trimap : {0.0F, 1.0F}) {
            EffectStack stack;
            const int key = add(stack, "mask.chroma");
            const int refine = add(stack, "key.refine", {{"radius", radius}, {"trimap", trimap}});
            wire(stack, In, key);
            wire(stack, In, refine);
            wire(stack, key, refine, EffectPorts::Second);
            wire(stack, refine, Out);
            gpu.compare(qPrintable(QStringLiteral("refine r%1 trimap %2").arg(radius).arg(trimap)), chainOf(stack, size));
        }
    }
    for (int method = 0; method < 3; ++method) {
        EffectStack stack;
        const int key = add(stack, "key.ibk");
        const int unmix = add(stack, "key.unmix", {{"method", static_cast<float>(method)}});
        wire(stack, In, key);
        wire(stack, key, unmix);
        wire(stack, unmix, Out);
        gpu.compare(qPrintable(QStringLiteral("unmix method %1").arg(method)), chainOf(stack, size));
    }
    for (int algorithm = 0; algorithm < 6; ++algorithm) {
        for (int screen = 0; screen < 3; ++screen) {
            gpu.compare(qPrintable(QStringLiteral("despill %1, screen %2").arg(algorithm).arg(screen)),
                        chainOf(single("key.despill", {{"algorithm", static_cast<float>(algorithm)},
                                                       {"screen", static_cast<float>(screen)}}), size));
        }
    }
    gpu.compare("full key", chainOf(fullKey(), size));
}

// GPU time of the effect passes at UHD (timestamp queries, Probe::GpuEffects).
void measure() {
    const QSize size(3840, 2160);
    GpuCheck gpu(fxtest::screenShot(size.width(), size.height()).picture);
    std::printf("UHD, RGBA32F, GPU time of the effect passes:\n");
    const auto report = [&](const char* label, const EffectStack& stack) {
        ExportComposition frame;
        frame.primary = {nullptr, gpu.picture()};
        frame.composition.primary.effects = chainOf(stack, size);
        double best = 1e9;
        for (int i = 0; i < 4; ++i) {
            gpu.render(frame, size);
            best = std::min(best, perf::stats(Probe::GpuEffects).lastMs());
        }
        std::printf("  %-22s %3d passes %7.2f ms\n", label, frame.composition.primary.effects.size(), best);
        // A guard against a GPU stall, not a benchmark.
        check(best < 1000.0, QStringLiteral("%1 takes %2 ms at UHD").arg(QLatin1String(label)).arg(best));
    };
    report("Clean Plate", single("key.plate"));
    report("Clean Plate, grain", single("key.plate", {{"grain", 1.0F}}));
    report("Image-Based Keyer", single("key.ibk"));
    report("Matte Refine", single("key.refine"));
    report("Matte Refine 256 px", single("key.refine", {{"radius", 256.0F}, {"band", 128.0F}}));
    report("Color Unmix", single("key.unmix"));
    report("Despill", single("key.despill"));
    report("Edge Extend", single("key.edge"));
    report("Edge Blur", single("key.edgeblur"));
    report("Light Wrap", single("key.lightwrap"));
    report("Full key (10 nodes)", fullKey());
}

} // namespace

int main(int argc, char* argv[]) {
    QGuiApplication application(argc, argv);
    QString error;
    if (!VulkanContext::shared(&error)) {
        std::printf("vulkan_keying_tests skipped: %s\n", qPrintable(error));
        return 0;
    }
    {
        GpuCheck gpu(fxtest::screenShot(161, 99).picture);
        testGraphs(gpu);
    }
    measure();
    return fxtest::finish("vulkan_keying_tests");
}
