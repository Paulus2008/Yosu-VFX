#include "AudioPeaks.h"

void AudioPeaks::append(const float* samples, int count, int stride) {
    for (int first = 0; first < count; first += framesPerPeak) {
        const int last = std::min(count, first + framesPerPeak);
        for (int channel = 0; channel < width; ++channel) {
            float peak = 0.0F;
            for (int frame = first; frame < last; ++frame) {
                peak = std::max(peak, std::abs(samples[static_cast<std::ptrdiff_t>(frame) * stride + channel]));
            }
            values.push_back(encoded(peak));
        }
    }
    frames += count;
}

float AudioPeaks::peakBetween(qint64 first, qint64 last, int channel) const noexcept {
    const qint64 total = count();
    const qint64 from = std::clamp<qint64>((first - firstFrame) / framesPerPeak, 0, total);
    const qint64 to = std::clamp<qint64>((last - firstFrame + framesPerPeak - 1) / framesPerPeak, 0, total);
    if (last <= first || last <= firstFrame || from >= to || channel >= width) {
        return 0.0F;
    }
    std::uint16_t peak = 0;
    const int step = channel < 0 ? 1 : width;
    const auto end = static_cast<std::size_t>(to * width);
    for (auto index = static_cast<std::size_t>(from * width + std::max(channel, 0)); index < end;
         index += static_cast<std::size_t>(step)) {
        peak = std::max(peak, values[index]);
    }
    return static_cast<float>(peak) * Scale;
}
