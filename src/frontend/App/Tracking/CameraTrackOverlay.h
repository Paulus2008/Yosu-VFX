#pragma once

#include "App/Viewer/ViewerOverlay.h"
#include "backend/Tracking/Camera/CameraTrackData.h"

#include <QLineF>
#include <QPointF>
#include <QSize>
#include <QVector>
#include <QString>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

// Viewer overlay of a selected Camera Tracker (3D) node, drawn straight
// over the picture (no helper nodes in the graph):
//   - the tracked features of the current frame, coloured by their
//     reprojection error (green below half the outlier threshold, yellow
//     up to it, red above; grey where no camera is solved);
//   - trails: where each feature was in the frames before;
//   - error feedback: a line from the tracked to the reprojected position
//     (scaled up so sub-pixel errors are visible);
//   - the ground grid (Y = 0, 1 m), the origin and the world axes
//     (X red, Y green, Z blue, 1 m), projected with the solved camera;
//   - a status line: solved / gap (cut, dark, blurred, few features),
//     error, tracks, segment.
// A click picks the nearest feature (its id is used for the alignment:
// origin, axis, ground and scale points).
class CameraTrackOverlay final : public ViewerOverlay {
public:
    struct Options {
        bool features = true;
        bool trails = true;
        bool errors = true;
        bool reference = true; // ground grid, origin, axes
    };

    CameraTrackOverlay() = default;

    void setAnalysis(std::shared_ptr<const CameraTrackAnalysis> analysis, double threshold);
    void setFrame(std::int64_t frame) { frame_ = frame; }
    void setOptions(const Options& options) { options_ = options; }
    void setSelected(std::int32_t id) { selected_ = id; }
    // Called with the id of a clicked feature (-1: none near).
    void setPickHandler(std::function<void(std::int32_t)> handler) { pick_ = std::move(handler); }

    void paint(QPainter& painter, const ViewerMapping& mapping) const override;
    bool press(const QPointF& point, const ViewerMapping& mapping, Qt::KeyboardModifiers modifiers) override;
    void move(const QPointF&, const ViewerMapping&, Qt::KeyboardModifiers) override {}
    void release(const QPointF&, const ViewerMapping&) override {}
    Qt::CursorShape cursorAt(const QPointF& point, const ViewerMapping& mapping) const override;

    // Geometry for the tests: a feature / world point in picture pixels.
    QPointF featureInPicture(float x, float y, const QSize& picture) const;
    std::optional<QPointF> projectToPicture(const double world[3], const QSize& picture) const;
    // The feature nearest to `picturePoint` within `radius` picture px.
    std::int32_t featureAt(const QPointF& picturePoint, const QSize& picture, double radius) const;
    QString statusText() const;
    // Reprojection error (px of the analysis picture) of feature `id` at
    // the current frame; negative if unknown.
    double errorOf(std::int32_t id) const;

    // Tests: how often the frame's geometry was built (paint reuses it
    // until the analysis, frame, picture size, options, selection or
    // threshold change; pan and zoom only re-map it).
    int rebuilds() const noexcept { return rebuilds_; }

    static constexpr int TrailLength = 12;
    static constexpr double ErrorScale = 4.0;

private:
    enum Group { Good, Fair, Bad, Grey, GroupCount };
    // The frame's geometry in picture pixels, grouped by pen.
    struct Scene {
        const CameraTrackAnalysis* analysis = nullptr;
        std::int64_t frame = 0;
        QSize picture;
        Options options;
        std::int32_t selected = -1;
        double threshold = 0.0;
        QVector<QLineF> grid;
        std::optional<QPointF> origin;
        QLineF axes[3];
        QVector<QLineF> trails;
        QVector<QLineF> errors[GroupCount];
        QVector<QPointF> features[GroupCount];
        std::optional<QPointF> selectedAt;
        int selectedGroup = Grey;
    };
    void rebuild(const QSize& picture) const;

    mutable Scene scene_;
    mutable int rebuilds_ = 0;
    std::shared_ptr<const CameraTrackAnalysis> analysis_;
    double threshold_ = 2.0;
    std::int64_t frame_ = 0;
    Options options_;
    std::int32_t selected_ = -1;
    std::function<void(std::int32_t)> pick_;
};
