#include "LifeCurves.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace {

constexpr float Apart = 1e-3F; // two keys
constexpr const char* Names[LifeCurves::TrackCount] = {"scale", "opacity", "spin", "drag", "temperature"};

// Independent of the language of the system.
bool numberOf(std::string_view text, float* out) {
    double value = 0.0;
    const auto [end, failure] = std::from_chars(text.data(), text.data() + text.size(), value);
    *out = static_cast<float>(value);
    return failure == std::errc() && end == text.data() + text.size() && std::isfinite(*out);
}
void append(std::string* out, float value) {
    char buffer[32];
    const auto [end, failure] = std::to_chars(buffer, buffer + sizeof buffer, value);
    out->append(buffer, failure == std::errc() ? static_cast<std::size_t>(end - buffer) : 0);
}

template <typename Use>
void split(std::string_view text, char separator, Use use) {
    while (!text.empty()) {
        const std::size_t end = std::min(text.find(separator), text.size());
        use(text.substr(0, end));
        text.remove_prefix(std::min(end + 1, text.size()));
    }
}

template <typename Entry>
void tidy(std::vector<Entry>* entries) {
    std::stable_sort(entries->begin(), entries->end(), [](const Entry& a, const Entry& b) { return a.at < b.at; });
    entries->erase(std::unique(entries->begin(), entries->end(), [](const Entry& a, const Entry& b) { return b.at - a.at < Apart * 0.5F; }), entries->end());
    if (entries->size() > LifeCurves::MostKeys) {
        entries->resize(LifeCurves::MostKeys);
    }
}

// The slope at key `i` that keeps the curve between its neighbours (Fritsch, Carlson).
float slopeAt(const std::vector<LifeCurves::Key>& keys, std::size_t i) {
    const auto secant = [&keys](std::size_t k) { return (keys[k + 1].value - keys[k].value) / (keys[k + 1].at - keys[k].at); };
    if (i == 0 || i + 1 == keys.size()) {
        return 0.0F;
    }
    const float before = secant(i - 1);
    const float after = secant(i);
    return before * after <= 0.0F ? 0.0F : 2.0F * before * after / (before + after);
}

} // namespace

LifeCurves LifeCurves::parse(const std::string& text) {
    LifeCurves curves;
    split(text, ';', [&](std::string_view part) {
        const std::size_t equals = part.find('=');
        if (equals == std::string_view::npos) {
            return;
        }
        const std::string_view name = part.substr(0, equals);
        const auto known = std::find(std::begin(Names), std::end(Names), name);
        const bool ramp = name == "ramp";
        if (!ramp && known == std::end(Names)) {
            return;
        }
        split(part.substr(equals + 1), ',', [&](std::string_view entry) {
            float numbers[4];
            std::size_t count = 0;
            bool good = true;
            split(entry, ':', [&](std::string_view number) { good = good && count < 4 && numberOf(number, &numbers[count++]); });
            if (!good || count != (ramp ? 4U : 2U)) {
                return;
            }
            const float at = std::clamp(numbers[0], 0.0F, 1.0F);
            const auto bounded = [&numbers](std::size_t i) { return std::clamp(numbers[i], 0.0F, Highest); };
            if (ramp) {
                curves.ramp.push_back({at, {bounded(1), bounded(2), bounded(3)}});
            } else {
                const auto track = static_cast<std::size_t>(known - std::begin(Names));
                curves.tracks[track].push_back({at, track == Spin ? std::clamp(numbers[1], -Highest, Highest) : bounded(1)});
            }
        });
    });
    for (std::vector<Key>& keys : curves.tracks) {
        tidy(&keys);
    }
    tidy(&curves.ramp);
    return curves;
}

std::string LifeCurves::text() const {
    std::string out;
    const auto begin = [&out](const char* name) { out.append(out.empty() ? "" : ";").append(name).append("="); };
    for (std::size_t track = 0; track < TrackCount; ++track) {
        if (tracks[track].empty()) {
            continue;
        }
        begin(Names[track]);
        for (std::size_t i = 0; i < tracks[track].size(); ++i) {
            out.append(i == 0 ? "" : ",");
            append(&out, tracks[track][i].at);
            out.push_back(':');
            append(&out, tracks[track][i].value);
        }
    }
    if (!ramp.empty()) {
        begin("ramp");
        for (std::size_t i = 0; i < ramp.size(); ++i) {
            out.append(i == 0 ? "" : ",");
            append(&out, ramp[i].at);
            for (const float channel : ramp[i].color) {
                out.push_back(':');
                append(&out, channel);
            }
        }
    }
    return out;
}

float LifeCurves::valueAt(Track track, float at) const {
    const std::vector<Key>& keys = tracks[track];
    if (keys.empty()) {
        return 1.0F;
    }
    const auto next = std::upper_bound(keys.begin(), keys.end(), at, [](float t, const Key& key) { return t < key.at; });
    if (next == keys.begin() || next == keys.end()) {
        return next == keys.end() ? keys.back().value : keys.front().value;
    }
    const auto i = static_cast<std::size_t>(next - keys.begin()) - 1;
    const float width = keys[i + 1].at - keys[i].at;
    const float t = (at - keys[i].at) / width;
    const float rest = 1.0F - t;
    return keys[i].value * (1.0F + 2.0F * t) * rest * rest + slopeAt(keys, i) * width * t * rest * rest +
           keys[i + 1].value * t * t * (3.0F - 2.0F * t) - slopeAt(keys, i + 1) * width * t * t * rest;
}

std::array<float, 3> LifeCurves::colorAt(float at) const {
    if (ramp.empty()) {
        return {1.0F, 1.0F, 1.0F};
    }
    const auto next = std::upper_bound(ramp.begin(), ramp.end(), at, [](float t, const Stop& stop) { return t < stop.at; });
    if (next == ramp.begin() || next == ramp.end()) {
        return next == ramp.end() ? ramp.back().color : ramp.front().color;
    }
    const Stop& a = *(next - 1);
    const float t = (at - a.at) / (next->at - a.at);
    std::array<float, 3> color{};
    for (std::size_t c = 0; c < 3; ++c) {
        color[c] = a.color[c] + (next->color[c] - a.color[c]) * t;
    }
    return color;
}

bool LifeCurves::isNeutral(Track track) const {
    return std::all_of(tracks[track].begin(), tracks[track].end(), [](const Key& key) { return key.value == 1.0F; });
}

std::size_t LifeCurves::setKey(Track track, float at, float value) {
    std::vector<Key>& keys = tracks[track];
    const Key wanted{std::clamp(at, 0.0F, 1.0F), std::clamp(value, track == Spin ? -Highest : 0.0F, Highest)};
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if (std::abs(keys[i].at - wanted.at) < Apart) {
            keys[i].value = wanted.value;
            return i;
        }
    }
    if (keys.size() >= MostKeys) {
        return keys.size();
    }
    const auto place = std::upper_bound(keys.begin(), keys.end(), wanted.at, [](float t, const Key& key) { return t < key.at; });
    return static_cast<std::size_t>(keys.insert(place, wanted) - keys.begin());
}

// Kim et al., 1667 K to 25000 K; the volume shader has the same (Scene3D/march.glsl).
std::array<float, 3> LifeCurves::blackBody(float kelvin) {
    const double t = std::clamp(static_cast<double>(kelvin), 1000.0, 25000.0);
    const double x = t < 4000.0 ? -0.2661239e9 / (t * t * t) - 0.2343589e6 / (t * t) + 0.8776956e3 / t + 0.179910
                                : -3.0258469e9 / (t * t * t) + 2.1070379e6 / (t * t) + 0.2226347e3 / t + 0.240390;
    const double y = t < 2222.0   ? -1.1063814 * x * x * x - 1.34811020 * x * x + 2.18555832 * x - 0.20219683
                     : t < 4000.0 ? -0.9549476 * x * x * x - 1.37418593 * x * x + 2.09137015 * x - 0.16748867
                                  : 3.0817580 * x * x * x - 5.87338670 * x * x + 3.75112997 * x - 0.37001483;
    const double X = x / y;
    const double Z = (1.0 - x - y) / y;
    const double r = std::max(3.2404542 * X - 1.5371385 - 0.4985314 * Z, 0.0);
    const double g = std::max(-0.9692660 * X + 1.8760108 + 0.0415560 * Z, 0.0);
    const double b = std::max(0.0556434 * X - 0.2040259 + 1.0572252 * Z, 0.0);
    const double most = std::max({r, g, b});
    return {static_cast<float>(r / most), static_cast<float>(g / most), static_cast<float>(b / most)};
}
