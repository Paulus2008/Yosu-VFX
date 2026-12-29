#pragma once

#include "ImagePyramid.h"

#include <vector>

// One measured motion vector of the grid: from (x, y) in the earlier
// picture to (x + dx, y + dy) in the later one, pixel-index coordinates of
// level 0. `weight` (0..1) combines the analysis mask and how well the
// window is textured; `error` is the forward-backward distance in px.
struct FlowVector {
    float x = 0.0F;
    float y = 0.0F;
    float dx = 0.0F;
    float dy = 0.0F;
    float weight = 0.0F;
    float error = 0.0F;
};

struct FlowSettings {
    int gridSpacing = 16;  // px between grid points (level 0)
    int windowRadius = 7;  // half size of the matching window, px
    int iterations = 12;   // Gauss-Newton steps per level
    float epsilon = 0.01F; // px: stop when the update gets smaller
    // Smallest eigenvalue of the window's structure tensor (per pixel of the
    // window) below which a window is too flat to match.
    float minimumTexture = 2e-5F;
    // Forward-backward check: a vector whose backward match misses the start
    // by more than this (px) is dropped. <= 0 disables the check.
    float maximumRoundTrip = 0.75F;
};

// Dense, area-wide flow: a regular grid over the whole picture, each point
// matched with pyramidal Lucas-Kanade (coarse to fine, subpixel, mean
// brightness removed per window so exposure changes do not bias it) and
// verified by matching back. `weights` (size width * height of level 0, may
// be empty) excludes or down-weights areas (analysis region and mask): grid
// points with weight 0 are not measured. Runs on the worker's threads.
std::vector<FlowVector> measureFlow(const ImagePyramid& previous, const ImagePyramid& current,
                                    const std::vector<float>& weights,
                                    const FlowSettings& settings, int* attempted = nullptr);

// One point tracked from `from` into `to` (pyramidal Lucas-Kanade, the
// kernel of measureFlow) and, if `settings.maximumRoundTrip` > 0, matched
// back (forward-backward check). Used by the feature tracker of the Camera
// Tracker (3D), which follows individual corners instead of a grid.
struct PointMatch {
    bool ok = false;
    float x = 0.0F;      // position in `to`, pixel-index coordinates of level 0
    float y = 0.0F;
    float roundTrip = 0.0F; // forward-backward distance, px
    float texture = 0.0F;   // smallest structure-tensor eigenvalue per pixel
};
PointMatch trackPoint(const ImagePyramid& from, const ImagePyramid& to, float x, float y,
                      float guessX, float guessY, const FlowSettings& settings,
                      std::vector<float>& scratch);
