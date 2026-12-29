#pragma once

#include "Transform2D.h"

#include <QRect>
#include <QRectF>
#include <QSize>

#include <algorithm>
#include <array>
#include <cmath>

// Data window and display window. A picture (data window) keeps the raster and
// the pixel shape of its file up to the canvas (display window). One matrix
// takes a canvas pixel to the place in the file it shows:
//
//   P_source = M_fit^-1 * M_clip^-1 * P_canvas
//
// M_fit lays the picture on the canvas (scaling mode, pixel aspect), M_clip is
// the clip's Transform2D. Nothing is cut between the two: a position outside
// the picture is transparent, one outside the canvas is never asked for.

// How a picture fills the canvas.
enum class MediaFit : int {
    Fit = 0,     // the whole picture, aspect kept, transparent bars
    Fill = 1,    // covers the canvas, aspect kept, the rest hangs over
    Stretch = 2, // exactly the canvas's size
    Original = 3, // 1:1 pixels, centred
    // Not a choice of the user: exactly where the clip itself lies, for what is
    // made of its footage (another layer of the file, its matte).
    InPlace = 4
};
inline constexpr int MediaFitCount = 4; // to choose from

// The format of a picture and the width of its pixels in heights (2.0 = 2:1
// anamorphic). A file may hold more than its format (EXR data window,
// overscan): `margins` are those pixels around it.
struct PictureShape {
    QSize size;
    double pixelAspect = 1.0;
    std::array<int, 4> margins{}; // left, top, right, bottom

    bool isKnown() const noexcept { return !size.isEmpty(); }
    bool hasMargins() const noexcept { return margins != std::array<int, 4>{}; }
    // All pixels of the file.
    QSize fileSize() const noexcept {
        return {size.width() + margins[0] + margins[2], size.height() + margins[1] + margins[3]};
    }
    // The margins as shares of the file, whatever the size it is decoded at.
    std::array<float, 4> marginShares() const noexcept {
        const auto w = static_cast<float>(std::max(1, fileSize().width()));
        const auto h = static_cast<float>(std::max(1, fileSize().height()));
        return {static_cast<float>(margins[0]) / w, static_cast<float>(margins[1]) / h, static_cast<float>(margins[2]) / w,
                static_cast<float>(margins[3]) / h};
    }
    // `format` within a file of `file` pixels.
    static PictureShape inFile(const QSize& file, const QRect& format, double pixelAspect = 1.0) noexcept {
        if (format.isEmpty()) {
            return {file, pixelAspect, {}};
        }
        return {format.size(), pixelAspect,
                {std::max(0, format.x()), std::max(0, format.y()), std::max(0, file.width() - format.x() - format.width()),
                 std::max(0, file.height() - format.y() - format.height())}};
    }
    // In square pixels; no side gets smaller.
    QSize squareSize() const noexcept {
        return pixelAspect >= 1.0 ? QSize(static_cast<int>(std::lround(size.width() * pixelAspect)), size.height())
                                  : QSize(size.width(), static_cast<int>(std::lround(size.height() / pixelAspect)));
    }
    bool operator==(const PictureShape& other) const noexcept {
        return size == other.size && pixelAspect == other.pixelAspect && margins == other.margins;
    }
    bool operator!=(const PictureShape& other) const noexcept { return !(*this == other); }
};

namespace PictureWindow {

// M_fit: where the picture lies on the canvas, in whole pixels and centred; it
// may reach beyond the canvas. `unit`: canvas pixels per pixel for Original.
inline QRect onCanvas(const PictureShape& picture, const QSize& canvas, MediaFit fit, double unit = 1.0) {
    if (picture.size.isEmpty() || canvas.isEmpty()) {
        return {};
    }
    const double width = picture.size.width() * picture.pixelAspect;
    const double height = picture.size.height();
    const auto whole = [](double value) { return static_cast<int>(std::floor(value + 1e-6)); };
    QSize size = canvas;
    if (fit == MediaFit::Original) {
        size = {static_cast<int>(std::lround(width * unit)), static_cast<int>(std::lround(height * unit))};
    } else if (fit == MediaFit::Fit || fit == MediaFit::Fill) {
        const int across = whole(canvas.height() * width / height);
        const bool byHeight = fit == MediaFit::Fit ? across <= canvas.width() : across >= canvas.width();
        size = byHeight ? QSize(across, canvas.height())
                        : QSize(canvas.width(), whole(canvas.width() * height / width));
    }
    size = size.expandedTo(QSize(1, 1));
    // Floor division keeps the offsets of a picture that hangs over exact.
    const auto centre = [](int outer, int inner) {
        const int difference = outer - inner;
        return difference >= 0 ? difference / 2 : -((-difference + 1) / 2);
    };
    return {QPoint(centre(canvas.width(), size.width()), centre(canvas.height(), size.height())), size};
}

// The whole way in one matrix (row major, homogeneous): from a canvas pixel,
// as its distance from the middle of the canvas, to the texel index of a
// picture of `source` pixels lying at `content`. `sampling`: M_clip^-1 in
// canvas heights from the middle, `offset`: added to its result, in pixels.
// Without perspective the last row is 0 0 1.
inline std::array<double, 9> sourceMatrix(const std::array<double, 9>& sampling, double offsetX, double offsetY,
                                          const QRectF& content, const QSize& source, const QSize& canvas) {
    const double h = canvas.height();
    const double scaleX = source.width() / content.width();
    const double scaleY = source.height() / content.height();
    // Texel index = (canvas position - content origin) * scale - 0.5.
    const double x0 = 0.5 * canvas.width() + offsetX - content.x() - 0.5 / scaleX;
    const double y0 = 0.5 * h + offsetY - content.y() - 0.5 / scaleY;
    const std::array<double, 9>& m = sampling;
    std::array<double, 9> result{scaleX * (m[0] + x0 * m[6] / h), scaleX * (m[1] + x0 * m[7] / h), scaleX * (h * m[2] + x0 * m[8]),
                                 scaleY * (m[3] + y0 * m[6] / h), scaleY * (m[4] + y0 * m[7] / h), scaleY * (h * m[5] + y0 * m[8]),
                                 m[6] / h, m[7] / h, m[8]};
    // By |m8|: its sign says what lies behind the projection centre.
    if (const double scale = std::abs(m[8]); scale > 1e-14 && scale != 1.0) {
        for (double& value : result) {
            value /= scale;
        }
    }
    return result;
}

} // namespace PictureWindow
