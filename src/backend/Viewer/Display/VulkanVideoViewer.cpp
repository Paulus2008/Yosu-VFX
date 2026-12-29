#include "VulkanVideoViewer.h"

#include "backend/RenderCore/Upload/VulkanFrameUploader.h"
#include "backend/RenderCore/Display/VulkanVideoWindow.h"

#include <QCoreApplication>
#include <QLoggingCategory>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QTimer>
#include <QVBoxLayout>

#include <memory>
#include <utility>

Q_LOGGING_CATEGORY(lcVulkanViewer, "fx.video.viewer")

namespace {

// Measured from the first expose: the swapchain exists only once the window
// is exposed.
constexpr int VulkanInitTimeoutMs = 10000;

// Hands converted frames from the upload worker to the window. Outlives the
// viewer if a callback is still running; the window pointer is cleared under
// the lock before the window goes away.
struct FrameSink {
    QMutex mutex;
    VulkanVideoWindow* window = nullptr;
    // The descriptors requested last, per side of a split window; results
    // of older requests are dropped.
    std::array<const VideoFrameDescriptor*, 2> latest{};
    bool split = false;

    void deliver(std::size_t side, const std::shared_ptr<const GpuVideoFrame>& frame) {
        QMutexLocker locker(&mutex);
        if (!window || !frame || frame->source() != latest[side]) {
            return;
        }
        if (split) {
            window->showSplitFrame(static_cast<int>(side), frame);
        } else {
            window->showFrame(frame);
        }
    }
};

// Re-sends the native window's mouse and wheel events to the viewer
// widget. Unhandled there, Qt passes mouse events on to its parents; wheel
// events only when they come from the system, so those climb here.
class PointerForwarder final : public QObject {
public:
    PointerForwarder(QWidget* target, QObject* parent) : QObject(parent), target_(target) {}

protected:
    bool eventFilter(QObject*, QEvent* event) override {
        switch (event->type()) {
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonRelease:
        case QEvent::MouseButtonDblClick:
        case QEvent::MouseMove: {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            QMouseEvent copy(mouse->type(), mouse->position(), mouse->scenePosition(),
                             mouse->globalPosition(), mouse->button(), mouse->buttons(),
                             mouse->modifiers());
            QCoreApplication::sendEvent(target_, &copy);
            return true;
        }
        case QEvent::Wheel: {
            const auto* wheel = static_cast<QWheelEvent*>(event);
            QPointF position = wheel->position();
            for (QWidget* widget = target_; widget; widget = widget->parentWidget()) {
                QWheelEvent copy(position, wheel->globalPosition(), wheel->pixelDelta(), wheel->angleDelta(), wheel->buttons(),
                                 wheel->modifiers(), wheel->phase(), wheel->inverted());
                if ((QCoreApplication::sendEvent(widget, &copy) && copy.isAccepted()) || widget->isWindow()) {
                    break;
                }
                position = widget->mapToParent(position);
            }
            return true;
        }
        default:
            return false;
        }
    }

private:
    QWidget* target_;
};

QString initTimeoutMessage() {
    return QStringLiteral("Qt could not initialize the Vulkan viewer surface.");
}

} // namespace

class VulkanVideoViewer::Impl final {
public:
    explicit Impl(VulkanVideoViewer* owner)
        : owner(owner),
          sink(std::make_shared<FrameSink>()) {
        uploader = VulkanFrameUploader::shared(&error);
        if (!uploader) {
            return;
        }
        window = new VulkanVideoWindow(uploader);
        sink->window = window;

        QPointer<VulkanVideoViewer> guardedOwner(owner);
        auto handleFailure = [this, guardedOwner](const QString& message) {
            // Upload failures arrive on the worker thread.
            QMetaObject::invokeMethod(
                guardedOwner,
                [this, guardedOwner, message] {
                    if (!guardedOwner || !error.isEmpty()) {
                        return;
                    }
                    qCWarning(lcVulkanViewer).noquote()
                        << "VULKAN VIEWER FALLBACK:" << message;
                    error = message;
                    errorIsInitTimeout = message == initTimeoutMessage();
                    if (fallbackHandler && descriptor) {
                        fallbackHandler(descriptor->toCpuImage(), message);
                    }
                },
                Qt::QueuedConnection);
        };
        // The uploader serves the latest request of each requester.
        for (int& requester : requesters) {
            requester = uploader->registerRequester(handleFailure);
        }
        window->setFailureHandler(handleFailure);

        window->setFirstExposeHandler([this, guardedOwner] {
            QTimer::singleShot(VulkanInitTimeoutMs, this->owner, [this, guardedOwner] {
                if (!guardedOwner || !window) {
                    return;
                }
                qCInfo(lcVulkanViewer) << "Vulkan init check, valid =" << window->isValid();
                if (!window->isValid() && error.isEmpty()) {
                    error = initTimeoutMessage();
                    errorIsInitTimeout = true;
                    if (fallbackHandler && descriptor) {
                        fallbackHandler(descriptor->toCpuImage(), error);
                    }
                }
            });
        });

        auto* layout = new QVBoxLayout(owner);
        layout->setContentsMargins(0, 0, 0, 0);
        container = QWidget::createWindowContainer(window, owner);
        container->setFocusPolicy(Qt::NoFocus);
        window->installEventFilter(new PointerForwarder(owner, owner));
        layout->addWidget(container);
    }

    ~Impl() {
        if (uploader) {
            for (const int requester : requesters) {
                uploader->unregisterRequester(requester);
            }
        }
        {
            QMutexLocker locker(&sink->mutex);
            sink->window = nullptr;
        }
        if (window) {
            window->setFailureHandler({});
        }
        delete container; // owns the window
        container = nullptr;
        window = nullptr;
    }

    void show(std::shared_ptr<const VideoFrameDescriptor> frame) {
        if (frame == descriptor && !sink->split) { // split: written by this thread only
            return;
        }
        descriptor = std::move(frame);
        {
            QMutexLocker locker(&sink->mutex);
            sink->latest = {descriptor.get(), nullptr};
            sink->split = false;
        }
        splitDescriptors = {};
        if (!descriptor || !descriptor->hasGpuData()) {
            window->showFrame(nullptr);
            return;
        }
        request(0, descriptor);
    }

    void showSplit(std::array<std::shared_ptr<const VideoFrameDescriptor>, 2> frames) {
        {
            QMutexLocker locker(&sink->mutex);
            sink->latest = {frames[0].get(), frames[1].get()};
            sink->split = true;
        }
        for (std::size_t side = 0; side < frames.size(); ++side) {
            if (!frames[side] || !frames[side]->hasGpuData()) {
                window->showSplitFrame(static_cast<int>(side), nullptr);
            } else if (frames[side] != splitDescriptors[side]) {
                request(side, frames[side]);
            }
        }
        splitDescriptors = std::move(frames);
    }

    void request(std::size_t side, const std::shared_ptr<const VideoFrameDescriptor>& frame) {
        std::weak_ptr<FrameSink> weakSink = sink;
        uploader->request(requesters[side], frame,
                          [weakSink, side](std::shared_ptr<const GpuVideoFrame> converted) {
                              if (std::shared_ptr<FrameSink> target = weakSink.lock()) {
                                  target->deliver(side, converted);
                              }
                          });
    }

    VulkanVideoViewer* owner = nullptr;
    std::shared_ptr<VulkanFrameUploader> uploader;
    std::shared_ptr<FrameSink> sink;
    VulkanVideoWindow* window = nullptr;
    QWidget* container = nullptr;
    std::array<int, 2> requesters{};
    std::shared_ptr<const VideoFrameDescriptor> descriptor; // GUI thread
    std::array<std::shared_ptr<const VideoFrameDescriptor>, 2> splitDescriptors; // GUI thread

    QString error;
    // A timeout is not a hard failure: if the window becomes valid later,
    // the error is cleared and the GPU path is used again.
    bool errorIsInitTimeout = false;
    std::function<void(QImage, QString)> fallbackHandler;
};

VulkanVideoViewer::VulkanVideoViewer(QWidget* parent)
    : QWidget(parent),
      impl_(std::make_unique<Impl>(this)) {
    setAutoFillBackground(false);
    setMouseTracking(true);
}

VulkanVideoViewer::~VulkanVideoViewer() = default;

bool VulkanVideoViewer::isAvailable() const {
    if (impl_->errorIsInitTimeout && impl_->window && impl_->window->isValid()) {
        qCInfo(lcVulkanViewer) << "Vulkan viewer became valid after the init timeout";
        impl_->error.clear();
        impl_->errorIsInitTimeout = false;
    }
    return impl_->window && impl_->error.isEmpty();
}

QString VulkanVideoViewer::errorString() const {
    return impl_->error;
}

void VulkanVideoViewer::setVideoFrame(std::shared_ptr<const VideoFrameDescriptor> frame) {
    if (!impl_->window) {
        return;
    }
    if (!impl_->error.isEmpty()) {
        if (impl_->fallbackHandler && frame) {
            impl_->fallbackHandler(frame->toCpuImage(), impl_->error);
        }
        return;
    }
    impl_->show(std::move(frame));
}

bool VulkanVideoViewer::showsLatest() const {
    const std::shared_ptr<const GpuVideoFrame> shown = impl_->window ? impl_->window->currentFrame() : nullptr;
    return shown && shown->source() == impl_->descriptor.get();
}

void VulkanVideoViewer::setSplitFrames(std::array<std::shared_ptr<const VideoFrameDescriptor>, 2> frames) {
    if (impl_->window && impl_->error.isEmpty()) {
        impl_->showSplit(std::move(frames));
    }
}

void VulkanVideoViewer::setFallbackHandler(std::function<void(QImage, QString)> handler) {
    impl_->fallbackHandler = std::move(handler);
}

void VulkanVideoViewer::setChannelView(const ChannelView& view) {
    if (impl_->window) {
        impl_->window->setChannelView(view);
    }
}

QImage VulkanVideoViewer::grabPicture(int maxWidth) {
    return impl_->window && impl_->error.isEmpty() ? impl_->window->grabPicture(maxWidth)
                                                   : QImage();
}

std::optional<VideoScopes> VulkanVideoViewer::measureScopes(const ScopeRequest& request) {
    return impl_->window && impl_->error.isEmpty() ? impl_->window->measureScopes(request) : VideoScopes();
}

QImage VulkanVideoViewer::grabWindow() {
    return impl_->window && impl_->error.isEmpty() ? impl_->window->grab() : QImage();
}

void VulkanVideoViewer::setViewTransform(const ViewerTransform& transform) {
    if (impl_->window) {
        impl_->window->setViewTransform(transform);
    }
}

QImage VulkanVideoViewer::setOverlay(QImage overlay) {
    return impl_->window ? impl_->window->setOverlay(std::move(overlay)) : QImage();
}

void VulkanVideoViewer::setPointerCursor(Qt::CursorShape shape) {
    if (impl_->window && impl_->window->cursor().shape() != shape) {
        impl_->window->setCursor(shape);
    }
}

double VulkanVideoViewer::windowDevicePixelRatio() const {
    return impl_->window ? impl_->window->devicePixelRatio() : devicePixelRatioF();
}
