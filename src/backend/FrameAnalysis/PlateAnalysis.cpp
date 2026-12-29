#include "PlateAnalysis.h"

#include <algorithm>
#include <unordered_set>

QImage PlateAnalysis::run(const AnalysisRequest& request, QString* error) {
    const FootageReader::Options& reader = request.footage.reader;
    const auto read = [&](std::int64_t frame) {
        const QImage picture = footage_.frame(reader, Height, frame, error);
        if (picture.isNull()) {
            return QImage();
        }
        return request.footage.toWorking ? request.footage.toWorking(picture)
                                         : picture.convertToFormat(QImage::Format_RGBA32FPx4);
    };
    // Every source frame once: a slower source repeats its frames, and
    // before its start and after its end there are no others.
    std::vector<std::int64_t> frames;
    std::unordered_set<std::int64_t> seen{request.sourceFrame};
    for (const std::int64_t frame : TemporalPlate::sampleFrames(request.media.frame, request.media.plate->range)) {
        if (seen.insert(FootageReader::sourceFrameOf(reader, frame)).second) {
            frames.push_back(frame);
        }
    }
    QImage result = plate_.run(*request.media.plate, request.stream, request.media.frame, frames, read);
    if (!result.isNull()) {
        error->clear(); // a neighbour that cannot be read is only left out
    }
    return result;
}
