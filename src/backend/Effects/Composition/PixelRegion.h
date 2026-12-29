#pragma once

#include <QSize>

#include <algorithm>
#include <cstdint>

// Half-open rectangle of pixels [x0, x1) x [y0, y1) in the coordinates of a
// whole picture.
struct PixelRegion {
    int x0 = 0;
    int y0 = 0;
    int x1 = 0;
    int y1 = 0;

    static PixelRegion whole(const QSize& size) { return {0, 0, size.width(), size.height()}; }

    int width() const noexcept { return x1 - x0; }
    int height() const noexcept { return y1 - y0; }
    bool isEmpty() const noexcept { return x1 <= x0 || y1 <= y0; }
    std::int64_t area() const noexcept { return isEmpty() ? 0 : std::int64_t(width()) * height(); }
    bool contains(const PixelRegion& o) const noexcept {
        return o.isEmpty() || (x0 <= o.x0 && y0 <= o.y0 && x1 >= o.x1 && y1 >= o.y1);
    }

    PixelRegion united(const PixelRegion& o) const noexcept {
        return isEmpty() ? o : o.isEmpty() ? *this
             : PixelRegion{std::min(x0, o.x0), std::min(y0, o.y0), std::max(x1, o.x1), std::max(y1, o.y1)};
    }
    PixelRegion grown(int x, int y) const noexcept { return {x0 - x, y0 - y, x1 + x, y1 + y}; }
    PixelRegion moved(int x, int y) const noexcept { return {x0 + x, y0 + y, x1 + x, y1 + y}; }
    // Clamped into a picture, at least one pixel: what clamp-to-edge reads.
    PixelRegion within(const QSize& size) const noexcept {
        PixelRegion r;
        r.x0 = std::clamp(x0, 0, size.width() - 1);
        r.y0 = std::clamp(y0, 0, size.height() - 1);
        r.x1 = std::clamp(x1, r.x0 + 1, size.width());
        r.y1 = std::clamp(y1, r.y0 + 1, size.height());
        return r;
    }
    bool operator==(const PixelRegion& o) const noexcept {
        return x0 == o.x0 && y0 == o.y0 && x1 == o.x1 && y1 == o.y1;
    }
};
