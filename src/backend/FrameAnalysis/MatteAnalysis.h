#pragma once

#include "AnalysisRequest.h"
#include "FootageReaders.h"
#include "backend/Matting/MatteEngine.h"

#include <utility>

// AI mattes: footage, masks of the node as a trimap, network.
// The result is Grayscale16 with the aspect of the footage.
class MatteAnalysis final : public FrameAnalysis {
public:
    explicit MatteAnalysis(MatteEngine::LoadingHandler loading = {}) : engine_(std::move(loading)) {}
    QImage run(const AnalysisRequest& request, QString* error) override;

private:
    FootageReaders footage_;
    MatteEngine engine_;
};
