#include "LoudnessNormalizer.h"

#include <QObject>

#include <algorithm>
#include <cmath>

namespace {

constexpr int MaximumPasses = 7;
constexpr float NoCeiling = 1e4F; // the limiter is there, with its filter, and has nothing to do

float linear(float decibels) {
    return std::pow(10.0F, decibels / 20.0F);
}

} // namespace

const std::vector<LoudnessTarget>& loudnessTargets() {
    static const std::vector<LoudnessTarget> targets{
        {-24.0F, QT_TRANSLATE_NOOP("QObject", "-24 LUFS (cinema / broadcast)")},
        {-16.0F, QT_TRANSLATE_NOOP("QObject", "-16 LUFS (web / stereo)")},
        {-14.0F, QT_TRANSLATE_NOOP("QObject", "-14 LUFS (streaming)")}};
    return targets;
}

void LoudnessNormalizer::prepare(AudioMixPlan& plan) {
    const float ceiling = linear(CeilingDbtp);
    plan.limiterCeiling = plan.limiterCeiling > 0.0F ? std::min(plan.limiterCeiling, ceiling) : ceiling;
    if (plan.sendsToRoom() && !plan.room) {
        plan.room =
            std::make_shared<const RoomFilters>(makeRoomResponse(plan.roomSettings, plan.layout, plan.sampleRate));
    }
}

std::optional<Loudness> LoudnessNormalizer::measure(AudioMixPlan plan, SpeakerLayout output, OfflineMix::Form form, qint64 totalSamples,
                                                    const std::function<bool(double)>& progress, QString* error, float trim) {
    OfflineMix mix(std::move(plan), output, form);
    mix.setTrim(trim);
    if (!mix.checkSources(error)) {
        return std::nullopt;
    }
    std::vector<float> block(static_cast<std::size_t>(OfflineMix::BlockFrames) * static_cast<std::size_t>(mix.outputChannels()));
    for (qint64 sample = 0; sample < totalSamples; sample += OfflineMix::BlockFrames) {
        const auto frames = static_cast<int>(std::min<qint64>(OfflineMix::BlockFrames, totalSamples - sample));
        if (!progress(static_cast<double>(sample) / static_cast<double>(totalSamples))) {
            return std::nullopt;
        }
        if (!mix.render(sample, frames, block.data())) {
            *error = mix.error();
            return std::nullopt;
        }
    }
    return mix.loudness();
}

std::optional<float> LoudnessNormalizer::trimFor(const AudioMixPlan& plan, SpeakerLayout output, OfflineMix::Form form,
                                                 qint64 totalSamples, float targetLufs,
                                                 const std::function<bool(double)>& progress, QString* error) {
    double begun = 0.0; // each pass is half of what is left of the bar
    const auto pass = [&](float trimDb, bool limited) {
        AudioMixPlan measured = plan;
        measured.limiterCeiling = limited ? plan.limiterCeiling : NoCeiling;
        const double share = 0.5 * (1.0 - begun);
        const std::optional<Loudness> result = measure(std::move(measured), output, form, totalSamples,
                                                       [&](double done) { return progress(begun + share * done); }, error, linear(trimDb));
        begun += share;
        return result;
    };

    const std::optional<Loudness> raw = pass(0.0F, false);
    if (!raw) {
        return std::nullopt;
    }
    if (!Loudness::isValid(raw->integrated)) {
        return 1.0F;
    }
    float trim = std::clamp(targetLufs - raw->integrated, -MaximumTrimDb, MaximumTrimDb);
    // Below the ceiling the limiter passes everything as it is.
    if (raw->truePeak + trim < 20.0F * std::log10(plan.limiterCeiling) - 0.1F) {
        return linear(trim);
    }
    float bestTrim = trim;
    float bestError = MaximumTrimDb;
    float slope = 1.0F; // LU per dB of gain, less the more the limiter works
    float lastTrim = 0.0F;
    float lastLoudness = 0.0F;
    for (int number = 1; number < MaximumPasses; ++number) {
        const std::optional<Loudness> result = pass(trim, true);
        if (!result) {
            return std::nullopt;
        }
        const float missing = targetLufs - result->integrated;
        if (std::abs(missing) < bestError) {
            bestError = std::abs(missing);
            bestTrim = trim;
        }
        if (std::abs(missing) <= Tolerance) {
            break;
        }
        if (number > 1 && std::abs(trim - lastTrim) > 1e-3F) {
            slope = std::clamp((result->integrated - lastLoudness) / (trim - lastTrim), 0.1F, 1.0F);
        }
        lastTrim = trim;
        lastLoudness = result->integrated;
        trim = std::clamp(trim + missing / slope, -MaximumTrimDb, MaximumTrimDb);
    }
    return linear(bestTrim);
}
