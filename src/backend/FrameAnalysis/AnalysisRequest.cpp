#include "AnalysisRequest.h"

#include "backend/Effects/Stack/MatteRequest.h"
#include "backend/Effects/Stack/PlateRequest.h"
#include "backend/Matting/MatteEngine.h"

#include <algorithm>

AnalysisFootage AnalysisFootage::of(const QString& path, const QImage& still, const MediaTimebase& timebase,
                                    const FrameRate& timelineRate, FrameRateConversion conversion,
                                    const ColorTransformRequest& color) {
    AnalysisFootage footage;
    footage.reader.path = path;
    footage.reader.still = still;
    footage.reader.timelineRate = timelineRate;
    if (still.isNull()) {
        footage.reader.sourceRate = timebase.rate.isValid() ? timebase.rate : timelineRate;
        footage.reader.sourceFrameCount = timebase.frameCount;
    }
    footage.reader.conversion = conversion;
    footage.colorKey = color.inputColorSpace + QLatin1Char('>') + color.workingColorSpace;
    // Float pictures (EXR) are in the working space already.
    footage.toWorking = [color](const QImage& image) {
        return image.format() == QImage::Format_RGBA32FPx4 ? image : ColorManagement::instance().toWorking(image, color);
    };
    return footage;
}

AnalysisRequest::AnalysisRequest(const EffectMediaRequest& mediaRequest, const AnalysisFootage& source)
    : media(mediaRequest), footage(source) {
    const FootageReader::Options& reader = footage.reader;
    sourceFrame = FootageReader::sourceFrameOf(reader, media.frame);
    if (reader.sourceRate.isValid() && reader.timelineRate.isValid()) {
        const std::int64_t numerator = reader.sourceRate.num * reader.timelineRate.den;
        const std::int64_t denominator = reader.sourceRate.den * reader.timelineRate.num;
        frameStep = std::max<std::int64_t>(1, (numerator + denominator - 1) / denominator);
    }
    QString settings;
    if (media.matte) {
        settings = QStringLiteral("matte|%1|%2|%3|%4")
                       .arg(media.matte->model)
                       .arg(MatteEngine::revisionOf(media.matte->model))
                       .arg(media.matte->size)
                       .arg(static_cast<int>(media.matte->range));
    } else if (media.plate) {
        settings = QStringLiteral("plate|%1|%2|%3|%4")
                       .arg(media.plate->screen)
                       .arg(static_cast<double>(media.plate->threshold))
                       .arg(static_cast<double>(media.plate->softness))
                       .arg(media.plate->range);
    }
    stream = QStringLiteral("%1|%2|%3|%4/%5|%6/%7")
                 .arg(settings, reader.path, footage.colorKey)
                 .arg(reader.sourceRate.num).arg(reader.sourceRate.den)
                 .arg(reader.timelineRate.num).arg(reader.timelineRate.den);
    if (!reader.still.isNull()) {
        stream += QStringLiteral("|%1").arg(reader.still.cacheKey());
    }
    // media.media also holds the masks of the node at this frame.
    key = QStringLiteral("%1|%2|%3").arg(stream).arg(sourceFrame).arg(media.media);
}
