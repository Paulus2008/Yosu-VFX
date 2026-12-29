#include "ShotMatch.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace {

// Shares of the picture that become points of a curve: close where shadows and
// highlights begin, without the last percent (single lights, dead pixels).
constexpr std::array<double, 9> Shares{0.01, 0.05, 0.15, 0.30, 0.50, 0.70, 0.85, 0.95, 0.99};
constexpr int MaximumSamples = 1 << 17;
constexpr float SmallestDistance = 0.02F;

// How the colours of a picture are spread: code values per channel, and chroma.
struct Colours {
    std::array<std::vector<float>, 4> sorted;
    std::vector<std::array<float, 3>> pixels;
    bool linear = true;

    static Colours of(const QImage& picture, bool linear) {
        Colours result;
        result.linear = linear;
        const QImage image = picture.format() == QImage::Format_RGBA32FPx4 ? picture : picture.convertToFormat(QImage::Format_RGBA32FPx4);
        const double count = static_cast<double>(image.width()) * image.height();
        const int step = std::max(1, static_cast<int>(std::ceil(std::sqrt(count / MaximumSamples))));
        for (int y = step / 2; y < image.height(); y += step) {
            const auto* row = reinterpret_cast<const float*>(image.constScanLine(y));
            for (int x = step / 2; x < image.width(); x += step) {
                const float* p = row + x * 4;
                if (p[3] >= 0.5F && std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2])) {
                    result.pixels.push_back({p[0], p[1], p[2]});
                }
            }
        }
        result.sort();
        return result;
    }
    // The same pixels through the kernel GradeCurves.
    Colours through(const GradeCurves& curves) const {
        Colours result = *this;
        const std::vector<float> program = curves.program(linear);
        for (std::array<float, 3>& pixel : result.pixels) {
            EffectKernels::gradeCurves(program, pixel.data());
        }
        result.sort();
        return result;
    }
    bool isEmpty() const { return pixels.empty(); }
    float at(std::size_t channel, double share) const {
        const std::vector<float>& values = sorted[channel];
        return values[static_cast<std::size_t>(std::lround(share * static_cast<double>(values.size() - 1)))];
    }
    float distance(const Colours& other) const {
        float sum = 0.0F;
        for (std::size_t channel = 0; channel < sorted.size(); ++channel) {
            for (const double share : Shares) {
                sum += std::abs(at(channel, share) - other.at(channel, share));
            }
        }
        return sum / static_cast<float>(sorted.size() * Shares.size());
    }
    double chroma() const {
        double sum = 0.0;
        for (const float value : sorted[3]) {
            sum += static_cast<double>(value);
        }
        return sum / static_cast<double>(sorted[3].size());
    }

private:
    void sort() {
        for (std::vector<float>& values : sorted) {
            values.clear();
            values.reserve(pixels.size());
        }
        for (const std::array<float, 3>& pixel : pixels) {
            std::array<float, 3> code{};
            for (std::size_t c = 0; c < 3; ++c) {
                code[c] = EffectKernels::gradeCode(pixel[c], linear ? 1 : 0);
                sorted[c].push_back(code[c]);
            }
            sorted[3].push_back(EffectKernels::GradeColor::of(code.data(), linear).chroma);
        }
        for (std::vector<float>& values : sorted) {
            std::sort(values.begin(), values.end());
        }
    }
};

} // namespace

std::optional<GradeStage> ShotMatch::match(const QImage& source, const QImage& reference, bool linear) {
    const Colours from = Colours::of(source, linear);
    const Colours to = Colours::of(reference, linear);
    if (from.isEmpty() || to.isEmpty()) {
        return std::nullopt;
    }
    GradeStage stage;
    for (std::size_t channel = 0; channel < 3; ++channel) {
        GradeCurves::Points points;
        for (const double share : Shares) {
            const GradeCurves::Point point{from.at(channel, share), to.at(channel, share)};
            if (point.x > SmallestDistance && point.x < 1.0F - SmallestDistance &&
                (points.empty() || point.x >= points.back().x + SmallestDistance)) {
                points.push_back(point);
            }
        }
        if (points.empty()) {
            continue; // nothing on the scale to go by
        }
        // Beyond what is in the picture the last step goes on.
        const float low = points.front().y - points.front().x;
        const float high = points.back().y - points.back().x;
        points.insert(points.begin(), {0.0F, std::max(0.0F, low)});
        points.push_back({1.0F, std::min(1.0F, 1.0F + high)});
        stage.curves.setPoints(static_cast<GradeCurveKind>(1 + channel), std::move(points));
    }
    // What the curves leave of the difference in chroma, as far as it brings the
    // two closer.
    const Colours toned = from.through(stage.curves);
    const double have = toned.chroma();
    float closest = toned.distance(to);
    const GradeCurves tones = stage.curves;
    for (const double share : {0.5, 1.0}) {
        const auto level = have > 1e-4 ? static_cast<float>(std::clamp(0.5 * std::pow(to.chroma() / have, share), 0.25, 1.0)) : 0.5F;
        GradeCurves curves = tones;
        curves.setPoints(GradeCurveKind::LumaSaturation, {{0.0F, level}, {1.0F, level}});
        if (const float distance = from.through(curves).distance(to); distance < closest) {
            closest = distance;
            stage.curves = std::move(curves);
        }
    }
    return stage;
}

float ShotMatch::difference(const QImage& a, const QImage& b, bool linear) {
    const Colours left = Colours::of(a, linear);
    const Colours right = Colours::of(b, linear);
    if (left.isEmpty() || right.isEmpty()) {
        return left.isEmpty() == right.isEmpty() ? 0.0F : 1.0F;
    }
    return left.distance(right);
}
