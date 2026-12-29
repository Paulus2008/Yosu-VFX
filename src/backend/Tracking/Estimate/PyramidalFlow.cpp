#include "PyramidalFlow.h"

#include "backend/Concurrency/Parallel.h"

#include <cmath>

namespace {

// The (2r+1)^2 window of `image` centred on (cx, cy), bilinear. All taps of
// a window share one sub-pixel offset, so its weights are computed once and
// rows are read by pointer; only a window that touches the edge takes the
// clamped per-tap path (LumaImage::sample, the same formula).
void sampleWindow(const LumaImage& image, float cx, float cy, int radius, float* out) {
    const float fx = std::floor(cx);
    const float fy = std::floor(cy);
    const int x0 = static_cast<int>(fx) - radius;
    const int y0 = static_cast<int>(fy) - radius;
    const int side = 2 * radius + 1;
    if (x0 >= 0 && y0 >= 0 && x0 + side < image.width && y0 + side < image.height) {
        const float ax = cx - fx;
        const float ay = cy - fy;
        const auto width = static_cast<std::size_t>(image.width);
        for (int v = 0; v < side; ++v) {
            const float* row0 = &image.pixels[static_cast<std::size_t>(y0 + v) * width + static_cast<std::size_t>(x0)];
            const float* row1 = row0 + width;
            for (int u = 0; u < side; ++u) {
                const float top = row0[u] + (row0[u + 1] - row0[u]) * ax;
                const float bottom = row1[u] + (row1[u + 1] - row1[u]) * ax;
                *out++ = top + (bottom - top) * ay;
            }
        }
        return;
    }
    for (int v = -radius; v <= radius; ++v) {
        for (int u = -radius; u <= radius; ++u) {
            *out++ = image.sample(cx + static_cast<float>(u), cy + static_cast<float>(v));
        }
    }
}

struct Match {
    bool ok = false;
    float dx = 0.0F;
    float dy = 0.0F;
    float texture = 0.0F; // smallest eigenvalue per pixel at level 0
};

// Pyramidal Lucas-Kanade of one window from `from` into `to`: the
// displacement of the point (px, py) (level 0) starting from `guess`.
Match matchPoint(const ImagePyramid& from, const ImagePyramid& to, float px, float py,
                 float guessX, float guessY, const FlowSettings& settings,
                 std::vector<float>& scratch) {
    Match result;
    const int levels = std::min(from.levelCount(), to.levelCount());
    if (levels <= 0) {
        return result;
    }
    const int radius = settings.windowRadius;
    const int side = 2 * radius + 1;
    const auto count = static_cast<std::size_t>(side * side);
    scratch.resize(count * 4);
    float* t = scratch.data();
    float* ix = t + count;
    float* iy = ix + count;
    float* j = iy + count; // the target window of an iteration
    const float top = std::ldexp(1.0F, -(levels - 1));
    float dx = guessX * top;
    float dy = guessY * top;
    for (int level = levels - 1; level >= 0; --level) {
        const float scale = std::ldexp(1.0F, -level);
        const float x = px * scale;
        const float y = py * scale;
        const LumaImage& source = from.level(level);
        const LumaImage& gx = from.gradientX(level);
        const LumaImage& gy = from.gradientY(level);
        const LumaImage& target = to.level(level);
        // Template, its gradients, its mean and the structure tensor.
        double a = 0.0;
        double b = 0.0;
        double c = 0.0;
        double meanT = 0.0;
        sampleWindow(source, x, y, radius, t);
        sampleWindow(gx, x, y, radius, ix);
        sampleWindow(gy, x, y, radius, iy);
        for (std::size_t k = 0; k < count; ++k) {
            meanT += t[k];
            a += static_cast<double>(ix[k]) * ix[k];
            b += static_cast<double>(ix[k]) * iy[k];
            c += static_cast<double>(iy[k]) * iy[k];
        }
        meanT /= static_cast<double>(count);
        const double n = static_cast<double>(count);
        const double minimumEigen =
            0.5 * ((a + c) - std::sqrt((a - c) * (a - c) + 4.0 * b * b)) / n;
        const double determinant = a * c - b * b;
        if (level == 0) {
            result.texture = static_cast<float>(minimumEigen);
        }
        const bool solvable = minimumEigen >= settings.minimumTexture && determinant > 1e-18;
        if (solvable) {
            for (int iteration = 0; iteration < settings.iterations; ++iteration) {
                const float cx = x + dx;
                const float cy = y + dy;
                if (cx < -radius || cy < -radius || cx > target.width + radius ||
                    cy > target.height + radius) {
                    return result; // left the picture
                }
                // The target window once per step (its mean, then the error).
                sampleWindow(target, cx, cy, radius, j);
                double meanJ = 0.0;
                for (std::size_t k = 0; k < count; ++k) {
                    meanJ += j[k];
                }
                meanJ /= n;
                double bx = 0.0;
                double by = 0.0;
                for (std::size_t k = 0; k < count; ++k) {
                    const double e = (t[k] - meanT) - (static_cast<double>(j[k]) - meanJ);
                    bx += e * ix[k];
                    by += e * iy[k];
                }
                const double stepX = (c * bx - b * by) / determinant;
                const double stepY = (a * by - b * bx) / determinant;
                if (!std::isfinite(stepX) || !std::isfinite(stepY)) {
                    return result;
                }
                dx += static_cast<float>(stepX);
                dy += static_cast<float>(stepY);
                if (stepX * stepX + stepY * stepY <
                    static_cast<double>(settings.epsilon) * settings.epsilon) {
                    break;
                }
            }
        } else if (level == 0) {
            return result; // too flat to match at full detail
        }
        if (level > 0) {
            dx *= 2.0F;
            dy *= 2.0F;
        }
    }
    const LumaImage& base = to.level(0);
    const float ex = px + dx;
    const float ey = py + dy;
    if (ex < 0.0F || ey < 0.0F || ex > static_cast<float>(base.width - 1) ||
        ey > static_cast<float>(base.height - 1)) {
        return result;
    }
    result.ok = true;
    result.dx = dx;
    result.dy = dy;
    return result;
}

} // namespace

std::vector<FlowVector> measureFlow(const ImagePyramid& previous, const ImagePyramid& current,
                                    const std::vector<float>& weights,
                                    const FlowSettings& settings, int* attempted) {
    std::vector<FlowVector> vectors;
    if (previous.isEmpty() || current.isEmpty()) {
        if (attempted) {
            *attempted = 0;
        }
        return vectors;
    }
    const LumaImage& base = previous.level(0);
    const int spacing = std::max(2, settings.gridSpacing);
    const int margin = settings.windowRadius + 1;
    struct Point {
        float x;
        float y;
        float weight;
    };
    std::vector<Point> points;
    for (int y = margin + spacing / 2; y < base.height - margin; y += spacing) {
        for (int x = margin + spacing / 2; x < base.width - margin; x += spacing) {
            float weight = 1.0F;
            if (!weights.empty()) {
                weight = weights[static_cast<std::size_t>(y) * static_cast<std::size_t>(base.width) +
                                 static_cast<std::size_t>(x)];
            }
            if (weight > 0.05F) {
                points.push_back({static_cast<float>(x), static_cast<float>(y), weight});
            }
        }
    }
    if (attempted) {
        *attempted = static_cast<int>(points.size());
    }
    std::vector<FlowVector> measured(points.size());
    std::vector<char> valid(points.size(), 0);
    parallelFor(
        static_cast<int>(points.size()),
        [&](int begin, int end) {
            std::vector<float> scratch;
            for (int i = begin; i < end; ++i) {
                const Point& point = points[static_cast<std::size_t>(i)];
                const Match forward =
                    matchPoint(previous, current, point.x, point.y, 0.0F, 0.0F, settings, scratch);
                if (!forward.ok) {
                    continue;
                }
                float roundTrip = 0.0F;
                if (settings.maximumRoundTrip > 0.0F) {
                    const Match backward =
                        matchPoint(current, previous, point.x + forward.dx, point.y + forward.dy,
                                   -forward.dx, -forward.dy, settings, scratch);
                    if (!backward.ok) {
                        continue;
                    }
                    roundTrip = std::hypot(forward.dx + backward.dx, forward.dy + backward.dy);
                    if (roundTrip > settings.maximumRoundTrip) {
                        continue;
                    }
                }
                FlowVector& vector = measured[static_cast<std::size_t>(i)];
                vector.x = point.x;
                vector.y = point.y;
                vector.dx = forward.dx;
                vector.dy = forward.dy;
                vector.error = roundTrip;
                const float texture =
                    std::min(1.0F, forward.texture / (8.0F * settings.minimumTexture));
                vector.weight = point.weight * texture;
                valid[static_cast<std::size_t>(i)] = 1;
            }
        },
        4);
    for (std::size_t i = 0; i < measured.size(); ++i) {
        if (valid[i]) {
            vectors.push_back(measured[i]);
        }
    }
    return vectors;
}

PointMatch trackPoint(const ImagePyramid& from, const ImagePyramid& to, float x, float y,
                      float guessX, float guessY, const FlowSettings& settings,
                      std::vector<float>& scratch) {
    PointMatch result;
    const Match forward = matchPoint(from, to, x, y, guessX, guessY, settings, scratch);
    if (!forward.ok) {
        return result;
    }
    if (settings.maximumRoundTrip > 0.0F) {
        const Match backward =
            matchPoint(to, from, x + forward.dx, y + forward.dy, -forward.dx, -forward.dy, settings, scratch);
        if (!backward.ok) {
            return result;
        }
        result.roundTrip = std::hypot(forward.dx + backward.dx, forward.dy + backward.dy);
        if (result.roundTrip > settings.maximumRoundTrip) {
            return result;
        }
    }
    result.ok = true;
    result.x = x + forward.dx;
    result.y = y + forward.dy;
    result.texture = forward.texture;
    return result;
}
