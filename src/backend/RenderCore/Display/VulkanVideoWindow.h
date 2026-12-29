#pragma once

#include "VulkanScopeMeter.h"
#include "backend/RenderCore/Upload/VulkanFrameUploader.h"
#include "backend/ImageRendering/ChannelView.h"
#include "backend/ImageRendering/ViewerTransform.h"

#include <QImage>
#include <QWindow>

#include <functional>
#include <memory>

// A viewport onto the shared Vulkan device. It owns only its swapchain and
// the display pass (sample the converted frame, apply the display LUT); it
// never uploads or converts video itself. Frames arrive as GpuVideoFrame
// from the VulkanFrameUploader, so several viewports showing the same frame
// share one upload and one conversion.
//
// An HDR output transform (PQ, HLG) is shown on a 10 bit HDR swapchain where the
// screen has one (VulkanVideoSettings::hdrScreen), else rolled off to 8 bit SDR
// (SignalMapping). The kind of swapchain follows the colour pipeline and the screen.
class VulkanVideoWindow final : public QWindow {
public:
    using FailureHandler = std::function<void(const QString&)>;

    explicit VulkanVideoWindow(std::shared_ptr<VulkanFrameUploader> uploader);
    ~VulkanVideoWindow() override;

    // Thread-safe; the window repaints at its next vsync.
    void showFrame(std::shared_ptr<const GpuVideoFrame> frame);
    // Splits the window into two halves, each with a fitted picture of its
    // own (trim viewer: 0 = left, outgoing; 1 = right, incoming; null =
    // empty), drawn in one pass. showFrame() ends the split. Thread-safe.
    void showSplitFrame(int side, std::shared_ptr<const GpuVideoFrame> frame);
    std::shared_ptr<const GpuVideoFrame> currentFrame() const;
    // Repaint without a new frame (display LUT changed).
    void scheduleRepaint();
    // Display-only channel view (RGB / A / R / G / B, checkerboard).
    void setChannelView(const ChannelView& view);
    ChannelView channelView() const;
    // Zoom and pan of the picture (ViewerTransform; pan in logical px).
    void setViewTransform(const ViewerTransform& transform);
    ViewerTransform viewTransform() const;
    // Interface drawing over the picture (mask handles): premultiplied
    // ARGB at the window's device pixel size, blended on top; null = none.
    // Part of grab(), never of grabPicture() (snapshots) and the scopes. GUI thread.
    // Returns the picture before, for the next one to be painted into.
    QImage setOverlay(QImage overlay);

    // Called on the GUI thread.
    void setFailureHandler(FailureHandler handler);
    void setFirstExposeHandler(std::function<void()> handler);

    // True once the swapchain exists and no failure occurred.
    bool isValid() const;
    quint64 presentedFrames() const;
    // The swapchain is an HDR one.
    bool showsHdr() const;

    // The current frame as the screen shows it (stage 1, display LUT), but
    // only the picture: its own aspect ratio, no letterbox, at most
    // `maxWidth` px wide, 8 bit SDR (also of an HDR output). Null without a frame. GUI thread; the
    // same frame and LUT return the last picture without GPU work (stills).
    QImage grabPicture(int maxWidth);
    // The scopes of the current frame (VulkanScopeMeter::poll): never waits. An empty
    // measurement without a frame. GUI thread.
    std::optional<VideoScopes> measureScopes(const ScopeRequest& request);
    // The whole window as the screen shows it (letterbox, channel view), at
    // its pixel size and depth (GUI thread; tests).
    QImage grab();

protected:
    void exposeEvent(QExposeEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    bool event(QEvent* event) override;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
