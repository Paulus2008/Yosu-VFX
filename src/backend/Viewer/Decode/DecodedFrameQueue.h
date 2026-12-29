#pragma once

#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <QString>

#include <algorithm>
#include <vector>

// Bounded store of frames the decoder thread decoded ahead of the playhead
// (playback prefetch) or before a cut (first frame of the next clip).
//
// Bounded twice: by frame count and by bytes, because each frame holds a
// decoder buffer (with zero-copy: a block of the GPU host-frame pool). When
// the queue is full, insert() refuses and prefetching pauses until the
// playhead consumes or drops frames; nothing grows without limit.
class DecodedFrameQueue final {
public:
    DecodedFrameQueue(int maximumFrames, qint64 maximumBytes) noexcept
        : maximumFrames_(std::max(1, maximumFrames)), maximumBytes_(maximumBytes) {}

    // The frame of `path` that covers positionUs (nearest within half a frame
    // duration, the decoder's own matching rule), else null.
    const VideoFrameDescriptor* find(const QString& path, qint64 positionUs) const {
        for (const Entry& entry : entries_) {
            if (entry.path == path && covers(entry, positionUs)) {
                return &entry.frame;
            }
        }
        return nullptr;
    }

    // Duration of the frame find() returns, 0 if none.
    qint64 durationUs(const QString& path, qint64 positionUs) const {
        for (const Entry& entry : entries_) {
            if (entry.path == path && covers(entry, positionUs)) {
                return entry.durationUs;
            }
        }
        return 0;
    }

    bool contains(const QString& path, qint64 positionUs) const {
        return find(path, positionUs) != nullptr;
    }

    // False (and nothing stored) when full or when the frame is already there.
    // `beyondBounds`: also when full, for the one first frame after a cut.
    // Making room instead would cost a seek: the decoder that plays has passed
    // the frames in here.
    bool insert(const QString& path, qint64 durationUs, const VideoFrameDescriptor& frame, bool beyondBounds = false) {
        if (frame.ptsUs < 0 || contains(path, frame.ptsUs)) {
            return false;
        }
        const qint64 frameBytes = std::max<qint64>(frame.uploadSizeBytes(), 1);
        if (!beyondBounds && (static_cast<int>(entries_.size()) >= maximumFrames_ ||
                              (!entries_.empty() && bytes_ + frameBytes > maximumBytes_))) {
            return false;
        }
        entries_.push_back({path, frame.ptsUs, std::max<qint64>(1, durationUs), frameBytes, frame});
        bytes_ += frameBytes;
        return true;
    }

    // Keeps what forward playback at `positionUs` still needs: frames of
    // `path` from there up to `windowUs` ahead, and the prepared first frame
    // of the next cut (`cutPath` at `cutUs`, which may be the same file).
    void retainWindow(const QString& path, qint64 positionUs, qint64 windowUs, const QString& cutPath,
                      qint64 cutUs) {
        removeIf([&](const Entry& entry) {
            const bool ahead = entry.path == path && entry.ptsUs + entry.durationUs / 2 >= positionUs &&
                               entry.ptsUs <= positionUs + windowUs;
            return !ahead && !(entry.path == cutPath && covers(entry, cutUs));
        });
    }

    void clear() {
        entries_.clear();
        bytes_ = 0;
    }

    bool full() const noexcept {
        return static_cast<int>(entries_.size()) >= maximumFrames_ || bytes_ >= maximumBytes_;
    }
    int size() const noexcept { return static_cast<int>(entries_.size()); }
    qint64 bytes() const noexcept { return bytes_; }

private:
    struct Entry {
        QString path;
        qint64 ptsUs = 0;
        qint64 durationUs = 1;
        qint64 bytes = 0;
        VideoFrameDescriptor frame;
    };

    static bool covers(const Entry& entry, qint64 positionUs) {
        const qint64 distance = entry.ptsUs > positionUs ? entry.ptsUs - positionUs
                                                         : positionUs - entry.ptsUs;
        return 2 * distance <= entry.durationUs;
    }

    template <typename Predicate>
    void removeIf(Predicate predicate) {
        const auto end = std::remove_if(entries_.begin(), entries_.end(), predicate);
        entries_.erase(end, entries_.end());
        bytes_ = 0;
        for (const Entry& entry : entries_) {
            bytes_ += entry.bytes;
        }
    }

    int maximumFrames_;
    qint64 maximumBytes_;
    qint64 bytes_ = 0;
    std::vector<Entry> entries_;
};
