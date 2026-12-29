#include "TrimPictures.h"

#include "ImageViewer.h"
#include "PartnerFrameSource.h"
#include "backend/Time/TimeText.h"

#include <utility>

TrimPictures::TrimPictures(ImageViewer* viewer, std::shared_ptr<FrameBufferAllocator> allocator, Handlers handlers,
                           QObject* parent)
    : QObject(parent), viewer_(viewer), allocator_(std::move(allocator)), handlers_(std::move(handlers)) {}

void TrimPictures::show(const TimelineWidget::TrimPreview& preview, const FrameRate& rate) {
    active_ = true;
    const std::array<const TimelineWidget::TrimPreview::Picture*, 2> pictures{&preview.outgoing, &preview.incoming};
    const bool slip = preview.tool == TrimTool::Slip;
    for (std::size_t index = 0; index < sides_.size(); ++index) {
        Side& side = sides_[index];
        const TimelineClip* clip = pictures[index]->clip;
        side.used = clip != nullptr;
        captions_[index].clear();
        if (!clip) {
            continue;
        }
        side.clip = *clip;
        side.frame = pictures[index]->frame;
        const QString kind = (index == 0) != slip ? tr("Out") : tr("In");
        const std::int64_t sourceFrame = rate.frameAt(clip->sourceTimeAt(side.frame, rate));
        captions_[index] = tr("%1  %2  %3").arg(kind, TimelineWidget::clipName(*clip), frameTimecode(sourceFrame, rate));
    }
    distance_ = frameDeltaTimecode(preview.distance, rate);
    refresh();
}

void TrimPictures::refresh() {
    ImageViewer::SplitView split;
    split.captions = captions_;
    split.centre = distance_;
    for (std::size_t index = 0; index < sides_.size(); ++index) {
        Side& side = sides_[index];
        if (!side.used) {
            continue;
        }
        std::shared_ptr<const VideoFrameDescriptor> raw = handlers_.still(QString::fromStdString(side.clip.sourcePath));
        if (!raw) {
            if (!side.decoder) {
                side.decoder = std::make_unique<PartnerFrameSource>(allocator_);
                side.decoder->setReadyHandler([this] {
                    if (active_) {
                        refresh();
                    }
                });
            }
            const auto [path, positionUs] = handlers_.video(side.clip, side.frame);
            raw = side.decoder->frame(path, positionUs);
        }
        // The side that stands still keeps its picture (no work on the GPU).
        if (raw != side.raw || !side.composed) {
            side.raw = raw;
            side.composed = raw ? handlers_.compose(raw, side.clip, side.frame) : nullptr;
        }
        split.frames[index] = side.composed;
    }
    viewer_->setSplitView(std::move(split));
}

void TrimPictures::finish() {
    active_ = false;
    sides_ = {};
}
