#pragma once

#include "AudioPeaks.h"
#include "backend/Audio/Decode/AudioSourceRef.h"

#include <QObject>

#include <condition_variable>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

// Fine peaks for a timeline that is zoomed in further than the envelope of a
// whole source can show (AudioPeakCache): blocks of BlockFrames frames with
// one peak per FramesPerPeak, read when they are first asked for. A worker of
// its own decodes them, so a long analysis never keeps a zoom waiting; it
// reads the newest request first and forgets the oldest ones when the view
// moves on. The few blocks a window shows stay in memory.
//
// find() and the handler run on the thread that owns the cache (GUI thread).
class AudioDetailCache final : public QObject {
public:
    using Block = std::shared_ptr<const AudioPeaks>;
    static constexpr int FramesPerPeak = 8;
    static constexpr int BlockFrames = 1 << 16;
    static constexpr std::size_t MaximumBytes = 16U << 20U;
    static constexpr std::size_t MaximumRequests = 32;

    explicit AudioDetailCache(QObject* parent = nullptr);
    ~AudioDetailCache() override;

    // Called when a block has arrived.
    void setReadyHandler(std::function<void()> handler) { ready_ = std::move(handler); }
    // The block `index` (frames index * BlockFrames on, at `sampleRate`), or
    // null: then it is on its way. A block that cannot be read has an error.
    Block find(const AudioSourceRef& source, qint64 index, int sampleRate);
    // Drops the blocks of a file (it was removed or changed).
    void forget(const QString& path);
    std::size_t bytes() const noexcept { return bytes_; }

private:
    struct Key {
        AudioSourceRef source;
        qint64 index = 0;
        int sampleRate = 0;
        bool operator==(const Key& other) const {
            return index == other.index && sampleRate == other.sampleRate && source == other.source;
        }
    };
    struct Entry {
        Key key;
        Block block;
    };
    void run();
    void store(const Key& key, Block block, std::uint64_t revision);

    std::function<void()> ready_;
    std::list<Entry> blocks_; // most recently used first
    std::size_t bytes_ = 0;

    std::mutex mutex_;
    std::condition_variable wake_;
    std::vector<Key> requests_; // the newest last
    std::vector<Key> underway_; // taken by the worker, not yet stored
    std::uint64_t revision_ = 0; // counts forget(): what was read before is of the old file
    bool stopping_ = false;
    std::thread worker_;
};
