#pragma once

#include "VideoSignal.h"

#include <QImage>

#include <array>
#include <cstdint>
#include <vector>

// The vertical scale of the scopes. Values are never clamped before they are
// measured: what is beyond a scale is counted at its edge and as clipped.
enum class ScopeScale {
    Code,   // the signal itself, 0..100 % (IRE), a margin on both sides
    Pq,     // 0..10,000 nits, spaced as ST.2084
    Hlg,    // 0..1000 nits, spaced as HLG
    AcesCct // scene-linear light up to 65,504, spaced as ACEScct
};

// All a measurement needs to know: what the pixels are and how they are counted.
// The push constants of scopes.comp are made of it.
struct ScopeSetup {
    ScopeScale scale = ScopeScale::Code;
    VideoSignal signal;

    // The scale at 0 and at 1 of a scope.
    float lowest() const;
    float highest() const;
    // Where a code value of the signal lies on the scale, 0..1 (may be beyond), and
    // where an amount of light does.
    float place(float code) const;
    float placeOfLight(float light) const;

    bool operator==(const ScopeSetup& o) const { return scale == o.scale && signal == o.signal; }
    bool operator!=(const ScopeSetup& o) const { return !(*this == o); }
};

// Measurements of one picture: waveform (luma per column), RGB parade (each channel
// per column), histogram, vectorscope (Cb, Cr) and CIE 1931 chromaticity. Measured on
// the GPU (VulkanScopeMeter) or, the same math, on the CPU.
struct VideoScopes {
    static constexpr int Levels = 256;
    static constexpr int MaximumColumns = 512;
    static constexpr int Plane = 256; // edge of the vectorscope and the CIE diagram
    static constexpr int Luma = 3;    // beside R, G, B
    static constexpr int Channels = 4;
    // The part of the CIE diagram: x and y from 0.
    static constexpr float CieWidth = 0.8F;
    static constexpr float CieHeight = 0.9F;

    // The raw counts, as the shader writes them.
    struct Layout {
        static constexpr std::size_t Pixels = 0;
        static constexpr std::size_t Low = 1;                 // per channel: at or below 0
        static constexpr std::size_t High = Low + Channels;   // per channel: at or above the end
        static constexpr std::size_t Counts = High + Channels; // channel, column, level
        static constexpr std::size_t vector(int columns) { return Counts + static_cast<std::size_t>(Channels) * columns * Levels; }
        static constexpr std::size_t chroma(int columns) { return vector(columns) + Plane * Plane; }
        static constexpr std::size_t size(int columns) { return chroma(columns) + Plane * Plane; }
    };

    ScopeSetup setup;
    int columns = 0;
    std::vector<std::uint32_t> data;
    std::array<std::array<std::uint32_t, Levels>, Channels> histogram{};

    // Takes the counts and sums up the histogram.
    static VideoScopes of(const ScopeSetup& setup, int columns, std::vector<std::uint32_t> data);
    static VideoScopes measure(const QImage& picture, const ScopeSetup& setup = {}, int maxColumns = MaximumColumns);

    bool isEmpty() const noexcept { return data.empty() || data[Layout::Pixels] == 0; }
    std::uint32_t pixels() const { return data.empty() ? 0 : data[Layout::Pixels]; }
    // Counts of a column, by level from the bottom.
    const std::uint32_t* column(int channel, int index) const {
        return data.data() + Layout::Counts + (static_cast<std::size_t>(channel) * columns + index) * Levels;
    }
    const std::uint32_t* vectorscope() const { return data.data() + Layout::vector(columns); }
    const std::uint32_t* chromaticity() const { return data.data() + Layout::chroma(columns); }
    // Share of the pixels (0..1) at or beyond the ends of the signal.
    float clippedLow(int channel) const { return share(Layout::Low + static_cast<std::size_t>(channel)); }
    float clippedHigh(int channel) const { return share(Layout::High + static_cast<std::size_t>(channel)); }

private:
    float share(std::size_t at) const { return isEmpty() ? 0.0F : static_cast<float>(data[at]) / static_cast<float>(data[Layout::Pixels]); }
};
