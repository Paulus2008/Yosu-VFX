#pragma once

#include "ImagePyramid.h"
#include "backend/Tracking/Model/Corners.h"

#include <optional>
#include <vector>

// A picture of the planar tracker, prepared once: the pyramid and how visible
// each pixel is (0 = covered by the occluder mask, empty = all visible).
struct PlanarPicture {
    ImagePyramid pyramid;
    std::vector<float> visible;

    double aspect() const { return static_cast<double>(pyramid.level(0).width) / pyramid.level(0).height; }
};

// Where a surface went: motion space, and how sure that is (0..1: how well the
// pictures match there times how much of the surface takes part).
struct PlanarMatch {
    MotionMatrix motion;
    float confidence = 0.0F;
};

// The motion of the surface between `corners` of `from`, from points matched
// one by one (pyramidal Lucas-Kanade there and back) and the largest group of
// them that moves as one plane (RANSAC): what covers the surface and moves on
// its own drops out. Catches large movements. `guess` is where to search first.
std::optional<MotionMatrix> planarFlow(const PlanarPicture& from, const Corners& corners, const PlanarPicture& to,
                                       MotionModel model, const MotionMatrix& guess);

// The surface as it looks in one picture, matched as a whole: inverse
// compositional Gauss-Newton on the homography, coarse to fine, with robust
// weights (Tukey) against what covers it and a gain and offset for the light.
// Everything that depends on this picture only is computed once, so a template
// of the reference frame serves the whole clip. Precise, but needs a start
// within a few pixels (planarFlow).
class PlanarTemplate final {
public:
    PlanarTemplate(const PlanarPicture& picture, const Corners& corners, MotionModel model);

    // The motion into `picture`, starting from `start`. Nothing if the surface
    // has too little detail or cannot be followed there.
    std::optional<PlanarMatch> align(const PlanarPicture& picture, const MotionMatrix& start) const;

private:
    // The pixels of the surface on one level, one array per value (they are
    // read in this order by the inner loop).
    struct Level {
        int size = 0;
        std::vector<float> x; // template coordinates
        std::vector<float> y;
        std::vector<float> value;
        std::vector<float> weight;
        std::vector<float> slopes; // `parameters_` per pixel: value by parameter
    };

    std::vector<Level> levels_;
    MotionMatrix place_; // template coordinates (surface about -1..1) -> motion space
    int parameters_ = 8;
    MotionModel model_ = MotionModel::Perspective;
};
