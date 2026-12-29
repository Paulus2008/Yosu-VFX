#pragma once

#include "VideoStreamDecoder.h"
#include "backend/Memory/MemoryTierManager.h"

#include <QString>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

// Decoded frames around the playhead of one long-GOP source, for scrubbing
// and reverse playback: inside a cached GOP every frame is a lookup, not a
// decode. Sorted by timestamp; times and sizes lie in their own arrays, so
// lookups touch no picture data.
//
// Bounded by bytes. A full cache gives up the frame that is needed last: in
// reverse playback the ones after the playhead, else the farthest one.
//
// Frames in blocks of an allocator belong to the MemoryTierManager: they may
// lie on the scratch drive, and the next ones in the direction of play are
// fetched back before they are asked for. With the drive the cache holds a
// whole GOP even at 8K (about 100 MB per frame).
class GopCache final {
public:
    static constexpr int FramesAhead = 6; // fetched back from the drive
    static constexpr int SpilledFrames = 64; // a GOP, if the drive takes it

    explicit GopCache(qint64 maximumBytes, std::shared_ptr<MemoryTierManager> memory = nullptr)
        : baseBytes_(maximumBytes), maximumBytes_(maximumBytes), memory_(std::move(memory)) {}

    // Where frames that come back from the drive go.
    void setAllocator(std::shared_ptr<FrameBufferAllocator> allocator) { allocator_ = std::move(allocator); }

    // The frame of `path` shown at `positionUs`, or none. Waits for the
    // drive if the frame is there.
    std::optional<DecodedFrame> find(const QString& path, qint64 positionUs) {
        if (path != path_ || times_.empty()) {
            return std::nullopt;
        }
        const auto after = std::upper_bound(times_.begin(), times_.end(), positionUs);
        auto index = static_cast<std::size_t>(after - times_.begin());
        if (index >= frames_.size() || !frames_[index].frame.covers(positionUs)) {
            if (index == 0 || !frames_[index - 1].frame.covers(positionUs)) {
                return std::nullopt;
            }
            --index;
        }
        std::optional<DecodedFrame> frame = frames_[index].picture();
        if (!frame) {
            erase(index); // lost on the drive: decoded again
        }
        return frame;
    }

    // Starts over for another source or position.
    void reset(const QString& path) {
        path_ = path;
        times_.clear();
        sizes_.clear();
        frames_.clear();
        bytes_ = 0;
        maximumBytes_ = baseBytes_;
    }

    // The playhead the next insert() keeps frames around.
    void setPlayhead(qint64 positionUs, bool reverse) {
        const bool backwards = reverse || positionUs < playheadUs_;
        playheadUs_ = positionUs;
        reverse_ = reverse;
        const auto at = std::lower_bound(times_.begin(), times_.end(), positionUs) - times_.begin();
        const std::ptrdiff_t step = backwards ? -1 : 1;
        for (std::ptrdiff_t i = 0; i < FramesAhead; ++i) {
            const std::ptrdiff_t index = at + i * step;
            if (index >= 0 && index < static_cast<std::ptrdiff_t>(frames_.size())) {
                frames_[static_cast<std::size_t>(index)].block.prefetch();
            }
        }
    }

    // False: the frame does not fit, because every cached one is needed
    // earlier. A frame that is there already counts as stored.
    bool insert(const DecodedFrame& frame) {
        const qint64 timeUs = frame.picture.ptsUs;
        const auto position = std::lower_bound(times_.begin(), times_.end(), timeUs);
        if (position != times_.end() && *position == timeUs) {
            return true;
        }
        const auto index = position - times_.begin();
        const qint64 size = std::max<qint64>(1, frame.picture.uploadSizeBytes());
        if (memory_ && memory_->canSpill()) {
            maximumBytes_ = std::max(baseBytes_, std::min(size * SpilledFrames,
                                                          static_cast<qint64>(memory_->capacity() / 2)));
        }
        times_.insert(position, timeUs);
        sizes_.insert(sizes_.begin() + index, size);
        frames_.insert(frames_.begin() + index, Entry(frame, memory_.get(), allocator_));
        bytes_ += size;
        bool stored = true;
        while (!times_.empty() && (bytes_ > maximumBytes_ || (memory_ && times_.size() > 1 && !memory_->fits(0)))) {
            const bool last = neededLast();
            const std::size_t victim = last ? times_.size() - 1 : 0;
            stored = stored && times_[victim] != timeUs;
            erase(victim);
        }
        return stored;
    }

    const QString& path() const noexcept { return path_; }
    bool isEmpty() const noexcept { return times_.empty(); }
    int size() const noexcept { return static_cast<int>(times_.size()); }
    qint64 bytes() const noexcept { return bytes_; } // in RAM and on the drive
    qint64 maximumBytes() const noexcept { return maximumBytes_; }
    // Start of the first cached frame, -1 if empty.
    qint64 firstUs() const noexcept { return times_.empty() ? -1 : times_.front(); }
    qint64 lastUs() const noexcept { return times_.empty() ? -1 : times_.back(); }
    // Bytes of the frames before the playhead.
    qint64 bytesBeforePlayhead() const noexcept {
        qint64 sum = 0;
        for (std::size_t index = 0; index < times_.size() && times_[index] < playheadUs_; ++index) {
            sum += sizes_[index];
        }
        return sum;
    }

private:
    // A frame whose pixels the manager keeps: `frame` without them, and
    // where its planes begin in the block.
    struct Entry {
        Entry(const DecodedFrame& decoded, MemoryTierManager* memory,
              const std::shared_ptr<FrameBufferAllocator>& allocator)
            : frame(decoded) {
            VideoFrameDescriptor& picture = frame.picture;
            if (!memory || !allocator || !picture.planeBlock || !picture.planeData.isEmpty()) {
                return;
            }
            const std::uint8_t* base = picture.planeBlock->data;
            block = memory->put(picture.planeBlock, picture.planeBlock->size, allocator);
            if (!block) {
                return;
            }
            for (std::size_t i = 0; i < picture.externalPlanes.size(); ++i) {
                offsets[i] = picture.externalPlanes[i] ? picture.externalPlanes[i] - base : -1;
            }
            alpha = picture.alphaPlane ? picture.alphaPlane - base : -1;
            picture.externalPlanes = {};
            picture.alphaPlane = nullptr;
            picture.planeBlock.reset();
            picture.avFrame.reset();
        }

        std::optional<DecodedFrame> picture() const {
            if (!block) {
                return frame;
            }
            TierBlock::Data data = block.acquire();
            if (!data) {
                return std::nullopt;
            }
            DecodedFrame result = frame;
            for (std::size_t i = 0; i < offsets.size(); ++i) {
                result.picture.externalPlanes[i] = offsets[i] >= 0 ? data->data + offsets[i] : nullptr;
            }
            result.picture.alphaPlane = alpha >= 0 ? data->data + alpha : nullptr;
            result.picture.planeBlock = std::move(data);
            return result;
        }

        DecodedFrame frame;
        TierBlock block;
        std::array<std::ptrdiff_t, 3> offsets{};
        std::ptrdiff_t alpha = -1;
    };

    // Which end is needed last: true = the latest frame.
    bool neededLast() const noexcept {
        const qint64 before = playheadUs_ - times_.front();
        const qint64 after = times_.back() - playheadUs_;
        return reverse_ ? after > 0 : after >= before;
    }

    void erase(std::size_t index) {
        const auto offset = static_cast<std::ptrdiff_t>(index);
        bytes_ -= sizes_[index];
        times_.erase(times_.begin() + offset);
        sizes_.erase(sizes_.begin() + offset);
        frames_.erase(frames_.begin() + offset);
    }

    const qint64 baseBytes_;
    qint64 maximumBytes_;
    std::shared_ptr<MemoryTierManager> memory_;
    std::shared_ptr<FrameBufferAllocator> allocator_;
    qint64 bytes_ = 0;
    qint64 playheadUs_ = 0;
    bool reverse_ = false;
    QString path_;
    std::vector<qint64> times_;
    std::vector<qint64> sizes_;
    std::vector<Entry> frames_;
};
