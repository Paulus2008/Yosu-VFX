#pragma once

#include "AnalysisRequest.h"
#include "FootageReaders.h"
#include "backend/Keying/TemporalPlate.h"

// Clean plates from neighbouring frames: footage in the working space,
// TemporalPlate. The result is RGBA16FPx4, alpha 0 = the screen is covered
// in all of them.
class PlateAnalysis final : public FrameAnalysis {
public:
    static constexpr int Height = 540; // px; the screen itself is smooth

    QImage run(const AnalysisRequest& request, QString* error) override;

private:
    FootageReaders footage_;
    TemporalPlate plate_;
};
