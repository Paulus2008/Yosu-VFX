#pragma once

#include "backend/Effects/Stack/EffectChain.h"
#include "backend/Geometry/PictureWindow.h"

#include <QRect>
#include <QRectF>
#include <QSize>

#include <array>

// The raster the stages of a layer run on, and where it lies.
struct LayerWindow {
    QSize raster;
    QRect picture;   // all pixels of the file, in the raster
    // What the coordinates of the effects refer to: the format of the picture,
    // or picture and canvas with effects on the canvas. Smaller than the raster
    // where the file or an effect keeps overscan.
    QRect format;
    QRectF onCanvas; // the raster before the clip's transform
    // Raster pixels across per raster pixel down, for equal lengths on the
    // canvas (1 = square, 0.5 = 2:1 anamorphic).
    double squeeze = 1.0;
};

// How a layer lies on the canvas: fitted, cut, placed, and joined with what
// lies below it. Plain numbers of one frame (ClipLook::pictureAt() and
// TimelineComposer).
struct LayerLook {
    // M_fit (PictureWindow::onCanvas).
    MediaFit fit = MediaFit::Fit;
    double pixelAspect = 1.0;
    double unit = 1.0; // canvas pixels per pixel of the picture (Original)
    // Of the file beyond its format (PictureShape::marginShares()).
    std::array<float, 4> margins{};
    // The raster reaches this share of the format beyond each of its sides, for
    // effects that move pixels out of it and back (EffectStack::overscan()).
    float overscan = 0.0F;
    // M_clip^-1: canvas position -> position it shows, both in canvas heights
    // from the middle (row major, homogeneous).
    std::array<double, 9> sampling{1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0};
    // Cut off on each side, as a share of the picture, and the width of the
    // soft edge as a share of its height.
    std::array<float, 4> crop{}; // left, right, top, bottom
    float softness = 0.0F;
    float opacity = 1.0F;
    MergeMode blend = MergeMode::Over;
    // What the crop needs of the LayerWindow: the format of the picture in its
    // raster, as shares of that (x, y, width, height), and its squeeze.
    std::array<float, 4> picture{0.0F, 0.0F, 1.0F, 1.0F};
    float squeeze = 1.0F;

    bool isPlaced() const noexcept { return sampling != LayerLook().sampling; }
    bool isMasked() const noexcept {
        return crop != std::array<float, 4>{} || softness > 0.0F || opacity != 1.0F;
    }
    // A picture that is fitted as every viewer and encoder does it.
    bool isNeutral() const noexcept {
        return !isPlaced() && !isMasked() && blend == MergeMode::Over && fit == MediaFit::Fit && pixelAspect == 1.0 &&
               margins == std::array<float, 4>{} && overscan == 0.0F;
    }
    // Nothing of it reaches the canvas, and what lies below stays as it is:
    // clear, cut away or outside. Such a layer is left out: no decoder, no
    // pass. `picture`: the shape of the whole file; unknown: only clear and
    // cut away count.
    bool isHidden(const PictureShape& shape, const QSize& canvas) const;

    // The raster for a picture of `source` pixels (the whole file): its own, or
    // with effects on the canvas one that covers picture and canvas, no coarser
    // than either; grown by the overscan.
    LayerWindow window(const QSize& source, const QSize& canvas, bool effectsOnCanvas) const;
    // The format of a file of `source` pixels.
    QRect formatIn(const QSize& source) const noexcept;
    // M_clip * M_fit: a pixel position of the raster -> canvas pixels.
    Matrix2D toCanvas(const LayerWindow& window, const QSize& canvas) const noexcept;

    // The LayerMask pass for the crop and the opacity (none without them).
    void appendMask(EffectChain* chain) const;
    // The one resampling from the raster to the canvas.
    PictureSampling samplingOf(const LayerWindow& window, const QSize& canvas) const;

    bool operator==(const LayerLook& other) const noexcept {
        return fit == other.fit && pixelAspect == other.pixelAspect && unit == other.unit && margins == other.margins &&
               overscan == other.overscan && crop == other.crop &&
               softness == other.softness && opacity == other.opacity && sampling == other.sampling &&
               blend == other.blend && picture == other.picture && squeeze == other.squeeze;
    }
    bool operator!=(const LayerLook& other) const noexcept { return !(*this == other); }
};
