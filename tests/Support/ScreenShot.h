#pragma once

// A synthetic green-screen shot with known parts: alpha, foreground and
// screen, and picture = alpha * foreground + (1 - alpha) * screen.

#include <QImage>

#include <algorithm>
#include <cmath>

namespace fxtest {

struct ScreenShot {
    QImage picture; // opaque, as a camera delivers it
    QImage foreground;
    QImage screen;
    QImage alpha; // (a, a, a, a)
};

inline float* pixelOf(QImage& image, int x, int y) {
    return reinterpret_cast<float*>(image.scanLine(y)) + x * 4;
}
inline const float* pixelOf(const QImage& image, int x, int y) {
    return reinterpret_cast<const float*>(image.constScanLine(y)) + x * 4;
}

// An ellipse with a soft edge and thin hairs in front of a screen whose
// lighting falls to `darkest` across the picture. The foreground is neutral
// with structure, so its colour difference is exactly 0.
inline ScreenShot screenShot(int width, int height, float darkest = 0.4F) {
    ScreenShot shot;
    for (QImage* image : {&shot.picture, &shot.foreground, &shot.screen, &shot.alpha}) {
        *image = QImage(width, height, QImage::Format_RGBA32FPx4);
    }
    const auto w = static_cast<float>(width);
    const auto h = static_cast<float>(height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float u = (static_cast<float>(x) + 0.5F) / w;
            const float v = (static_cast<float>(y) + 0.5F) / h;
            const float light = 1.0F + (darkest - 1.0F) * u;
            const float screen[3] = {0.08F * light, 0.7F * light, 0.12F * light};
            const float dx = (u - 0.5F) * w;
            const float dy = (v - 0.55F) * h;
            const float r = std::sqrt(dx * dx + dy * dy);
            const float edge = 0.22F * h;
            float a = std::clamp((edge - r) / 4.0F + 0.5F, 0.0F, 1.0F);
            // Hairs: rays from the edge outward, half transparent.
            const float angle = std::atan2(dy, dx);
            if (dy < 0.0F && r > edge - 4.0F && r < edge * 1.35F && std::sin(angle * 24.0F) > 0.8F) {
                a = std::max(a, 0.5F);
            }
            const float grey = 0.45F + 0.25F * std::sin(dy * 0.15F);
            const float front[3] = {grey, grey, grey};
            for (int c = 0; c < 3; ++c) {
                pixelOf(shot.foreground, x, y)[c] = front[c];
                pixelOf(shot.screen, x, y)[c] = screen[c];
                pixelOf(shot.picture, x, y)[c] = a * front[c] + (1.0F - a) * screen[c];
                pixelOf(shot.alpha, x, y)[c] = a;
            }
            pixelOf(shot.foreground, x, y)[3] = 1.0F;
            pixelOf(shot.screen, x, y)[3] = 1.0F;
            pixelOf(shot.picture, x, y)[3] = 1.0F;
            pixelOf(shot.alpha, x, y)[3] = a;
        }
    }
    return shot;
}

} // namespace fxtest
