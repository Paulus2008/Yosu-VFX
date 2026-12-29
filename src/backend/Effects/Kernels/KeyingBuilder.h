#pragma once

#include "backend/Effects/Stack/EffectChain.h"
#include "backend/Effects/Stack/PlateRequest.h"

#include <QSize>

#include <optional>

// Keying steps that take more than one pass (EffectChain.h, kernels 36..52).
// Every function replaces the current picture by its result and leaves the
// hold stack as it found it; false = nothing usable was added.
namespace KeyingBuilder {

// Screen colour of all keying nodes.
enum class Screen : int { Green = 0, Blue = 1, Red = 2 };

struct PlateSettings {
    Screen screen = Screen::Green;
    float threshold = 0.4F; // screen share from which a pixel is screen
    float softness = 0.2F;
    float erode = 4.0F;      // px taken off the screen area: no fringes
    float blur = 0.0F;       // px
    float grain = 0.0F;      // noise of the screen on the filled area
    // Neighbouring frames first (EffectChain::appendPlate).
    struct Temporal {
        PlateRequest request;
        std::int64_t frame = 0;
        MediaFit fit = MediaFit::Fit;
    };
    std::optional<Temporal> temporal;
};
// The screen without the foreground: screen pixels stay, the rest comes from
// neighbouring frames that show it, and what none of them shows is filled
// from around it (push-pull pyramid). `size`: the picture (empty = unknown).
bool appendCleanPlate(EffectChain* chain, const PlateSettings& settings, const QSize& size);

// Colours of pixels with an alpha from `solid` on pushed outward up to
// about `radius` px; alpha stays.
bool appendEdgeExtend(EffectChain* chain, float solid, float radius, float amount);

struct RefineSettings {
    float radius = 12.0F;  // px of the window
    float detail = 0.03F;  // colour contrast that counts as an edge
    float strength = 1.0F;
    float band = 16.0F;    // px of the unknown band of the trimap; 0 = none
};
// Guided filter: the alpha of the current picture follows its RGB edges.
bool appendRefine(EffectChain* chain, const RefineSettings& settings);

// Pyramid levels that carry a colour `radius` px far.
int levelsFor(float radius);

} // namespace KeyingBuilder
