#include "ImageViewer.h"

#include "backend/RenderCore/Frames/VideoFrameProcessing.h"
#include "backend/Viewer/Display/VulkanVideoViewer.h"
#include "ViewerOverlay.h"

#include <QKeyEvent>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPixmap>
#include <QPainter>
#include <QPaintEvent>
#include <QRect>
#include <QSize>
#include <QResizeEvent>
#include <QWheelEvent>

#include <cmath>
#include <memory>
#include <utility>

namespace {

// The CPU path draws the picture with this margin.
constexpr int CpuMargin = 24;

} // namespace

ImageViewer::ImageViewer(QWidget* parent)
    : QWidget(parent) {
    // Small enough that two viewports share the width freely (splitter).
    setMinimumSize(200, 72);
    setAutoFillBackground(false);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true); // overlay cursors
}

void ImageViewer::setSplitView(SplitView split) {
    split_ = std::move(split);
    if (ensureGpuViewer()) {
        image_ = {};
        gpuFrameActive_ = true;
        gpuViewer_->setSplitFrames(split_->frames);
        setGpuViewerVisible(true);
    } else {
        for (std::size_t side = 0; side < splitImages_.size(); ++side) {
            const QImage image = split_->frames[side] ? split_->frames[side]->toCpuImage() : QImage();
            splitImages_[side] = image.isNull() || !cpuFrameTransform_ ? image : cpuFrameTransform_(image);
        }
    }
    loading_ = false;
    refreshOverlay();
}

void ImageViewer::drawSplitTexts(QPainter& painter) const {
    painter.setFont(font());
    const auto plate = [&](const QString& text, int centre, int top, const QColor& colour) {
        if (text.isEmpty()) {
            return;
        }
        const QSize size = painter.fontMetrics().size(Qt::TextSingleLine, text) + QSize(20, 10);
        const QRect box(centre - size.width() / 2, top, size.width(), size.height());
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(20, 22, 26, 225));
        painter.drawRoundedRect(box, 5, 5);
        painter.setPen(colour);
        painter.drawText(box, Qt::AlignCenter, text);
    };
    painter.setPen(QPen(QColor(15, 16, 18), 2));
    painter.drawLine(width() / 2, 0, width() / 2, height());
    plate(split_->captions[0], width() / 4, 10, QColor(232, 235, 239));
    plate(split_->captions[1], width() * 3 / 4, 10, QColor(232, 235, 239));
    QFont large = font();
    large.setBold(true);
    large.setPointSizeF(large.pointSizeF() * 1.5);
    painter.setFont(large);
    plate(split_->centre, width() / 2, height() - 56, QColor(255, 214, 110));
}

void ImageViewer::setImage(QImage image) {
    if (split_) {
        split_.reset();
        splitImages_ = {};
        refreshOverlay();
    }
    gpuFrameActive_ = false;
    setGpuViewerVisible(false);
    image_ = std::move(image);
    updateShownImage();
    loading_ = false;
    update();
}

void ImageViewer::setChannelView(const ChannelView& view) {
    if (view == channelView_) {
        return;
    }
    channelView_ = view;
    if (gpuViewer_) {
        gpuViewer_->setChannelView(view);
    }
    updateShownImage();
    update();
}

ChannelView ImageViewer::channelView() const {
    return channelView_;
}

void ImageViewer::updateShownImage() {
    // RGB keeps the image (alpha is drawn over the checkerboard or black);
    // the other views are opaque greyscale renderings of one channel.
    shownImage_ = channelView_.channel == ViewerChannel::Rgb
        ? image_ : renderChannelView(image_, channelView_);
}

bool ImageViewer::setVideoFrame(std::shared_ptr<const VideoFrameDescriptor> frame,
                                QString* notice) {
    if (!frame || !frame->hasGpuData()) {
        return false;
    }

    if (!ensureGpuViewer()) {
        if (notice && !gpuFallbackNoticeSent_) {
            *notice = gpuViewer_->errorString();
            gpuFallbackNoticeSent_ = true;
        }
        QImage fallbackImage = frame->toCpuImage();
        if (fallbackImage.isNull()) {
            return false;
        }
        setImage(cpuFrameTransform_ ? cpuFrameTransform_(fallbackImage)
                                    : std::move(fallbackImage));
        return true;
    }

    image_ = {};
    loading_ = false;
    gpuFrameActive_ = true;
    if (split_) {
        split_.reset();
        refreshOverlay();
    }
    const QSize pictureSize = VideoFrameProcessing::shownSize(*frame);
    const VideoFrameProcessing::ClipRaster raster = VideoFrameProcessing::clipRaster(*frame);
    gpuViewer_->setVideoFrame(std::move(frame));
    setGpuViewerVisible(true);
    if (pictureSize != gpuPictureSize_ || raster != gpuRaster_) {
        gpuPictureSize_ = pictureSize;
        gpuRaster_ = raster;
        refreshOverlay(); // the handles follow the picture's geometry
    }
    update();
    return true;
}

bool ImageViewer::isUpToDate() const { return !gpuFrameActive_ || !gpuViewer_ || !gpuViewer_->isAvailable() || gpuViewer_->showsLatest(); }

bool ImageViewer::ensureGpuViewer() {
    if (!gpuViewer_) {
        gpuViewer_ = new VulkanVideoViewer(this);
        gpuViewer_->setChannelView(channelView_);
        gpuViewer_->setViewTransform(transform_);
        gpuViewer_->setGeometry(rect());
        gpuViewer_->setFallbackHandler(
            [this](QImage fallbackImage, const QString& reason) {
                gpuFallbackNoticeSent_ = true;
                if (!fallbackImage.isNull()) {
                    setImage(cpuFrameTransform_ ? cpuFrameTransform_(fallbackImage)
                                                : std::move(fallbackImage));
                }
                if (statusHandler_) {
                    statusHandler_(reason);
                }
            });
    }
    return gpuViewer_->isAvailable();
}

void ImageViewer::renewDevice() {
    delete gpuViewer_; // its window belongs to the lost device
    gpuViewer_ = nullptr;
    gpuFrameActive_ = false;
    gpuFallbackNoticeSent_ = false;
}

void ImageViewer::setGpuViewerVisible(bool visible) {
    // Toggle only on a real change: each hide/show of the window container
    // unexposes/exposes the native Vulkan surface.
    if (gpuViewer_ && gpuViewer_->isHidden() == visible) {
        gpuViewer_->setVisible(visible);
    }
}

void ImageViewer::setStatusHandler(std::function<void(const QString&)> handler) {
    statusHandler_ = std::move(handler);
}

void ImageViewer::setCpuFrameTransform(std::function<QImage(const QImage&)> transform) {
    cpuFrameTransform_ = std::move(transform);
}

void ImageViewer::setLoading(bool loading) {
    // The Vulkan viewer is deliberately left alone here. It used to be hidden
    // whenever image_ was null, which is always true in the GPU path, so it
    // was hidden right after every frame and never stayed exposed. While
    // loading (e.g. scrubbing) the last GPU frame now simply stays visible.
    loading_ = loading;
    update();
}

QSize ImageViewer::sizeHint() const {
    return {960, 540};
}

void ImageViewer::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.fillRect(rect(), QColor(29, 31, 35));

    if (split_) {
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        for (int side = 0; side < 2; ++side) {
            const QImage& picture = splitImages_[static_cast<std::size_t>(side)];
            if (!picture.isNull()) {
                const QSize half(width() / 2, height());
                painter.drawImage(ViewerTransform::fitRect(picture.size(), half).translated(side * half.width(), 0),
                                  picture);
            }
        }
        drawSplitTexts(painter);
        return;
    }
    if (image_.isNull()) {
        painter.setPen(QColor(160, 165, 173));
        painter.drawText(rect(), Qt::AlignCenter,
                         loading_ ? tr("Loading...") : tr("Open an image to begin"));
        return;
    }

    // The geometry of ViewerTransform (letterbox, zoom, pan), as on the GPU.
    const ViewerMapping mapping = viewerMapping();
    const QRect displayRect = mapping.widgetRect().toAlignedRect();
    painter.setClipRect(rect().adjusted(CpuMargin, CpuMargin, -CpuMargin, -CpuMargin));

    const bool checkerboard =
        channelView_.channel == ViewerChannel::Rgb && channelView_.checkerboard;
    if (!checkerboard) {
        painter.fillRect(displayRect, Qt::black);
    }
    if (checkerboard) {
        // One tiled brush (was one fillRect per 16 px tile: thousands per
        // paint), anchored at the picture's corner as before.
        static const QPixmap tile = [] {
            QPixmap pixmap(32, 32);
            pixmap.fill(QColor(48, 51, 56));
            QPainter tilePainter(&pixmap);
            tilePainter.fillRect(0, 0, 16, 16, QColor(65, 68, 73));
            tilePainter.fillRect(16, 16, 16, 16, QColor(65, 68, 73));
            return pixmap;
        }();
        painter.setBrushOrigin(displayRect.topLeft());
        painter.fillRect(displayRect, QBrush(tile));
        painter.setBrushOrigin(0, 0);
    }

    drawPicture(painter, displayRect);
    painter.setPen(QColor(15, 16, 18));
    painter.drawRect(displayRect);
    if (overlay_) {
        painter.setClipping(false);
        overlay_->paint(painter, overlayMapping());
    }
    painter.setClipping(false);
    drawNotice(painter);
}

void ImageViewer::setNotice(const QString& text) {
    if (notice_ != text) {
        notice_ = text;
        refreshOverlay();
    }
}

void ImageViewer::drawNotice(QPainter& painter) const {
    if (notice_.isEmpty()) {
        return;
    }
    painter.setFont(font());
    QRectF text = painter.boundingRect(QRectF(rect()).adjusted(24, 12, -24, -12),
                                       Qt::AlignCenter | Qt::TextWordWrap, notice_);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QColor(115, 181, 237));
    painter.setBrush(QColor(27, 29, 33, 225));
    painter.drawRoundedRect(text.adjusted(-16, -9, 16, 9), 6, 6);
    painter.setPen(QColor(232, 235, 239));
    painter.drawText(text, Qt::AlignCenter | Qt::TextWordWrap, notice_);
}

void ImageViewer::drawPicture(QPainter& painter, const QRect& displayRect) {
    const QRect visible = displayRect.intersected(rect().adjusted(CpuMargin, CpuMargin, -CpuMargin, -CpuMargin));
    if (visible.isEmpty() || shownImage_.isNull()) {
        return;
    }
    // Zoomed in far: only the visible part is scaled (not the whole picture
    // at many times the widget size).
    if (static_cast<qint64>(displayRect.width()) * displayRect.height() >
        4 * static_cast<qint64>(std::max(1, width())) * std::max(1, height())) {
        const double sx = static_cast<double>(shownImage_.width()) / displayRect.width();
        const double sy = static_cast<double>(shownImage_.height()) / displayRect.height();
        const QRectF source((visible.x() - displayRect.x()) * sx, (visible.y() - displayRect.y()) * sy,
                            visible.width() * sx, visible.height() * sy);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter.drawImage(QRectF(visible), shownImage_, source);
        return;
    }
    // The picture scaled once per picture and size: pan, overlay repaints
    // and cursor updates only blit it.
    if (scaledKey_ != shownImage_.cacheKey() || scaled_.size() != displayRect.size()) {
        scaled_ = QPixmap::fromImage(displayRect.size() == shownImage_.size()
                                         ? shownImage_
                                         : shownImage_.scaled(displayRect.size(), Qt::IgnoreAspectRatio,
                                                              Qt::SmoothTransformation));
        scaledKey_ = shownImage_.cacheKey();
    }
    painter.drawPixmap(displayRect.topLeft(), scaled_);
}

void ImageViewer::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (gpuViewer_) {
        gpuViewer_->setGeometry(rect());
    }
    refreshOverlay();
}

QImage ImageViewer::snapshot(int maxWidth) const {
    if (gpuFrameActive_ && gpuViewer_) {
        return gpuViewer_->grabPicture(maxWidth);
    }
    if (image_.isNull() || maxWidth <= 0) {
        return {};
    }
    const QImage picture = image_.width() > maxWidth ? image_.scaledToWidth(maxWidth, Qt::SmoothTransformation) : image_;
    if (!picture.hasAlphaChannel()) {
        return picture;
    }
    // As shown: over black.
    QImage shown(picture.size(), QImage::Format_RGBX64);
    shown.fill(Qt::black);
    QPainter(&shown).drawImage(0, 0, picture);
    return shown;
}

std::optional<VideoScopes> ImageViewer::measureScopes(const ScopeRequest& request) {
    if (gpuFrameActive_ && gpuViewer_) {
        measuredImage_ = 0;
        return gpuViewer_->measureScopes(request);
    }
    if (image_.isNull() || request.working) {
        measuredImage_ = 0;
        return VideoScopes();
    }
    if (measuredImage_ == image_.cacheKey() && measuredRequest_ == request) {
        return std::nullopt;
    }
    measuredImage_ = image_.cacheKey();
    measuredRequest_ = request;
    return VideoScopes::measure(snapshot(VideoScopes::MaximumColumns), request.setup);
}

// --- Overlay, zoom and pan ------------------------------------------------------

QSize ImageViewer::pictureSize() const {
    if (gpuFrameActive_ && gpuViewer_) {
        return gpuPictureSize_;
    }
    return image_.size();
}

ViewerMapping ImageViewer::viewerMapping() const {
    if (gpuFrameActive_ && gpuViewer_) {
        // The native window's device pixels, as its display pass draws them.
        const double ratio = gpuViewer_->windowDevicePixelRatio();
        const QSize device(static_cast<int>(std::lround(gpuViewer_->width() * ratio)),
                           static_cast<int>(std::lround(gpuViewer_->height() * ratio)));
        return {transform_, gpuPictureSize_, device, ratio, QPointF(gpuViewer_->pos())};
    }
    const QSize area = (size() - QSize(2 * CpuMargin, 2 * CpuMargin)).expandedTo(QSize(1, 1));
    return {transform_, image_.size(), area, 1.0, QPointF(CpuMargin, CpuMargin)};
}

ViewerMapping ImageViewer::overlayMapping() const {
    const ViewerMapping mapping = viewerMapping();
    return gpuFrameActive_ && gpuViewer_ ? mapping.ofRaster(gpuRaster_.size, gpuRaster_.toShown) : mapping;
}

void ImageViewer::setOverlay(std::shared_ptr<ViewerOverlay> overlay) {
    if (overlay == overlay_) {
        return;
    }
    overlay_ = std::move(overlay);
    overlayDragging_ = false;
    if (!overlay_) {
        setPointerCursor(Qt::ArrowCursor);
    }
    refreshOverlay();
}

void ImageViewer::refreshOverlay() {
    // The GPU overlay is a window-sized picture painted on the CPU and
    // uploaded: drawn once per event-loop turn, however often it is asked
    // for (frame change, selection, panel options and a drag can all ask
    // within one turn). The CPU path paints it in paintEvent.
    if (gpuViewer_ && !overlayPending_) {
        overlayPending_ = true;
        QMetaObject::invokeMethod(this, [this] { paintGpuOverlay(); }, Qt::QueuedConnection);
    }
    update();
}

void ImageViewer::paintGpuOverlay() {
    if (!overlayPending_) {
        return;
    }
    overlayPending_ = false;
    if (gpuViewer_) {
        QImage image;
        const ViewerMapping mapping = viewerMapping();
        if (gpuFrameActive_ && (split_ || ((overlay_ || !notice_.isEmpty()) && mapping.isValid()))) {
            // Device pixels of the native window, drawn in logical coordinates.
            const double ratio = gpuViewer_->windowDevicePixelRatio();
            const QSize device(static_cast<int>(std::lround(gpuViewer_->width() * ratio)),
                               static_cast<int>(std::lround(gpuViewer_->height() * ratio)));
            const QSize wanted = device.expandedTo(QSize(1, 1));
            image = overlaySpare_.size() == wanted ? std::move(overlaySpare_) : QImage(wanted, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
            QPainter painter(&image);
            painter.scale(ratio, ratio);
            painter.translate(-QPointF(gpuViewer_->pos()));
            if (split_) {
                drawSplitTexts(painter);
            } else {
                if (overlay_) {
                    overlay_->paint(painter, overlayMapping());
                }
                drawNotice(painter);
            }
        }
        const bool shown = !image.isNull();
        QImage before = gpuViewer_->setOverlay(std::move(image));
        overlaySpare_ = shown ? std::move(before) : QImage();
    }
}

void ImageViewer::setViewTransform(const ViewerTransform& transform) {
    if (transform == transform_) {
        return;
    }
    transform_ = transform;
    applyView();
}

void ImageViewer::applyView() {
    if (gpuViewer_) {
        gpuViewer_->setViewTransform(transform_);
    }
    refreshOverlay();
}

void ImageViewer::setPointerCursor(Qt::CursorShape shape) {
    if (cursor().shape() != shape) {
        setCursor(shape);
    }
    if (gpuViewer_) {
        gpuViewer_->setPointerCursor(shape);
    }
}

void ImageViewer::mousePressEvent(QMouseEvent* event) {
    // The native window passes its events on, but gives no focus.
    setFocus(Qt::MouseFocusReason);
    const ViewerMapping mapping = viewerMapping();
    if (event->button() == Qt::LeftButton && overlay_ && mapping.isValid() &&
        overlay_->press(event->position(), overlayMapping(), event->modifiers())) {
        overlayDragging_ = true;
        event->accept();
        return;
    }
    if (event->button() == Qt::MiddleButton && mapping.isValid()) {
        panning_ = true;
        panStart_ = event->position();
        panTransform_ = transform_;
        setPointerCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void ImageViewer::mouseMoveEvent(QMouseEvent* event) {
    const ViewerMapping mapping = viewerMapping();
    if (overlayDragging_ && overlay_) {
        overlay_->move(event->position(), overlayMapping(), event->modifiers());
        refreshOverlay();
        event->accept();
        return;
    }
    if (panning_ && !(event->buttons() & Qt::MiddleButton)) { // let go outside, unseen
        panning_ = false;
    }
    if (panning_) {
        ViewerTransform panned = panTransform_;
        panned.pan += event->position() - panStart_;
        setViewTransform(panned);
        event->accept();
        return;
    }
    if (overlay_ && mapping.isValid() && overlay_->hover(event->position(), overlayMapping())) {
        refreshOverlay();
    }
    setPointerCursor(overlay_ && mapping.isValid() ? overlay_->cursorAt(event->position(), overlayMapping())
                                                   : Qt::ArrowCursor);
    QWidget::mouseMoveEvent(event);
}

void ImageViewer::mouseReleaseEvent(QMouseEvent* event) {
    if (overlayDragging_ && event->button() == Qt::LeftButton) {
        overlayDragging_ = false;
        if (overlay_) {
            overlay_->release(event->position(), overlayMapping());
        }
        refreshOverlay();
        event->accept();
        return;
    }
    if (panning_ && event->button() == Qt::MiddleButton) {
        panning_ = false;
        setPointerCursor(Qt::ArrowCursor);
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void ImageViewer::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() == Qt::MiddleButton) {
        setViewTransform({}); // back to fit
        event->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void ImageViewer::wheelEvent(QWheelEvent* event) {
    const ViewerMapping mapping = viewerMapping();
    const int steps = event->angleDelta().y();
    if (!mapping.isValid() || steps == 0) {
        QWidget::wheelEvent(event);
        return;
    }
    // 120 = one notch; touchpads send fractions of it.
    setViewTransform(mapping.zoomedAt(std::pow(ViewerTransform::WheelStep, steps / 120.0), event->position()));
    if (panning_) { // goes on from here
        panStart_ = event->position();
        panTransform_ = transform_;
    }
    event->accept();
}

void ImageViewer::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Z && event->modifiers() == Qt::ShiftModifier) {
        setViewTransform({});
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

