#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// What happens to a particle over its life: factors by the share of the life that is
// over (0 = birth, 1 = death), and a colour ramp. Kept as the text of a ParticleAge
// node:
//
//   scale=0:0.2,0.3:1,1:0;ramp=0:4:2:1,1:0.2:0:0
//
// Between two keys runs a monotone cubic (a Bézier that never leaves them), before the
// first and behind the last one it stays. A curve without keys is 1 throughout.
struct LifeCurves {
    enum Track : std::uint8_t { Scale, Opacity, Spin, Drag, Temperature };
    static constexpr std::size_t TrackCount = 5;
    static constexpr std::size_t MostKeys = 32;
    static constexpr float Highest = 100.0F; // of a value

    struct Key {
        float at = 0.0F;
        float value = 1.0F;
        bool operator==(const Key& o) const { return at == o.at && value == o.value; }
    };
    struct Stop {
        float at = 0.0F;
        std::array<float, 3> color{1.0F, 1.0F, 1.0F}; // linear, above 1 as well
        bool operator==(const Stop& o) const { return at == o.at && color == o.color; }
    };
    std::array<std::vector<Key>, TrackCount> tracks; // by place, no two at one
    std::vector<Stop> ramp;

    // What cannot be read is left out; keys come sorted and within their bounds.
    static LifeCurves parse(const std::string& text);
    std::string text() const;

    float valueAt(Track track, float at) const;
    std::array<float, 3> colorAt(float at) const;
    // 1 everywhere: as if it were not there.
    bool isNeutral(Track track) const;
    // The place of the new or moved key. Keys keep apart.
    std::size_t setKey(Track track, float at, float value);

    // Linear Rec. 709 of a black body, its brightest channel 1.
    static std::array<float, 3> blackBody(float kelvin);
};
