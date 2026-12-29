#include "LayerLook.h"

#include <algorithm>
#include <cmath>

bool LayerLook::isHidden(const PictureShape& shape, const QSize& canvas) const {
    if (blend == MergeMode::In || blend == MergeMode::Out || blend == MergeMode::Mask) {
        return false; // where it shows nothing it clears what lies below
    }
    if (opacity <= 0.0F || (softness <= 0.0F && (crop[0] + crop[1] >= 1.0F || crop[2] + crop[3] >= 1.0F))) {
        return true;
    }
    if (!isPlaced() || canvas.isEmpty()) {
        return false;
    }
    QSizeF size;
    if (shape.isKnown()) {
        size = PictureWindow::onCanvas({shape.size, pixelAspect}, canvas, fit, unit).size();
        // With what the file has beyond its format.
        size.rwidth() *= static_cast<double>(shape.size.width() + 2 * std::max(shape.margins[0], shape.margins[2])) / shape.size.width();
        size.rheight() *= static_cast<double>(shape.size.height() + 2 * std::max(shape.margins[1], shape.margins[3])) / shape.size.height();
    } else if (fit == MediaFit::Fit || fit == MediaFit::Stretch) {
        size = canvas; // it is no larger than that
    } else {
        return false;
    }
    size *= 1.0 + 2.0 * overscan;
    // The canvas as the layer sees it, a parallelogram, against the whole
    // picture, a rectangle: they are apart if they are along one of the four
    // normals. In canvas heights.
    const double height = canvas.height();
    const double w = 0.5 * canvas.width() / height;
    constexpr double h = 0.5;
    constexpr double Reach = 0.02; // of the filter
    const double pictureW = 0.5 * size.width() / height + Reach;
    const double pictureH = 0.5 * size.height() / height + Reach;
    const std::array<double, 9>& m = sampling;
    const auto apart = [&](double x, double y) {
        const double centre = x * m[2] + y * m[5];
        const double shown = std::abs(x * m[0] + y * m[3]) * w + std::abs(x * m[1] + y * m[4]) * h;
        return std::abs(centre) > shown + std::abs(x) * pictureW + std::abs(y) * pictureH;
    };
    return apart(1.0, 0.0) || apart(0.0, 1.0) || apart(-m[3], m[0]) || apart(-m[4], m[1]);
}

QRect LayerLook::formatIn(const QSize& source) const noexcept {
    const auto pixels = [](float share, int length) { return static_cast<int>(std::lround(share * static_cast<float>(length))); };
    const int left = pixels(margins[0], source.width());
    const int top = pixels(margins[1], source.height());
    return {left, top, std::max(1, source.width() - left - pixels(margins[2], source.width())),
            std::max(1, source.height() - top - pixels(margins[3], source.height()))};
}

namespace {

// `window` with room for all pixels of the file and for the overscan. Its
// `picture` is the format of the file so far, `inFile` that within the file.
LayerWindow grown(LayerWindow window, const QRect& inFile, const QSize& file, float overscan) {
    const double x = static_cast<double>(window.picture.width()) / inFile.width();
    const double y = static_cast<double>(window.picture.height()) / inFile.height();
    const QRect all(window.picture.x() - static_cast<int>(std::lround(inFile.x() * x)),
                    window.picture.y() - static_cast<int>(std::lround(inFile.y() * y)),
                    static_cast<int>(std::lround(file.width() * x)), static_cast<int>(std::lround(file.height() * y)));
    const int growX = static_cast<int>(std::ceil(overscan * static_cast<float>(window.format.width())));
    const int growY = static_cast<int>(std::ceil(overscan * static_cast<float>(window.format.height())));
    const QRect raster = QRect(QPoint(0, 0), window.raster).united(all).united(window.format.adjusted(-growX, -growY, growX, growY));
    const double perX = window.onCanvas.width() / window.raster.width();
    const double perY = window.onCanvas.height() / window.raster.height();
    window.onCanvas = QRectF(window.onCanvas.x() + raster.x() * perX, window.onCanvas.y() + raster.y() * perY,
                             raster.width() * perX, raster.height() * perY);
    window.raster = raster.size();
    window.picture = all.translated(-raster.topLeft());
    window.format.translate(-raster.topLeft());
    return window;
}

} // namespace

LayerWindow LayerLook::window(const QSize& file, const QSize& canvas, bool effectsOnCanvas) const {
    const QRect inFile = formatIn(file);
    const QSize source = inFile.size();
    const QRect whole(QPoint(0, 0), source);
    const bool grows = source != file || overscan > 0.0F;
    const auto finished = [&](const LayerWindow& window) { return grows ? grown(window, inFile, file, overscan) : window; };
    const QRect rect = PictureWindow::onCanvas({source, pixelAspect}, canvas, fit, unit);
    if (rect.isEmpty()) {
        return finished({source, whole, whole, QRectF(whole), 1.0});
    }
    const bool square = pixelAspect == 1.0 && fit != MediaFit::Stretch;
    double x = static_cast<double>(source.width()) / rect.width(); // raster pixels per canvas pixel
    double y = static_cast<double>(source.height()) / rect.height();
    if (!effectsOnCanvas) {
        return finished({source, whole, whole, QRectF(rect), square ? 1.0 : x / y});
    }
    QSize inner = source; // pixel for pixel where the file is the finer one
    if (!square || x < 1.0 || y < 1.0) {
        x = y = std::max({1.0, x, y});
        inner = {static_cast<int>(std::lround(rect.width() * x)), static_cast<int>(std::lround(rect.height() * y))};
    }
    const auto pixels = [](int canvasPixels, double scale) {
        return static_cast<int>(std::ceil(std::max(0, canvasPixels) * scale - 1e-6));
    };
    const QPoint at(pixels(rect.x(), x), pixels(rect.y(), y));
    const QSize raster(at.x() + inner.width() + pixels(canvas.width() - rect.x() - rect.width(), x),
                       at.y() + inner.height() + pixels(canvas.height() - rect.y() - rect.height(), y));
    return finished({raster, QRect(at, inner), QRect(QPoint(0, 0), raster),
                     QRectF(rect.x() - at.x() / x, rect.y() - at.y() / y, raster.width() / x, raster.height() / y), 1.0});
}

Matrix2D LayerLook::toCanvas(const LayerWindow& window, const QSize& canvas) const noexcept {
    // Raster -> canvas before the transform -> (sampling^-1) -> canvas.
    const double h = std::max(1, canvas.height());
    const double middleX = 0.5 * canvas.width();
    const double middleY = 0.5 * canvas.height();
    const double x = window.onCanvas.width() / std::max(1, window.raster.width());
    const double y = window.onCanvas.height() / std::max(1, window.raster.height());
    const std::array<double, 9>& m = sampling;
    const double determinant = m[0] * m[4] - m[1] * m[3];
    const Matrix2D back{m[4] / determinant, -m[1] / determinant, 0.0, -m[3] / determinant, m[0] / determinant, 0.0};
    const auto [tx, ty] = back.map(window.onCanvas.x() - middleX - m[2] * h, window.onCanvas.y() - middleY - m[5] * h);
    return {back.a * x, back.b * y, tx + middleX, back.c * x, back.d * y, ty + middleY};
}

void LayerLook::appendMask(EffectChain* chain) const {
    if (isMasked()) {
        chain->append({EffectKernel::LayerMask,
                       {picture[0] + crop[0] * picture[2], picture[1] + crop[2] * picture[3],
                        picture[0] + (1.0F - crop[1]) * picture[2], picture[1] + (1.0F - crop[3]) * picture[3],
                        softness * picture[3], opacity, squeeze}});
    }
}

PictureSampling LayerLook::samplingOf(const LayerWindow& window, const QSize& canvas) const {
    return EffectChain::sampling(PictureWindow::sourceMatrix(sampling, 0.0, 0.0, window.onCanvas, window.raster, canvas), 0,
                                 1, window.raster);
}
