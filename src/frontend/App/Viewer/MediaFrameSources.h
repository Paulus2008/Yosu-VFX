#pragma once

#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"
#include "backend/Viewer/Decode/DecodeResolution.h"

#include <QObject>
#include <QString>

#include <functional>
#include <memory>
#include <vector>

class PartnerFrameSource;
class QTimer;

// Pictures of the videos a composed frame needs beside its main one: the clips
// that lie below and the media nodes of the Effects graph. One decoder per
// layer (PartnerFrameSource), so layers never take turns on one.
//
// beginFrame() starts a composed frame. Whatever frame() is asked for until the
// next one belongs to it and keeps its decoder; a decoder is only taken from a
// video that neither this frame nor the one before showed, the one unused for
// longest first. So the number of decoders follows the layers at the playhead
// (KeptSources without need, MaximumSources at most) and a frame with more
// layers than that lacks a layer instead of never being finished.
class MediaFrameSources final : public QObject {
public:
    using ReadyHandler = std::function<void()>;
    static constexpr int KeptSources = 4;
    static constexpr int MaximumSources = 16;
    // The other layers of a frame get this long to arrive with the first.
    static constexpr int GatherMs = 40;

    // `allocator`: GPU-readable frame memory (may be null).
    explicit MediaFrameSources(std::shared_ptr<FrameBufferAllocator> allocator = {}, QObject* parent = nullptr);
    ~MediaFrameSources() override;

    // Once for all pictures of a frame: when the last one arrived, at the
    // latest GatherMs after the first.
    void setReadyHandler(ReadyHandler handler) { readyHandler_ = std::move(handler); }

    void beginFrame();
    // Answers at once with the decoded picture within `toleranceUs` of
    // `positionUs`, the exact time in the video (0 when paused: exactly that
    // one), or null - never a picture of another time or video - and asks for
    // the wanted one. Ask for the top layer first: it is served before others.
    std::shared_ptr<const VideoFrameDescriptor> frame(const QString& path, qint64 positionUs, qint64 toleranceUs = 0);
    // Its first picture will be wanted soon: opens a decoder and decodes it.
    void prepare(const QString& path, qint64 positionUs);
    // As VideoPreview::setResolution().
    void setResolution(DecodeResolutionPolicy resolution, bool playing);
    void clear();
    int decoderCount() const noexcept { return static_cast<int>(sources_.size()); }

private:
    struct Source {
        QString path;
        qint64 positionUs = -1;
        quint64 used = 0; // frame it was last asked for
        PartnerFrameSource* decoder = nullptr;
    };
    Source* sourceFor(const QString& path, qint64 positionUs);
    void arrived();

    std::shared_ptr<FrameBufferAllocator> allocator_;
    std::vector<Source> sources_;
    ReadyHandler readyHandler_;
    QTimer* gather_ = nullptr;
    quint64 frame_ = 2; // two ahead of "never used"
    DecodeResolutionPolicy resolution_ = DecodeResolution::ForceFull;
};
