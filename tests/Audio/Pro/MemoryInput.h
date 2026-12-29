#pragma once

#include "backend/Audio/Record/AudioInput.h"

#include <mutex>
#include <utility>

// An input with two channels whose samples the test gives.
namespace protests {

class MemoryInput final : public AudioInput {
public:
    explicit MemoryInput(int rate, MemoryInput** self) : rate_(rate) { *self = this; }
    std::vector<Device> devices() const override { return {{QStringLiteral("in"), QStringLiteral("Memory")}}; }
    std::vector<QString> inputs(const QString&) const override { return {QStringLiteral("1"), QStringLiteral("2")}; }
    int start(const QString& device, const std::vector<int>&, Callbacks callbacks, QString* error) override {
        if (device != QStringLiteral("in")) {
            *error = QStringLiteral("not there");
            return 0;
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        callbacks_ = std::move(callbacks);
        return rate_;
    }
    void stop() override {
        const std::lock_guard<std::mutex> lock(mutex_);
        callbacks_ = {};
    }
    // From any thread; not started: nobody hears it.
    void push(const float* samples, int frames) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (callbacks_.captured) {
            callbacks_.captured(samples, frames);
        }
    }
    void fail() { callbacks_.failed(QStringLiteral("unplugged")); }

private:
    std::mutex mutex_;
    int rate_;
    Callbacks callbacks_;
};

} // namespace protests
