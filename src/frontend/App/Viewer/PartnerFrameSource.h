#pragma once

#include "backend/Viewer/Decode/DecodeResolution.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <QObject>
#include <QString>

#include <functional>
#include <memory>

class FFmpegVideoDecoder;

// Second picture of a transition in the viewer when the partner clip is a
// video: decodes it on its own decoder, next to the viewer's main one.
// frame() answers at once with the last decoded frame of that source (it may
// lag a little while playing) and asks for the wanted one; the ready handler
// fires when a new frame arrived, so the viewer composes the frame again. The
// export decodes partners itself.
class PartnerFrameSource final : public QObject {
public:
    using ReadyHandler = std::function<void()>;

    // `allocator`: GPU-readable frame memory (may be null).
    explicit PartnerFrameSource(std::shared_ptr<FrameBufferAllocator> allocator = {},
                                QObject* parent = nullptr);

    void setReadyHandler(ReadyHandler handler);
    // positionUs: exact source time of the wanted frame. toleranceUs < 0:
    // the latest frame of `path` (transitions: may lag while playing);
    // otherwise only a frame within toleranceUs of positionUs. Null until the
    // source delivered its first frame.
    std::shared_ptr<const VideoFrameDescriptor> frame(const QString& path, qint64 positionUs,
                                                      qint64 toleranceUs = -1);
    // The picture asked for last has not arrived.
    bool isWaiting() const { return latestPath_ != requestedPath_ || latestUs_ != requestedUs_; }
    // As VideoPreview::setResolution().
    void setResolution(DecodeResolutionPolicy resolution, bool playing);
    void clear();

private:
    FFmpegVideoDecoder* decoder_ = nullptr;
    ReadyHandler readyHandler_;
    QString requestedPath_;
    qint64 requestedUs_ = -1;
    quint64 generation_ = 0;
    DecodeResolutionPolicy resolution_ = DecodeResolution::ForceFull;
    QString latestPath_;
    qint64 latestUs_ = -1;
    std::shared_ptr<const VideoFrameDescriptor> latest_;
};
