#include "LensFlare.h"

#include "backend/Effects/Stack/EffectChain.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

using namespace FlareProgram;

namespace {

constexpr float Pi = 3.14159265F;

// A ghost of a lens: FlareProgram::GhostFloats.
using Ghost = std::array<float, GhostFloats>;

// Where the reflections between the glasses lie. Coated glass reflects what its
// coating leaves: green, magenta, amber.
const std::vector<Ghost>& ghostsOf(FlareSettings::Lens lens) {
    static const std::vector<Ghost> prime{
        {-0.55F, 0.035F, 0.6F, 1.0F, 0.10F, 0.30F, 0.16F}, {0.28F, 0.020F, 0.3F, 0.6F, 0.35F, 0.20F, 0.40F},
        {0.45F, 0.055F, 0.8F, 1.0F, 0.08F, 0.22F, 0.12F},  {0.80F, 0.090F, 1.0F, 1.2F, 0.10F, 0.14F, 0.20F},
        {1.15F, 0.040F, 0.4F, 0.8F, 0.30F, 0.18F, 0.08F},  {1.60F, 0.170F, 1.4F, 1.6F, 0.05F, 0.08F, 0.07F}};
    static const std::vector<Ghost> zoom{
        {-0.90F, 0.060F, 0.8F, 1.2F, 0.08F, 0.20F, 0.10F}, {-0.60F, 0.025F, 0.3F, 0.6F, 0.30F, 0.16F, 0.08F},
        {-0.30F, 0.016F, 0.2F, 0.5F, 0.20F, 0.30F, 0.40F}, {0.18F, 0.012F, 0.2F, 0.4F, 0.45F, 0.35F, 0.20F},
        {0.35F, 0.034F, 0.7F, 0.8F, 0.10F, 0.28F, 0.14F},  {0.50F, 0.022F, 0.5F, 0.8F, 0.32F, 0.14F, 0.30F},
        {0.66F, 0.070F, 0.9F, 1.0F, 0.09F, 0.18F, 0.11F},  {0.85F, 0.046F, 0.6F, 1.0F, 0.26F, 0.17F, 0.08F},
        {1.05F, 0.110F, 1.2F, 1.3F, 0.07F, 0.12F, 0.15F},  {1.30F, 0.030F, 0.3F, 0.9F, 0.16F, 0.26F, 0.30F},
        {1.55F, 0.080F, 1.0F, 1.4F, 0.12F, 0.08F, 0.14F},  {1.95F, 0.220F, 1.6F, 1.8F, 0.04F, 0.07F, 0.05F}};
    static const std::vector<Ghost> anamorphic{
        {-0.70F, 0.030F, 0.5F, 1.0F, 0.06F, 0.16F, 0.40F}, {0.30F, 0.024F, 0.4F, 0.8F, 0.08F, 0.26F, 0.50F},
        {0.52F, 0.050F, 0.9F, 1.2F, 0.05F, 0.14F, 0.34F},  {0.74F, 0.032F, 0.6F, 1.0F, 0.30F, 0.16F, 0.10F},
        {0.96F, 0.085F, 1.2F, 1.4F, 0.05F, 0.12F, 0.28F},  {1.30F, 0.044F, 0.6F, 1.2F, 0.12F, 0.14F, 0.32F},
        {1.75F, 0.150F, 1.5F, 1.8F, 0.03F, 0.08F, 0.18F}};
    static const std::vector<Ghost> vintage{ // uncoated: warm, strong, badly corrected
        {-0.45F, 0.060F, 0.9F, 2.0F, 0.40F, 0.24F, 0.10F}, {0.32F, 0.040F, 0.5F, 1.8F, 0.50F, 0.30F, 0.14F},
        {0.60F, 0.095F, 1.0F, 2.4F, 0.34F, 0.20F, 0.10F},  {0.95F, 0.140F, 1.2F, 2.8F, 0.26F, 0.16F, 0.12F},
        {1.40F, 0.260F, 1.6F, 3.2F, 0.16F, 0.09F, 0.06F}};
    switch (lens) {
    case FlareSettings::Lens::Prime: return prime;
    case FlareSettings::Lens::Zoom: return zoom;
    case FlareSettings::Lens::Anamorphic: return anamorphic;
    case FlareSettings::Lens::Vintage: break;
    }
    return vintage;
}

float mix(float a, float b, float t) { return a + (b - a) * t; }
float smooth(float low, float high, float x) {
    const float t = std::clamp((x - low) / (high - low), 0.0F, 1.0F);
    return t * t * (3.0F - 2.0F * t);
}

float random(std::uint32_t x, std::uint32_t y, std::uint32_t salt) {
    std::uint32_t h = x * 73856093U ^ y * 19349663U ^ salt * 83492791U;
    h = h * 747796405U + 2891336453U;
    h = ((h >> ((h >> 28U) + 4U)) ^ h) * 277803737U;
    h = (h >> 22U) ^ h;
    return static_cast<float>(h >> 8U) * (1.0F / 16777216.0F);
}

// How far `x`, `y` is out in an iris of `blades`: 1 on its rim if that is 1 away.
float irisRadius(const std::vector<float>& p, float x, float y) {
    const float d = std::sqrt(x * x + y * y);
    const float sector = 2.0F * Pi / p[Blades];
    float turn = (std::atan2(y, x + 1e-9F) + p[Turn]) / sector;
    turn -= std::floor(turn + 0.5F);
    return mix(d * std::cos(turn * sector) / std::cos(0.5F * sector), d, p[Roundness]);
}

// Dust and smears on the front glass at `x`, `y` (heights).
float dust(float x, float y, float scale) {
    float sum = 0.0F;
    for (int layer = 0; layer < 2; ++layer) {
        const float cells = (layer == 0 ? 7.0F : 19.0F) / scale;
        const float gx = x * cells + 512.0F;
        const float gy = y * cells + 512.0F;
        const float cx = std::floor(gx);
        const float cy = std::floor(gy);
        for (int j = -1; j <= 1; ++j) {
            for (int i = -1; i <= 1; ++i) {
                const float ix = cx + static_cast<float>(i);
                const float iy = cy + static_cast<float>(j);
                const auto ux = static_cast<std::uint32_t>(static_cast<std::int32_t>(ix));
                const auto uy = static_cast<std::uint32_t>(static_cast<std::int32_t>(iy));
                const auto salt = static_cast<std::uint32_t>(layer * 4);
                const float dx = gx - ix - random(ux, uy, salt);
                const float dy = gy - iy - random(ux, uy, salt + 1U);
                const float radius = mix(0.08F, 0.42F, random(ux, uy, salt + 2U));
                const float r = std::sqrt(dx * dx + dy * dy) / radius;
                sum += (1.0F - smooth(0.7F, 1.0F, r)) * (0.4F + 0.6F * smooth(0.3F, 1.0F, r)) * random(ux, uy, salt + 3U) *
                       (layer == 0 ? 0.6F : 0.4F);
            }
        }
    }
    return sum;
}

// The light of `light` at `q`; both in heights from the middle of the format.
void addFlare(const std::vector<float>& p, const float* q, const float* light, const float* colour, float* sum) {
    const float vx = q[0] - light[0];
    const float vy = q[1] - light[1];
    const float d = std::sqrt(vx * vx + vy * vy);
    float glow = 0.0F;
    if (p[Glow] > 0.0F) {
        const float r = d / p[GlowSize];
        const float g = 1.0F / (1.0F + 12.0F * r * r);
        glow = p[Glow] * g * g;
    }
    float streak = 0.0F;
    float core = 0.0F;
    if (p[Streak] > 0.0F) {
        const float c = std::cos(p[StreakTurn]);
        const float s = std::sin(p[StreakTurn]);
        const float left = std::max(1.0F - std::abs(vx * c + vy * s) / p[StreakLength], 0.0F);
        const float b = (vy * c - vx * s) / p[StreakThickness];
        const float squared = left * left;
        streak = p[Streak] * squared * (std::exp(-b * b) + 0.18F * std::exp(-0.04F * b * b));
        core = squared * squared * squared;
    }
    float angle = 0.0F;
    float across = 0.0F;
    float reach = 0.0F;
    if (p[Star] > 0.0F) {
        // An even iris has a ray for each blade, an odd one two.
        const float rays = std::fmod(p[Blades], 2.0F) > 0.5F ? 2.0F * p[Blades] : p[Blades];
        const float sector = 2.0F * Pi / rays;
        angle = std::atan2(vy, vx + 1e-9F) + p[Turn];
        float turn = angle / sector;
        turn -= std::floor(turn + 0.5F);
        across = d * std::sin(turn * sector) / (0.0012F + 0.012F * d);
        across = std::exp(-across * across) * d / (d + 0.004F);
        reach = p[StarSize] * (0.75F + 0.25F * std::cos(3.0F * angle + 1.3F));
    }
    for (int c = 0; c < 3; ++c) {
        const float shift = static_cast<float>(1 - c); // red 1, green 0, blue -1
        float value = glow + streak * mix(p[StreakRed + static_cast<std::size_t>(c)], 1.0F, core);
        if (p[Star] > 0.0F) { // red is bent furthest
            const float left = std::max(1.0F - d / (reach * (1.0F + 0.15F * shift)), 0.0F);
            value += p[Star] * across * left * left;
        }
        if (p[Halo] > 0.0F) {
            const float ring = (d - p[HaloSize] * (1.0F + p[Dispersion] * shift)) / (0.035F * p[HaloSize]);
            value += 0.12F * p[Halo] * std::exp(-ring * ring);
        }
        const auto first = Header + static_cast<std::size_t>(p[GivenCount]) * LightFloats;
        for (int index = 0; index < static_cast<int>(p[GhostCount]); ++index) {
            const float* g = p.data() + first + static_cast<std::size_t>(index) * GhostFloats;
            const float part = p[Dispersion] * g[3] * shift;
            const float size = g[1] * (1.0F + part);
            const float gx = (q[0] + light[0] * g[0] * (1.0F + part)) * p[Squeeze] / size;
            const float gy = (q[1] + light[1] * g[0] * (1.0F + part)) / size;
            if (gx * gx + gy * gy > 2.6F) { // beyond the corners of five blades
                continue;
            }
            const float r = irisRadius(p, gx, gy);
            const float rim = smooth(0.7F, 0.97F, r);
            const float rings = 0.5F + 0.5F * std::cos(38.0F * r);
            value += g[4 + c] * (1.0F - smooth(0.93F, 1.0F, r)) * (0.45F + g[2] * rim * rim * (0.75F + 0.25F * rings));
        }
        sum[c] += colour[c] * value;
    }
}

} // namespace

bool FlareProgram::isValid(const std::vector<float>& p) {
    return p.size() >= Header && p[GivenCount] >= 0.0F && p[GivenCount] <= MostGiven && p[GhostCount] >= 0.0F && p[GhostCount] <= MostGhosts &&
           p.size() >= Header + static_cast<std::size_t>(p[GivenCount]) * LightFloats + static_cast<std::size_t>(p[GhostCount]) * GhostFloats;
}

bool LensFlare::append(EffectChain* chain, const FlareSettings& settings) {
    const bool finds = settings.detected > 0;
    std::vector<float> p(Header, 0.0F);
    const auto radians = [](float degrees) { return degrees * Pi / 180.0F; };
    const float strength = settings.intensity;
    p[Detected] = static_cast<float>(std::clamp(settings.detected, 0, MostLights));
    p[FormatWidth] = p[FormatHeight] = 1.0F;
    p[FlareOnly] = settings.flareOnly ? 1.0F : 0.0F;
    p[Blades] = static_cast<float>(std::clamp(settings.blades, 5, 9));
    p[Turn] = radians(settings.bladeTurn);
    p[Roundness] = settings.roundness;
    p[Squeeze] = settings.lens == FlareSettings::Lens::Anamorphic ? 1.8F : 1.0F;
    p[Glow] = 0.6F * strength * settings.glow;
    p[GlowSize] = 0.12F;
    p[Streak] = 0.8F * strength * settings.streak;
    p[StreakLength] = std::max(settings.streakLength, 1e-3F);
    p[StreakThickness] = std::max(settings.streakThickness, 2e-4F);
    std::copy(settings.streakTint.begin(), settings.streakTint.end(), p.begin() + StreakRed);
    p[StreakTurn] = radians(settings.streakTurn);
    p[Star] = strength * settings.star;
    p[StarSize] = std::max(settings.starSize, 1e-3F);
    p[Halo] = strength * settings.halo;
    p[HaloSize] = std::max(settings.haloSize, 1e-3F);
    p[Dispersion] = 0.03F * settings.dispersion;
    p[Dirt] = strength * settings.dirt;
    p[DirtScale] = std::max(settings.dirtScale, 0.05F);
    p[DirtPicture] = settings.dirtPicture ? 1.0F : 0.0F;
    const std::size_t given = std::min<std::size_t>(settings.given.size(), MostGiven);
    p[GivenCount] = static_cast<float>(given);
    for (std::size_t index = 0; index < given; ++index) {
        const FlareLight& light = settings.given[index];
        p.insert(p.end(), {light.at[0], light.at[1], light.colour[0], light.colour[1], light.colour[2]});
    }
    if (settings.ghosts > 0.0F && settings.ghostSize > 0.0F) {
        for (Ghost ghost : ghostsOf(settings.lens)) {
            ghost[1] *= settings.ghostSize;
            for (std::size_t c = 4; c < GhostFloats; ++c) {
                ghost[c] *= 0.5F * strength * settings.ghosts;
            }
            p.insert(p.end(), ghost.begin(), ghost.end());
            p[GhostCount] += 1.0F;
        }
    }
    chain->append({EffectKernel::Push, {}});
    chain->recall(1);
    return (!finds || (chain->append({EffectKernel::FlareTiles, {settings.threshold, settings.softness}}) &&
                       chain->append({EffectKernel::FlareGather, {}}) && chain->append({EffectKernel::FlareLights, {p[Detected]}}))) &&
           chain->append({EffectKernel::FlareDraw, std::move(p)});
}

namespace EffectKernels {

Pixel flareTiles(const std::vector<float>& p, const Frame& picture, int x, int y) {
    const int column = x % Columns;
    const int w = picture.width();
    const int h = picture.height();
    const float threshold = std::max(p[0], 0.0F);
    const float knee = std::max(threshold * std::clamp(p[1], 0.0F, 1.0F), 1e-5F);
    Pixel sum{};
    for (int py = y * h / Rows; py < (y + 1) * h / Rows; ++py) {
        for (int px = column * w / Columns; px < (column + 1) * w / Columns; ++px) {
            const Pixel& texel = picture.fetch(px, py);
            const float rgb[3] = {std::max(texel[0], 0.0F), std::max(texel[1], 0.0F), std::max(texel[2], 0.0F)};
            const float brightness = std::max({rgb[0], rgb[1], rgb[2]});
            float soft = std::clamp(brightness - threshold + knee, 0.0F, 2.0F * knee);
            soft = soft * soft / (4.0F * knee);
            const float share = std::max(soft, brightness - threshold) / std::max(brightness, 1e-5F) * texel[3];
            if (x < Columns) {
                const float weight = share * (0.2126F * rgb[0] + 0.7152F * rgb[1] + 0.0722F * rgb[2]);
                sum[0] += weight * (static_cast<float>(px) + 0.5F) / static_cast<float>(w);
                sum[1] += weight * (static_cast<float>(py) + 0.5F) / static_cast<float>(h);
                sum[2] += weight;
            } else {
                for (std::size_t c = 0; c < 3; ++c) {
                    sum[c] += share * rgb[c];
                }
            }
        }
    }
    const float area = static_cast<float>(w) * static_cast<float>(h);
    return {sum[0] / area, sum[1] / area, sum[2] / area, 1.0F};
}

Pixel flareGather(const Frame& tiles, int x, int y) {
    const int column = x % Columns;
    const int half = x - column;
    const float own = tiles.fetch(column, y)[2];
    Pixel sum{0.0F, 0.0F, 0.0F, 1.0F};
    if (!(own > 0.0F)) {
        return sum;
    }
    for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) {
            if (column + i < 0 || column + i >= Columns || y + j < 0 || y + j >= Rows) {
                continue;
            }
            const float other = tiles.fetch(column + i, y + j)[2];
            const bool before = j < 0 || (j == 0 && i < 0);
            if (other > own || (before && other == own)) {
                return {0.0F, 0.0F, 0.0F, 1.0F};
            }
            const Pixel& there = tiles.fetch(half + column + i, y + j);
            for (std::size_t c = 0; c < 3; ++c) {
                sum[c] += there[c];
            }
        }
    }
    return sum;
}

Pixel flareLights(const std::vector<float>& p, const Frame& gathered, int x, int) {
    const int wanted = x / 2;
    const int count = static_cast<int>(p[0]);
    if (wanted >= count) {
        return {0.0F, 0.0F, 0.0F, 1.0F};
    }
    float last = 1e30F;
    int lastAt = -1;
    int found = -1;
    float weight = 0.0F;
    float left = 0.0F; // of the first light that does not count
    for (int rank = 0; rank <= count; ++rank) {
        float best = 0.0F;
        int bestAt = -1;
        for (int at = 0; at < Columns * Rows; ++at) {
            const float w = gathered.fetch(at % Columns, at / Columns)[2];
            if (w > best && (w < last || (w == last && at > lastAt))) {
                best = w;
                bestAt = at;
            }
        }
        if (rank == wanted) {
            found = bestAt;
            weight = best;
        }
        if (bestAt < 0) {
            break;
        }
        left = rank == count ? best : 0.0F;
        last = best;
        lastAt = bestAt;
    }
    if (found < 0) {
        return {0.0F, 0.0F, 0.0F, 1.0F};
    }
    const float share = 1.0F - left / weight;
    if (x % 2 == 0) {
        const Pixel& at = gathered.fetch(found % Columns, found / Columns);
        return {at[0] / weight, at[1] / weight, weight * share, 1.0F};
    }
    // A light of a thousandth of the picture, four times white, is a light of 1;
    // much larger or brighter ones grow ever slower.
    const Pixel& colour = gathered.fetch(Columns + found % Columns, found / Columns);
    const float scale = 250.0F * share / (1.0F + 250.0F / 6.0F * std::max({colour[0], colour[1], colour[2]}));
    return {colour[0] * scale, colour[1] * scale, colour[2] * scale, 1.0F};
}

Pixel flareDraw(const std::vector<float>& p, const Frame& lights, const Frame& dirt, const Frame& picture, int x, int y) {
    const Pixel& original = picture.fetch(x, y);
    const auto w = static_cast<float>(picture.width());
    const auto h = static_cast<float>(picture.height());
    const float aspect = w * p[FormatWidth] / (h * p[FormatHeight]);
    const float q[2] = {(((static_cast<float>(x) + 0.5F) / w - p[FormatX]) / p[FormatWidth] - 0.5F) * aspect,
                        ((static_cast<float>(y) + 0.5F) / h - p[FormatY]) / p[FormatHeight] - 0.5F};
    float sum[3]{};
    float lit[3]{};
    const auto shine = [&](const float* at, const float* colour) {
        if (!(std::max({colour[0], colour[1], colour[2]}) > 0.0F)) {
            return;
        }
        addFlare(p, q, at, colour, sum);
        const float dx = q[0] - at[0];
        const float dy = q[1] - at[1];
        const float near = std::exp(-3.5F * std::sqrt(dx * dx + dy * dy));
        for (std::size_t c = 0; c < 3; ++c) {
            lit[c] += colour[c] * near;
        }
    };
    for (int index = 0; index < static_cast<int>(p[Detected]); ++index) {
        const Pixel& place = lights.fetch(2 * index, 0);
        const Pixel& colour = lights.fetch(2 * index + 1, 0);
        const float at[2] = {((place[0] - p[FormatX]) / p[FormatWidth] - 0.5F) * aspect, (place[1] - p[FormatY]) / p[FormatHeight] - 0.5F};
        shine(at, colour.data());
    }
    for (int index = 0; index < static_cast<int>(p[GivenCount]); ++index) {
        const float* light = p.data() + Header + static_cast<std::size_t>(index) * LightFloats;
        const float at[2] = {(light[0] - 0.5F) * aspect, light[1] - 0.5F};
        shine(at, light + 2);
    }
    if (p[Dirt] > 0.0F) {
        Pixel glass = dirt.fetch(x, y);
        if (p[DirtPicture] < 0.5F) {
            glass.fill(dust(q[0], q[1], p[DirtScale]));
            glass[3] = 1.0F;
        }
        for (std::size_t c = 0; c < 3; ++c) {
            sum[c] += p[Dirt] * lit[c] * std::max(glass[c], 0.0F) * glass[3];
        }
    }
    // Added like a glow: the light also covers transparent areas.
    const float base = p[FlareOnly] > 0.5F ? 0.0F : original[3];
    const float coverage = std::clamp(std::max({sum[0], sum[1], sum[2]}), 0.0F, 1.0F);
    const float alpha = base + (1.0F - base) * coverage;
    Pixel result{0.0F, 0.0F, 0.0F, alpha};
    for (std::size_t c = 0; c < 3 && alpha > 0.0F; ++c) {
        result[c] = (original[c] * base + sum[c]) / alpha;
    }
    return result;
}

} // namespace EffectKernels
