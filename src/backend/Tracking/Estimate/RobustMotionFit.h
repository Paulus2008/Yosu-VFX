#pragma once

#include "backend/Tracking/Model/MotionMatrix.h"

#include <cstdint>
#include <optional>
#include <vector>

// A point in the earlier picture, where it is in the later one, and how
// much it counts. Any consistent unit (the estimator uses motion space).
struct Correspondence {
    double x0 = 0.0;
    double y0 = 0.0;
    double x1 = 0.0;
    double y1 = 0.0;
    double weight = 1.0;
};

struct RobustFitSettings {
    MotionModel model = MotionModel::TRS;
    // Inlier distance in the correspondences' unit.
    double threshold = 0.003;
    int iterations = 300;
    // Huber constant of the M-estimation, as a share of the threshold.
    double huber = 0.5;
    int refinements = 6;
    std::uint32_t seed = 0x9E3779B9U; // deterministic: same input, same result
};

struct RobustFitResult {
    bool ok = false;
    MotionMatrix motion;
    int inliers = 0;
    double inlierWeight = 0.0; // weighted share of the inliers, 0..1
    double rms = 0.0;          // residual of the inliers, unit of the input
    std::vector<char> inlierMask;
};

// The dominant motion of all correspondences: RANSAC on minimal samples of
// the model (the largest weighted consensus wins, so moving foreground
// objects and mismatches drop out), then iteratively reweighted least
// squares with Huber weights on the consensus set (robust M-estimation).
// Translation, TRS (similarity), affine and perspective (normalised DLT).
RobustFitResult fitMotion(const std::vector<Correspondence>& points,
                          const RobustFitSettings& settings);

// Weighted least squares of one model on all points (no outlier handling).
std::optional<MotionMatrix> solveMotion(const std::vector<Correspondence>& points,
                                        MotionModel model);

// Distance between the mapped earlier point and the later one.
double residual(const MotionMatrix& motion, const Correspondence& point);
