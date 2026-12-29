#include "TemporalPlate.h"

#include "backend/Concurrency/Parallel.h"

#include <qfloat16.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace {

using Color = std::array<float, 4>;

constexpr float CleanTolerance = 0.04F;   // screen share below the best that still counts as clean
constexpr double LargestMismatch = 0.12;  // of the screen's brightness: another shot, a light change
constexpr float ActorWeight = 0.2F;       // of non-screen pixels in the motion analysis

struct Screen {
    std::size_t key;
    std::size_t first;
    std::size_t second;
};

Screen screenOf(int index) {
    static constexpr Screen Screens[] = {{1, 0, 2}, {2, 0, 1}, {0, 1, 2}};
    return Screens[std::clamp(index, 0, 2)];
}

// As the ScreenMatte kernel.
float excessOf(const Screen& s, const float* c) {
    return (c[s.key] - std::max(c[s.first], c[s.second])) / std::max(c[s.key], 1e-4F);
}

float smoothUnit(float t) {
    t = std::clamp(t, 0.0F, 1.0F);
    return t * t * (3.0F - 2.0F * t);
}

const qfloat16* rowOf(const QImage& image, int y) {
    return reinterpret_cast<const qfloat16*>(image.constScanLine(y));
}

// Bilinear; false outside the picture.
bool sampleColor(const QImage& image, double x, double y, float* out) {
    const double fx = std::floor(x);
    const double fy = std::floor(y);
    const int x0 = static_cast<int>(fx);
    const int y0 = static_cast<int>(fy);
    if (x < -0.5 || y < -0.5 || x > image.width() - 0.5 || y > image.height() - 0.5) {
        return false;
    }
    const int left = std::max(x0, 0);
    const int right = std::min(x0 + 1, image.width() - 1);
    const qfloat16* top = rowOf(image, std::max(y0, 0));
    const qfloat16* bottom = rowOf(image, std::min(y0 + 1, image.height() - 1));
    const auto wx = static_cast<float>(x - fx);
    const auto wy = static_cast<float>(y - fy);
    for (int c = 0; c < 3; ++c) {
        const float a = static_cast<float>(top[4 * left + c]) * (1.0F - wx) + static_cast<float>(top[4 * right + c]) * wx;
        const float b =
            static_cast<float>(bottom[4 * left + c]) * (1.0F - wx) + static_cast<float>(bottom[4 * right + c]) * wx;
        out[c] = a * (1.0F - wy) + b * wy;
    }
    return true;
}

// Mean brightness difference of the screen pixels both pictures show when
// `delta` (current -> sample) aligns them, relative to their brightness;
// none if they share too few.
std::optional<double> mismatch(const AnalysisFrame& current, const AnalysisFrame& sample, const MotionMatrix& delta) {
    const int w = current.image.width;
    const int h = current.image.height;
    double difference = 0.0;
    double brightness = 0.0;
    int count = 0;
    for (int y = 1; y < h; y += 3) {
        for (int x = 1; x < w; x += 3) {
            const auto index = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
            if (current.weights[index] < 1.0F) {
                continue;
            }
            const auto [u, v] = pixelToMotion(x + 0.5, y + 0.5, w, h);
            const auto there = delta.map(u, v);
            if (!there) {
                continue;
            }
            const auto [px, py] = motionToPixel(there->first, there->second, w, h);
            const int sx = static_cast<int>(std::floor(px));
            const int sy = static_cast<int>(std::floor(py));
            if (sx < 0 || sy < 0 || sx >= w || sy >= h ||
                sample.weights[static_cast<std::size_t>(sy) * static_cast<std::size_t>(w) +
                               static_cast<std::size_t>(sx)] < 1.0F) {
                continue;
            }
            const float own = current.image.pixels[index];
            difference += std::abs(own - sample.image.sample(static_cast<float>(px) - 0.5F,
                                                             static_cast<float>(py) - 0.5F));
            brightness += own;
            ++count;
        }
    }
    if (count < 64 || brightness <= 0.0) {
        return std::nullopt;
    }
    return difference / brightness;
}

// How the camera moved between two samples, none if they do not match.
std::optional<MotionMatrix> alignment(const AnalysisFrame& current, const AnalysisFrame& sample) {
    TrackAnalysisSettings settings;
    settings.model = MotionModel::Perspective;
    settings.analysisHeight = current.image.height;
    const PairEstimate pair = estimatePair(current, sample, settings);
    // Confidence and cut flag of the estimate say little here: a screen has
    // few features, so both report trouble for exact motions. What counts is
    // how well the screens match, and a motion has to beat standing still.
    const std::optional<double> still = mismatch(current, sample, MotionMatrix::identity());
    const std::optional<double> moved =
        pair.delta.isFinite() ? mismatch(current, sample, pair.delta) : std::nullopt;
    const bool moves = moved && (!still || *moved < *still * 0.95);
    const std::optional<double> best = moves ? moved : still;
    if (!best || *best > LargestMismatch) {
        return std::nullopt; // another shot, or no screen in common
    }
    return moves ? pair.delta : MotionMatrix::identity();
}

} // namespace

std::vector<std::int64_t> TemporalPlate::sampleFrames(std::int64_t frame, int range) {
    const int reach = std::max(1, range);
    const std::int64_t step = std::max(1, (reach + SamplesPerSide - 1) / SamplesPerSide);
    std::vector<std::int64_t> frames;
    const std::int64_t first = std::max<std::int64_t>(0, frame - reach);
    for (std::int64_t f = (first + step - 1) / step * step; f <= frame + reach; f += step) {
        if (f != frame) {
            frames.push_back(f);
        }
    }
    return frames;
}

const TemporalPlate::Sample* TemporalPlate::sample(const PlateRequest& request, std::int64_t frame,
                                                   const Reader& read) {
    const auto known = std::find_if(samples_.begin(), samples_.end(),
                                    [frame](const Sample& s) { return s.frame == frame; });
    if (known != samples_.end()) {
        samples_.splice(samples_.begin(), samples_, known);
        return &samples_.front();
    }
    const QImage picture = read(frame);
    if (picture.isNull()) {
        return nullptr;
    }
    if (samples_.size() >= MaximumSamples) {
        samples_.pop_back();
    }
    const Screen screen = screenOf(request.screen);
    const QSize size = picture.height() > MotionHeight
                           ? QSize(std::max(2, picture.width() * MotionHeight / picture.height()), MotionHeight)
                           : picture.size();
    const QImage small = picture.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                             .convertToFormat(QImage::Format_RGBA32FPx4);
    LumaImage luma(size.width(), size.height());
    std::vector<float> weights(luma.pixels.size());
    std::size_t i = 0;
    for (int y = 0; y < size.height(); ++y) {
        const auto* row = reinterpret_cast<const float*>(small.constScanLine(y));
        for (int x = 0; x < size.width(); ++x, ++i) {
            const float* c = row + 4 * x;
            const float value = 0.2126F * c[0] + 0.7152F * c[1] + 0.0722F * c[2];
            luma.pixels[i] = std::sqrt(std::clamp(value, 0.0F, 1.0F)); // even steps for the eye and the noise
            weights[i] = excessOf(screen, c) > request.threshold + request.softness ? 1.0F : ActorWeight;
        }
    }
    samples_.push_front({frame, picture.convertToFormat(QImage::Format_RGBA16FPx4),
                         AnalysisFrame::prepare(std::move(luma), std::move(weights),
                                                TrackAnalysisSettings().pyramidLevels)});
    return &samples_.front();
}

QImage TemporalPlate::run(const PlateRequest& request, const QString& stream, std::int64_t frame,
                          const std::vector<std::int64_t>& frames, const Reader& read) {
    used_ = 0;
    if (stream != stream_) {
        samples_.clear();
        stream_ = stream;
    }
    struct Layer {
        QImage color; // shares the sample's pixels
        MotionMatrix motion;
        bool moves = false;
    };
    std::vector<Layer> layers;
    AnalysisFrame current;
    {
        const Sample* own = sample(request, frame, read);
        if (!own) {
            return {};
        }
        layers.push_back({own->color, {}, false});
        current = own->motion;
    }
    for (const std::int64_t other : frames) {
        const Sample* neighbour = sample(request, other, read);
        if (!neighbour || neighbour->color.size() != layers.front().color.size()) {
            continue;
        }
        if (const std::optional<MotionMatrix> motion = alignment(current, neighbour->motion)) {
            layers.push_back({neighbour->color, *motion, !motion->isIdentity(1e-6)});
        }
    }
    used_ = static_cast<int>(layers.size()) - 1;

    const int width = layers.front().color.width();
    const int height = layers.front().color.height();
    const Screen screen = screenOf(request.screen);
    const float softness = std::max(request.softness, 1e-3F);
    QImage plate(width, height, QImage::Format_RGBA16FPx4);
    uchar* const pixels = plate.bits();
    const qsizetype stride = plate.bytesPerLine();
    parallelFor(height, [&](int begin, int end) {
        std::array<Color, 2 * SamplesPerSide + 2> found{}; // r g b, screen share
        for (int y = begin; y < end; ++y) {
            auto* out = reinterpret_cast<qfloat16*>(pixels + y * stride);
            for (int x = 0; x < width; ++x, out += 4) {
                std::size_t count = 0;
                float best = -1.0F;
                for (const Layer& layer : layers) {
                    if (count == found.size()) {
                        break;
                    }
                    Color& c = found[count];
                    if (!layer.moves) {
                        const qfloat16* row = rowOf(layer.color, y) + 4 * x;
                        c = {static_cast<float>(row[0]), static_cast<float>(row[1]), static_cast<float>(row[2]), 0.0F};
                    } else {
                        const auto [u, v] = pixelToMotion(x + 0.5, y + 0.5, width, height);
                        const auto there = layer.motion.map(u, v);
                        if (!there) {
                            continue;
                        }
                        const auto [px, py] = motionToPixel(there->first, there->second, width, height);
                        if (!sampleColor(layer.color, px - 0.5, py - 0.5, c.data())) {
                            continue;
                        }
                    }
                    c[3] = excessOf(screen, c.data());
                    best = std::max(best, c[3]);
                    ++count;
                }
                Color sum{};
                for (std::size_t i = 0; i < count; ++i) {
                    if (found[i][3] >= best - CleanTolerance) {
                        for (std::size_t c = 0; c < 3; ++c) {
                            sum[c] += found[i][c];
                        }
                        sum[3] += 1.0F;
                    }
                }
                const float scale = sum[3] > 0.0F ? 1.0F / sum[3] : 0.0F;
                for (std::size_t c = 0; c < 3; ++c) {
                    out[c] = qfloat16(sum[c] * scale);
                }
                out[3] = qfloat16(smoothUnit((best - request.threshold) / softness));
            }
        }
    }, 8);

    // Covered pixels get the mean screen colour: the plate is enlarged with
    // straight alpha, their own colour would bleed into the edge.
    std::array<double, 4> mean{};
    for (int y = 0; y < height; y += 4) {
        const qfloat16* row = rowOf(plate, y);
        for (int x = 0; x < width; x += 4) {
            if (static_cast<float>(row[4 * x + 3]) >= 1.0F) {
                for (int c = 0; c < 3; ++c) {
                    mean[static_cast<std::size_t>(c)] += static_cast<double>(static_cast<float>(row[4 * x + c]));
                }
                mean[3] += 1.0;
            }
        }
    }
    if (mean[3] > 0.0) {
        for (int y = 0; y < height; ++y) {
            auto* row = reinterpret_cast<qfloat16*>(pixels + y * stride);
            for (int x = 0; x < width; ++x) {
                if (static_cast<float>(row[4 * x + 3]) <= 0.0F) {
                    for (int c = 0; c < 3; ++c) {
                        row[4 * x + c] = qfloat16(static_cast<float>(mean[static_cast<std::size_t>(c)] / mean[3]));
                    }
                }
            }
        }
    }
    return plate;
}
