#pragma once

#include <QtGlobal>

#include <algorithm>

// Output latency of an audio device: how far the samples the backend reports
// as processed (QAudioSink::processedUSecs) run ahead of what the speaker has
// actually played.
//
// A measurement starts at an anchor: the moment the device starts pulling
// (a new sink), or resumes after it drained its buffer (an underrun). From
// then on the speaker can have played at most the elapsed wall time, so
//     latency >= (processed - processedAtAnchor) - elapsed
// and the maximum of that over a short window is the estimate. Headphones,
// Bluetooth (often 150-250 ms) and a backend reset each have their own
// latency, so the owner calls begin() again on every device change or reset;
// the estimate is kept unchanged outside the window.
class DeviceLatencyEstimator final {
public:
    DeviceLatencyEstimator(qint64 windowUs, qint64 maximumUs) noexcept
        : windowUs_(windowUs), maximumUs_(maximumUs) {}

    // Starts a new measurement. The previous estimate is dropped: right after
    // the anchor the device has nothing queued that is not accounted for.
    void begin(qint64 anchorNs, qint64 processedAtAnchorUs) noexcept {
        anchorNs_ = anchorNs;
        processedAtAnchorUs_ = processedAtAnchorUs;
        latencyUs_ = 0;
        active_ = true;
        ++measurements_;
    }

    // Feeds a processed-position report; returns the current estimate.
    qint64 observe(qint64 processedUs, qint64 nowNs) noexcept {
        if (active_) {
            const qint64 elapsedUs = std::max<qint64>(0, (nowNs - anchorNs_) / 1000);
            if (elapsedUs < windowUs_) {
                latencyUs_ = std::clamp<qint64>(
                    std::max(latencyUs_, processedUs - processedAtAnchorUs_ - elapsedUs), 0,
                    maximumUs_);
            } else {
                active_ = false;
            }
        }
        return latencyUs_;
    }

    qint64 latencyUs() const noexcept { return latencyUs_; }
    // True while the window of the last begin() is open.
    bool measuring() const noexcept { return active_; }
    // Number of begin() calls: each device change or reset adds one.
    int measurements() const noexcept { return measurements_; }

private:
    qint64 windowUs_;
    qint64 maximumUs_;
    qint64 anchorNs_ = 0;
    qint64 processedAtAnchorUs_ = 0;
    qint64 latencyUs_ = 0;
    bool active_ = false;
    int measurements_ = 0;
};
