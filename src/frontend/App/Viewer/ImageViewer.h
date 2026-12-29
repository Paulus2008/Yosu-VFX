#pragma once

#include "backend/ImageRendering/ChannelView.h"
#include "backend/ImageRendering/ViewerTransform.h"
#include "backend/RenderCore/Display/VulkanScopeMeter.h"
#include "backend/RenderCore/Frames/VideoFrameProcessing.h"

#include <QImage>
#include <QPixmap>
#include <QString>
#include <QWidget>

#include <array>
#include <functional>
#include <memory>
#include <optional>

class QPainter;
class QRect;
class QKeyEvent;
class QMouseEvent;
class QResizeEvent;
class QWheelEvent;
class ViewerOverlay;
class VulkanVideoViewer;
struct VideoFrameDescriptor;

class ImageViewer final : public QWidget {
public:
    explicit ImageViewer(QWidget* parent = nullptr);

    void setImage(QImage image);
    bool setVideoFrame(std::shared_ptr<const VideoFrameDescriptor> frame,
                       QString* notice = nullptr);
    // Nothing it was given is still being rendered.
    bool isUpToDate() const;
    // Two pictures side by side with a text above each and one between them
    // (trim viewer). setVideoFrame() and setImage() end it.
    struct SplitView {
        std::array<std::shared_ptr<const VideoFrameDescriptor>, 2> frames; // null = empty half
        std::array<QString, 2> captions;
        QString centre;
    };
    void setSplitView(SplitView split);
    bool showsSplitView() const noexcept { return split_.has_value(); }
    // The driver is back after a crash: the next picture is shown by the GPU again.
    void renewDevice();
    void setStatusHandler(std::function<void(const QString&)> handler);
    // Applied to video frames this viewer has to render on the CPU (formats
    // without a GPU path, Vulkan fallback). The Vulkan path applies the same
    // transform itself through the display LUT.
    void setCpuFrameTransform(std::function<QImage(const QImage&)> transform);
    void setLoading(bool loading);
    // Display-only channel view for both paths (GPU shader, CPU image).
    void setChannelView(const ChannelView& view);
    ChannelView channelView() const;
    // The picture this viewer shows (output / display transform applied,
    // channel view not), at most `maxWidth` px wide; null when empty.
    QImage snapshot(int maxWidth) const;
    // The scopes of it: a new measurement, an empty one without a picture, or nothing
    // new. Never waits (GPU); a picture on the CPU knows its output only.
    std::optional<VideoScopes> measureScopes(const ScopeRequest& request);
    QSize sizeHint() const override;

    // A short text on a dark plate in the middle of the picture, for a
    // picture that is still missing something; empty = none. Both paths.
    void setNotice(const QString& text);
    const QString& notice() const noexcept { return notice_; }

    // Interactive drawing over the picture (mask handles), both paths; null
    // = none. refreshOverlay() repaints it after its state changed.
    void setOverlay(std::shared_ptr<ViewerOverlay> overlay);
    const std::shared_ptr<ViewerOverlay>& overlay() const noexcept { return overlay_; }
    void refreshOverlay();
    // Zoom (mouse wheel, about the pointer) and pan (middle button drag); a
    // double-click with the middle button or Shift+Z fits the picture again.
    // Only the display pass and the overlay follow, on both paths: nothing is
    // decoded or computed for it.
    void setViewTransform(const ViewerTransform& transform);
    const ViewerTransform& viewTransform() const noexcept { return transform_; }
    // Widget point <-> picture position of what is shown now.
    ViewerMapping viewerMapping() const;
    // Of the raster the clip's effects run on: what the overlay's handles mean.
    ViewerMapping overlayMapping() const;

protected:
    void setGpuViewerVisible(bool visible);

    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    void updateShownImage();
    void drawNotice(QPainter& painter) const;
    void drawSplitTexts(QPainter& painter) const;
    void drawPicture(QPainter& painter, const QRect& displayRect);
    // Paints a pending GPU overlay now (refreshOverlay defers it).
    void paintGpuOverlay();
    // Creates the Vulkan viewer on first use; false without a Vulkan device.
    bool ensureGpuViewer();
    // The picture size shown now (GPU frame or CPU image); empty if none.
    QSize pictureSize() const;
    void applyView();
    void setPointerCursor(Qt::CursorShape shape);

    QImage image_;
    QImage shownImage_; // image_ after the channel view
    QPixmap scaled_;    // shownImage_ at the display size (CPU path)
    qint64 scaledKey_ = 0;
    bool overlayPending_ = false;
    QImage overlaySpare_; // GPU path: the overlay before the shown one, painted into next
    ChannelView channelView_{ViewerChannel::Rgb, true};
    VulkanVideoViewer* gpuViewer_ = nullptr;
    std::function<void(const QString&)> statusHandler_;
    std::function<QImage(const QImage&)> cpuFrameTransform_;
    bool gpuFallbackNoticeSent_ = false;
    // True while the Vulkan viewer shows the current video frame. Only this
    // flag decides whether the native Vulkan window is visible. Every hide
    // unexposes the QVulkanWindow, so visibility must not follow loading or
    // image_ state.
    bool gpuFrameActive_ = false;
    // What measureScopes() counted last of image_.
    qint64 measuredImage_ = 0;
    ScopeRequest measuredRequest_;
    bool loading_ = false;
    QSize gpuPictureSize_;
    VideoFrameProcessing::ClipRaster gpuRaster_;
    std::shared_ptr<ViewerOverlay> overlay_;
    QString notice_;
    std::optional<SplitView> split_;
    std::array<QImage, 2> splitImages_; // CPU path only
    ViewerTransform transform_;
    bool overlayDragging_ = false;
    bool panning_ = false;
    QPointF panStart_;
    ViewerTransform panTransform_;
};
