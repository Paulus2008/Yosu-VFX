#pragma once

#include "backend/RenderCore/Display/VulkanScopeMeter.h"
#include "backend/ImageRendering/ChannelView.h"
#include "backend/ImageRendering/ViewerTransform.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <QImage>
#include <QWidget>

#include <array>
#include <functional>
#include <memory>

// The Vulkan viewport as a widget. Mouse and wheel events on the native
// window are passed on to this widget and from there to its parent (the
// ImageViewer handles zoom, pan and overlay handles for both paths).
class VulkanVideoViewer final : public QWidget {
public:
    explicit VulkanVideoViewer(QWidget* parent = nullptr);
    ~VulkanVideoViewer() override;

    bool isAvailable() const;
    QString errorString() const;
    void setVideoFrame(std::shared_ptr<const VideoFrameDescriptor> frame);
    // The frame set last is rendered and in the window.
    bool showsLatest() const;
    // Two pictures side by side (VulkanVideoWindow::showSplitFrame); null =
    // that half stays empty. setVideoFrame() ends it.
    void setSplitFrames(std::array<std::shared_ptr<const VideoFrameDescriptor>, 2> frames);
    void setFallbackHandler(std::function<void(QImage, QString)> handler);
    void setChannelView(const ChannelView& view);
    // The shown picture without letterbox (VulkanVideoWindow::grabPicture).
    QImage grabPicture(int maxWidth);
    std::optional<VideoScopes> measureScopes(const ScopeRequest& request);
    // The window as shown: letterbox, zoom, overlay (tests).
    QImage grabWindow();
    // Zoom / pan and the interface overlay (VulkanVideoWindow).
    void setViewTransform(const ViewerTransform& transform);
    QImage setOverlay(QImage overlay);
    // The cursor over the native window (it ignores the widget cursor).
    void setPointerCursor(Qt::CursorShape shape);
    // Device pixels per logical pixel of the native window.
    double windowDevicePixelRatio() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
