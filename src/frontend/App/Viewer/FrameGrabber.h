#pragma once

#include "backend/Color/ColorManagement.h"
#include "backend/Export/Render/VulkanExportRenderer.h"

#include <QObject>
#include <QThreadPool>
#include <QTimer>

#include <functional>
#include <memory>
#include <optional>

// The picture of a composition in all of its pixels and in float, computed beside the
// GUI: for the tools that read values under the pointer or measure a whole frame.
class FrameGrabber final : public QObject {
public:
    // A frame to compute; `color` empty: the values as they are, no colour stage.
    struct Frame {
        ExportComposition composition;
        std::optional<ColorTransformRequest> color;
    };
    // The frame now; nothing while a picture of it is still being decoded.
    using Compose = std::function<std::optional<Frame>()>;
    // Runs on the worker; what it returns runs on the GUI thread.
    using Evaluate = std::function<std::function<void()>(const QImage& picture)>;

    explicit FrameGrabber(QObject* parent);
    ~FrameGrabber() override;

    // The last request counts: one that still waits for its pictures is dropped.
    // `unavailable`: they did not come.
    void grab(Compose compose, Evaluate evaluate, std::function<void()> unavailable);
    // Nobody wants what was asked for any more (another project).
    void drop();
    // Other work for the same thread.
    void run(std::function<std::function<void()>()> work);

private:
    struct Pending {
        Compose compose;
        Evaluate evaluate;
        std::function<void()> unavailable;
        int attempts = 0;
    };
    void tryNow();

    std::optional<Pending> pending_;
    int dropped_ = 0; // counts drop()
    QTimer retry_;
    std::shared_ptr<VulkanExportRenderer> renderer_; // used by the worker only
    QThreadPool worker_;                            // one thread
};
