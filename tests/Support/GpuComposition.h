#pragma once

#include "Support/TestCheck.h"
#include "backend/Export/Render/VulkanExportRenderer.h"
#include "backend/RenderCore/Device/VulkanContext.h"

#include <QElapsedTimer>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

// Compositions on the GPU for tests: working-space pictures in, float pictures
// out, by the renderer of the export. Straight alpha RGBA32F everywhere.
namespace fxtest {

inline const float* floatPixel(const QImage& image, int x, int y) {
    return reinterpret_cast<const float*>(image.constScanLine(y)) + x * 4;
}

// Without a Vulkan device isAvailable() is false; the test then checks the CPU
// reference alone.
class GpuComposition final {
public:
    explicit GpuComposition(const QSize& size) : size_(size) {
        if (QString error; !VulkanContext::shared(&error)) {
            std::printf("   no Vulkan device (%s): only the CPU reference is checked\n", qPrintable(error));
            return;
        }
        renderer_ = std::make_unique<VulkanExportRenderer>();
        ExportRenderSettings settings;
        settings.outputSize = size;
        settings.outputBits = 32;
        settings.alpha = true;
        QString error;
        require(renderer_->configure(settings, &error), error);
    }
    bool isAvailable() const { return renderer_ != nullptr; }

    QImage render(FrameComposition composition, const QImage& primary, const QImage& secondary = {},
                  const std::vector<QImage>& media = {}) {
        composition.canvas = size_;
        ExportComposition frame;
        frame.composition = std::move(composition);
        frame.primary = {nullptr, primary, true};
        frame.secondary = {nullptr, secondary, true};
        for (const QImage& image : media) {
            frame.primaryMedia.push_back({nullptr, image, true});
        }
        QImage result;
        QString error;
        require(renderer_->render(frame, &result, &error), error);
        return result;
    }

    // Milliseconds of a frame, the middle of `runs`.
    double cost(const FrameComposition& composition, const QImage& primary, const QImage& secondary = {}, int runs = 7) {
        std::vector<double> times;
        for (int run = 0; run < runs; ++run) {
            QElapsedTimer timer;
            timer.start();
            render(composition, primary, secondary);
            times.push_back(static_cast<double>(timer.nsecsElapsed()) / 1e6);
        }
        std::sort(times.begin(), times.end());
        return times[times.size() / 2];
    }

private:
    QSize size_;
    std::unique_ptr<VulkanExportRenderer> renderer_;
};

struct PictureDifference {
    double largest = 0.0;
    double mean = 0.0;
    double apart = 0.0; // share of the pixels that differ by more than 1e-3
};

inline PictureDifference pictureDifference(const QImage& a, const QImage& b) {
    require(a.size() == b.size() && !a.isNull(), QStringLiteral("the pictures have no common size"));
    PictureDifference result;
    std::size_t apart = 0;
    for (int y = 0; y < a.height(); ++y) {
        for (int x = 0; x < a.width(); ++x) {
            double worst = 0.0;
            for (int c = 0; c < 4; ++c) {
                const double delta = std::abs(static_cast<double>(floatPixel(a, x, y)[c]) - static_cast<double>(floatPixel(b, x, y)[c]));
                worst = std::isfinite(delta) ? std::max(worst, delta) : 1e9;
                result.mean += delta;
            }
            result.largest = std::max(result.largest, worst);
            apart += worst > 1e-3 ? 1 : 0;
        }
    }
    const double pixels = static_cast<double>(a.width()) * a.height();
    result.mean /= 4.0 * pixels;
    result.apart = static_cast<double>(apart) / pixels;
    return result;
}

} // namespace fxtest
