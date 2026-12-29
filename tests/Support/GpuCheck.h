#pragma once

// Runs a composition on the GPU (export renderer) and compares it with the
// CPU reference of the same kernels.

#include "TestCheck.h"

#include "backend/Effects/Composition/FrameComposition.h"
#include "backend/Export/Render/VulkanExportRenderer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

namespace fxtest {

constexpr float GpuTolerance = 1e-3F; // relative above 1, as vulkan_export_tests

class GpuCheck final {
public:
    explicit GpuCheck(QImage picture) : picture_(std::move(picture)) {}

    QImage render(const ExportComposition& frame, const QSize& output) {
        ExportRenderSettings settings;
        settings.outputSize = output;
        settings.outputBits = 32;
        settings.alpha = true;
        QString error;
        require(renderer_.configure(settings, &error), error);
        QImage image;
        require(renderer_.render(frame, &image, &error), error);
        return image;
    }

    // `composition` on both paths, with `media` in the primary's slots.
    void compare(const char* label, const FrameComposition& composition, const QSize& output,
                 const std::vector<QImage>& media = {}) {
        ExportComposition frame;
        frame.primary = {nullptr, picture_};
        frame.composition = composition;
        for (const QImage& image : media) {
            frame.primaryMedia.push_back({nullptr, image});
        }
        const QImage gpu = render(frame, output);
        FrameComposition reference = composition;
        reference.canvas = output;
        const QImage cpu = reference.composeReference(picture_, {}, media);
        if (!check(gpu.size() == cpu.size(), QStringLiteral("%1: sizes differ").arg(QLatin1String(label)))) {
            return;
        }
        float worst = 0.0F;
        QPoint where;
        for (int y = 0; y < gpu.height(); ++y) {
            const auto* p = reinterpret_cast<const float*>(gpu.constScanLine(y));
            const auto* q = reinterpret_cast<const float*>(cpu.constScanLine(y));
            for (int x = 0; x < gpu.width(); ++x) {
                // Colours as they show, times alpha: at an alpha near 0 the
                // straight ones are rounding noise.
                for (int c = 0; c < 4; ++c) {
                    const float a = c < 3 ? p[x * 4 + c] * p[x * 4 + 3] : p[x * 4 + 3];
                    const float b = c < 3 ? q[x * 4 + c] * q[x * 4 + 3] : q[x * 4 + 3];
                    const float off = std::abs(a - b) / std::max(1.0F, std::abs(b));
                    if (off > worst) {
                        worst = off;
                        where = {x, y};
                    }
                }
            }
        }
        std::printf("%-34s: max %.7f\n", label, static_cast<double>(worst));
        check(worst < GpuTolerance, QStringLiteral("%1: GPU and CPU differ by %2 at %3, %4").arg(QLatin1String(label)).arg(worst).arg(where.x()).arg(where.y()));
    }

    void compare(const char* label, const EffectChain& chain, const std::vector<QImage>& media = {}) {
        FrameComposition composition;
        composition.primary.effects = chain;
        compare(label, composition, picture_.size(), media);
    }

    const QImage& picture() const { return picture_; }
    VulkanExportRenderer& renderer() { return renderer_; }

private:
    QImage picture_;
    VulkanExportRenderer renderer_;
};

} // namespace fxtest
