#include "SofaFile.h"

#include "HeadModel.h"

#include <QFile>
#include <QObject>

#include <mysofa.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>

namespace {

constexpr float Minus3dB = 0.70710678F;
constexpr qint64 MaximumFileBytes = 512LL * 1024 * 1024;

struct SofaCloser {
    void operator()(MYSOFA_EASY* sofa) const { mysofa_close(sofa); }
};

EarPair measurement(MYSOFA_EASY* sofa, int length, float azimuth, float elevation, int sampleRate) {
    constexpr float Radians = 3.14159265F / 180.0F;
    const float level = std::cos(elevation * Radians);
    std::vector<float> ears[2]{std::vector<float>(static_cast<std::size_t>(length)),
                               std::vector<float>(static_cast<std::size_t>(length))};
    float delays[2]{};
    // SOFA looks along x, with y to the left and z up.
    mysofa_getfilter_float_nointerp(sofa, std::cos(azimuth * Radians) * level,
                                    -std::sin(azimuth * Radians) * level,
                                    std::sin(elevation * Radians), ears[0].data(), ears[1].data(),
                                    &delays[0], &delays[1]);
    for (int side = 0; side < 2; ++side) {
        // Sets that keep the travel time apart give it in seconds.
        const auto delay = static_cast<std::size_t>(std::clamp(
            static_cast<int>(std::lround(delays[side] * static_cast<float>(sampleRate))), 0, sampleRate / 10));
        ears[side].insert(ears[side].begin(), delay, 0.0F);
    }
    return {std::move(ears[0]), std::move(ears[1])};
}

std::size_t onsetOf(const std::vector<float>& samples) {
    float peak = 0.0F;
    for (const float value : samples) {
        peak = std::max(peak, std::abs(value));
    }
    const auto first = std::find_if(samples.begin(), samples.end(), [peak](float value) {
        return std::abs(value) > 0.02F * peak;
    });
    return static_cast<std::size_t>(first - samples.begin());
}

double energyOf(const std::vector<float>& samples) {
    double sum = 0.0;
    for (const float value : samples) {
        sum += static_cast<double>(value) * value;
    }
    return sum;
}

// For a direction in degrees, the azimuth clockwise from the front.
using Head = std::function<EarPair(float azimuth, float elevation)>;

bool responsesOf(const Head& head, const QString& name, SpeakerLayout layout, int sampleRate, SpeakerResponses* responses, QString* error);

} // namespace

bool loadSpeakerResponses(const QString& path, SpeakerLayout layout, int sampleRate,
                          SpeakerResponses* responses, QString* error) {
    if (path.isEmpty()) {
        return responsesOf([sampleRate](float azimuth, float elevation) { return calculatedHead(azimuth, elevation, sampleRate); },
                           QString(), layout, sampleRate, responses, error);
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > MaximumFileBytes) {
        *error = QObject::tr("Could not read the HRTF file %1.").arg(file.fileName());
        return false;
    }
    const QByteArray data = file.readAll();
    int length = 0;
    int status = 0;
    const std::unique_ptr<MYSOFA_EASY, SofaCloser> sofa(mysofa_open_data_no_norm(
        data.constData(), static_cast<long>(data.size()), static_cast<float>(sampleRate), &length,
        &status));
    if (!sofa || length <= 0) {
        *error = QObject::tr("%1 is not a usable SOFA file with head-related responses (error %2).")
                     .arg(file.fileName()).arg(status);
        return false;
    }
    return responsesOf([&sofa, length, sampleRate](float azimuth, float elevation) { return measurement(sofa.get(), length, azimuth, elevation, sampleRate); },
                       file.fileName(), layout, sampleRate, responses, error);
}

namespace {

bool responsesOf(const Head& head, const QString& name, SpeakerLayout layout, int sampleRate, SpeakerResponses* responses, QString* error) {
    const EarPair front = head(0.0F, 0.0F);
    const double energy = energyOf(front.left) + energyOf(front.right);
    if (!std::isfinite(energy) || energy <= 0.0) {
        *error = QObject::tr("The HRTF file %1 has no response from the front.").arg(name);
        return false;
    }
    const auto level = static_cast<float>(1.0 / std::sqrt(energy));

    const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
    std::vector<EarPair> speakers;
    std::size_t start = std::min(onsetOf(front.left), onsetOf(front.right));
    const std::size_t frontStart = start;
    std::size_t end = 0;
    for (int channel = 0; channel < info.channels; ++channel) {
        const Speaker& speaker = info.speakers[static_cast<std::size_t>(channel)];
        speakers.push_back(speaker.lowFrequency
            ? EarPair()
            : head(speaker.azimuth, speaker.elevation));
        for (const std::vector<float>* ear : {&speakers.back().left, &speakers.back().right}) {
            if (!ear->empty()) {
                start = std::min(start, onsetOf(*ear));
                end = std::max(end, ear->size());
            }
        }
    }
    start -= std::min<std::size_t>(start, 8); // the rise before the onset
    responses->layout = layout;
    responses->sampleRate = sampleRate;
    responses->frames = static_cast<int>(end - start);
    responses->samples.assign(static_cast<std::size_t>(info.channels) * 2 * (end - start), 0.0F);
    for (int channel = 0; channel < info.channels; ++channel) {
        const EarPair& speaker = speakers[static_cast<std::size_t>(channel)];
        for (int side = 0; side < 2; ++side) {
            float* target = responses->ear(channel, side);
            const std::vector<float>& source = side == 0 ? speaker.left : speaker.right;
            if (source.empty()) {
                target[frontStart - start] = Minus3dB; // LFE: with the centre
                continue;
            }
            for (std::size_t frame = start; frame < source.size(); ++frame) {
                target[frame - start] = source[frame] * level;
            }
        }
    }
    return true;
}

} // namespace
