#pragma once

#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QTransform>

struct Matrix2D;

// How a viewer shows its picture: fitted into the target with the picture's
// aspect ratio kept (letterbox, the integer math of the GPU display pass),
// then scaled by `zoom` around the target's centre and moved by `pan`.
// Pure geometry, shared by the Vulkan display pass, the CPU viewer and the
// on-screen handles, so a handle lands exactly on its picture pixel.
struct ViewerTransform {
    static constexpr double MinimumZoom = 0.1;
    static constexpr double MaximumZoom = 16.0;
    static constexpr double WheelStep = 1.25; // of one notch

    double zoom = 1.0; // 1 = fit
    QPointF pan;       // in logical (widget) pixels

    bool isFit() const { return zoom == 1.0 && pan.isNull(); }
    bool operator==(const ViewerTransform& other) const {
        return zoom == other.zoom && pan == other.pan;
    }
    bool operator!=(const ViewerTransform& other) const { return !(*this == other); }

    // The letterbox rectangle of `picture` in `target` at zoom 1: the
    // display pass's math (int truncation, centred).
    static QRect fitRect(const QSize& picture, const QSize& target);
};

// A ViewerTransform applied to one picture in one target, in both pixel
// spaces: `target` is the drawing area in device pixels (its origin in the
// widget at `origin` logical px), widget points are logical pixels.
class ViewerMapping final {
public:
    ViewerMapping() = default;
    ViewerMapping(const ViewerTransform& transform, const QSize& picture, const QSize& target,
                  double devicePixelRatio = 1.0, const QPointF& origin = {});

    // The same for a raster that lies in the shown picture (a clip that is
    // fitted, moved, turned on the canvas): `toPicture` takes its pixels there.
    // Positions are then those of the raster; deviceRect() stays the picture's.
    ViewerMapping ofRaster(const QSize& raster, const Matrix2D& toPicture) const;

    bool isValid() const { return !picture_.isEmpty() && !target_.isEmpty(); }
    const QSize& picture() const { return picture_; }
    // Where the shown picture is drawn, device pixels of the target.
    const QRectF& deviceRect() const { return deviceRect_; }
    // The same in widget (logical) coordinates.
    QRectF widgetRect() const;

    // Widget point (logical px) <-> picture pixel (0..width, 0..height).
    QPointF toPicture(const QPointF& widget) const;
    QPointF toWidget(const QPointF& picture) const;
    const QTransform& toWidget() const { return toWidget_; }
    // Widget point <-> normalised picture position (0..1, y down), the
    // coordinate system of the mask effects.
    QPointF toNormalized(const QPointF& widget) const;
    QPointF fromNormalized(const QPointF& normalized) const;
    // Widget pixels per picture pixel (their mean where they differ).
    double scale() const;

    // The transform `factor` times as large (within the zoom range) that keeps
    // the picture point under `anchor` (widget px) where it is.
    ViewerTransform zoomedAt(double factor, const QPointF& anchor) const;

private:
    ViewerTransform transform_;
    QSize picture_;
    QSize target_;
    double ratio_ = 1.0;
    QPointF origin_;
    QRectF deviceRect_;
    QTransform toWidget_;
    QTransform toPicture_;
};

