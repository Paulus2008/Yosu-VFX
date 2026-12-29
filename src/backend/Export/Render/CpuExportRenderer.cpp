#include "CpuExportRenderer.h"

#include "backend/ImageRendering/CpuVideoFrameRenderer.h"

#include <algorithm>


CpuExportRenderer::CpuExportRenderer(const ColorTransformRequest& color, const QSize& size, int bits, bool alpha)
    : color_(color), size_(size), deep_(bits > 8), float_(bits == 32), alpha_(alpha),
      colorIdentity_(ColorManagement::instance().isIdentity(color)) {}

QImage CpuExportRenderer::imageOf(const ExportFrameSource& source) const {
    return source.video ? CpuVideoFrameRenderer::renderVideoFrame(*source.video, deep_) : source.image;
}

QImage CpuExportRenderer::empty(bool data) const {
    if (data) {
        QImage zeros(size_, QImage::Format_RGBA32FPx4);
        zeros.fill(Qt::transparent);
        return zeros;
    }
    return CpuVideoFrameRenderer::emptyExportFrame(size_, deep_, alpha_);
}

// As pass 1 of video_export.comp with alphaOutput 3: the nearest pixel, centred.
QImage CpuExportRenderer::numbers(const QImage& source) const {
    const QImage pixels = source.convertToFormat(QImage::Format_RGBA32FPx4);
    if (pixels.size() == size_) {
        return pixels;
    }
    QImage output = empty(true);
    const QSize content = pixels.size().scaled(size_, Qt::KeepAspectRatio).expandedTo(QSize(1, 1));
    const int left = (size_.width() - content.width()) / 2;
    const int top = (size_.height() - content.height()) / 2;
    for (int y = 0; y < content.height(); ++y) {
        const auto* from = reinterpret_cast<const float*>(pixels.constScanLine(static_cast<int>((2LL * y + 1) * pixels.height() / (2LL * content.height()))));
        auto* to = reinterpret_cast<float*>(output.scanLine(top + y)) + left * 4;
        for (int x = 0; x < content.width(); ++x, to += 4) {
            std::copy_n(from + (2LL * x + 1) * pixels.width() / (2LL * content.width()) * 4, 4, to);
        }
    }
    return output;
}

QImage CpuExportRenderer::render(const ExportComposition& frame) const {
    if (frame.primary.isNull()) {
        return {};
    }
    if (colorIdentity_ && frame.composition.isEmpty() && !frame.data) {
        return CpuVideoFrameRenderer::renderExportFrame(imageOf(frame.primary), size_, deep_, alpha_);
    }
    const ColorManagement& color = ColorManagement::instance();
    // Effects and composition: the CPU reference of the GPU kernels.
    const auto working = [&](const ExportFrameSource& entry) {
        const QImage image = imageOf(entry);
        // 3D renders and EXR layers are there already: no second transform.
        return image.isNull() || entry.isWorking() ? image : color.toWorking(image, color_);
    };
    const auto allWorking = [&](const std::vector<ExportFrameSource>& sources) {
        std::vector<QImage> images(sources.size());
        std::transform(sources.begin(), sources.end(), images.begin(), working);
        return images;
    };
    const QImage composed = frame.composition.composeReference(
        working(frame.primary), frame.composition.hasSecondary ? working(frame.secondary) : QImage(),
        allWorking(frame.primaryMedia), allWorking(frame.secondaryMedia));
    if (frame.data) {
        return numbers(composed);
    }
    // In float, so the working space is never clipped, even for 8-bit
    // outputs; quantized only after the output transform.
    return color.toOutput(CpuVideoFrameRenderer::renderExportFrame(composed, size_, true, alpha_), color_, deep_, nullptr, float_);
}
