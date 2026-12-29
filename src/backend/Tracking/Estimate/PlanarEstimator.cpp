#include "PlanarEstimator.h"

#include "PyramidalFlow.h"
#include "RobustMotionFit.h"
#include "backend/Concurrency/Parallel.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace {

constexpr int FlowPoints = 240;        // wanted on the surface
constexpr double FlowThreshold = 1.5;  // px a point may be off and still belong to the plane
constexpr int MaximumSamples = 12000;  // per level: more does not make it better
constexpr int MinimumSamples = 48;
constexpr int Iterations = 24;
constexpr double Converged = 0.004;    // px at the corners
constexpr int MaximumParameters = 8;

// The corners in pixels of a level, and whether a pixel centre lies inside.
struct Quad {
    std::array<double, 4> x{};
    std::array<double, 4> y{};
    double area = 0.0;

    Quad(const Corners& corners, int width, int height) {
        for (std::size_t i = 0; i < 4; ++i) {
            x[i] = static_cast<double>(corners[i * 2]) * width;
            y[i] = static_cast<double>(corners[i * 2 + 1]) * height;
        }
        for (std::size_t i = 0; i < 4; ++i) {
            const std::size_t j = (i + 1) % 4;
            area += 0.5 * (x[i] * y[j] - x[j] * y[i]);
        }
    }
    bool contains(double px, double py) const {
        bool inside = false;
        for (std::size_t i = 0, j = 3; i < 4; j = i++) {
            if ((y[i] > py) != (y[j] > py) && px < (x[j] - x[i]) * (py - y[i]) / (y[j] - y[i]) + x[i]) {
                inside = !inside;
            }
        }
        return inside;
    }
    // Calls visit(x, y) for the pixels inside, every `step`-th, `margin` px
    // from the border of the picture.
    template <typename Visit>
    void pixels(int width, int height, int step, int margin, Visit&& visit) const {
        const auto [left, right] = std::minmax_element(x.begin(), x.end());
        const auto [top, bottom] = std::minmax_element(y.begin(), y.end());
        const int x0 = std::max(margin, static_cast<int>(std::floor(std::max(-1.0, *left))));
        const int y0 = std::max(margin, static_cast<int>(std::floor(std::max(-1.0, *top))));
        const int x1 = std::min(width - margin, static_cast<int>(std::ceil(std::min(width + 1.0, *right))));
        const int y1 = std::min(height - margin, static_cast<int>(std::ceil(std::min(height + 1.0, *bottom))));
        for (int py = y0; py < y1; py += step) {
            for (int px = x0; px < x1; px += step) {
                if (contains(px + 0.5, py + 0.5)) {
                    visit(px, py);
                }
            }
        }
    }
};

// Visibility at a pixel position of any level.
float visibleAt(const PlanarPicture& picture, double x, double y, const LumaImage& level) {
    if (picture.visible.empty()) {
        return 1.0F;
    }
    const LumaImage& full = picture.pyramid.level(0);
    const int px = std::clamp(static_cast<int>(x * full.width / level.width), 0, full.width - 1);
    const int py = std::clamp(static_cast<int>(y * full.height / level.height), 0, full.height - 1);
    return picture.visible[static_cast<std::size_t>(py) * static_cast<std::size_t>(full.width) + static_cast<std::size_t>(px)];
}

// Solves the symmetric system in place (Cholesky). False if it is not
// positive definite: the surface does not determine all parameters.
bool solveSymmetric(std::array<double, 64>& a, std::array<double, 8>& b, int n) {
    const auto at = [&a, n](int row, int column) -> double& { return a[static_cast<std::size_t>(row * n + column)]; };
    double largest = 0.0;
    for (int i = 0; i < n; ++i) {
        largest = std::max(largest, at(i, i));
    }
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j <= i; ++j) {
            double sum = at(i, j);
            for (int k = 0; k < j; ++k) {
                sum -= at(i, k) * at(j, k);
            }
            if (i == j) {
                if (!(sum > largest * 1e-7)) {
                    return false;
                }
                at(i, i) = std::sqrt(sum);
            } else {
                at(i, j) = sum / at(j, j);
            }
        }
    }
    for (int i = 0; i < n; ++i) {
        for (int k = 0; k < i; ++k) {
            b[static_cast<std::size_t>(i)] -= at(i, k) * b[static_cast<std::size_t>(k)];
        }
        b[static_cast<std::size_t>(i)] /= at(i, i);
    }
    for (int i = n - 1; i >= 0; --i) {
        for (int k = i + 1; k < n; ++k) {
            b[static_cast<std::size_t>(i)] -= at(k, i) * b[static_cast<std::size_t>(k)];
        }
        b[static_cast<std::size_t>(i)] /= at(i, i);
    }
    return true;
}

int parametersOf(MotionModel model) {
    switch (model) {
    case MotionModel::Translation: return 2;
    case MotionModel::TRS: return 4;
    case MotionModel::Affine: return 6;
    case MotionModel::Perspective: break;
    }
    return 8;
}

// The small warp of the parameters `d` in template coordinates.
MotionMatrix warpOf(const std::array<double, 8>& d, MotionModel model) {
    MotionMatrix warp;
    switch (model) {
    case MotionModel::Translation: warp.m = {1.0, 0.0, d[0], 0.0, 1.0, d[1], 0.0, 0.0, 1.0}; break;
    case MotionModel::TRS: warp.m = {1.0 + d[2], -d[3], d[0], d[3], 1.0 + d[2], d[1], 0.0, 0.0, 1.0}; break;
    case MotionModel::Affine: warp.m = {1.0 + d[2], d[3], d[0], d[4], 1.0 + d[5], d[1], 0.0, 0.0, 1.0}; break;
    case MotionModel::Perspective: warp.m = {1.0 + d[2], d[3], d[0], d[4], 1.0 + d[5], d[1], d[6], d[7], 1.0}; break;
    }
    return warp;
}

// The change of the value by each parameter of warpOf at (x, y), from the
// slope of the picture (gx, gy) there.
void slopesAt(float x, float y, float gx, float gy, MotionModel model, float* out) {
    out[0] = gx;
    out[1] = gy;
    if (model == MotionModel::Translation) {
        return;
    }
    if (model == MotionModel::TRS) {
        out[2] = gx * x + gy * y;
        out[3] = gy * x - gx * y;
        return;
    }
    out[2] = gx * x;
    out[3] = gx * y;
    out[4] = gy * x;
    out[5] = gy * y;
    if (model == MotionModel::Perspective) {
        const float radial = gx * x + gy * y;
        out[6] = -radial * x;
        out[7] = -radial * y;
    }
}

// How much larger (> 1) or smaller the surface is drawn after `motion`.
double scaleOf(const MotionMatrix& motion, double x, double y) {
    const MotionMatrix h = motion.normalized();
    const double w = h.m[6] * x + h.m[7] * y + 1.0;
    // The determinant of the derivative of a homography.
    const double determinant = h.m[0] * (h.m[4] - h.m[5] * h.m[7]) - h.m[1] * (h.m[3] - h.m[5] * h.m[6]) +
                               h.m[2] * (h.m[3] * h.m[7] - h.m[4] * h.m[6]);
    return std::sqrt(std::abs(determinant / (w * w * w)));
}

float smoothstep(float from, float to, float x) {
    const float t = std::clamp((x - from) / (to - from), 0.0F, 1.0F);
    return t * t * (3.0F - 2.0F * t);
}

} // namespace

std::optional<MotionMatrix> planarFlow(const PlanarPicture& from, const Corners& corners, const PlanarPicture& to,
                                       MotionModel model, const MotionMatrix& guess) {
    const LumaImage& base = from.pyramid.level(0);
    const double width = base.width;
    const double height = base.height;
    const Quad quad(corners, base.width, base.height);
    const int spacing = std::max(4, static_cast<int>(std::sqrt(std::abs(quad.area) / FlowPoints)));
    FlowSettings settings;
    struct Start {
        float x;
        float y;
        float guessX;
        float guessY;
        float weight;
    };
    std::vector<Start> starts;
    starts.reserve(FlowPoints * 2);
    quad.pixels(base.width, base.height, spacing, settings.windowRadius + 1, [&](int x, int y) {
        const float weight = visibleAt(from, x + 0.5, y + 0.5, base);
        const auto [u, v] = pixelToMotion(x + 0.5, y + 0.5, width, height);
        const auto there = guess.map(u, v);
        if (weight < 0.5F || !there) {
            return;
        }
        const auto [px, py] = motionToPixel(there->first, there->second, width, height);
        starts.push_back({static_cast<float>(x), static_cast<float>(y), static_cast<float>(px - 0.5 - x),
                          static_cast<float>(py - 0.5 - y), weight});
    });
    std::vector<Correspondence> matches(starts.size());
    parallelFor(
        static_cast<int>(starts.size()),
        [&](int begin, int end) {
            std::vector<float> scratch;
            for (int i = begin; i < end; ++i) {
                const Start& start = starts[static_cast<std::size_t>(i)];
                Correspondence& match = matches[static_cast<std::size_t>(i)];
                const PointMatch found =
                    trackPoint(from.pyramid, to.pyramid, start.x, start.y, start.guessX, start.guessY, settings, scratch);
                match.weight = found.ok ? start.weight * visibleAt(to, found.x + 0.5, found.y + 0.5, base) : 0.0;
                std::tie(match.x0, match.y0) = pixelToMotion(start.x + 0.5, start.y + 0.5, width, height);
                std::tie(match.x1, match.y1) = pixelToMotion(found.x + 0.5, found.y + 0.5, width, height);
            }
        },
        8);
    matches.erase(std::remove_if(matches.begin(), matches.end(), [](const Correspondence& match) { return match.weight < 0.5; }),
                  matches.end());
    RobustFitSettings fit;
    fit.model = model;
    fit.threshold = FlowThreshold / height;
    const RobustFitResult result = fitMotion(matches, fit);
    // A handful of points always agrees on something.
    if (!result.ok || result.inliers < minimumPoints(model) * 2) {
        return std::nullopt;
    }
    return result.motion;
}

PlanarTemplate::PlanarTemplate(const PlanarPicture& picture, const Corners& corners, MotionModel model)
    : parameters_(parametersOf(model)), model_(model) {
    const double aspect = picture.aspect();
    double cx = 0.0;
    double cy = 0.0;
    for (std::size_t i = 0; i < 8; i += 2) {
        cx += 0.25 * (static_cast<double>(corners[i]) - 0.5) * aspect;
        cy += 0.25 * (static_cast<double>(corners[i + 1]) - 0.5);
    }
    double radius = 1e-6;
    for (std::size_t i = 0; i < 8; i += 2) {
        radius = std::max(radius, std::hypot((static_cast<double>(corners[i]) - 0.5) * aspect - cx,
                                             static_cast<double>(corners[i + 1]) - 0.5 - cy));
    }
    place_ = MotionMatrix::translation(cx, cy) * MotionMatrix::scaling(radius, radius);

    levels_.resize(static_cast<std::size_t>(picture.pyramid.levelCount()));
    for (int index = 0; index < picture.pyramid.levelCount(); ++index) {
        const LumaImage& image = picture.pyramid.level(index);
        const LumaImage& gx = picture.pyramid.gradientX(index);
        const LumaImage& gy = picture.pyramid.gradientY(index);
        const Quad quad(corners, image.width, image.height);
        const int step = std::max(1, static_cast<int>(std::ceil(std::sqrt(std::abs(quad.area) / MaximumSamples))));
        Level& level = levels_[static_cast<std::size_t>(index)];
        const auto expected = static_cast<std::size_t>(std::abs(quad.area) / (step * step) * 1.1) + 64;
        for (std::vector<float>* values : {&level.x, &level.y, &level.value, &level.weight}) {
            values->reserve(expected);
        }
        level.slopes.reserve(expected * static_cast<std::size_t>(parameters_));
        // Pixels of this level per template unit.
        const auto unit = static_cast<float>(radius * image.height);
        quad.pixels(image.width, image.height, step, 1, [&](int px, int py) {
            const float weight = visibleAt(picture, px + 0.5, py + 0.5, image);
            if (weight < 0.05F) {
                return;
            }
            const auto [u, v] = pixelToMotion(px + 0.5, py + 0.5, image.width, image.height);
            const auto x = static_cast<float>((u - cx) / radius);
            const auto y = static_cast<float>((v - cy) / radius);
            level.x.push_back(x);
            level.y.push_back(y);
            level.value.push_back(image.at(px, py));
            level.weight.push_back(weight);
            std::array<float, MaximumParameters> slopes{};
            slopesAt(x, y, gx.at(px, py) * unit, gy.at(px, py) * unit, model_, slopes.data());
            level.slopes.insert(level.slopes.end(), slopes.begin(), slopes.begin() + parameters_);
        });
        level.size = static_cast<int>(level.x.size());
    }
}

std::optional<PlanarMatch> PlanarTemplate::align(const PlanarPicture& picture, const MotionMatrix& start) const {
    const int levels = std::min(static_cast<int>(levels_.size()), picture.pyramid.levelCount());
    // A surface that got smaller has lost its fine detail: its coarser levels
    // compare with the finer ones there.
    const auto centre = start.map(place_.m[2], place_.m[5]);
    if (levels == 0 || !centre) {
        return std::nullopt;
    }
    const double scale = scaleOf(start, place_.m[2], place_.m[5]);
    if (!(scale > 1.0 / 64.0) || !(scale < 64.0)) {
        return std::nullopt;
    }
    const int shift = static_cast<int>(std::lround(std::log2(scale)));
    const int finest = std::clamp(-shift, 0, levels - 1);
    int coarsest = std::min(finest + 2, levels - 1);
    while (coarsest > finest && levels_[static_cast<std::size_t>(coarsest)].size < MinimumSamples * 4) {
        --coarsest;
    }

    MotionMatrix warp = start * place_; // template coordinates -> motion space there
    std::vector<float> there;
    std::vector<float> weights;
    std::vector<float> errors;
    float correlation = 0.0F;
    float support = 0.0F;
    const auto n = static_cast<std::size_t>(parameters_);
    for (int index = coarsest; index >= finest; --index) {
        const Level& level = levels_[static_cast<std::size_t>(index)];
        if (level.size < MinimumSamples) {
            return std::nullopt;
        }
        const LumaImage& image = picture.pyramid.level(std::clamp(index + shift, 0, levels - 1));
        const auto count = static_cast<std::size_t>(level.size);
        there.resize(count);
        weights.assign(count, 1.0F);
        for (int iteration = 0; iteration < Iterations; ++iteration) {
            // The surface as it is there. weights < 0: outside or covered.
            double total = 0.0;
            double visible = 0.0;
            std::array<float, 9> m{};
            std::transform(warp.m.begin(), warp.m.end(), m.begin(), [](double value) { return static_cast<float>(value); });
            for (std::size_t i = 0; i < count; ++i) {
                total += level.weight[i];
                const float x = level.x[i];
                const float y = level.y[i];
                const float w = m[6] * x + m[7] * y + m[8];
                const float px = (m[0] * x + m[1] * y + m[2]) / w * static_cast<float>(image.height) + 0.5F * static_cast<float>(image.width);
                const float py = (m[3] * x + m[4] * y + m[5]) / w * static_cast<float>(image.height) + 0.5F * static_cast<float>(image.height);
                const bool inside = w > 0.0F && px >= 1.0F && py >= 1.0F && px <= static_cast<float>(image.width) - 1.0F &&
                                    py <= static_cast<float>(image.height) - 1.0F;
                const float seen = inside ? visibleAt(picture, px, py, image) : 0.0F;
                if (seen < 0.05F) {
                    weights[i] = -1.0F;
                    continue;
                }
                weights[i] = std::max(weights[i], 0.0F);
                there[i] = image.sample(px - 0.5F, py - 0.5F);
                visible += level.weight[i];
            }
            if (visible < 0.1 * total) {
                return std::nullopt;
            }
            // Gain and offset of the light, over what took part last time.
            double sw = 0.0, st = 0.0, si = 0.0, stt = 0.0, sii = 0.0, sti = 0.0;
            for (std::size_t i = 0; i < count; ++i) {
                const double w = weights[i] > 0.0F ? static_cast<double>(weights[i]) * level.weight[i] : 0.0;
                const double t = level.value[i];
                const double v = there[i];
                sw += w;
                st += w * t;
                si += w * v;
                stt += w * t * t;
                sii += w * v * v;
                sti += w * t * v;
            }
            if (!(sw > 0.0)) {
                return std::nullopt;
            }
            const double varianceT = stt / sw - st / sw * (st / sw);
            const double varianceI = sii / sw - si / sw * (si / sw);
            const double covariance = sti / sw - st / sw * (si / sw);
            if (!(varianceT > 1e-7) || !(varianceI > 1e-8)) {
                return std::nullopt; // nothing to see
            }
            correlation = static_cast<float>(covariance / std::sqrt(varianceT * varianceI));
            // there ~ gain * template + offset; brought back to the template.
            const double gain = std::clamp(covariance / varianceT, 0.2, 5.0);
            const auto back = static_cast<float>(1.0 / gain);
            const auto offset = static_cast<float>(st / sw - si / sw / gain);

            // The spread of the errors decides what is an outlier.
            errors.clear();
            for (std::size_t i = 0; i < count; ++i) {
                if (weights[i] >= 0.0F) {
                    there[i] = there[i] * back + offset - level.value[i];
                    errors.push_back(std::abs(there[i]));
                }
            }
            const auto middle = errors.begin() + static_cast<std::ptrdiff_t>(errors.size() / 2);
            std::nth_element(errors.begin(), middle, errors.end());
            const float limit = 4.685F * std::max(0.004F, 1.4826F * *middle);

            std::array<double, 64> a{};
            std::array<double, 8> b{};
            double taking = 0.0;
            for (std::size_t i = 0; i < count; ++i) {
                if (weights[i] < 0.0F) {
                    continue;
                }
                const float ratio = there[i] / limit;
                const float robust = std::abs(ratio) < 1.0F ? (1.0F - ratio * ratio) * (1.0F - ratio * ratio) : 0.0F;
                weights[i] = robust;
                if (robust == 0.0F) {
                    continue;
                }
                const float weight = robust * level.weight[i];
                taking += static_cast<double>(level.weight[i]) * (robust > 0.3F ? 1.0 : 0.0);
                const float* slopes = level.slopes.data() + i * n;
                for (std::size_t row = 0; row < n; ++row) {
                    const float scaled = weight * slopes[row];
                    b[row] += static_cast<double>(scaled) * there[i];
                    for (std::size_t column = 0; column <= row; ++column) {
                        a[row * n + column] += static_cast<double>(scaled) * slopes[column];
                    }
                }
            }
            support = static_cast<float>(taking / total);
            if (!solveSymmetric(a, b, parameters_)) {
                return std::nullopt;
            }
            const std::optional<MotionMatrix> step = warpOf(b, model_).inverse();
            if (!step) {
                return std::nullopt;
            }
            warp = (warp * *step).normalized();
            if (!warp.isFinite()) {
                return std::nullopt;
            }
            // The largest movement of a corner of the template, in pixels there.
            const double moved = (std::abs(b[0]) + std::abs(b[1]) + (parameters_ > 2 ? std::abs(b[2]) + std::abs(b[3]) : 0.0) +
                                  (parameters_ > 4 ? std::abs(b[4]) + std::abs(b[5]) : 0.0) +
                                  (parameters_ > 6 ? std::abs(b[6]) + std::abs(b[7]) : 0.0)) *
                                 place_.m[0] * scale * image.height;
            if (moved < Converged) {
                break;
            }
        }
    }
    const std::optional<MotionMatrix> back = place_.inverse();
    if (!back) {
        return std::nullopt;
    }
    PlanarMatch match;
    match.motion = (warp * *back).normalized();
    match.confidence = std::max(0.0F, correlation) * smoothstep(0.05F, 0.35F, support);
    return match;
}
