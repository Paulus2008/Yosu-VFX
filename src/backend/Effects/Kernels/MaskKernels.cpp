#include "MaskKernels.h"

#include "MaskPathProgram.h"
#include "backend/Effects/Stack/EffectChain.h"
#include "backend/Effects/Stack/MathCurve.h"

#include <cmath>

namespace EffectKernels {

float maskCoverage(float distance, float feather, const float* curve) {
    const float t = feather <= 0.0F ? (distance <= 0.0F ? 1.0F : 0.0F)
                                    : std::clamp(0.5F - distance / feather, 0.0F, 1.0F);
    if (curve[0] >= 1.0F) {
        return MathCurve::evaluate(curve, t);
    }
    return t * t * (3.0F - 2.0F * t);
}

Pixel maskValue(float m, float invert, float opacity) {
    if (invert > 0.5F) {
        m = 1.0F - m;
    }
    m *= opacity;
    return {m, m, m, m};
}

// Trig-free nearest point on an ellipse: the point (a*tx, b*ty) is moved
// along the circle of curvature; 6 steps reach float precision for aspect
// ratios far beyond what a picture has.
float ellipseDistance(float x, float y, float a, float b) {
    const float px = std::abs(x);
    const float py = std::abs(y);
    float tx = 0.70710678F;
    float ty = 0.70710678F;
    for (int i = 0; i < 6; ++i) {
        const float ex = (a * a - b * b) * (tx * tx * tx) / a;
        const float ey = (b * b - a * a) * (ty * ty * ty) / b;
        const float rx = a * tx - ex;
        const float ry = b * ty - ey;
        const float qx = px - ex;
        const float qy = py - ey;
        const float scale = std::sqrt((rx * rx + ry * ry) / std::max(qx * qx + qy * qy, 1e-12F));
        tx = std::clamp((qx * scale + ex) / a, 0.0F, 1.0F);
        ty = std::clamp((qy * scale + ey) / b, 0.0F, 1.0F);
        const float length = std::max(std::sqrt(tx * tx + ty * ty), 1e-6F);
        tx /= length;
        ty /= length;
    }
    const float dx = a * tx - px;
    const float dy = b * ty - py;
    const float distance = std::sqrt(dx * dx + dy * dy);
    const float ux = x / a;
    const float uy = y / b;
    return ux * ux + uy * uy < 1.0F ? -distance : distance;
}

// Rotation arrives as cos / sin from the builder.
Pixel maskShape(const std::vector<float>& p, int width, int height, int x, int y) {
    const auto w = static_cast<float>(width);
    const auto h = static_cast<float>(height);
    const float dx = static_cast<float>(x) + 0.5F - p[1] * w;
    const float dy = static_cast<float>(y) + 0.5F - p[2] * h;
    const float hx = std::max(p[3] * w * 0.5F, 1e-3F);
    const float hy = std::max(p[4] * h * 0.5F, 1e-3F);
    const float lx = p[5] * dx + p[6] * dy;
    const float ly = -p[6] * dx + p[5] * dy;
    float distance = 0.0F;
    if (p[0] > 1.5F) {
        distance = ellipseDistance(lx, ly, hx, hy);
    } else if (p[0] > 0.5F) {
        const float ex = lx / hx;
        const float ey = ly / hy;
        distance = (std::sqrt(ex * ex + ey * ey) - 1.0F) * std::min(hx, hy);
    } else {
        const float qx = std::abs(lx) - hx;
        const float qy = std::abs(ly) - hy;
        const float ox = std::max(qx, 0.0F);
        const float oy = std::max(qy, 0.0F);
        distance = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0F);
    }
    return maskValue(maskCoverage(distance - p[MaskShapeCurve - 1], p[7], &p[MaskShapeCurve]), p[8], p[9]);
}

namespace {

constexpr int SplineSteps = 8; // polygon vertices per curve segment

int splineCount(const std::vector<float>& p) {
    return std::clamp(static_cast<int>(p[0] + 0.5F), 3, MaskSplinePoints);
}

// Vertex `k` of the closed Catmull-Rom curve, in pixels.
std::array<float, 2> splineVertex(const std::vector<float>& p, int count, int k, float w,
                                  float h) {
    const int segment = k / SplineSteps;
    const float t = static_cast<float>(k % SplineSteps) / static_cast<float>(SplineSteps);
    const auto point = [&](int index, int axis) {
        const int i = (index + count) % count; // index >= -1, as in the shader
        return p[4 + static_cast<std::size_t>(i) * 2 + static_cast<std::size_t>(axis)] *
               (axis == 0 ? w : h);
    };
    std::array<float, 2> result{};
    for (int axis = 0; axis < 2; ++axis) {
        const float p0 = point(segment - 1, axis);
        const float p1 = point(segment, axis);
        const float p2 = point(segment + 1, axis);
        const float p3 = point(segment + 2, axis);
        result[static_cast<std::size_t>(axis)] =
            0.5F * (2.0F * p1 + (p2 - p0) * t + (2.0F * p0 - 5.0F * p1 + 4.0F * p2 - p3) * t * t +
                    (3.0F * p1 - p0 - 3.0F * p2 + p3) * t * t * t);
    }
    return result;
}

} // namespace

std::vector<std::array<float, 2>> splineVertices(const std::vector<float>& p, int width, int height) {
    std::vector<std::array<float, 2>> vertices;
    const int count = splineCount(p);
    vertices.reserve(static_cast<std::size_t>(count) * SplineSteps);
    for (int k = 0; k < count * SplineSteps; ++k) {
        vertices.push_back(splineVertex(p, count, k, static_cast<float>(width), static_cast<float>(height)));
    }
    return vertices;
}

// Inside by crossings, distance to the polygon.
Pixel maskSpline(const std::vector<float>& p, const std::vector<std::array<float, 2>>& vertices,
                 int x, int y) {
    const float px = static_cast<float>(x) + 0.5F;
    const float py = static_cast<float>(y) + 0.5F;
    bool inside = false;
    float nearest = 1e30F;
    const std::size_t n = vertices.size();
    for (std::size_t i = 0; i < n; ++i) {
        const std::array<float, 2>& a = vertices[i];
        const std::array<float, 2>& b = vertices[(i + 1) % n];
        const float ex = b[0] - a[0];
        const float ey = b[1] - a[1];
        const float wx = px - a[0];
        const float wy = py - a[1];
        const float t = std::clamp((wx * ex + wy * ey) / std::max(ex * ex + ey * ey, 1e-12F),
                                   0.0F, 1.0F);
        const float rx = wx - ex * t;
        const float ry = wy - ey * t;
        nearest = std::min(nearest, std::sqrt(rx * rx + ry * ry));
        if ((a[1] > py) != (b[1] > py)) {
            const float crossing = a[0] + (py - a[1]) * ex / ey;
            if (px < crossing) {
                inside = !inside;
            }
        }
    }
    return maskValue(maskCoverage((inside ? -nearest : nearest) - p[MaskSplineCurve - 1], p[1], &p[MaskSplineCurve]), p[2],
                     p[3]);
}

Pixel maskInvert(const Pixel& texel) {
    const float m = 1.0F - std::clamp(texel[3], 0.0F, 1.0F);
    return {m, m, m, m};
}

namespace {

// How deep the pixel lies in shape `s`: 0 at the outer end of its feather, 1 at
// the inner one. Distance to the nearest edge, inside by crossings.
float pathDepth(const std::vector<float>& p, std::size_t s, float px, float py, float w, float h) {
    using namespace MaskPathProgram;
    const std::size_t shape = Header + s * ShapeFloats;
    const auto firstChunk = static_cast<std::size_t>(p[shape]);
    const int chunks = static_cast<int>(p[shape + 1]);
    const float halfStroke = p[shape + 3];
    float nearest = 1e30F; // squared
    float feather = 0.0F;  // of the nearest place
    bool inside = false;
    for (int c = 0; c < chunks; ++c) {
        const float* chunk = &p[firstChunk + static_cast<std::size_t>(c) * ChunkFloats];
        const float minX = chunk[2] * w;
        const float minY = chunk[3] * h;
        const float maxX = chunk[4] * w;
        const float maxY = chunk[5] * h;
        const float bx = std::max({minX - px, px - maxX, 0.0F});
        const float by = std::max({minY - py, py - maxY, 0.0F});
        const bool crosses = py >= minY && py <= maxY && px <= maxX;
        if (!crosses && bx * bx + by * by >= nearest) {
            continue; // neither nearer nor crossed by the ray
        }
        const float* v = &p[static_cast<std::size_t>(chunk[0])];
        for (int e = 0; e < static_cast<int>(chunk[1]); ++e, v += VertexFloats) {
            const float* next = v + VertexFloats;
            const float ax = v[0] * w;
            const float ay = v[1] * h;
            const float ex = next[0] * w - ax;
            const float ey = next[1] * h - ay;
            const float wx = px - ax;
            const float wy = py - ay;
            const float t = std::clamp((wx * ex + wy * ey) / std::max(ex * ex + ey * ey, 1e-12F), 0.0F, 1.0F);
            const float rx = wx - ex * t;
            const float ry = wy - ey * t;
            if (const float d = rx * rx + ry * ry; d < nearest) {
                nearest = d;
                feather = (v[2] + (next[2] - v[2]) * t) * h;
            }
            if ((ay > py) != (next[1] * h > py) && px < ax + (py - ay) * ex / ey) {
                inside = !inside;
            }
        }
    }
    const float edge = std::sqrt(nearest);
    // A shape that is taken away shrinks where the mask grows.
    const float grown = static_cast<int>(p[shape + 2]) == 1 ? -p[6] : p[6];
    const float d = (halfStroke > 0.0F ? edge - halfStroke : (inside ? -edge : edge)) - grown;
    const float whole = p[1] + feather;
    return whole <= 0.0F ? (d <= 0.0F ? 1.0F : 0.0F) : std::clamp((0.5F * p[1] + feather - d) / whole, 0.0F, 1.0F);
}

} // namespace

// Union = the deeper one, intersection the shallower, for every moment of the
// shutter; the mask is their mean.
Pixel maskPath(const std::vector<float>& p, int width, int height, int x, int y) {
    const auto shapes = static_cast<std::size_t>(p[0]);
    const auto moments = static_cast<std::size_t>(p[5]);
    const float* curve = &p[static_cast<std::size_t>(p[4])];
    float sum = 0.0F;
    for (std::size_t moment = 0; moment < moments; ++moment) {
        float depth = 0.0F;
        for (std::size_t s = moment * shapes; s < (moment + 1) * shapes; ++s) {
            const float own = pathDepth(p, s, static_cast<float>(x) + 0.5F, static_cast<float>(y) + 0.5F, static_cast<float>(width),
                                        static_cast<float>(height));
            const int combine = static_cast<int>(p[MaskPathProgram::Header + s * MaskPathProgram::ShapeFloats + 2]);
            depth = combine == 1 ? std::min(depth, 1.0F - own) : combine == 2 ? std::min(depth, own) : std::max(depth, own);
        }
        sum += curve[0] >= 1.0F ? MathCurve::evaluate(curve, depth) : depth * depth * (3.0F - 2.0F * depth);
    }
    return maskValue(sum / static_cast<float>(moments), p[2], p[3]);
}

Pixel maskMix(const Pixel& mask, const Pixel& effected, const Pixel& input) {
    const float m = std::clamp(mask[3], 0.0F, 1.0F);
    const Pixel e = premultiply(effected);
    const Pixel a = premultiply(input);
    Pixel sum{};
    for (std::size_t c = 0; c < 4; ++c) {
        sum[c] = a[c] * (1.0F - m) + e[c] * m;
    }
    return unpremultiply(sum);
}

Pixel maskApply(const Pixel& mask, const Pixel& picture) {
    return {picture[0], picture[1], picture[2], picture[3] * std::clamp(mask[3], 0.0F, 1.0F)};
}

namespace {

float smooth(float t) {
    t = std::clamp(t, 0.0F, 1.0F);
    return t * t * (3.0F - 2.0F * t);
}

constexpr float MinimumSoftness = 1e-3F;

// Rec. 709 Cb / Cr of a colour scaled to a maximum of 1: independent of the
// exposure, so an unevenly lit screen keeps its key.
std::array<float, 2> chroma(float r, float g, float b) {
    const float scale = 1.0F / std::max({r, g, b, 1e-4F});
    const float luma = 0.2126F * r + 0.7152F * g + 0.0722F * b;
    return {(b - luma) * scale / 1.8556F, (r - luma) * scale / 1.5748F};
}

} // namespace

Pixel keyer(const std::vector<float>& p, const Pixel& texel) {
    float m = 0.0F;
    if (p[0] > 0.5F) {
        const std::array<float, 2> key = chroma(p[1], p[2], p[3]);
        const std::array<float, 2> c = chroma(texel[0], texel[1], texel[2]);
        const float dx = c[0] - key[0];
        const float dy = c[1] - key[1];
        m = smooth((std::sqrt(dx * dx + dy * dy) - p[4]) / std::max(p[5], MinimumSoftness));
    } else {
        const float luma = texel[0] * p[1] + texel[1] * p[2] + texel[2] * p[3];
        m = smooth((luma - p[4]) / std::max(p[5], MinimumSoftness)) *
            (1.0F - smooth((luma - p[6]) / std::max(p[7], MinimumSoftness)));
    }
    if (p[8] > 0.5F) {
        m = 1.0F - m;
    }
    m *= std::clamp(texel[3], 0.0F, 1.0F);
    return {m, m, m, m};
}

Pixel morphology(const std::vector<float>& p, const Frame& source, int x, int y) {
    const float radius = std::abs(p[0]);
    const bool grow = p[0] > 0.0F;
    const int whole = static_cast<int>(std::floor(radius));
    const int dx = p[1] > 0.5F ? 0 : 1;
    const int dy = 1 - dx;
    float value = std::clamp(source.fetch(x, y)[3], 0.0F, 1.0F);
    float wider = value;
    for (int i = 1; i <= whole + 1; ++i) {
        for (const int sign : {-1, 1}) {
            const float a = std::clamp(
                source.fetchBorder(x + sign * i * dx, y + sign * i * dy)[3], 0.0F, 1.0F);
            wider = grow ? std::max(wider, a) : std::min(wider, a);
        }
        if (i == whole) {
            value = wider;
        }
    }
    const float fraction = radius - static_cast<float>(whole);
    const float m = value + (wider - value) * fraction;
    return {m, m, m, m};
}

} // namespace EffectKernels
