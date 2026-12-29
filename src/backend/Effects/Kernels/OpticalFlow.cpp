#include "OpticalFlow.h"

#include "backend/Effects/Stack/EffectChain.h"

#include <cmath>

namespace OpticalFlow {

namespace {

constexpr int SmallestLevel = 12; // px of the shorter side
constexpr int MostLevels = 12;

} // namespace

std::optional<Layer> layerNamed(const QString& name) {
    for (std::size_t i = 0; i < LayerNames.size(); ++i) {
        if (name == QLatin1String(LayerNames[i])) {
            return static_cast<Layer>(i);
        }
    }
    return std::nullopt;
}

bool append(EffectChain* chain, const QSize& size, const Settings& settings) {
    const QSize picture = size.isEmpty() ? QSize(1920, 1080) : size;
    bool ok = chain->append({EffectKernel::FlowPair, {}});
    int side = std::min(picture.width(), picture.height());
    for (int i = 0; i < std::clamp(settings.level, 0, 3) && side > SmallestLevel; ++i) {
        ok = ok && chain->append({EffectKernel::FlowDown, {}});
        side = (side + 1) / 2;
    }
    // The features of every level, fine to coarse.
    std::vector<int> levels;
    for (;;) {
        const int pair = chain->slotCount();
        chain->store(pair);
        ok = ok && chain->append({EffectKernel::FlowFeatures, {}});
        levels.push_back(chain->slotCount());
        chain->store(levels.back());
        if (side <= SmallestLevel || static_cast<int>(levels.size()) == MostLevels) {
            break;
        }
        chain->load(pair);
        ok = ok && chain->append({EffectKernel::FlowDown, {}});
        side = (side + 1) / 2;
    }
    ok = ok && chain->append({EffectKernel::Fill, {0.0F, 0.0F, 0.0F, 0.0F}});
    const int steps = std::clamp(settings.steps, 1, 100);
    for (auto level = levels.rbegin(); ok && level != levels.rend(); ++level) {
        const auto held = [&](int slot) {
            chain->load(slot);
            return chain->append({EffectKernel::Push, {}});
        };
        if (level != levels.rbegin()) {
            const int coarse = chain->slotCount();
            chain->store(coarse);
            ok = ok && held(*level);
            chain->load(coarse);
            ok = ok && chain->append({EffectKernel::FlowUp, {}});
        }
        for (int warp = 0; warp < std::clamp(settings.warps, 1, 20); ++warp) {
            const int state = chain->slotCount();
            chain->store(state);
            std::array<int, 2> data{};
            for (int way = 0; way < 2; ++way) {
                ok = ok && held(*level);
                chain->load(state);
                ok = ok && chain->append({EffectKernel::FlowData, {static_cast<float>(way)}});
                data[static_cast<std::size_t>(way)] = chain->slotCount();
                chain->store(data[static_cast<std::size_t>(way)]);
            }
            for (int step = 0; step < steps; ++step) {
                ok = ok && held(data[1]) && held(data[0]);
            }
            chain->load(state);
            for (int step = 0; step < steps; ++step) {
                ok = ok && chain->append({EffectKernel::FlowRelax, {std::max(settings.smoothness, 0.01F)}});
            }
            ok = ok && chain->append({EffectKernel::FlowMedian, {}});
        }
    }
    return ok;
}

} // namespace OpticalFlow

namespace EffectKernels {

namespace {

constexpr float ContrastFloor = 0.02F; // below this, contrast is noise
constexpr float SlopeFloor = 0.1F;
constexpr float DataEpsilon = 0.3F;    // px
constexpr float SmoothEpsilon = 0.05F; // px
constexpr float SmoothWeight = 0.15F;

struct Vec {
    float x = 0.0F;
    float y = 0.0F;
};

Pixel bilinear(const Frame& frame, float x, float y) {
    const float fx = std::floor(x);
    const float fy = std::floor(y);
    const int ix = static_cast<int>(fx);
    const int iy = static_cast<int>(fy);
    const float tx = x - fx;
    const float ty = y - fy;
    Pixel sum{};
    for (int i = 0; i < 4; ++i) {
        const float weight = ((i & 1) != 0 ? tx : 1.0F - tx) * ((i >> 1) != 0 ? ty : 1.0F - ty);
        const Pixel& texel = frame.fetch(ix + (i & 1), iy + (i >> 1));
        for (std::size_t c = 0; c < 4; ++c) {
            sum[c] += weight * texel[c];
        }
    }
    return sum;
}

float brightness(const Pixel& value) {
    const float light = 0.3F * value[0] + 0.5F * value[1] + 0.2F * value[2];
    return std::sqrt(std::max(light * value[3], 0.0F));
}

} // namespace

Pixel flowPair(const Frame& b, const Frame& a, int x, int y) {
    return {brightness(a.fetch(x, y)), brightness(b.fetch(x, y)), 0.0F, 1.0F};
}

Pixel flowDown(const Frame& pair, int x, int y) {
    constexpr float Weights[4] = {0.125F, 0.375F, 0.375F, 0.125F};
    Pixel sum{};
    for (int j = 0; j < 4; ++j) {
        for (int i = 0; i < 4; ++i) {
            const Pixel& texel = pair.fetch(2 * x - 1 + i, 2 * y - 1 + j);
            for (std::size_t c = 0; c < 4; ++c) {
                sum[c] += Weights[i] * Weights[j] * texel[c];
            }
        }
    }
    return sum;
}

Pixel flowFeatures(const Frame& pair, int x, int y) {
    constexpr float Weights[5] = {0.0625F, 0.25F, 0.375F, 0.25F, 0.0625F};
    const Pixel& middle = pair.fetch(x, y);
    std::array<float, 2> mean{}; // from here on: differences to the middle, which round less
    std::array<float, 2> square{};
    for (int j = 0; j < 5; ++j) {
        for (int i = 0; i < 5; ++i) {
            const Pixel& texel = pair.fetch(x - 2 + i, y - 2 + j);
            for (std::size_t c = 0; c < 2; ++c) {
                const float value = texel[c] - middle[c];
                mean[c] += Weights[i] * Weights[j] * value;
                square[c] += Weights[i] * Weights[j] * value * value;
            }
        }
    }
    Pixel out{};
    for (std::size_t c = 0; c < 2; ++c) {
        const float variance = std::max(square[c] - mean[c] * mean[c], 0.0F);
        out[c] = -mean[c] / std::sqrt(variance + ContrastFloor * ContrastFloor);
        const float slopeX = 0.5F * (pair.fetch(x + 1, y)[c] - pair.fetch(x - 1, y)[c]);
        const float slopeY = 0.5F * (pair.fetch(x, y + 1)[c] - pair.fetch(x, y - 1)[c]);
        out[c + 2] = std::max(std::exp(-8.0F * std::sqrt(slopeX * slopeX + slopeY * slopeY)), 0.1F);
    }
    return out;
}

Pixel flowUp(const Frame& state, const Frame& features, int x, int y) {
    const float scaleX = static_cast<float>(state.width()) / static_cast<float>(features.width());
    const float scaleY = static_cast<float>(state.height()) / static_cast<float>(features.height());
    const Pixel value = bilinear(state, (static_cast<float>(x) + 0.5F) * scaleX - 0.5F, (static_cast<float>(y) + 0.5F) * scaleY - 0.5F);
    return {value[0] / scaleX, value[1] / scaleY, value[2] / scaleX, value[3] / scaleY};
}

Pixel flowMedian(const Frame& state, int x, int y) {
    Pixel out{};
    for (std::size_t c = 0; c < 4; ++c) {
        std::array<float, 9> values{};
        for (int i = 0; i < 9; ++i) {
            values[static_cast<std::size_t>(i)] = state.fetch(x + i % 3 - 1, y + i / 3 - 1)[c];
        }
        std::nth_element(values.begin(), values.begin() + 4, values.end());
        out[c] = values[4];
    }
    return out;
}

Pixel flowData(const std::vector<float>& p, const Frame& state, const Frame& features, int x, int y) {
    const std::size_t own = p[0] > 0.5F ? 1 : 0;
    const std::size_t other = 1 - own;
    const Pixel& motion = state.fetch(x, y);
    const Vec u{motion[2 * own], motion[2 * own + 1]};
    const float hold = features.fetch(x, y)[2 + own];
    const float toX = static_cast<float>(x) + u.x;
    const float toY = static_cast<float>(y) + u.y;
    if (!(toX > -0.5F && toY > -0.5F && toX < static_cast<float>(features.width()) - 0.5F && toY < static_cast<float>(features.height()) - 0.5F)) {
        return {0.0F, 0.0F, 0.0F, hold};
    }
    const auto here = [&](int dx, int dy) { return features.fetch(x + dx, y + dy)[own]; };
    const auto there = [&](float dx, float dy) { return bilinear(features, toX + dx, toY + dy)[other]; };
    const float slopeX = 0.25F * (here(1, 0) - here(-1, 0) + there(1.0F, 0.0F) - there(-1.0F, 0.0F));
    const float slopeY = 0.25F * (here(0, 1) - here(0, -1) + there(0.0F, 1.0F) - there(0.0F, -1.0F));
    const float change = there(0.0F, 0.0F) - here(0, 0);
    const float scale = 1.0F / std::sqrt(slopeX * slopeX + slopeY * slopeY + SlopeFloor * SlopeFloor);
    const float ix = slopeX * scale;
    const float iy = slopeY * scale;
    return {ix, iy, change * scale - ix * u.x - iy * u.y, hold};
}

Pixel flowRelax(const std::vector<float>& p, const Frame& state, const Frame& there, const Frame& back, int x, int y) {
    const Pixel& before = state.fetch(x, y);
    Pixel out{};
    for (std::size_t way = 0; way < 2; ++way) {
        const Frame& data = way == 0 ? there : back;
        const Pixel& d = data.fetch(x, y);
        const std::size_t c = 2 * way;
        const Vec u{before[c], before[c + 1]};
        float weights = 0.0F;
        Vec sum;
        for (int i = 0; i < 9; ++i) {
            const int dx = i % 3 - 1;
            const int dy = i / 3 - 1;
            if ((dx == 0 && dy == 0) || x + dx < 0 || y + dy < 0 || x + dx >= state.width() || y + dy >= state.height()) {
                continue;
            }
            const Pixel& neighbour = state.fetch(x + dx, y + dy);
            const Vec n{neighbour[c], neighbour[c + 1]};
            const float jump = (n.x - u.x) * (n.x - u.x) + (n.y - u.y) * (n.y - u.y);
            const float weight = (dx != 0 && dy != 0 ? 0.5F : 1.0F) * std::min(d[3], data.fetch(x + dx, y + dy)[3]) /
                                 std::sqrt(jump + SmoothEpsilon * SmoothEpsilon);
            weights += weight;
            sum.x += weight * n.x;
            sum.y += weight * n.y;
        }
        weights = SmoothWeight * p[0] * weights + 1e-6F;
        sum.x = SmoothWeight * p[0] * sum.x + 1e-6F * u.x;
        sum.y = SmoothWeight * p[0] * sum.y + 1e-6F * u.y;
        const float rest = d[0] * u.x + d[1] * u.y + d[2];
        const float robust = 1.0F / std::sqrt(rest * rest + DataEpsilon * DataEpsilon);
        const float a = weights + robust * d[0] * d[0];
        const float b = robust * d[0] * d[1];
        const float e = weights + robust * d[1] * d[1];
        const float right = sum.x - robust * d[0] * d[2];
        const float down = sum.y - robust * d[1] * d[2];
        const float determinant = a * e - b * b;
        out[c] = (e * right - b * down) / determinant;
        out[c + 1] = (a * down - b * right) / determinant;
    }
    return out;
}

namespace {

// The state in pixels of a picture `width` x `height`.
struct Motion {
    const Frame& state;
    float width;
    float height;

    Vec at(std::size_t way, Vec position) const {
        const float scaleX = static_cast<float>(state.width()) / width;
        const float scaleY = static_cast<float>(state.height()) / height;
        const Pixel value = bilinear(state, (position.x + 0.5F) * scaleX - 0.5F, (position.y + 0.5F) * scaleY - 0.5F);
        return {value[2 * way] / scaleX, value[2 * way + 1] / scaleY};
    }
    // 1 where what is at `position` cannot be seen in the other picture: the way
    // back does not lead here.
    float hidden(std::size_t way, Vec position, float threshold) const {
        const Vec u = at(way, position);
        const Vec there{position.x + u.x, position.y + u.y};
        if (!(there.x > -1.0F && there.y > -1.0F && there.x < width && there.y < height)) {
            return 1.0F;
        }
        const Vec v = at(1 - way, there);
        const float t = std::clamp(std::sqrt((u.x + v.x) * (u.x + v.x) + (u.y + v.y) * (u.y + v.y)) - threshold, 0.0F, 1.0F);
        return t * t * (3.0F - 2.0F * t);
    }
};

// Catmull-Rom, premultiplied; exact at the middle of a pixel.
Pixel cubic(const Frame& frame, Vec at) {
    const float fx = std::floor(at.x);
    const float fy = std::floor(at.y);
    const auto weightsOf = [](float t) {
        return std::array<float, 4>{t * (-0.5F + t * (1.0F - 0.5F * t)), 1.0F + t * t * (-2.5F + 1.5F * t),
                                    t * (0.5F + t * (2.0F - 1.5F * t)), t * t * (-0.5F + 0.5F * t)};
    };
    const std::array<float, 4> wx = weightsOf(at.x - fx);
    const std::array<float, 4> wy = weightsOf(at.y - fy);
    Pixel sum{};
    for (int j = 0; j < 4; ++j) {
        for (int i = 0; i < 4; ++i) {
            const float weight = wx[static_cast<std::size_t>(i)] * wy[static_cast<std::size_t>(j)];
            const Pixel texel = premultiply(frame.fetch(static_cast<int>(fx) - 1 + i, static_cast<int>(fy) - 1 + j));
            for (std::size_t c = 0; c < 4; ++c) {
                sum[c] += weight * texel[c];
            }
        }
    }
    sum[3] = std::clamp(sum[3], 0.0F, 1.0F);
    return sum;
}

Pixel mixed(const Pixel& a, const Pixel& b, float t) {
    Pixel out{};
    for (std::size_t c = 0; c < 4; ++c) {
        out[c] = a[c] + (b[c] - a[c]) * t;
    }
    return out;
}

constexpr float Ring[8][2] = {{1.0F, 0.0F}, {0.7F, 0.7F}, {0.0F, 1.0F}, {-0.7F, 0.7F}, {-1.0F, 0.0F}, {-0.7F, -0.7F}, {0.0F, -1.0F}, {0.7F, -0.7F}};

// The pixel of picture `way` that is at `position` after `part` of its motion,
// and how far off that is.
struct Origin {
    Vec at;
    float off = 0.0F;
};
Origin originOf(const Motion& motion, std::size_t way, Vec position, float part) {
    Origin best;
    best.off = 1e30F;
    for (int seed = 0; seed < 2; ++seed) {
        Vec u = motion.at(seed == 0 ? way : 1 - way, position);
        if (seed == 1) {
            u = {-u.x, -u.y};
        }
        Vec at{position.x - part * u.x, position.y - part * u.y};
        for (int i = 0; i < 3; ++i) {
            u = motion.at(way, at);
            const Vec next{position.x - part * u.x, position.y - part * u.y};
            const float off = std::hypot(next.x - at.x, next.y - at.y);
            if (off < best.off) {
                best = {at, off};
            }
            at = next;
        }
    }
    return best;
}

} // namespace

Pixel flowLayer(const std::vector<float>& p, const Frame& state, const Frame& picture, int x, int y) {
    const Motion motion{state, static_cast<float>(picture.width()), static_cast<float>(picture.height())};
    const Vec at{static_cast<float>(x), static_cast<float>(y)};
    if (p[0] > 1.5F) {
        return {motion.hidden(0, at, p[1]), motion.hidden(1, at, p[1]), 0.0F, 1.0F};
    }
    const Vec u = motion.at(p[0] > 0.5F ? 1 : 0, at);
    return {u.x, -u.y, 0.0F, 1.0F};
}

Pixel flowBlend(const std::vector<float>& p, const Frame& state, const Frame& b, const Frame& a, int x, int y) {
    const Motion motion{state, static_cast<float>(a.width()), static_cast<float>(a.height())};
    const Vec position{static_cast<float>(x), static_cast<float>(y)};
    const float time = p[0];
    const std::array<float, 2> part{time, 1.0F - time};
    const std::array<const Frame*, 2> pictures{&a, &b};
    // From each picture: what passes here, seen in both or in one alone.
    Pixel sum{};
    Pixel alone{};
    float seen = 0.0F;
    float single = 0.0F;
    float trust = 0.0F;
    float found = 0.0F;
    float apart = 0.0F;
    for (std::size_t way = 0; way < 2; ++way) {
        const Origin origin = originOf(motion, way, position, part[way]);
        const float meets = std::exp(-origin.off * origin.off);
        const float both = meets * (1.0F - motion.hidden(way, origin.at, p[1]));
        const Pixel own = cubic(*pictures[way], origin.at);
        const Vec u = motion.at(way, origin.at);
        const Pixel other = cubic(*pictures[1 - way], {origin.at.x + u.x, origin.at.y + u.y});
        const Pixel blended = mixed(own, other, part[way]);
        // The nearer picture counts more, also where only one has it.
        const float only = (meets + 1e-3F) * (1.0F - part[way]);
        const float weight = both * (1.0F - part[way]) + 1e-6F;
        float change = 0.0F;
        for (std::size_t c = 0; c < 4; ++c) {
            sum[c] += weight * blended[c];
            alone[c] += only * own[c];
            change = std::max(change, std::abs(own[c] - other[c]) / (0.1F + std::abs(own[c]) + std::abs(other[c])));
        }
        apart += weight * change;
        seen += weight;
        single += only;
        trust = std::max(trust, both);
        found = std::max(found, meets);
    }
    const float known = std::clamp(2.0F * trust, 0.0F, 1.0F);
    Pixel result{};
    for (std::size_t c = 0; c < 4; ++c) {
        result[c] = known * sum[c] / seen + (1.0F - known) * alone[c] / std::max(single, 1e-9F);
    }
    // Wrong: the pictures do not agree along the motion, nothing arrives here, or
    // the ways back fail all around (a cut, not the hem of something that passes).
    float lost = 0.0F;
    if (known < 1.0F) {
        const float reach = 0.06F * motion.height;
        for (int i = 0; i < 8; ++i) {
            const Vec around{std::clamp(position.x + reach * Ring[i][0], 0.0F, motion.width - 1.0F),
                             std::clamp(position.y + reach * Ring[i][1], 0.0F, motion.height - 1.0F)};
            lost += 0.125F * motion.hidden(static_cast<std::size_t>(i & 1), around, p[1]);
        }
    }
    const float wrong = std::clamp((known * apart / seen - 0.08F) * 6.0F + (1.0F - known) * std::max(1.0F - found, 2.0F * lost - 1.0F), 0.0F, 1.0F);
    const float back = p[2] * wrong;
    if (back > 0.0F) {
        const Pixel first = premultiply(a.fetch(x, y));
        const Pixel last = premultiply(b.fetch(x, y));
        result = mixed(result, p[3] > 0.5F ? (time < 0.5F ? first : last) : mixed(first, last, time), back);
    }
    return unpremultiply(result);
}

} // namespace EffectKernels
