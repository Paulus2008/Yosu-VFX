#pragma once

#include <array>
#include <cstdint>
#include <vector>

// The waves of a sea as wind makes them: how high each one is and which way it goes
// (JONSWAP with the directions of Hasselmann, deep water, after Tessendorf). Three squares
// of different size, each with waves the others do not have, so nothing is seen to repeat.
// RenderCore/Liquid/OceanWaves adds them up at a time.
struct OceanSpectrum {
    static constexpr int Squares = 3;
    static constexpr double Period = 1024.0; // seconds: then it all begins again

    struct Square {
        float length = 0.0F; // metres of an edge
        float wave = 0.0F;   // 1 / m, the usual one of it: its flow dies away downwards as exp(wave y)
    };
    std::int32_t size = 0; // waves along an edge, a power of two
    std::array<Square, Squares> squares;
    // Four floats a wave, row by row, square by square: its amplitude, and that of the one
    // the other way, conjugated.
    std::vector<float> waves;
    float height = 0.0F; // significant: four standard deviations, metres
    float fastest = 0.0F; // m / s, about what water goes in the highest waves

    // `values`: OceanValues.
    static OceanSpectrum of(const std::vector<float>& values);
};
