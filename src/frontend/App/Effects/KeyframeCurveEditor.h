#pragma once

#include "FrameAxis.h"
#include "backend/Effects/Stack/EffectKeyframes.h"

#include <QWidget>

#include <functional>
#include <vector>

// Curve of one animated float over the clip, on the frame axis of the key
// time line below it (FrameAxis).
//
//   drag a key            move it in time and value (Shift: value only)
//   drag a tangent        its slope; Alt breaks the key (in and out apart)
//   double-click          add a key on the curve
//   right-click a key     interpolation, tangents, delete
//
// A segment without Bezier interpolation becomes one as soon as a tangent of
// its first key is set. Changes are reported as the whole new track.
class KeyframeCurveEditor final : public QWidget {
public:
    using ChangedHandler = std::function<void(const KeyframeTrack&)>;

    enum class Handle { None, Key, In, Out };
    struct Hit {
        Handle handle = Handle::None;
        std::size_t key = 0;
    };

    explicit KeyframeCurveEditor(QWidget* parent = nullptr);

    void setRange(std::int64_t firstFrame, std::int64_t frameCount);
    void setPlayhead(std::int64_t frame);
    // The curve and the limits of its parameter.
    void setTrack(const KeyframeTrack& track, float minimum, float maximum);
    const KeyframeTrack& track() const noexcept { return track_; }
    void setChangedHandler(ChangedHandler handler) { changedHandler_ = std::move(handler); }

    // The context-menu commands on key `index`.
    void setInterpolation(std::size_t index, KeyframeInterpolation interpolation);
    void setTangents(std::size_t index, KeyframeTangents tangents);
    void removeKey(std::size_t index);

    // Geometry (tests).
    QPointF handlePosition(const Hit& hit) const;
    Hit hitTest(const QPointF& point) const;

    QSize sizeHint() const override { return {400, 150}; }
    QSize minimumSizeHint() const override { return {120, 90}; }

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private:
    FrameAxis axis() const { return {first_, count_, static_cast<double>(width())}; }
    double y(double value) const;
    double valueAt(double y) const;
    void fitValues();
    void report(KeyframeTrack track);

    std::int64_t first_ = 0;
    std::int64_t count_ = 0;
    std::int64_t playhead_ = 0;
    KeyframeTrack track_;
    float minimum_ = 0.0F;
    float maximum_ = 1.0F;
    // Shown value range; stays while a drag runs.
    double low_ = 0.0;
    double high_ = 1.0;
    ChangedHandler changedHandler_;
    Hit grabbed_;
    KeyframeTrack pressTrack_;
};
