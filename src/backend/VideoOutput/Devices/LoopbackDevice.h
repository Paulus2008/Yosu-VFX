#pragma once

#include "PacedDevice.h"

#include <deque>
#include <mutex>

// An output that goes nowhere: it runs like a card and keeps the last seconds
// of what it was given, for tests and to try the output without hardware.
class LoopbackDevice final : public PacedDevice {
public:
    struct Captured {
        std::shared_ptr<const OutputPicture> picture;
        OutputTimecode timecode;
        std::vector<std::int32_t> samples; // interleaved
    };
    static constexpr std::size_t KeptFrames = 240;
    static constexpr std::size_t KeptPictures = 2; // the memory behind them is needed again

    ~LoopbackDevice() override { stop(); }
    QString id() const override { return QStringLiteral("loopback"); }
    QString name() const override { return QStringLiteral("Loopback (no hardware)"); }
    std::vector<OutputFormat> formats() const override { return OutputFormat::common({OutputPacking::Yuv422, OutputPacking::Rgb444, OutputPacking::Deep422}); }
    bool start(const OutputFormat& format, int channels, Callbacks callbacks, QString* error) override;

    // What came since the last call, oldest first; older pictures are gone. Any thread.
    std::vector<Captured> take();

private:
    void deliver(const Frame& frame) override;

    int channels_ = 2;
    std::mutex mutex_;
    std::deque<Captured> captured_;
};
