#include "SoundStage.h"

namespace Synthesis {

void Ring::echo(double seconds, double back, double wet) {
    const auto shift = static_cast<std::size_t>(std::llround(seconds * Rate));
    const std::vector<float> dryLeft = left;
    const std::vector<float> dryRight = right;
    double gain = wet;
    for (std::size_t tap = 1; tap <= 6; ++tap, gain *= back) {
        const std::size_t late = tap * shift;
        for (std::size_t i = loops_ ? 0 : std::min(late, frames()); i < frames(); ++i) {
            const std::size_t from = (i + frames() - late % frames()) % frames();
            left[i] += static_cast<float>(gain * static_cast<double>((tap % 2 ? dryRight : dryLeft)[from]));
            right[i] += static_cast<float>(gain * static_cast<double>((tap % 2 ? dryLeft : dryRight)[from]));
        }
    }
}

void Ring::reverb(double seconds, double wet) {
    constexpr std::array<std::size_t, 8> Lengths{1499, 1889, 2381, 2999, 3547, 4127, 4801, 5387};
    std::array<std::vector<double>, 8> lines;
    std::array<std::size_t, 8> place{};
    std::array<double, 8> dull{};
    std::array<double, 8> gain{};
    for (std::size_t i = 0; i < 8; ++i) {
        lines[i].assign(Lengths[i], 0.0);
        gain[i] = decay(static_cast<double>(Lengths[i]) * Step, seconds);
    }
    std::vector<float> wetLeft(frames());
    std::vector<float> wetRight(frames());
    // The first round fills it with what still rings from the end of the loop.
    for (int round = loops_ ? 0 : 1; round < 2; ++round) {
        for (std::size_t i = 0; i < frames(); ++i) {
            std::array<double, 8> out{};
            double sum = 0.0;
            for (std::size_t k = 0; k < 8; ++k) {
                dull[k] += 0.55 * (lines[k][place[k]] - dull[k]);
                out[k] = dull[k] * gain[k];
                sum += out[k];
            }
            for (std::size_t k = 0; k < 8; ++k) {
                lines[k][place[k]] = out[k] - 0.25 * sum + static_cast<double>(k % 2 ? right[i] : left[i]);
                place[k] = place[k] + 1 == Lengths[k] ? 0 : place[k] + 1;
            }
            wetLeft[i] = static_cast<float>(out[0] + out[2] + out[4] + out[6]);
            wetRight[i] = static_cast<float>(out[1] + out[3] + out[5] + out[7]);
        }
    }
    const auto share = static_cast<float>(0.35 * wet);
    for (std::size_t i = 0; i < frames(); ++i) {
        left[i] += share * wetLeft[i];
        right[i] += share * wetRight[i];
    }
}

void Ring::reverse() {
    std::reverse(left.begin(), left.end());
    std::reverse(right.begin(), right.end());
}

void Ring::add(const Ring& other) {
    for (std::size_t i = 0; i < frames(); ++i) {
        left[i] += other.left[i];
        right[i] += other.right[i];
    }
}

void Ring::scale(const std::function<double(double)>& gainAt) {
    for (std::size_t i = 0; i < frames(); ++i) {
        const auto gain = static_cast<float>(gainAt(static_cast<double>(i) / static_cast<double>(frames())));
        left[i] *= gain;
        right[i] *= gain;
    }
}

double Ring::power() const {
    double sum = 0.0;
    for (std::size_t i = 0; i < frames(); ++i) {
        sum += static_cast<double>(left[i]) * static_cast<double>(left[i]) + static_cast<double>(right[i]) * static_cast<double>(right[i]);
    }
    return std::sqrt(sum / (2.0 * static_cast<double>(frames())));
}

double Ring::peak() const {
    float most = 1e-9F;
    for (std::size_t i = 0; i < frames(); ++i) {
        most = std::max({most, std::abs(left[i]), std::abs(right[i])});
    }
    return static_cast<double>(most);
}

void Stage::filter(Pass pass, const std::function<double(double)>& hz, double q) {
    for (std::vector<float>* side : {&left, &right}) {
        Sweep sweep;
        for (int round = loops() ? 0 : 1; round < 2; ++round) {
            for (std::size_t i = 0; i < frames(); ++i) {
                sweep.step(static_cast<double>((*side)[i]), hz(static_cast<double>(i) * Step), q);
                if (round == 1) {
                    (*side)[i] = static_cast<float>(pass == Pass::Low ? sweep.low() : pass == Pass::Band ? sweep.band() : sweep.high());
                }
            }
        }
    }
}

void Stage::drive(double amount) {
    const double gain = amount / peak();
    for (std::vector<float>* side : {&left, &right}) {
        for (float& value : *side) {
            value = static_cast<float>(std::tanh(gain * static_cast<double>(value)));
        }
    }
}

} // namespace Synthesis
