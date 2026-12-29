#pragma once

#include "DeviceClock.h"
#include "backend/Audio/Playback/DirectOutput.h"

#include <QString>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace fxtest {

// An audio device in memory: it has `channels` outputs, pulls 480 frames every
// 10 ms on a thread of its own, as a real one does, and keeps what it was
// given, until it is told to fail. Its id is "memory". With a buffer it runs that
// far ahead of what is heard, as every real device does.
class MemoryOutput final : public DirectOutput {
public:
    struct Record {
        std::atomic<bool> fail{false};
        std::atomic<int> starts{0};
        std::atomic<bool> running{false};
        std::atomic<int> playChannels{0};
        std::atomic<int> first{-1}; // output of the first channel
        std::array<std::atomic<float>, 16> last{}; // newest sample per channel

        // Interleaved samples since the last call.
        std::vector<float> take() {
            const std::lock_guard lock(mutex);
            return std::exchange(heard, {});
        }
        std::mutex mutex;
        std::vector<float> heard;
    };
    static QString id() { return QStringLiteral("memory"); }

    MemoryOutput(int channels, std::shared_ptr<Record> record, int bufferFrames = 0)
        : channels_(channels), bufferFrames_(bufferFrames), record_(std::move(record)) {}
    ~MemoryOutput() override { stop(); }

    std::vector<Device> devices() const override { return {{id(), QStringLiteral("Memory")}}; }
    std::vector<QString> outputs(const QString&) const override {
        return std::vector<QString>(static_cast<std::size_t>(channels_), QStringLiteral("Out"));
    }
    std::optional<Format> findFormat(const QString& device, int channels, std::uint32_t) const override {
        if (device != id() || channels > channels_) {
            return std::nullopt;
        }
        return Format{48000, channels_, SampleType::Int24, 0};
    }
    bool start(const QString&, const Format&, const std::vector<int>& routing, Callbacks callbacks, QString*) override {
        stop();
        stop_ = false;
        const auto channels = static_cast<int>(routing.size());
        record_->first = routing[0];
        record_->playChannels = channels;
        record_->running = true;
        ++record_->starts;
        thread_ = std::thread([this, channels, callbacks = std::move(callbacks)] {
            std::vector<float> samples(static_cast<std::size_t>(480 * channels));
            std::int64_t written = 0;
            DeviceClock clock;
            const auto begin = std::chrono::steady_clock::now();
            while (!stop_) {
                if (record_->fail) {
                    callbacks.failed(QStringLiteral("unplugged"));
                    return;
                }
                callbacks.render(samples.data(), 480);
                written += 480;
                for (int channel = 0; channel < channels; ++channel) {
                    record_->last[static_cast<std::size_t>(channel)] =
                        samples[static_cast<std::size_t>(479 * channels + channel)];
                }
                {
                    const std::lock_guard lock(record_->mutex);
                    record_->heard.insert(record_->heard.end(), samples.begin(), samples.end());
                }
                const std::int64_t heard = std::max<std::int64_t>(0, written - bufferFrames_);
                clock.sleepUntil(begin + std::chrono::milliseconds(heard / 48));
                callbacks.position(heard * 1000 / 48, written - heard);
            }
        });
        return true;
    }
    void stop() override {
        stop_ = true;
        if (thread_.joinable()) {
            thread_.join();
        }
        record_->running = false;
    }

private:
    int channels_;
    int bufferFrames_;
    std::shared_ptr<Record> record_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

} // namespace fxtest
