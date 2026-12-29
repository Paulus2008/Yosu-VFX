#pragma once

#include "AudioStream.h"
#include "backend/Concurrency/WakeSignal.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

// The decode thread of the streaming layer: file I/O and decoding for every
// registered AudioStream. Each round it serves the most urgent stream (a
// pending seek first, then the one with the least buffered ahead of its
// consumer) by one chunk, so a seek on one stream does not wait for another
// to fill.
//
// Without work it sleeps on a WakeSignal. The streams notify it
// themselves (lock-free, also from the audio thread): on seek(), on a jump
// detected by read() and when a read() leaves the ring below its refill
// mark. A heartbeat (HeartbeatMs) is only a fallback.
//
// add()/remove()/clear() are for control threads (GUI), never for the
// audio thread: they take a mutex the worker holds only to copy the list.
// Streams stay alive while the worker serves them (shared ownership).
class AudioStreamWorker final {
public:
    // Frames decoded per service call.
    static constexpr int ChunkFrames = 4096;
    // Longest sleep without a notification.
    static constexpr int HeartbeatMs = 50;

    AudioStreamWorker();
    ~AudioStreamWorker();
    AudioStreamWorker(const AudioStreamWorker&) = delete;
    AudioStreamWorker& operator=(const AudioStreamWorker&) = delete;

    // Attaches the worker's wake signal to `stream` (before the stream is
    // handed to its consumer) and serves it from now on.
    void add(std::shared_ptr<AudioStream> stream);
    void remove(const AudioStream* stream);
    void clear();
    // Lock-free; any thread.
    void wake() noexcept;

private:
    void run();

    mutable std::mutex mutex_;
    std::vector<std::shared_ptr<AudioStream>> streams_;
    std::atomic<std::uint64_t> generation_{0};
    std::atomic<bool> stopping_{false};
    std::shared_ptr<WakeSignal> signal_;
    std::thread thread_;
};
