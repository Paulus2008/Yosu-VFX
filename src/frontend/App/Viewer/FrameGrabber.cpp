#include "FrameGrabber.h"

#include "backend/Export/Render/CpuExportRenderer.h"
#include "backend/RenderCore/Device/VulkanContext.h"

#include <utility>

namespace {

constexpr int RetryMs = 80;
constexpr int Attempts = 50; // 4 s for the decoder

QImage render(VulkanExportRenderer& renderer, const FrameGrabber::Frame& frame) {
    ExportRenderSettings settings;
    settings.outputSize = frame.composition.composition.canvas;
    settings.outputBits = 32;
    settings.alpha = frame.color.has_value(); // what lies outside the picture is told apart
    QImage picture;
    QString error;
    if (VulkanContext::shared(&error) && (frame.color ? renderer.configure(settings, *frame.color, &error) : renderer.configure(settings, &error)) &&
        renderer.render(frame.composition, &picture, &error)) {
        return picture;
    }
    return CpuExportRenderer(frame.color.value_or(ColorTransformRequest()), settings.outputSize, 32, settings.alpha).render(frame.composition);
}

} // namespace

FrameGrabber::FrameGrabber(QObject* parent)
    : QObject(parent), renderer_(std::make_shared<VulkanExportRenderer>(VulkanContext::Queue::Upload)) /* reads the viewer's 3D renders */ {
    worker_.setMaxThreadCount(1);
    retry_.setInterval(RetryMs);
    retry_.setSingleShot(true);
    connect(&retry_, &QTimer::timeout, this, [this] { tryNow(); });
}

FrameGrabber::~FrameGrabber() {
    worker_.clear();
    worker_.waitForDone();
}

void FrameGrabber::grab(Compose compose, Evaluate evaluate, std::function<void()> unavailable) {
    pending_ = Pending{std::move(compose), std::move(evaluate), std::move(unavailable), 0};
    tryNow();
}

void FrameGrabber::drop() {
    pending_.reset();
    ++dropped_;
}

void FrameGrabber::tryNow() {
    if (!pending_) {
        return;
    }
    std::optional<Frame> frame = pending_->compose();
    if (!frame) {
        if (++pending_->attempts < Attempts) {
            retry_.start();
        } else {
            std::exchange(pending_, std::nullopt)->unavailable();
        }
        return;
    }
    run([this, asked = dropped_, frame = std::move(*frame), evaluate = std::exchange(pending_, std::nullopt)->evaluate, renderer = renderer_]() -> std::function<void()> {
        return [this, asked, finish = evaluate(render(*renderer, frame))] {
            if (finish && asked == dropped_) {
                finish();
            }
        };
    });
}

void FrameGrabber::run(std::function<std::function<void()>()> work) {
    worker_.start([this, work = std::move(work)] {
        // The destructor waits for this thread: `this` is alive here, and a queued
        // call dies with it.
        if (std::function<void()> finish = work()) {
            QMetaObject::invokeMethod(this, std::move(finish), Qt::QueuedConnection);
        }
    });
}
