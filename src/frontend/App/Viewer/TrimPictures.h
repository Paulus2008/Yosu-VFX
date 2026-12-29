#pragma once

#include "App/Timeline/TimelineWidget.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <QObject>

#include <array>
#include <functional>
#include <memory>

class ImageViewer;
class PartnerFrameSource;

// The trim viewer: while an edit is dragged the main viewer shows the last
// frame of the outgoing and the first frame of the incoming clip side by
// side, with the distance dragged. Each side has a decoder of its own (the
// latest wanted frame wins, so a fast drag never queues up); they exist only
// while a trim runs.
class TrimPictures final : public QObject {
public:
    struct Handlers {
        // Picture of a clip that is no video (still), null = none yet.
        std::function<std::shared_ptr<const VideoFrameDescriptor>(const QString& path)> still;
        // File to decode and time of the clip's frame.
        std::function<std::pair<QString, qint64>(const TimelineClip&, int frame)> video;
        // The picture with the clip's effects and grade.
        std::function<std::shared_ptr<const VideoFrameDescriptor>(std::shared_ptr<const VideoFrameDescriptor>,
                                                                  const TimelineClip&, int frame)> compose;
    };

    TrimPictures(ImageViewer* viewer, std::shared_ptr<FrameBufferAllocator> allocator, Handlers handlers,
                 QObject* parent = nullptr);

    void show(const TimelineWidget::TrimPreview& preview, const FrameRate& rate);
    // The viewer keeps the pictures until its next frame.
    void finish();
    bool isActive() const noexcept { return active_; }

private:
    void refresh();

    // A side with its clip as it was at the last mouse move.
    struct Side {
        bool used = false;
        TimelineClip clip;
        int frame = 0;
        std::unique_ptr<PartnerFrameSource> decoder;
        // Last composed picture, for a side that did not change.
        std::shared_ptr<const VideoFrameDescriptor> raw;
        std::shared_ptr<const VideoFrameDescriptor> composed;
    };

    ImageViewer* viewer_;
    std::shared_ptr<FrameBufferAllocator> allocator_;
    Handlers handlers_;
    std::array<Side, 2> sides_;
    std::array<QString, 2> captions_;
    QString distance_;
    bool active_ = false;
};
