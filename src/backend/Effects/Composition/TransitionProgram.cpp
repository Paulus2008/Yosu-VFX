#include "TransitionProgram.h"

#include "backend/Effects/Kernels/OpticalFlow.h"
#include "backend/Geometry/Transform2D.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace TransitionProgram {

namespace {

using EffectKernels::Frame;
using EffectKernels::Pixel;

constexpr float Pi = 3.14159265F;
constexpr int MotionSamples = 32;  // Slide, Push
constexpr int CameraSamples = 48;  // Zoom, WhipPan, CameraPush
constexpr int LensSamples = 96;
constexpr float TurnC = -0.73736888F; // cosine and sine of the golden angle
constexpr float TurnS = 0.67549029F;

float ease(float t) { return t * t * (3.0F - 2.0F * t); }
float easeSpeed(float t) { return 6.0F * t * (1.0F - t); }
float smooth(float low, float high, float value) { return ease(std::clamp((value - low) / (high - low), 0.0F, 1.0F)); }

float lensRadius(float amount, float swell, float height) { return amount * 0.08F * height * swell; }
float glitchReach(float amount, float height) { return amount * 0.25F * height; }

// 0..1 from two whole numbers: the same bits on CPU and GPU.
float noiseAt(int x, int y, std::uint32_t seed) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393U + static_cast<std::uint32_t>(y) * 668265263U + seed * 2246822519U;
    h = (h ^ (h >> 13U)) * 1274126177U;
    h ^= h >> 16U;
    return static_cast<float>(h & 0xFFFFFFU) / 16777216.0F;
}

// Value noise with three octaves, about 0..1.
float cloud(float x, float y) {
    float sum = 0.0F;
    float weight = 0.5F;
    for (std::uint32_t octave = 0; octave < 3; ++octave) {
        const float fx = std::floor(x);
        const float fy = std::floor(y);
        const int ix = static_cast<int>(fx);
        const int iy = static_cast<int>(fy);
        const float u = ease(x - fx);
        const float v = ease(y - fy);
        const float top = noiseAt(ix, iy, octave) * (1.0F - u) + noiseAt(ix + 1, iy, octave) * u;
        const float low = noiseAt(ix, iy + 1, octave) * (1.0F - u) + noiseAt(ix + 1, iy + 1, octave) * u;
        sum += weight * (top * (1.0F - v) + low * v);
        weight *= 0.5F;
        x *= 2.0F;
        y *= 2.0F;
    }
    return sum / 0.875F;
}

Pixel plus(const Pixel& a, const Pixel& b, float weight) {
    return {a[0] + b[0] * weight, a[1] + b[1] * weight, a[2] + b[2] * weight, a[3] + b[3] * weight};
}
Pixel blend(const Pixel& a, const Pixel& b, float t) { return plus(plus(Pixel{}, a, 1.0F - t), b, t); }

// Everything one pixel needs; the names are those of transition.glsl.
class Mixer final {
public:
    Mixer(const std::vector<float>& p, const Frame& a, const Frame& b)
        : p_(p), out_(p[Incoming] > 0.5F ? a : b), in_(p[Incoming] > 0.5F ? b : a), w_(static_cast<float>(a.width())),
          h_(static_cast<float>(a.height())), t_(p[Progress]), dx_(p[DirectionX]), dy_(p[DirectionY]) {}

    Pixel at(TransitionKind kind, int x, int y) const {
        switch (kind) {
        case TransitionKind::Wipe:
        case TransitionKind::Iris:
        case TransitionKind::Clock: return wipe(kind, x, y);
        case TransitionKind::Slide:
        case TransitionKind::Push: return moving(x, y, kind == TransitionKind::Push);
        case TransitionKind::Zoom: return zoom(x, y);
        case TransitionKind::WhipPan: return whip(x, y);
        case TransitionKind::LensBlur: return lens(x, y);
        case TransitionKind::LightLeak: return leak(x, y);
        case TransitionKind::FilmBurn: return burn(x, y);
        case TransitionKind::Glitch: return glitch(x, y);
        case TransitionKind::Split: return split(x, y);
        case TransitionKind::CameraPush: return push3d(x, y);
        default: break;
        }
        return dip(x, y);
    }

private:
    const Frame& layer(bool incoming) const { return incoming ? in_ : out_; }
    // Premultiplied; transparent outside the picture.
    Pixel texel(bool incoming, int x, int y) const { return EffectKernels::premultiply(layer(incoming).fetchBorder(x, y)); }
    // The picture mirrored at its edges, so there is no border.
    static int mirrored(int value, int size) {
        const int period = 2 * size;
        const int inside = ((value % period) + period) % period;
        return inside < size ? inside : period - 1 - inside;
    }
    Pixel mirroredTexel(bool incoming, int x, int y) const {
        const Frame& picture = layer(incoming);
        return texel(incoming, mirrored(x, picture.width()), mirrored(y, picture.height()));
    }
    // Bilinear, `x`, `y` in pixels with whole numbers on the centres.
    Pixel sample(bool incoming, float x, float y) const {
        const float fx = std::floor(x);
        const float fy = std::floor(y);
        const int ix = static_cast<int>(fx);
        const int iy = static_cast<int>(fy);
        return blend(blend(mirroredTexel(incoming, ix, iy), mirroredTexel(incoming, ix + 1, iy), x - fx),
                     blend(mirroredTexel(incoming, ix, iy + 1), mirroredTexel(incoming, ix + 1, iy + 1), x - fx), y - fy);
    }
    Pixel colour() const { return {p_[Colour], p_[Colour + 1], p_[Colour + 2], 1.0F}; }

    Pixel dip(int x, int y) const {
        return t_ < 0.5F ? blend(texel(false, x, y), colour(), t_ * 2.0F) : blend(colour(), texel(true, x, y), t_ * 2.0F - 1.0F);
    }

    // The three wipes: how far along its way the edge reaches this pixel.
    Pixel wipe(TransitionKind kind, int x, int y) const {
        const float softness = std::max(p_[Softness], 0.0F);
        const float border = std::max(p_[Border], 0.0F);
        const float px = static_cast<float>(x) + 0.5F;
        const float py = static_cast<float>(y) + 0.5F;
        const float cx = px - 0.5F * w_;
        const float cy = py - 0.5F * h_;
        float at = 0.0F;
        float span = 0.0F;
        if (kind == TransitionKind::Iris) {
            at = std::sqrt(cx * cx + cy * cy);
            span = 0.5F * std::sqrt(w_ * w_ + h_ * h_);
        } else if (kind == TransitionKind::Clock) {
            const float turn = std::atan2(dx_ * cy - dy_ * cx, dx_ * cx + dy_ * cy) / (2.0F * Pi);
            span = Pi * h_; // the length of the hand's way on a circle as high as the picture
            at = (turn < 0.0F ? turn + 1.0F : turn) * span;
        } else {
            at = px * dx_ + py * dy_ - std::min(w_ * dx_, 0.0F) - std::min(h_ * dy_, 0.0F);
            span = std::abs(w_ * dx_) + std::abs(h_ * dy_);
        }
        const float edge = softness + border > 0.0F ? t_ * (span + softness + border) - 0.5F * (softness + border)
                                                    : std::floor(t_ * span + 0.5F);
        const auto behind = [&](float position) {
            return softness > 0.0F ? std::clamp((position - at) / softness + 0.5F, 0.0F, 1.0F) : at < position ? 1.0F : 0.0F;
        };
        const float in = behind(edge - 0.5F * border);
        const float line = behind(edge + 0.5F * border) - in;
        return plus(plus(plus(Pixel{}, texel(true, x, y), in), colour(), line), texel(false, x, y), 1.0F - in - line);
    }

    // Cut through the middle: the halves move apart, a line at their edges.
    Pixel split(int x, int y) const {
        const float softness = std::max(p_[Softness], 0.0F);
        const float border = std::max(p_[Border], 0.0F);
        const float at = (static_cast<float>(x) + 0.5F - 0.5F * w_) * dx_ + (static_cast<float>(y) + 0.5F - 0.5F * h_) * dy_;
        const float side = at < 0.0F ? -1.0F : 1.0F;
        const float span = 0.5F * (std::abs(w_ * dx_) + std::abs(h_ * dy_));
        const float moved = ease(t_) * (span + border + softness);
        // From the cut to here, along the way of this half.
        const auto open = [&](float edge) {
            return softness > 0.0F ? std::clamp((edge - std::abs(at)) / softness, 0.0F, 1.0F) : std::abs(at) < edge ? 1.0F : 0.0F;
        };
        const float in = open(moved - border);
        const float line = open(moved) - in;
        const Pixel half = sample(false, static_cast<float>(x) - side * dx_ * moved, static_cast<float>(y) - side * dy_ * moved);
        return plus(plus(plus(Pixel{}, texel(true, x, y), in), colour(), line), half, 1.0F - in - line);
    }

    // Slide and Push in whole pixels, averaged over the open shutter.
    Pixel moving(int x, int y, bool push) const {
        const float travel = std::min(dx_ != 0.0F ? w_ / std::abs(dx_) : 1e9F, dy_ != 0.0F ? h_ / std::abs(dy_) : 1e9F);
        const float smear = std::max(p_[Blur], 0.0F) * travel;
        const int samples = std::clamp(static_cast<int>(std::ceil(smear)), 1, MotionSamples);
        const auto whole = [](float value) { return static_cast<int>(std::floor(value + 0.5F)); };
        Pixel total{};
        for (int i = 0; i < samples; ++i) {
            const float moved = std::floor(t_ * travel + 0.5F + ((static_cast<float>(i) + 0.5F) / static_cast<float>(samples) - 0.5F) * smear);
            const float rest = travel - moved;
            const Pixel over = texel(true, x + whole(dx_ * rest), y + whole(dy_ * rest));
            const Pixel under = push ? texel(false, x - whole(dx_ * moved), y - whole(dy_ * moved)) : texel(false, x, y);
            total = plus(total, plus(over, under, 1.0F - over[3]), 1.0F / static_cast<float>(samples));
        }
        return total;
    }

    // Through the outgoing picture into the incoming one.
    Pixel zoom(int x, int y) const {
        const float depth = p_[Depth];
        const float share = smooth(0.3F, 0.7F, t_);
        const float smear = depth * easeSpeed(t_) * std::max(p_[Blur], 0.0F);
        const int samples = smear > 0.0F ? CameraSamples : 1;
        const float cx = static_cast<float>(x) + 0.5F - 0.5F * w_;
        const float cy = static_cast<float>(y) + 0.5F - 0.5F * h_;
        Pixel total{};
        for (int i = 0; i < samples; ++i) {
            const float at = ease(t_) * depth + ((static_cast<float>(i) + 0.5F) / static_cast<float>(samples) - 0.5F) * smear;
            const auto seen = [&](bool incoming) {
                const float scale = std::exp(incoming ? depth - at : -at);
                return sample(incoming, cx * scale + 0.5F * w_ - 0.5F, cy * scale + 0.5F * h_ - 0.5F);
            };
            const Pixel here = share <= 0.0F ? seen(false) : share >= 1.0F ? seen(true) : blend(seen(false), seen(true), share);
            total = plus(total, here, 1.0F / static_cast<float>(samples));
        }
        return total;
    }

    // One turn of the camera from one picture to the other.
    Pixel whip(int x, int y) const {
        const float travel = (std::abs(dx_) * w_ + std::abs(dy_) * h_) * (1.0F + 2.0F * p_[Amount]);
        const float share = smooth(0.4F, 0.6F, t_);
        const float smear = travel * easeSpeed(t_) * std::max(p_[Blur], 0.0F);
        const int samples = smear > 1.0F ? CameraSamples : 1;
        Pixel total{};
        for (int i = 0; i < samples; ++i) {
            const float moved = ease(t_) * travel + ((static_cast<float>(i) + 0.5F) / static_cast<float>(samples) - 0.5F) * smear;
            const auto seen = [&](bool incoming) {
                const float offset = incoming ? travel - moved : -moved;
                return sample(incoming, static_cast<float>(x) + dx_ * offset, static_cast<float>(y) + dy_ * offset);
            };
            const Pixel here = share <= 0.0F ? seen(false) : share >= 1.0F ? seen(true) : blend(seen(false), seen(true), share);
            total = plus(total, here, 1.0F / static_cast<float>(samples));
        }
        return total;
    }

    // One picture stands behind the other. The camera swings aside as it flies, always
    // aimed at the middle, and passes the near one shortly before its glass.
    Pixel push3d(int x, int y) const {
        const float gap = 1.5F + p_[Amount];
        const float lean = 0.7F * p_[Amount] * p_[Swell]; // tangent of the swing
        const float smear = gap * easeSpeed(t_) * std::max(p_[Blur], 0.0F);
        const int samples = smear > 0.0F ? CameraSamples : 1;
        // Lengths in heights of the picture, which is as far away as it is high.
        const float cx = (static_cast<float>(x) + 0.5F - 0.5F * w_) / h_;
        const float cy = (static_cast<float>(y) + 0.5F - 0.5F * h_) / h_;
        const float along = cx * dx_ + cy * dy_;
        const float across = cy * dx_ - cx * dy_;
        const float away = 1.0F / std::max(1.0F - along * lean, 0.1F);
        const float u = (along + lean) * away - lean;
        const float v = across * std::sqrt(1.0F + lean * lean) * away;
        Pixel total{};
        for (int i = 0; i < samples; ++i) {
            const float gone = ease(t_) * gap + ((static_cast<float>(i) + 0.5F) / static_cast<float>(samples) - 0.5F) * smear;
            const float share = 1.0F - smooth(0.12F, 0.45F, 1.0F - gone);
            const auto seen = [&](bool incoming) {
                const float far = (incoming ? 1.0F + gap - gone : 1.0F - gone) * h_;
                return sample(incoming, (u * dx_ - v * dy_) * far + 0.5F * w_ - 0.5F, (u * dy_ + v * dx_) * far + 0.5F * h_ - 0.5F);
            };
            const Pixel here = share <= 0.0F ? seen(false) : share >= 1.0F ? seen(true) : blend(seen(false), seen(true), share);
            total = plus(total, here, 1.0F / static_cast<float>(samples));
        }
        return total;
    }

    // Out of focus and back; the pictures change where nothing is sharp.
    Pixel lens(int x, int y) const {
        const float radius = lensRadius(p_[Amount], p_[Swell], h_);
        const float share = smooth(0.25F, 0.75F, t_);
        const int samples = radius > 0.5F ? LensSamples : 1;
        Pixel total{};
        float c = 1.0F; // a spoke that turns by the golden angle
        float s = 0.0F;
        for (int i = 0; i < samples; ++i) {
            const float r = samples > 1 ? radius * std::sqrt((static_cast<float>(i) + 0.5F) / static_cast<float>(samples)) : 0.0F;
            const int sx = x + static_cast<int>(std::floor(r * c + 0.5F));
            const int sy = y + static_cast<int>(std::floor(r * s + 0.5F));
            const float turned = c * TurnC - s * TurnS;
            s = c * TurnS + s * TurnC;
            c = turned;
            const Pixel here = share <= 0.0F ? mirroredTexel(false, sx, sy) : share >= 1.0F ? mirroredTexel(true, sx, sy)
                                             : blend(mirroredTexel(false, sx, sy), mirroredTexel(true, sx, sy), share);
            total = plus(total, here, 1.0F / static_cast<float>(samples));
        }
        return total;
    }

    // Light that falls on the film from the side while the picture changes.
    Pixel leak(int x, int y) const {
        const float u = (static_cast<float>(x) + 0.5F - 0.5F * w_) / h_;
        const float v = (static_cast<float>(y) + 0.5F - 0.5F * h_) / h_;
        const float along = u * dx_ + v * dy_;
        const float across = v * dx_ - u * dy_;
        const float reach = 0.5F * (std::abs(dx_) * w_ + std::abs(dy_) * h_) / h_;
        float light = 0.0F;
        for (int i = 0; i < 3; ++i) {
            const float n = static_cast<float>(i);
            const float a = (along - (2.0F * t_ - 1.0F) * (reach + 0.2F) * (0.7F + 0.3F * n)) / (0.35F + 0.15F * n);
            const float c = (across - 0.3F * (n - 1.0F) - 0.15F * std::sin(4.0F * t_ + 2.0F * n)) / (0.45F + 0.1F * n);
            light += std::exp(-a * a - c * c);
        }
        light *= 3.0F * p_[Amount] * p_[Swell];
        Pixel sum = blend(texel(false, x, y), texel(true, x, y), smooth(0.25F, 0.75F, t_));
        for (std::size_t c = 0; c < 3; ++c) {
            sum[c] += light * p_[Colour + c] * sum[3];
        }
        return sum;
    }

    // The film melts from a few places on; the edge glows, before it is char.
    Pixel burn(int x, int y) const {
        const float u = (static_cast<float>(x) + 0.5F) / h_;
        const float v = (static_cast<float>(y) + 0.5F) / h_;
        constexpr float Edge = 0.12F;
        const float front = t_ * (1.0F + 2.0F * Edge) - Edge - cloud(3.0F * u, 3.0F * v); // > 0: burnt
        const float hole = std::clamp(front / 0.01F + 0.5F, 0.0F, 1.0F);
        const float char_ = std::clamp(1.0F + front / Edge, 0.0F, 1.0F); // rises towards the hole
        const float glow = char_ * char_ * char_ * (1.0F - hole);
        Pixel film = texel(false, x, y);
        for (std::size_t c = 0; c < 3; ++c) {
            film[c] = film[c] * (1.0F - char_) + 4.0F * p_[Amount] * glow * p_[Colour + c] * film[3];
        }
        return blend(film, texel(true, x, y), hole);
    }

    // Rows torn sideways, colours apart, and rows of the other picture.
    Pixel glitch(int x, int y) const {
        const float strength = p_[Swell];
        const int step = static_cast<int>(std::floor(t_ * 16.0F));
        const int fine = static_cast<int>(std::floor((static_cast<float>(y) + 0.5F) / h_ * 48.0F));
        const int row = noiseAt(fine / 6, step, 1U) < 0.5F ? fine / 6 : 100 + fine; // broad and narrow ones
        const bool torn = noiseAt(row, step, 2U) < 0.75F * strength;
        const float shift = torn ? (2.0F * noiseAt(row, step, 3U) - 1.0F) * glitchReach(p_[Amount], h_) * strength : 0.0F;
        const float apart = 0.08F * glitchReach(p_[Amount], h_) * strength * (torn ? 2.0F : 1.0F);
        const bool incoming = noiseAt(row, step, 4U) < smooth(0.2F, 0.8F, t_);
        const auto whole = [](float value) { return static_cast<int>(std::floor(value + 0.5F)); };
        const Pixel middle = mirroredTexel(incoming, x + whole(shift), y);
        const Pixel red = mirroredTexel(incoming, x + whole(shift + apart), y);
        const Pixel blue = mirroredTexel(incoming, x + whole(shift - apart), y);
        return {red[0], middle[1], blue[2], middle[3]};
    }

    const std::vector<float>& p_;
    const Frame& out_;
    const Frame& in_;
    float w_;
    float h_;
    float t_;
    float dx_;
    float dy_;
};

} // namespace

std::vector<float> parameters(const TransitionStyle& style, float weight, bool secondaryIncoming, float step) {
    const TransitionShape& shape = style.shape;
    const Turn2D direction = Turn2D::ofDegrees(transitionDirection(style.kind) + shape.turn);
    std::array<float, 3> colour = shape.colour;
    if (style.kind == TransitionKind::DipToBlack || style.kind == TransitionKind::DipToWhite) {
        colour.fill(style.kind == TransitionKind::DipToWhite ? 1.0F : 0.0F);
    }
    const float progress = secondaryIncoming ? weight : 1.0F - weight;
    return {weight, static_cast<float>(static_cast<int>(style.kind)), progress,
            secondaryIncoming ? 1.0F : 0.0F, static_cast<float>(direction.c), static_cast<float>(direction.s),
            shape.softness, shape.borderWidth, colour[0], colour[1], colour[2], shape.motionBlur * step, shape.amount,
            std::max(0.0F, std::sin(Pi * progress)), std::log(1.0F + 3.0F * shape.amount)};
}

Reach reachOf(const float* p, const QSize& size) {
    const auto height = static_cast<float>(size.height());
    switch (static_cast<TransitionKind>(static_cast<int>(p[Kind] + 0.5F))) {
    case TransitionKind::Zoom:
    case TransitionKind::Split:
    case TransitionKind::CameraPush:
    case TransitionKind::WhipPan: return {true, 0, 0};
    case TransitionKind::LensBlur: {
        const int radius = static_cast<int>(std::ceil(lensRadius(p[Amount], p[Swell], height))) + 1;
        return {false, radius, radius};
    }
    case TransitionKind::Glitch: return {false, static_cast<int>(std::ceil(1.2F * glitchReach(p[Amount], height))) + 1, 0};
    default: return {};
    }
}

Pixel mix(const std::vector<float>& p, const Frame& a, const Frame& b, int x, int y) {
    const auto kind = static_cast<TransitionKind>(static_cast<int>(p[Kind] + 0.5F));
    const bool own = kind != TransitionKind::CrossDissolve && kind != TransitionKind::MorphCut;
    return EffectKernels::unpremultiply(
        own ? Mixer(p, a, b).at(kind, x, y)
            : blend(EffectKernels::premultiply(a.fetch(x, y)), EffectKernels::premultiply(b.fetch(x, y)), p[Weight]));
}

bool isMorph(const std::vector<float>& p) noexcept {
    return static_cast<TransitionKind>(static_cast<int>(p[Kind] + 0.5F)) == TransitionKind::MorphCut;
}

EffectChain morph(const std::vector<float>& p, const QSize& size) {
    // A = the primary, B = the secondary: `Weight` is the place between them.
    const EffectPass secondary{EffectKernel::MediaSource, {0.0F, static_cast<float>(MediaFit::Stretch)}};
    EffectChain chain;
    if (p[Weight] <= 0.0F || p[Weight] >= 1.0F) { // one of the two as it is
        if (p[Weight] >= 1.0F) {
            chain.append(secondary);
        }
        return chain;
    }
    chain.append({EffectKernel::Push, {}}); // A, for the flow
    chain.append(secondary);
    OpticalFlow::Settings settings;
    settings.level = size.height() > 1200 ? 2 : 1;
    settings.warps = 8; // a jump cut moves a head further than a frame does (lensflare_morph_tests)
    OpticalFlow::append(&chain, size, settings);
    const int state = chain.slotCount();
    chain.store(state);
    chain.append({EffectKernel::Source, {}});
    chain.append({EffectKernel::Push, {}});
    chain.append(secondary);
    chain.append({EffectKernel::Push, {}});
    chain.load(state);
    // Little of what the motion does not explain is crossfaded: that would be a ghost.
    chain.append({EffectKernel::FlowBlend, {p[Weight], 1.5F, 0.3F, 0.0F}});
    return chain;
}

} // namespace TransitionProgram
