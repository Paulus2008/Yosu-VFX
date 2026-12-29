#include "MatteAnalysis.h"

#include "backend/Effects/Stack/MatteRequest.h"

#include <QCoreApplication>

#include <algorithm>
#include <cmath>

namespace {

QString tr(const char* text) { return QCoreApplication::translate("Matting", text); }

// The alpha of a mask chain over the footage (working space), 0..1 per
// pixel; empty with *error if it needs other pictures.
std::vector<float> maskOf(const EffectChain& chain, const EffectMediaRequest& media, const QImage& working,
                          QString* error) {
    std::vector<QImage> pictures;
    for (const EffectMediaRequest& other : chain.media()) {
        if (other.media != media.matte->footage || other.frame != media.frame || other.isAnalysis() ||
            other.isRendered()) {
            *error = tr("The Trimap, Core and Garbage of this network can only read the footage of the node itself.");
            return {};
        }
        pictures.push_back(working);
    }
    const QImage result = chain.applyReference(working, pictures);
    std::vector<float> mask;
    mask.reserve(static_cast<std::size_t>(working.width()) * static_cast<std::size_t>(working.height()));
    for (int y = 0; y < result.height(); ++y) {
        const auto* row = reinterpret_cast<const float*>(result.constScanLine(y));
        for (int x = 0; x < result.width(); ++x) {
            mask.push_back(std::clamp(row[4 * x + 3], 0.0F, 1.0F));
        }
    }
    return mask;
}

QImage trimapOf(const AnalysisRequest& request, const QImage& picture, QString* error) {
    const MatteGuides* guides = request.media.guides.get();
    if (!guides || guides->isEmpty()) {
        return {};
    }
    const QImage small = picture.scaled(MatteGuideSize, MatteGuideSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    const QImage working = request.footage.toWorking ? request.footage.toWorking(small)
                                                     : small.convertToFormat(QImage::Format_RGBA32FPx4);
    const auto evaluate = [&](const std::shared_ptr<const EffectChain>& chain) {
        return chain && error->isEmpty() ? maskOf(*chain, request.media, working, error) : std::vector<float>();
    };
    const std::vector<float> trimap = evaluate(guides->trimap);
    const std::vector<float> core = evaluate(guides->core);
    const std::vector<float> garbage = evaluate(guides->garbage);
    if (!error->isEmpty()) {
        return {};
    }
    QImage result(working.size(), QImage::Format_Grayscale8);
    std::size_t i = 0;
    for (int y = 0; y < result.height(); ++y) {
        uchar* row = result.scanLine(y);
        for (int x = 0; x < result.width(); ++x, ++i) {
            // Networks are trained on three values.
            const float value = trimap.empty() ? 0.5F : trimap[i];
            row[x] = value > 0.95F ? 255 : value < 0.05F ? 0 : 128;
            if (!core.empty() && core[i] > 0.5F) {
                row[x] = 255;
            }
            if (!garbage.empty() && garbage[i] > 0.5F) {
                row[x] = 0;
            }
        }
    }
    return result;
}

} // namespace

QImage MatteAnalysis::run(const AnalysisRequest& request, QString* error) {
    const MatteRequest& matte = *request.media.matte;
    // The model first: without one nothing is decoded.
    if (*error = MatteEngine::problemOf(matte.model); !error->isEmpty()) {
        return {};
    }
    const QImage picture = footage_.frame(request.footage.reader, matte.size, request.media.frame, error);
    if (picture.isNull()) {
        return {};
    }
    MatteEngine::Inputs inputs;
    inputs.trimap = [&](QString* reason) { return trimapOf(request, picture, reason); };
    inputs.stream = request.stream;
    inputs.frame = request.sourceFrame;
    inputs.largestStep = request.frameStep;
    return engine_.run(matte, picture, inputs, error);
}
