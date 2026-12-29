#include "DefocusKernels.h"

#include "backend/Effects/Defocus/DefocusProgram.h"

#include <cmath>

namespace EffectKernels {

namespace {

using namespace DefocusProgram;

float smooth(float low, float high, float x) {
    const float t = std::clamp((x - low) / (high - low), 0.0F, 1.0F);
    return t * t * (3.0F - 2.0F * t);
}

// How far a radius is in front of the focus (0 .. 1), and in class k.
float frontOf(float coc) { return smooth(0.0F, 1.0F, coc); }
float classOf(float radius) {
    return std::clamp(std::log2(std::max(radius, 1e-3F) / ClassRadius), 0.0F, static_cast<float>(Levels));
}
float inClass(int k, float radius) { return std::max(0.0F, 1.0F - std::abs(classOf(radius) - static_cast<float>(k))); }

enum class Part { None, Front, Behind, Fill };

// What the texel (x, y) of the atlas holds.
struct Place {
    Part part = Part::None;
    int level = 0;
    int x = 0;
    int y = 0;
};

Place placeOf(const Atlas& atlas, int x, int y) {
    const int right = x >= atlas.column ? 1 : 0;
    const int inside = x - right * atlas.column;
    for (int level = 1; level <= Levels; ++level) {
        const int width = Atlas::divided(atlas.width, 1 << level);
        const int row = y - atlas.top[static_cast<std::size_t>(level)];
        if (row < 0 || row >= Atlas::divided(atlas.height, 1 << level)) {
            continue;
        }
        if (inside < width) {
            return {right ? Part::Behind : Part::Front, level, inside, row};
        }
        const int fill = inside - atlas.column / 2;
        if (level >= 2 && !right && fill >= 0 && fill < width) {
            return {Part::Fill, level, fill, row};
        }
    }
    return {};
}

float weightIn(Part part, int level, float coc) {
    const float front = frontOf(coc);
    return part == Part::Fill ? 1.0F - front : (part == Part::Front ? front : 1.0F - front) * inClass(level, std::abs(coc));
}

// Highlights of blurred pixels.
Pixel lit(const Pixel& straight, float radius, float gain, float threshold) {
    Pixel result = premultiply(straight);
    if (gain > 0.0F) {
        const float peak = std::max({straight[0], straight[1], straight[2]});
        const float over = std::max(peak - threshold, 0.0F) / std::max(peak, 1e-6F) * gain * smooth(0.5F, 2.0F, radius);
        for (std::size_t c = 0; c < 3; ++c) {
            result[c] *= 1.0F + over;
        }
    }
    return result;
}

struct Aperture {
    const std::vector<float>& p;
    float eyeX = 0.0F; // middle of the second disc of a cat's eye, radii
    float eyeY = 0.0F;
    float share = 1.0F;

    // The share of a disc of `radius` texels around (0, 0) at (x, y).
    float at(float x, float y, float radius) const {
        x *= p[Squeeze];
        const float length = std::sqrt(x * x + y * y);
        float distance = length;
        const int blades = static_cast<int>(p[Blades]);
        if (blades > 0) {
            const float tx = p[TurnCos] * x + p[TurnSin] * y;
            const float ty = -p[TurnSin] * x + p[TurnCos] * y;
            const float wedge = 6.2831853F / static_cast<float>(blades);
            float along = 0.0F;
            for (int blade = 0; blade < blades; ++blade) {
                const float angle = static_cast<float>(blade) * wedge;
                along = std::max(along, tx * std::cos(angle) + ty * std::sin(angle));
            }
            // straight edge: cos(wedge / 2) * length / along of the circle
            const float edge = std::cos(0.5F * wedge) * length / std::max(along, 1e-6F);
            distance = length / std::max(edge + (1.0F - edge) * p[Curvature], 1e-6F);
        }
        float result = std::clamp(radius - distance + 0.5F, 0.0F, 1.0F);
        if (eyeX != 0.0F || eyeY != 0.0F) {
            const float ex = x - eyeX * radius;
            const float ey = y - eyeY * radius;
            result *= std::clamp(radius - std::sqrt(ex * ex + ey * ey) + 0.5F, 0.0F, 1.0F);
        }
        return result;
    }
    float area(float radius) const { return std::max(3.14159265F * (radius * radius + 1.0F / 12.0F) * share, 1.0F); }
};

struct Sum {
    Pixel colour{};
    float weight = 0.0F;

    void add(const Pixel& value, float w) {
        for (std::size_t c = 0; c < 4; ++c) {
            colour[c] += value[c] * w;
        }
        weight += w;
    }
};

} // namespace

Pixel defocusCoc(const std::vector<float>& p, const Pixel& depth) {
    const float value = depth[3] > 0.0F ? depth[static_cast<std::size_t>(std::clamp(p[Channel], 0.0F, 3.0F))] : 0.0F;
    const bool there = depth[3] > 0.0F;
    const float z = there ? distanceOf(value, static_cast<Depth>(static_cast<int>(p[Convention])), p[Near], p[Far]) : INFINITY;
    const float front = std::max(p[Focus] - p[HalfZone], 1e-6F);
    const float behind = std::max(p[Focus] + p[HalfZone], 1e-6F);
    float radius = 0.0F;
    if (!std::isfinite(z)) {
        radius = -p[Infinity];
    } else if (z < front) {
        radius = p[Infinity] * (front / z - 1.0F);
    } else if (z > behind) {
        radius = p[Infinity] * (behind / z - 1.0F);
    }
    radius = std::clamp(radius, -p[Limit], p[Limit]);
    return {radius, radius, radius, 1.0F};
}

Pixel defocusPack(const Frame& coc, int x, int y) {
    const Atlas atlas({coc.width(), coc.height()});
    Pixel result{};
    if (x < atlas.width && y < atlas.height) {
        result[0] = coc.fetch(x, y)[0];
    }
    if (const Place place = placeOf(atlas, x, y); place.part != Part::None) {
        const int size = 1 << place.level;
        const int endX = std::min((place.x + 1) * size, atlas.width);
        const int endY = std::min((place.y + 1) * size, atlas.height);
        float weights = 0.0F;
        float radii = 0.0F;
        for (int row = place.y * size; row < endY; ++row) {
            for (int column = place.x * size; column < endX; ++column) {
                const float c = coc.fetch(column, row)[0];
                const float w = weightIn(place.part, place.level, c);
                weights += w;
                radii += w * std::abs(c);
            }
        }
        result[1] = weights > 0.0F ? radii / weights : 0.0F;
        result[2] = weights / static_cast<float>((endX - place.x * size) * (endY - place.y * size));
    }
    // Classes of a tile: in front, and one column further those behind.
    const int right = x >= atlas.column ? 1 : 0;
    const int tileX = x - right * atlas.column;
    if (tileX < Atlas::divided(atlas.width, TileSize) && y < Atlas::divided(atlas.height, TileSize)) {
        int mask = 0;
        for (int row = y * TileSize; row < std::min((y + 1) * TileSize, atlas.height); ++row) {
            for (int column = tileX * TileSize; column < std::min((tileX + 1) * TileSize, atlas.width); ++column) {
                const float c = coc.fetch(column, row)[0];
                if (right ? c >= 1.0F : c <= 0.0F) {
                    continue;
                }
                const float at = classOf(std::abs(c));
                mask |= (1 << static_cast<int>(std::floor(at))) | (1 << static_cast<int>(std::ceil(at)));
            }
        }
        result[3] = static_cast<float>(mask);
    }
    return result;
}

Pixel defocusLevels(const std::vector<float>& p, const Frame& pack, const Frame& picture, int x, int y) {
    const Atlas atlas({picture.width(), picture.height()});
    if (const Place place = placeOf(atlas, x, y); place.part != Part::None) {
        const int size = 1 << place.level;
        Sum sum;
        for (int row = place.y * size; row < std::min((place.y + 1) * size, atlas.height); ++row) {
            for (int column = place.x * size; column < std::min((place.x + 1) * size, atlas.width); ++column) {
                const float c = pack.fetch(column, row)[0];
                const float w = weightIn(place.part, place.level, c);
                if (w > 0.0F) {
                    sum.add(lit(picture.fetch(column, row), std::abs(c), p[Gain], p[Threshold]), w);
                }
            }
        }
        for (float& value : sum.colour) {
            value = sum.weight > 0.0F ? value / sum.weight : 0.0F;
        }
        return sum.colour;
    }
    // The classes that reach a tile.
    const int tileX = x - atlas.column - atlas.column / 2;
    const int tileY = y - atlas.top[2];
    const int columns = Atlas::divided(atlas.width, TileSize);
    const int rows = Atlas::divided(atlas.height, TileSize);
    if (tileX < 0 || tileX >= columns || tileY < 0 || tileY >= rows) {
        return {};
    }
    std::array<int, 2> masks{};
    const int most = 1 << (Levels - 1);
    for (int dy = -most; dy <= most; ++dy) {
        for (int dx = -most; dx <= most; ++dx) {
            const int tx = tileX + dx;
            const int ty = tileY + dy;
            if (tx < 0 || tx >= columns || ty < 0 || ty >= rows) {
                continue;
            }
            const int away = std::max(std::abs(dx), std::abs(dy));
            int reaching = 0; // classes whose discs span that many tiles
            for (int k = 0; k <= Levels; ++k) {
                reaching |= away <= std::max(1, (1 << k) / 2) ? 1 << k : 0;
            }
            masks[0] |= static_cast<int>(pack.fetch(tx, ty)[3]) & reaching;
            masks[1] |= static_cast<int>(pack.fetch(tx + atlas.column, ty)[3]) & reaching;
        }
    }
    return {static_cast<float>(masks[0]), static_cast<float>(masks[1]), 0.0F, 1.0F};
}

Pixel defocusGather(const std::vector<float>& p, const Frame& picture, const Frame& pack, const Frame& levels, int x, int y) {
    const Atlas atlas({picture.width(), picture.height()});
    const Pixel& own = picture.fetch(x, y);
    const float radius = std::abs(pack.fetch(x, y)[0]);
    const Pixel masks = levels.fetch(atlas.column + atlas.column / 2 + x / TileSize, atlas.top[2] + y / TileSize);
    const int inFront = static_cast<int>(masks[0]);
    const int behind = static_cast<int>(masks[1]);
    if (inFront == 0 && radius < 0.5F) {
        return own;
    }
    Aperture aperture{p};
    aperture.share = p[Share];
    if (p[CatsEye] > 0.0F) {
        // Towards the edge a second disc cuts the first from outside.
        const float qx = (((static_cast<float>(x) + 0.5F) / static_cast<float>(atlas.width) - p[Format]) / p[Format + 2] * 2.0F - 1.0F) * 0.70710678F;
        const float qy = (((static_cast<float>(y) + 0.5F) / static_cast<float>(atlas.height) - p[Format + 1]) / p[Format + 3] * 2.0F - 1.0F) * 0.70710678F;
        aperture.eyeX = p[CatsEye] * qx;
        aperture.eyeY = p[CatsEye] * qy;
        const float half = std::min(0.5F * std::sqrt(aperture.eyeX * aperture.eyeX + aperture.eyeY * aperture.eyeY), 0.999F);
        aperture.share *= 0.63661977F * (std::acos(half) - half * std::sqrt(1.0F - half * half));
    }
    // One class: every texel whose disc covers this pixel.
    const auto collect = [&](int k, bool front, float limit, Sum* sum) {
        const auto texel = static_cast<float>(1 << k);
        const float ux = (static_cast<float>(x) + 0.5F) / texel;
        const float uy = (static_cast<float>(y) + 0.5F) / texel;
        const float reach = std::min(std::min(2.0F * ClassRadius * texel, p[MaximumPx]), limit) / texel + 1.0F;
        const int width = Atlas::divided(atlas.width, 1 << k);
        const int height = Atlas::divided(atlas.height, 1 << k);
        const int left = front ? 0 : atlas.column;
        for (int row = static_cast<int>(std::floor(uy - reach)); row <= static_cast<int>(std::floor(uy + reach)); ++row) {
            for (int column = static_cast<int>(std::floor(ux - reach)); column <= static_cast<int>(std::floor(ux + reach)); ++column) {
                const int cx = std::clamp(column, 0, width - 1);
                const int cy = std::clamp(row, 0, height - 1);
                float weight = 0.0F;
                float r = 0.0F;
                if (k == 0) {
                    const float c = pack.fetch(cx, cy)[0];
                    weight = weightIn(front ? Part::Front : Part::Behind, 0, c);
                    r = std::abs(c);
                } else {
                    const Pixel& at = pack.fetch(left + cx, atlas.top[static_cast<std::size_t>(k)] + cy);
                    weight = at[2];
                    r = at[1];
                }
                if (weight <= 0.0F) {
                    continue;
                }
                const float disc = std::max(std::min(r, limit) / texel, 0.5F);
                weight *= aperture.at(ux - static_cast<float>(column) - 0.5F, uy - static_cast<float>(row) - 0.5F, disc) / aperture.area(disc);
                if (weight > 0.0F) {
                    sum->add(k == 0 ? lit(picture.fetch(cx, cy), r, p[Gain], p[Threshold])
                                    : levels.fetch(left + cx, atlas.top[static_cast<std::size_t>(k)] + cy), weight);
                }
            }
        }
    };
    Sum front;
    Sum back;
    const int deepest = static_cast<int>(std::ceil(classOf(radius)));
    for (int k = 0; k <= Levels; ++k) {
        if (inFront & (1 << k)) {
            collect(k, true, 1e9F, &front);
        }
        // What lies behind this pixel is no wider here than the pixel itself.
        if (k <= deepest + 1 && (behind & (1 << k))) {
            collect(k, false, std::max(radius, 0.5F), &back);
        }
    }
    if (front.weight <= 0.0F && radius < 0.5F) {
        return own; // to the bit
    }
    // The whole of a surface may add up to a little less than 1.
    const float cover = std::min(front.weight * 1.06F, 1.0F);
    if (cover < 1.0F && back.weight < 1e-3F) {
        // Uncovered by a blurred edge: what lies around it further back.
        const int k = std::clamp(static_cast<int>(std::ceil(classOf(radius))), 2, Levels);
        const auto texel = static_cast<float>(1 << k);
        const float ux = (static_cast<float>(x) + 0.5F) / texel;
        const float uy = (static_cast<float>(y) + 0.5F) / texel;
        const float reach = std::max(radius / texel, 1.0F) + 1.0F;
        const int width = Atlas::divided(atlas.width, 1 << k);
        const int height = Atlas::divided(atlas.height, 1 << k);
        for (int row = static_cast<int>(std::floor(uy - reach)); row <= static_cast<int>(std::floor(uy + reach)); ++row) {
            for (int column = static_cast<int>(std::floor(ux - reach)); column <= static_cast<int>(std::floor(ux + reach)); ++column) {
                if (column < 0 || column >= width || row < 0 || row >= height) {
                    continue;
                }
                const int ax = atlas.column / 2 + column;
                const int ay = atlas.top[static_cast<std::size_t>(k)] + row;
                const float dx = ux - static_cast<float>(column) - 0.5F;
                const float dy = uy - static_cast<float>(row) - 0.5F;
                const float nearer = std::max(1.0F - std::sqrt(dx * dx + dy * dy) / (reach + 0.5F), 0.0F);
                const float weight = pack.fetch(ax, ay)[2] * nearer * nearer;
                if (weight > 0.0F) {
                    back.add(levels.fetch(ax, ay), weight);
                }
            }
        }
    }
    Pixel sum{};
    const bool hasBack = back.weight > 0.0F;
    const float share = !hasBack ? 1.0F : cover;
    for (std::size_t c = 0; c < 4; ++c) {
        sum[c] = (front.weight > 0.0F ? front.colour[c] / front.weight * share : 0.0F) +
                 (hasBack ? back.colour[c] / back.weight * (1.0F - cover) : 0.0F);
    }
    sum[3] = std::clamp(sum[3], 0.0F, 1.0F);
    return front.weight > 0.0F || hasBack ? unpremultiply(sum) : own;
}

} // namespace EffectKernels
