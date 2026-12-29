#include "VideoScopes.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr float CodeMargin = 0.1F;
constexpr float AcesCctPeak = 1.4679964F; // 65,504

SignalTransfer transferOf(ScopeScale scale) {
    return scale == ScopeScale::Pq ? SignalTransfer::Pq : scale == ScopeScale::Hlg ? SignalTransfer::Hlg : SignalTransfer::AcesCct;
}

int bin(float place, int count) {
    return std::isfinite(place) ? static_cast<int>(std::clamp(std::floor(place * static_cast<float>(count)), 0.0F, static_cast<float>(count - 1)))
           : place > 0.0F       ? count - 1
                                : 0;
}

} // namespace

float ScopeSetup::lowest() const { return scale == ScopeScale::Code ? -CodeMargin : 0.0F; }
float ScopeSetup::highest() const { return scale == ScopeScale::Code ? 1.0F + CodeMargin : scale == ScopeScale::AcesCct ? AcesCctPeak : 1.0F; }

float ScopeSetup::place(float code) const {
    return scale == ScopeScale::Code ? (code - lowest()) / (highest() - lowest()) : placeOfLight(signal.toLight(code));
}

float ScopeSetup::placeOfLight(float light) const {
    const float value = scale == ScopeScale::Code ? signal.fromLight(light) : VideoSignal::encode(transferOf(scale), light);
    return (value - lowest()) / (highest() - lowest());
}

VideoScopes VideoScopes::of(const ScopeSetup& setup, int columns, std::vector<std::uint32_t> data) {
    VideoScopes scopes;
    if (columns < 1 || data.size() != Layout::size(columns)) {
        return scopes;
    }
    scopes.setup = setup;
    scopes.columns = columns;
    scopes.data = std::move(data);
    for (int channel = 0; channel < Channels; ++channel) {
        std::array<std::uint32_t, Levels>& sums = scopes.histogram[static_cast<std::size_t>(channel)];
        for (int column = 0; column < columns; ++column) {
            const std::uint32_t* counts = scopes.column(channel, column);
            for (std::size_t level = 0; level < Levels; ++level) {
                sums[level] += counts[level];
            }
        }
    }
    return scopes;
}

// As scopes.comp.
VideoScopes VideoScopes::measure(const QImage& picture, const ScopeSetup& setup, int maxColumns) {
    if (picture.isNull() || maxColumns < 1) {
        return {};
    }
    const QImage image = picture.format() == QImage::Format_RGBA32FPx4 ? picture : picture.convertToFormat(QImage::Format_RGBA32FPx4);
    const int columns = std::min({image.width(), maxColumns, MaximumColumns});
    std::vector<std::uint32_t> data(Layout::size(columns));
    const VideoSignal::Weights weights = setup.signal.weights();
    const VideoSignal::Matrix xyz = VideoSignal::toXyz(setup.signal.primaries);
    const bool code = setup.scale == ScopeScale::Code;
    for (int y = 0; y < image.height(); ++y) {
        const auto* row = reinterpret_cast<const float*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const float* rgb = row + 4 * x;
            float light[3];
            float scaled[4];
            for (int c = 0; c < 3; ++c) {
                light[c] = setup.signal.toLight(rgb[c]);
                scaled[c] = code ? rgb[c] : VideoSignal::encode(transferOf(setup.scale), light[c]);
            }
            // Y' of the signal, or the scale of its luminance.
            const float luminance = xyz[3] * light[0] + xyz[4] * light[1] + xyz[5] * light[2];
            scaled[3] = code ? weights.luma(rgb) : VideoSignal::encode(transferOf(setup.scale), luminance);
            const float values[4] = {code ? rgb[0] : light[0], code ? rgb[1] : light[1], code ? rgb[2] : light[2], code ? scaled[3] : luminance};
            const auto column = static_cast<std::size_t>(static_cast<std::int64_t>(x) * columns / image.width());
            for (std::size_t c = 0; c < Channels; ++c) {
                const float place = (scaled[c] - setup.lowest()) / (setup.highest() - setup.lowest());
                ++data[Layout::Counts + (c * static_cast<std::size_t>(columns) + column) * Levels + static_cast<std::size_t>(bin(place, Levels))];
                data[Layout::Low + c] += values[c] <= 0.0F ? 1 : 0;
                data[Layout::High + c] += scaled[c] >= (code ? 1.0F : setup.highest()) ? 1 : 0;
            }
            const int cb = bin(weights.cb(scaled) + 0.5F, Plane);
            const int cr = bin(weights.cr(scaled) + 0.5F, Plane);
            ++data[Layout::vector(columns) + static_cast<std::size_t>((Plane - 1 - cr) * Plane + cb)];
            const float sum = (xyz[0] + xyz[3] + xyz[6]) * light[0] + (xyz[1] + xyz[4] + xyz[7]) * light[1] + (xyz[2] + xyz[5] + xyz[8]) * light[2];
            if (luminance > 1e-4F && sum > 0.0F) { // black has no colour
                const int cx = bin((xyz[0] * light[0] + xyz[1] * light[1] + xyz[2] * light[2]) / sum / CieWidth, Plane);
                const int cy = bin(luminance / sum / CieHeight, Plane);
                ++data[Layout::chroma(columns) + static_cast<std::size_t>((Plane - 1 - cy) * Plane + cx)];
            }
        }
    }
    data[Layout::Pixels] = static_cast<std::uint32_t>(image.width()) * static_cast<std::uint32_t>(image.height());
    return of(setup, columns, std::move(data));
}
