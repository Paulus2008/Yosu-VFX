#pragma once

#include "App/Viewer/MaskOverlay.h"
#include "App/Viewer/ViewerOverlay.h"
#include "backend/Tracking/Estimate/GlobalMotionEstimator.h"
#include "backend/Tracking/Model/MotionMatrix.h"

#include <memory>
#include <optional>
#include <vector>

// Viewer overlay of a selected Camera Tracker (2D) node:
//   - the analysis region with the handles of a rectangle mask (the
//     tracker's values 0..4 have the rectangle's layout; edits go through
//     the same handler, keyframes included);
//   - the tracked frame: the region of the reference frame carried along by
//     the measured motion up to the current frame (where the picture content
//     of the reference went), violet; dashed where the frame's confidence is
//     low;
//   - the measured vector field of the current frame (if the last analysis
//     of this node measured it): inliers green, outliers red, scaled up so
//     sub-pixel motion is visible.
class TrackerOverlay final : public ViewerOverlay {
public:
    TrackerOverlay(std::vector<float> values);

    MaskOverlay& region() noexcept { return region_; }
    void setValues(std::vector<float> values) { region_.setValues(std::move(values)); }
    // Reference -> current frame (motion space), none = not analysed.
    void setTrackedFrame(std::optional<MotionMatrix> motion, float confidence);
    void setVectors(std::vector<PreviewVector> vectors);

    void paint(QPainter& painter, const ViewerMapping& mapping) const override;
    bool press(const QPointF& point, const ViewerMapping& mapping,
               Qt::KeyboardModifiers modifiers) override;
    void move(const QPointF& point, const ViewerMapping& mapping,
              Qt::KeyboardModifiers modifiers) override;
    void release(const QPointF& point, const ViewerMapping& mapping) override;
    Qt::CursorShape cursorAt(const QPointF& point, const ViewerMapping& mapping) const override;

    // Corners of the tracked frame in picture pixels (tests); empty if none
    // or behind the projection centre.
    std::vector<QPointF> trackedCorners(const QSize& picture) const;
    // Vectors are drawn this many times longer than measured.
    static constexpr double VectorScale = 4.0;

private:
    MaskOverlay region_;
    std::optional<MotionMatrix> motion_;
    float confidence_ = 1.0F;
    std::vector<PreviewVector> vectors_;
};
