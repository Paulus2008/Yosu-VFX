#pragma once

#include "TrackAnalyzer.h"
#include "backend/Footage/FootageReader.h"

// The footage of a tracker as luma at the analysis size (FootageReader does
// the decoding).
class LumaFrameReader final : public TrackFrameSource {
public:
    using Options = FootageReader::Options;

    bool open(const Options& options, QString* error = nullptr);
    bool isOpen() const noexcept { return reader_.isOpen(); }
    // Size of the analysis pictures.
    int width() const noexcept { return reader_.size().width(); }
    int height() const noexcept { return reader_.size().height(); }

    std::optional<LumaImage> luma(std::int64_t frame) override;
    std::int64_t sourceFrameOf(std::int64_t frame) const override;
    std::uint64_t identity() const override { return identity_; }

    // Diagnostics and tests.
    int rotationDegrees() const noexcept { return reader_.rotationDegrees(); }
    int seeks() const noexcept { return reader_.seeks(); }
    int decodedFrames() const noexcept { return reader_.decodedFrames(); }

private:
    FootageReader reader_;
    std::uint64_t identity_ = 0;
};
