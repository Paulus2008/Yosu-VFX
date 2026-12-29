#pragma once

#include "backend/Color/ColorManagement.h"
#include "backend/Effects/Stack/EffectChain.h"
#include "backend/Footage/FootageReader.h"

#include <QImage>
#include <QString>

#include <cstdint>
#include <functional>

// The footage behind an analysis request of a chain, as the host knows it:
// file, time bases and the conversion into the working space.
struct AnalysisFootage {
    // `still`: the loaded picture of a still, else null. A video without a
    // known time base counts in timeline frames.
    static AnalysisFootage of(const QString& path, const QImage& still, const MediaTimebase& timebase,
                              const FrameRate& timelineRate, FrameRateConversion conversion,
                              const ColorTransformRequest& color);

    FootageReader::Options reader;
    std::function<QImage(const QImage&)> toWorking; // thread-safe, RGBA32FPx4
    QString colorKey; // changes with the conversion
};

// One job of an AnalysisSource: a matte or a clean plate of one frame.
struct AnalysisRequest {
    AnalysisRequest(const EffectMediaRequest& media, const AnalysisFootage& footage);

    EffectMediaRequest media; // isAnalysis()
    AnalysisFootage footage;
    std::int64_t sourceFrame = 0; // the source's own frame
    // Source frames one timeline frame moves on by at most.
    std::int64_t frameStep = 1;
    QString stream; // footage and settings, the same for all frames
    QString key;    // stream, frame and what changes with it
};

// Computes the pictures of one kind of request. Lives on one thread.
class FrameAnalysis {
public:
    virtual ~FrameAnalysis() = default;
    // Null with *error set.
    virtual QImage run(const AnalysisRequest& request, QString* error) = 0;
};
