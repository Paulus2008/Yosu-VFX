#include "WarpKernels.h"

#include "SamplingKernels.h"
#include "backend/Effects/Warp/WarpProgram.h"

#include <cmath>
#include <optional>

namespace EffectKernels {

namespace {

// A slightly smaller picture keeps its sharp filter; from the first to the
// second minification it gives way to the average over the footprint, so no
// edge of sharpness runs through a bent picture (shader: the same names).
constexpr float SharpUpTo = 1.25F;
constexpr float AveragedFrom = 1.75F;

Pixel warpSample(const Frame& frame, float ix, float iy, std::array<float, 4> j, float filter) {
    const float longest = std::sqrt(std::max(j[0] * j[0] + j[1] * j[1], j[2] * j[2] + j[3] * j[3]));
    const float averaged = std::clamp((longest - SharpUpTo) / (AveragedFrom - SharpUpTo), 0.0F, 1.0F);
    Pixel sum{};
    if (averaged < 1.0F) {
        sum = footprintSum(frame, ix, iy, 0.0F, 0.0F, 0.0F, 0.0F, 0, filter);
    }
    if (averaged > 0.0F) {
        const Pixel wide = footprintSum(frame, ix, iy, j[0], j[1], j[2], j[3], 0, filter);
        for (std::size_t c = 0; c < 4; ++c) {
            sum[c] += (wide[c] - sum[c]) * averaged;
        }
    }
    sum[3] = std::clamp(sum[3], 0.0F, 1.0F);
    return unpremultiply(sum);
}

struct Ray {
    float x;
    float y;
    // Change of it per step of the output position.
    std::array<float, 4> j{};
};

// Jacobian entries a, b, b, d of the polynomial at (x, y).
std::array<float, 3> lensSlopes(const float* k, float x, float y, float radial) {
    const float r2 = x * x + y * y;
    const float slope = 2.0F * (k[0] + r2 * (2.0F * k[1] + r2 * 3.0F * k[2]));
    return {radial + x * x * slope + 2.0F * k[3] * y + 6.0F * k[4] * x, x * y * slope + 2.0F * k[3] * x + 2.0F * k[4] * y,
            radial + y * y * slope + 6.0F * k[3] * y + 2.0F * k[4] * x};
}

float lensRadial(const float* k, float r2) { return 1.0F + r2 * (k[0] + r2 * (k[1] + r2 * k[2])); }

std::optional<Ray> lensRay(const float* p, float x, float y) {
    const float* k = p + LensProgram::K1;
    const float limit = p[LensProgram::Limit];
    const int mode = static_cast<int>(p[LensProgram::Mode] + 0.5F);
    const auto lens = [k](float u, float v, float radial) {
        const float r2 = u * u + v * v;
        return std::array<float, 2>{u * radial + 2.0F * k[3] * u * v + k[4] * (r2 + 2.0F * u * u),
                                    v * radial + k[3] * (r2 + 2.0F * v * v) + 2.0F * k[4] * u * v};
    };
    if ((mode & 1) == 0) {
        const float r2 = x * x + y * y;
        if (r2 > limit) {
            return std::nullopt;
        }
        const float radial = lensRadial(k, r2);
        const std::array<float, 2> to = lens(x, y, radial);
        const std::array<float, 3> s = lensSlopes(k, x, y, radial);
        return Ray{to[0], to[1], {s[0], s[1], s[1], s[2]}};
    }
    float ux = x;
    float uy = y;
    if (const float r2 = x * x + y * y; r2 > 0.8F * limit) {
        const float scale = std::sqrt(0.8F * limit / r2);
        ux *= scale;
        uy *= scale;
    }
    std::array<float, 3> s{1.0F, 0.0F, 1.0F};
    float determinant = 1.0F;
    for (int i = 0; i < LensModel::Iterations; ++i) {
        const float radial = lensRadial(k, ux * ux + uy * uy);
        const std::array<float, 2> at = lens(ux, uy, radial);
        s = lensSlopes(k, ux, uy, radial);
        determinant = s[0] * s[2] - s[1] * s[1];
        if (std::abs(determinant) < 1e-6F) {
            return std::nullopt;
        }
        const float ex = at[0] - x;
        const float ey = at[1] - y;
        ux -= (s[2] * ex - s[1] * ey) / determinant;
        uy -= (s[0] * ey - s[1] * ex) / determinant;
    }
    const std::array<float, 2> back = lens(ux, uy, lensRadial(k, ux * ux + uy * uy));
    if (!(std::abs(back[0] - x) + std::abs(back[1] - y) < 1e-3F) || ux * ux + uy * uy > limit) {
        return std::nullopt;
    }
    return Ray{ux, uy, {s[2] / determinant, -s[1] / determinant, -s[1] / determinant, s[0] / determinant}};
}

} // namespace

Pixel lensDistorted(const std::vector<float>& p, const Frame& frame, int x, int y) {
    using namespace LensProgram;
    const auto w = static_cast<float>(frame.width());
    const auto h = static_cast<float>(frame.height());
    const std::optional<Ray> ray = lensRay(p.data(), (static_cast<float>(x) + 0.5F) / w * p[Across] + p[AcrossShift],
                                           (static_cast<float>(y) + 0.5F) / h * p[Down] + p[DownShift]);
    if (!ray) {
        return {};
    }
    const float u = ray->x * p[ReadAcross] + p[ReadAcrossShift];
    const float v = ray->y * p[ReadDown] + p[ReadDownShift];
    if (p[LensProgram::Mode] > 1.5F) {
        return {u, 1.0F - v, 0.0F, 1.0F};
    }
    // Texels per output pixel: shares per share, times the size.
    const float acrossX = p[Across] * p[ReadAcross];
    const float acrossY = p[Across] * p[ReadDown] * h / w;
    const float downX = p[Down] * p[ReadAcross] * w / h;
    const float downY = p[Down] * p[ReadDown];
    return warpSample(frame, u * w - 0.5F, v * h - 0.5F,
                      {ray->j[0] * acrossX, ray->j[1] * acrossY, ray->j[2] * downX, ray->j[3] * downY}, p[Filter]);
}

Pixel gridWarped(const std::vector<float>& p, const Frame& frame, int x, int y) {
    using namespace GridProgram;
    const auto w = static_cast<float>(frame.width());
    const auto h = static_cast<float>(frame.height());
    const auto columns = static_cast<int>(p[Columns]);
    const auto rows = static_cast<int>(p[Rows]);
    const float* source = p.data() + Header;
    const float* target = source + columns * rows * WarpPointFloats;
    const float* lattice = target + columns * rows * WarpPointFloats;
    // Shares of the format.
    const float px = ((static_cast<float>(x) + 0.5F) / w - p[Format]) / p[Format + 2];
    const float py = ((static_cast<float>(y) + 0.5F) / h - p[Format + 1]) / p[Format + 3];
    const Pixel plain = frame.fetch(x, y);
    const Pixel beyond = p[Outside] > 0.5F ? plain : Pixel{};
    const float gx = (px - p[Bounds]) / (p[Bounds + 2] - p[Bounds]) * static_cast<float>(Lattice - 1);
    const float gy = (py - p[Bounds + 1]) / (p[Bounds + 3] - p[Bounds + 1]) * static_cast<float>(Lattice - 1);
    Pixel warped = beyond;
    if (gx >= -0.01F && gy >= -0.01F && gx <= static_cast<float>(Lattice) - 0.99F && gy <= static_cast<float>(Lattice) - 0.99F) {
        const int cx = std::clamp(static_cast<int>(std::floor(gx)), 0, Lattice - 2);
        const int cy = std::clamp(static_cast<int>(std::floor(gy)), 0, Lattice - 2);
        const float fx = gx - static_cast<float>(cx);
        const float fy = gy - static_cast<float>(cy);
        const float* node = lattice + (cy * Lattice + cx) * 2;
        std::array<float, 2> st{};
        for (int axis = 0; axis < 2; ++axis) {
            const float top = node[axis] + (node[2 + axis] - node[axis]) * fx;
            const float bottom = node[Lattice * 2 + axis] + (node[Lattice * 2 + 2 + axis] - node[Lattice * 2 + axis]) * fx;
            st[static_cast<std::size_t>(axis)] = top + (bottom - top) * fy;
        }
        const auto highS = static_cast<float>(columns - 1);
        const auto highT = static_cast<float>(rows - 1);
        WarpMesh::Surface at = WarpMesh::surface(target, columns, rows, st[0], st[1]);
        float determinant = 0.0F;
        for (int step = 0; step < Steps; ++step) {
            determinant = at.ds[0] * at.dt[1] - at.ds[1] * at.dt[0];
            if (std::abs(determinant) < 1e-12F) {
                break;
            }
            const float ex = at.at[0] - px;
            const float ey = at.at[1] - py;
            // Half a patch at most, and never far from the mesh.
            st[0] = std::clamp(st[0] - std::clamp((at.dt[1] * ex - at.dt[0] * ey) / determinant, -0.5F, 0.5F), -0.5F, highS + 0.5F);
            st[1] = std::clamp(st[1] - std::clamp((at.ds[0] * ey - at.ds[1] * ex) / determinant, -0.5F, 0.5F), -0.5F, highT + 0.5F);
            at = WarpMesh::surface(target, columns, rows, st[0], st[1]);
        }
        determinant = at.ds[0] * at.dt[1] - at.ds[1] * at.dt[0];
        constexpr float Reach = 1e-3F; // on the border counts as inside
        const bool inside = st[0] >= -Reach && st[1] >= -Reach && st[0] <= highS + Reach && st[1] <= highT + Reach &&
                            std::abs(at.at[0] - px) * w * p[Format + 2] < 0.5F && std::abs(at.at[1] - py) * h * p[Format + 3] < 0.5F &&
                            std::abs(determinant) > 1e-12F;
        if (inside) {
            const WarpMesh::Surface from = WarpMesh::surface(source, columns, rows, st[0], st[1]);
            // d(s, t) / d(output), then d(source) / d(output), in pixels.
            const float sx = at.dt[1] / determinant;
            const float sy = -at.dt[0] / determinant;
            const float tx = -at.ds[1] / determinant;
            const float ty = at.ds[0] / determinant;
            const float shape = w * p[Format + 2] / (h * p[Format + 3]);
            warped = warpSample(frame, (from.at[0] * p[Format + 2] + p[Format]) * w - 0.5F,
                                (from.at[1] * p[Format + 3] + p[Format + 1]) * h - 0.5F,
                                {from.ds[0] * sx + from.dt[0] * tx, (from.ds[1] * sx + from.dt[1] * tx) / shape,
                                 (from.ds[0] * sy + from.dt[0] * ty) * shape, from.ds[1] * sy + from.dt[1] * ty},
                                p[Filter]);
        }
    }
    if (p[Mix] >= 1.0F) {
        return warped;
    }
    const Pixel a = premultiply(plain);
    const Pixel b = premultiply(warped);
    Pixel sum{};
    for (std::size_t c = 0; c < 4; ++c) {
        sum[c] = a[c] + (b[c] - a[c]) * p[Mix];
    }
    return unpremultiply(sum);
}

Pixel cornerPinned(const std::vector<float>& p, const Frame& level, const Frame& full, int x, int y) {
    using namespace PinProgram;
    const auto w = static_cast<float>(full.width());
    const auto h = static_cast<float>(full.height());
    const int moments = std::clamp(static_cast<int>(p[Moments] + 0.5F), 1, MaximumMoments);
    const float smaller = std::exp2(p[Level]);
    const float ox = (static_cast<float>(x) + 0.5F - 0.5F * w) / h;
    const float oy = (static_cast<float>(y) + 0.5F - 0.5F * h) / h;
    Pixel sum{};
    for (int moment = 0; moment < moments; ++moment) {
        const float* m = p.data() + Matrices + moment * 9;
        const float X = m[0] * ox + m[1] * oy + m[2];
        const float Y = m[3] * ox + m[4] * oy + m[5];
        const float Z = m[6] * ox + m[7] * oy + m[8];
        if (!(Z > 1e-6F)) {
            continue; // behind the projection centre
        }
        const float zz = Z * Z;
        const float ix = X / Z * h + 0.5F * w;
        const float iy = Y / Z * h + 0.5F * h;
        const float jxx = (m[0] * Z - X * m[6]) / zz;
        const float jxy = (m[3] * Z - Y * m[6]) / zz;
        const float jyx = (m[1] * Z - X * m[7]) / zz;
        const float jyy = (m[4] * Z - Y * m[7]) / zz;
        const float longest = std::sqrt(std::max(jxx * jxx + jxy * jxy, jyx * jyx + jyy * jyy));
        const auto taps = static_cast<float>(FootprintTaps);
        const float far = smaller > 1.5F ? std::clamp((longest - 0.75F * taps) / (0.25F * taps), 0.0F, 1.0F) : 0.0F;
        if (far < 1.0F) {
            const Pixel near = footprintSum(full, ix - 0.5F, iy - 0.5F, jxx, jxy, jyx, jyy, 0, p[Filter]);
            for (std::size_t c = 0; c < 4; ++c) {
                sum[c] += near[c] * (1.0F - far);
            }
        }
        if (far > 0.0F) {
            const Pixel distant = footprintSum(level, ix / smaller - 0.5F, iy / smaller - 0.5F, jxx / smaller, jxy / smaller,
                                               jyx / smaller, jyy / smaller, 0, SampleFilter::Bilinear);
            for (std::size_t c = 0; c < 4; ++c) {
                sum[c] += distant[c] * far;
            }
        }
    }
    for (float& value : sum) {
        value /= static_cast<float>(moments);
    }
    sum[3] = std::clamp(sum[3], 0.0F, 1.0F);
    return unpremultiply(sum);
}

namespace {

// A channel of the map: 0 .. 3 = r g b a, 4 = luminance. Where the map is
// transparent it says nothing.
float mapValue(const std::vector<float>& p, const Frame& map, int channel, int x, int y) {
    const Pixel& t = map.fetch(x, y);
    const float value = channel < 4 ? t[static_cast<std::size_t>(std::max(channel, 0))] : 0.2126F * t[0] + 0.7152F * t[1] + 0.0722F * t[2];
    return (value - p[DisplaceProgram::Middle]) * (channel == 3 ? 1.0F : t[3]);
}

// How far the picture moves at a pixel, right and down.
std::array<float, 2> shiftAt(const std::vector<float>& p, const Frame& map, int x, int y) {
    using namespace DisplaceProgram;
    const auto channelX = static_cast<int>(p[ChannelX] + 0.5F);
    const auto channelY = static_cast<int>(p[ChannelY] + 0.5F);
    float dx = 0.0F;
    float dy = 0.0F;
    if (p[Slopes] > 0.5F) {
        dx = (mapValue(p, map, channelX, x + 1, y) - mapValue(p, map, channelX, x - 1, y)) * 0.5F * p[ScaleX];
        dy = (mapValue(p, map, channelY, x, y + 1) - mapValue(p, map, channelY, x, y - 1)) * 0.5F * p[ScaleY];
    } else {
        dx = mapValue(p, map, channelX, x, y) * p[ScaleX];
        dy = -mapValue(p, map, channelY, x, y) * p[ScaleY];
    }
    const float limit = p[Limit];
    // Also catches what is no number.
    return {dx > -limit ? std::min(dx, limit) : -limit, dy > -limit ? std::min(dy, limit) : -limit};
}

} // namespace

Pixel displaced(const std::vector<float>& p, const Frame& map, const Frame& picture, int x, int y) {
    const std::array<float, 2> here = shiftAt(p, map, x, y);
    const std::array<float, 2> left = shiftAt(p, map, x - 1, y);
    const std::array<float, 2> right = shiftAt(p, map, x + 1, y);
    const std::array<float, 2> above = shiftAt(p, map, x, y - 1);
    const std::array<float, 2> below = shiftAt(p, map, x, y + 1);
    return footprint(picture, static_cast<float>(x) - here[0], static_cast<float>(y) - here[1], 1.0F - (right[0] - left[0]) * 0.5F,
                     -(right[1] - left[1]) * 0.5F, -(below[0] - above[0]) * 0.5F, 1.0F - (below[1] - above[1]) * 0.5F,
                     static_cast<int>(p[DisplaceProgram::Edge] + 0.5F), p[DisplaceProgram::Filter]);
}

Pixel shuffled(const std::vector<float>& p, const Pixel& current, const Pixel& held) {
    Pixel out{};
    for (std::size_t c = 0; c < 4; ++c) {
        const auto route = static_cast<int>(p[c] + 0.5F);
        out[c] = route < 4   ? current[static_cast<std::size_t>(std::max(route, 0))]
                 : route < 8 ? held[static_cast<std::size_t>(route - 4)]
                             : static_cast<float>(route == 9);
    }
    return out;
}

} // namespace EffectKernels
