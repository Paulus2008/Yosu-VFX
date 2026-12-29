// The tiled evaluation on the GPU (CompositionPlan, VulkanEffectProcessor):
// every graph in tiles equals the same graph in one piece to the bit; a
// graph of 50 nodes at 8K DCI in 32-bit float within 4 GB of images.
//
// Exits with 0 and a "skipped" note when no Vulkan device is available.

#include "Support/TestCheck.h"
#include "Support/TileGraphs.h"
#include "backend/Effects/Composition/CompositionPlan.h"
#include "backend/Export/Render/VulkanExportRenderer.h"
#include "backend/RenderCore/Device/VulkanContext.h"

#include <QGuiApplication>

#include <chrono>
#include <cmath>
#include <cstring>

using fxtest::check;
using fxtest::require;

namespace {

QImage picture(const QSize& size, float phase) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            const float u = static_cast<float>(x) * 0.13F + phase;
            const float v = static_cast<float>(y) * 0.09F;
            row[x * 4] = 0.5F + 0.6F * std::sin(u) * std::cos(v);
            row[x * 4 + 1] = 0.4F + 0.5F * std::sin(u * 0.31F + v);
            row[x * 4 + 2] = (x / 9 + y / 7) % 2 == 0 ? 1.8F : 0.05F;
            row[x * 4 + 3] = 0.75F + 0.25F * std::cos(u * 0.7F - v);
        }
    }
    return image;
}

ExportRenderSettings settingsFor(const QSize& size, std::uint64_t memory) {
    ExportRenderSettings settings;
    settings.outputSize = size;
    settings.outputBits = 32;
    settings.alpha = true;
    settings.effectMemory = memory;
    return settings;
}

void testEqual(VulkanExportRenderer& renderer) {
    const QSize size(333, 214);
    const QImage primary = picture(size, 0.0F);
    const QImage other = picture(QSize(120, 90), 2.0F);
    for (const TileGraph& graph : tileGraphs(size)) {
        ExportComposition frame;
        frame.primary = {nullptr, primary};
        frame.secondary = {nullptr, other};
        frame.composition = graph.composition;
        frame.primaryMedia.assign(graph.composition.primaryMedia().size(), {nullptr, other});
        QImage whole;
        // One byte: always the smallest images.
        for (const std::uint64_t memory : {~std::uint64_t(0), std::uint64_t(1)}) {
            QString error;
            QImage image;
            require(renderer.configure(settingsFor(size, memory), &error), error);
            require(renderer.render(frame, &image, &error), error);
            if (whole.isNull()) {
                whole = image;
                continue;
            }
            float worst = 0.0F;
            int different = 0;
            for (int y = 0; y < size.height(); ++y) {
                const auto* a = reinterpret_cast<const float*>(whole.constScanLine(y));
                const auto* b = reinterpret_cast<const float*>(image.constScanLine(y));
                for (int i = 0; i < size.width() * 4; ++i) {
                    different += std::memcmp(a + i, b + i, sizeof(float)) == 0 ? 0 : 1;
                    worst = std::max(worst, std::abs(a[i] - b[i]));
                }
            }
            check(different == 0, QStringLiteral("%1: %2 values differ in tiles, at most by %3")
                                      .arg(graph.name).arg(different).arg(static_cast<double>(worst)));
        }
    }
    std::printf("tiles equal the whole picture in %zu graphs\n", tileGraphs(size).size());
}

void testLargeGraph(VulkanExportRenderer& renderer, const VulkanContext& context) {
    const QSize size(8192, 4320);
    constexpr std::uint64_t Budget = std::uint64_t(4) << 30;
    if (context.availableDeviceMemory() < (std::uint64_t(7) << 30)) {
        std::printf("8K graph skipped: too little free device memory\n");
        return;
    }
    // The source in HD, brought to 8K by the canvas: a small upload.
    ExportComposition frame;
    frame.primary = {nullptr, picture(QSize(2048, 1080), 0.0F)};
    frame.composition = branchedGraph(50, size);
    frame.composition.canvas = size;
    frame.composition.effectsOnCanvas = true;
    ExportRenderSettings settings = settingsFor(size, Budget);
    settings.outputBits = 8;
    settings.alpha = false;
    QString error;
    require(renderer.configure(settings, &error), error);
    for (const char* label : {"first", "next"}) {
        QImage image;
        const auto start = std::chrono::steady_clock::now();
        require(renderer.render(frame, &image, &error), error);
        std::printf("8K, 50 nodes within 4 GB, %s frame: %.0f ms, %llu MB of device memory left\n", label,
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(),
                    static_cast<unsigned long long>(context.availableDeviceMemory() >> 20));
        check(image.size() == size, QStringLiteral("The 8K graph has no picture."));
    }
}

// Each of the large-format nodes at 8K DCI, once in one piece and once within
// 1 GB of images: the same picture, and no node runs out of memory.
void testNodesAt8K(VulkanExportRenderer& renderer, const VulkanContext& context) {
    const QSize size(8192, 4320);
    if (context.availableDeviceMemory() < (std::uint64_t(9) << 30)) {
        std::printf("8K nodes skipped: too little free device memory\n");
        return;
    }
    const QImage source = picture(QSize(2048, 1080), 0.0F);
    QImage images[2];
    for (const TileGraph& graph : tileGraphs(size)) {
        if (!QStringList{QStringLiteral("lens distortion"), QStringLiteral("grid warp"), QStringLiteral("corner pin"),
                         QStringLiteral("depth of field"), QStringLiteral("paint"), QStringLiteral("roto")}.contains(graph.name)) {
            continue;
        }
        ExportComposition frame;
        frame.primary = {nullptr, source};
        frame.composition = graph.composition;
        frame.composition.canvas = size;
        frame.composition.effectsOnCanvas = true;
        double times[2]{};
        for (const int tiled : {0, 1}) {
            ExportRenderSettings settings = settingsFor(size, tiled ? std::uint64_t(1) << 30 : ~std::uint64_t(0));
            settings.outputBits = 8;
            settings.alpha = false;
            QString error;
            require(renderer.configure(settings, &error), error);
            for (int run = 0; run < 2; ++run) { // the first one makes the images
                const auto start = std::chrono::steady_clock::now();
                require(renderer.render(frame, &images[tiled], &error), graph.name + QStringLiteral(": ") + error);
                times[tiled] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            }
        }
        std::printf("8192 x 4320, %-15s: %.0f ms, within 1 GB of images %.0f ms\n", qPrintable(graph.name), times[0], times[1]);
        check(images[0] == images[1], graph.name + QStringLiteral(": the tiles give another picture at 8K"));
    }
}

} // namespace

int main(int argc, char* argv[]) {
    QGuiApplication application(argc, argv);
    QString error;
    const std::shared_ptr<VulkanContext> context = VulkanContext::shared(&error);
    if (!context) {
        std::printf("vulkan_tile_tests skipped: %s\n", qPrintable(error));
        return 0;
    }
    VulkanExportRenderer renderer;
    testEqual(renderer);
    testLargeGraph(renderer, *context);
    testNodesAt8K(renderer, *context);
    return fxtest::finish("vulkan_tile_tests");
}
