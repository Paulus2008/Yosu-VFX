#include "VectorBlur.h"

#include "backend/Effects/Stack/EffectChain.h"

#include <cmath>

namespace VectorBlur {

bool append(EffectChain* chain, const Settings& s) {
    const float longest = std::clamp(s.longest, 0.0F, MaximumLength);
    if (!(s.shutter != 0.0F) || longest < 0.5F) {
        return chain->append({EffectKernel::Shuffle, {4.0F, 5.0F, 6.0F, 7.0F}}); // the picture
    }
    const float middle = std::clamp(s.middle, -1.0F, 1.0F);
    const std::vector<float> motion{static_cast<float>(std::clamp(s.channelX, 0, 3)), static_cast<float>(std::clamp(s.channelY, 0, 3)),
                                    s.shutter, longest};
    const float reach = std::ceil((std::abs(middle) + 0.5F) * longest);
    const int vectors = chain->slotCount();
    chain->store(vectors);
    bool ok = chain->append({EffectKernel::VelocityTiles, motion}) &&
              chain->append({EffectKernel::VelocitySpread, {std::ceil(reach / Tile), std::abs(middle) + 0.5F}});
    ok = ok && chain->append({EffectKernel::Push, {}});
    chain->load(vectors);
    std::vector<float> blur = motion;
    blur.insert(blur.end(), {static_cast<float>(std::clamp(s.samples, 2, 64)), std::clamp(s.softness, 0.0F, 1.0F), middle, reach});
    return ok && chain->append({EffectKernel::VectorBlur, blur});
}

} // namespace VectorBlur

namespace EffectKernels {

namespace {

struct Way {
    float x = 0.0F;
    float y = 0.0F;
    float length = 0.0F;
};

// The way over the whole shutter; y down.
Way wayOf(const std::vector<float>& p, const Pixel& vector) {
    Way way{vector[static_cast<std::size_t>(p[0])] * p[2], -vector[static_cast<std::size_t>(p[1])] * p[2], 0.0F};
    way.length = std::sqrt(way.x * way.x + way.y * way.y);
    if (!(way.length < 1e15F)) {
        return {}; // no number
    }
    if (way.length > p[3]) {
        way.x *= p[3] / way.length;
        way.y *= p[3] / way.length;
        way.length = p[3];
    }
    return way;
}

float fraction(float value) { return value - std::floor(value); }

} // namespace

Pixel velocityTiles(const std::vector<float>& p, const Frame& vectors, int x, int y) {
    Way longest;
    for (int j = y * VectorBlur::Tile; j < std::min((y + 1) * VectorBlur::Tile, vectors.height()); ++j) {
        for (int i = x * VectorBlur::Tile; i < std::min((x + 1) * VectorBlur::Tile, vectors.width()); ++i) {
            const Way way = wayOf(p, vectors.fetch(i, j));
            if (way.length > longest.length) {
                longest = way;
            }
        }
    }
    return {longest.x, longest.y, longest.length, 1.0F};
}

Pixel velocitySpread(const std::vector<float>& p, const Frame& tiles, int x, int y) {
    const int reach = static_cast<int>(p[0]);
    Pixel longest{0.0F, 0.0F, 0.0F, 1.0F};
    for (int j = -reach; j <= reach; ++j) {
        for (int i = -reach; i <= reach; ++i) {
            const Pixel tile = tiles.fetchBorder(x + i, y + j);
            const auto gap = static_cast<float>((std::max(std::abs(i), std::abs(j)) - 1) * VectorBlur::Tile);
            if (tile[2] > longest[2] && tile[2] * p[1] >= gap) {
                longest = {tile[0], tile[1], tile[2], 1.0F};
            }
        }
    }
    return longest;
}

Pixel vectorBlur(const std::vector<float>& p, const Frame& vectors, const Frame& tiles, const Frame& picture, int x, int y) {
    const int samples = static_cast<int>(p[4]);
    // Different in neighbouring pixels: steps become fine noise.
    const float noise = fraction(52.9829189F * fraction(0.06711056F * static_cast<float>(x) + 0.00583715F * static_cast<float>(y)));
    const Pixel& tile = tiles.fetch(x / VectorBlur::Tile, y / VectorBlur::Tile);
    if (tile[2] < 0.5F) {
        return picture.fetch(x, y);
    }
    const Way own = wayOf(p, vectors.fetch(x, y));
    const Pixel here = premultiply(picture.fetch(x, y));
    Pixel sum{};
    for (int i = 0; i < samples; ++i) {
        const float moment = p[6] - 0.5F + (static_cast<float>(i) + noise) / static_cast<float>(samples);
        const bool along = (i & 1) != 0 && own.length > 0.5F;
        const float wayX = (along ? own.x : tile[0]) * moment;
        const float wayY = (along ? own.y : tile[1]) * moment;
        // What is here at this moment if it moves as `way` was at this place.
        const int atX = std::clamp(static_cast<int>(std::floor(static_cast<float>(x) - wayX + 0.5F)), 0, picture.width() - 1);
        const int atY = std::clamp(static_cast<int>(std::floor(static_cast<float>(y) - wayY + 0.5F)), 0, picture.height() - 1);
        const Way theirs = wayOf(p, vectors.fetch(atX, atY));
        const float missX = static_cast<float>(atX - x) + theirs.x * moment;
        const float missY = static_cast<float>(atY - y) + theirs.y * moment;
        const float miss = std::sqrt(missX * missX + missY * missY);
        const float length = std::sqrt(wayX * wayX + wayY * wayY);
        const float hits = std::clamp(2.0F - miss / (0.75F + p[5] * length), 0.0F, 1.0F);
        const float left = std::clamp(own.length * std::abs(moment) - 0.5F, 0.0F, 1.0F); // moved away itself
        const float weight = std::max(hits, left);
        const Pixel sample = premultiply(picture.fetch(atX, atY));
        for (std::size_t c = 0; c < 4; ++c) {
            sum[c] += here[c] + (sample[c] - here[c]) * weight;
        }
    }
    for (float& value : sum) {
        value /= static_cast<float>(samples);
    }
    return unpremultiply(sum);
}

} // namespace EffectKernels
