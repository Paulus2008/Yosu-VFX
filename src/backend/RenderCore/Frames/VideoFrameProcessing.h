#pragma once

#include "VideoFrameDescriptor.h"

#include "backend/Effects/Composition/FrameComposition.h"

#include <memory>
#include <tuple>
#include <vector>

// Per-frame processing attached to a VideoFrameDescriptor: the composition
// of the timeline frame the picture belongs to (clip effects, cross
// dissolve, timeline effects) and the second layer's picture. The upload
// worker converts both pictures and runs the composition as compute passes
// in the same submission, so effects always match the frame shown.
struct VideoFrameProcessing {
    FrameComposition composition;
    // The dissolve partner (composition.hasSecondary); converted like the
    // primary frame. Its own `processing` is ignored.
    std::shared_ptr<const VideoFrameDescriptor> secondary;
    // Pictures of the media nodes (Media Bin) by slot: of
    // composition.primaryMedia() and of the partner's chain; converted like
    // the frame (stage 0 included). Null or empty = transparent.
    std::vector<std::shared_ptr<const VideoFrameDescriptor>> primaryMedia;
    std::vector<std::shared_ptr<const VideoFrameDescriptor>> secondaryMedia;

    // The size `frame` is shown in: the canvas of its composition, else its
    // own in square pixels; the same at every viewer resolution
    // (previewScale), so overlays and tools keep their coordinates.
    static QSize shownSize(const VideoFrameDescriptor& frame) {
        if (!frame.processing || !frame.processing->composition.usesCanvas()) {
            return frame.shape().squareSize();
        }
        const QSize& canvas = frame.processing->composition.canvas;
        return canvas == frame.outputSize() ? frame.pictureSize() : canvas * frame.previewScale;
    }

    // What the coordinates of the clip's effects refer to (LayerWindow::format),
    // at the resolution of the original, and where its pixels are in the shown
    // picture.
    struct ClipRaster {
        QSize size;
        Matrix2D toShown;

        bool operator==(const ClipRaster& other) const noexcept { return size == other.size && toShown == other.toShown; }
        bool operator!=(const ClipRaster& other) const noexcept { return !(*this == other); }
    };
    static ClipRaster clipRaster(const VideoFrameDescriptor& frame) {
        const QSize picture = frame.pictureSize();
        const QSize shown = shownSize(frame);
        if (!frame.processing || !frame.processing->composition.usesCanvas()) {
            return {picture, {static_cast<double>(shown.width()) / std::max(1, picture.width()), 0.0, 0.0, 0.0,
                              static_cast<double>(shown.height()) / std::max(1, picture.height()), 0.0}};
        }
        const FrameComposition& composition = frame.processing->composition;
        const QSize source = frame.outputSize();
        const LayerWindow window = composition.primary.look.window(source, composition.canvas, composition.effectsOnCanvas);
        const double full = static_cast<double>(picture.height()) / std::max(1, source.height());
        const QSize size = window.format.size() == source ? picture
                                                          : QSize(static_cast<int>(std::lround(window.format.width() * full)),
                                                                  static_cast<int>(std::lround(window.format.height() * full)));
        Matrix2D m = composition.primary.look.toCanvas(window, composition.canvas);
        std::tie(m.tx, m.ty) = m.map(window.format.x(), window.format.y());
        const double x = static_cast<double>(window.format.width()) / std::max(1, size.width());
        const double y = static_cast<double>(window.format.height()) / std::max(1, size.height());
        const double across = static_cast<double>(shown.width()) / composition.canvas.width();
        const double down = static_cast<double>(shown.height()) / composition.canvas.height();
        return {size, {m.a * x * across, m.b * y * across, m.tx * across, m.c * x * down, m.d * y * down, m.ty * down}};
    }

    // A copy of `frame` carrying `processing` (planes are shared, not copied).
    static std::shared_ptr<const VideoFrameDescriptor> attach(
        const VideoFrameDescriptor& frame, std::shared_ptr<const VideoFrameProcessing> processing) {
        auto copy = std::make_shared<VideoFrameDescriptor>(frame);
        copy->processing = std::move(processing);
        return copy;
    }
};
