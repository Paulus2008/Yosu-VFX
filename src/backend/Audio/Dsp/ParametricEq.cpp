#include "ParametricEq.h"

#include <algorithm>
#include <cmath>

std::array<float, 2> EqSettings::range(int band) noexcept {
    return band == LowCut    ? std::array<float, 2>{20.0F, 500.0F}
           : band == HighCut ? std::array<float, 2>{1000.0F, 22000.0F}
                             : std::array<float, 2>{20.0F, 20000.0F};
}

EqSettings EqSettings::clamped() const noexcept {
    EqSettings result = *this;
    for (int index = 0; index < Bands; ++index) {
        EqBand& band = result.bands[static_cast<std::size_t>(index)];
        const std::array<float, 2> limits = range(index);
        band.hz = std::clamp(band.hz, limits[0], limits[1]);
        band.gainDb = std::clamp(band.gainDb, -MaximumGainDb, MaximumGainDb);
        band.q = std::clamp(band.q, MinimumQ, MaximumQ);
        band.slope = band.slope >= 48 ? 48 : band.slope >= 24 ? 24 : 12;
    }
    return result;
}

EqCurve EqCurve::of(const EqSettings& settings, int sampleRate) noexcept {
    EqCurve curve;
    const auto put = [&curve](int section, const Biquad& filter) {
        curve.sections[static_cast<std::size_t>(section)] = filter;
        curve.active = static_cast<std::uint16_t>(curve.active | 1U << section);
    };
    for (int index = 0; index < EqSettings::Bands; ++index) {
        const EqBand& band = settings.bands[static_cast<std::size_t>(index)];
        if (!band.on) {
            continue;
        }
        if (EqSettings::isCut(index)) {
            const int count = band.slope / 12;
            const int first = index == EqSettings::LowCut ? 0 : Sections - CutSections;
            for (int section = 0; section < count; ++section) {
                const double q = butterworthQ(section, count);
                put(first + section, index == EqSettings::LowCut ? Biquad::highPass(band.hz, q, sampleRate)
                                                                 : Biquad::lowPass(band.hz, q, sampleRate));
            }
        } else if (band.gainDb != 0.0F) {
            put(CutSections + index - 1,
                band.shape == EqBand::Shape::LowShelf    ? Biquad::lowShelf(band.hz, band.q, band.gainDb, sampleRate)
                : band.shape == EqBand::Shape::HighShelf ? Biquad::highShelf(band.hz, band.q, band.gainDb, sampleRate)
                                                         : Biquad::bell(band.hz, band.q, band.gainDb, sampleRate));
        }
    }
    return curve;
}

EqCurve EqCurve::audition(const EqSettings& settings, int band, int sampleRate) noexcept {
    const EqBand& chosen = settings.bands[static_cast<std::size_t>(band)];
    EqCurve curve;
    curve.sections[CutSections] =
        Biquad::bandPass(chosen.hz, EqSettings::isCut(band) ? 1.0 : std::max(0.7F, chosen.q), sampleRate);
    curve.active = 1U << CutSections;
    return curve;
}

double EqCurve::gainDb(double hz, int sampleRate) const noexcept {
    double power = 1.0;
    for (std::size_t section = 0; section < sections.size(); ++section) {
        if ((active >> section & 1U) != 0) {
            power *= sections[section].power(hz, sampleRate);
        }
    }
    return 10.0 * std::log10(std::max(power, 1e-30));
}

void EqFilter::reset(const EqCurve& curve) noexcept {
    state_ = {};
    goal_ = curve;
    ramped_ = RampFrames;
}

void EqFilter::run(const EqCurve& curve, const AudioBusView& bus, int from, int frames) noexcept {
    for (int channel = 0; channel < bus.channels; ++channel) {
        float* const samples = bus.channel(channel) + from;
        auto& states = state_[static_cast<std::size_t>(channel)];
        for (std::size_t section = 0; section < curve.sections.size(); ++section) {
            if ((curve.active >> section & 1U) == 0) {
                continue;
            }
            const Biquad filter = curve.sections[section];
            BiquadState state = states[section];
            for (int frame = 0; frame < frames; ++frame) {
                samples[frame] = static_cast<float>(state.step(filter, samples[frame]));
            }
            state.settle();
            states[section] = state;
        }
    }
}

void EqFilter::process(const EqCurve& curve, const AudioBusView& bus, int frames) noexcept {
    const auto between = [this] {
        EqCurve now = goal_;
        now.active = static_cast<std::uint16_t>(from_.active | goal_.active);
        // In steps, wherever a caller cuts its blocks.
        const double share = static_cast<double>(ramped_ / RampStep * RampStep) / RampFrames;
        const auto mix = [share](double a, double b) { return a + (b - a) * share; };
        for (std::size_t section = 0; section < now.sections.size(); ++section) {
            const Biquad& a = from_.sections[section];
            const Biquad& b = goal_.sections[section];
            now.sections[section] = {mix(a.b0, b.b0), mix(a.b1, b.b1), mix(a.b2, b.b2), mix(a.a1, b.a1), mix(a.a2, b.a2)};
        }
        return now;
    };
    if (!(curve == goal_)) {
        from_ = ramped_ < RampFrames ? between() : goal_;
        goal_ = curve;
        ramped_ = 0;
    }
    int done = 0;
    while (done < frames && ramped_ < RampFrames) {
        const int count = std::min(frames - done, RampStep - ramped_ % RampStep);
        run(between(), bus, done, count);
        done += count;
        ramped_ += count;
        if (ramped_ >= RampFrames) {
            // Sections that fell silent start from nothing the next time.
            for (auto& states : state_) {
                for (std::size_t section = 0; section < states.size(); ++section) {
                    if ((goal_.active >> section & 1U) == 0) {
                        states[section] = {};
                    }
                }
            }
        }
    }
    if (done < frames) {
        run(goal_, bus, done, frames - done);
    }
}
