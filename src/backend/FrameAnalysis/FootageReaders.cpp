#include "FootageReaders.h"

#include <QCoreApplication>

#include <algorithm>

QImage FootageReaders::frame(const FootageReader::Options& options, int height, std::int64_t frame, QString* error) {
    auto found = std::find_if(readers_.begin(), readers_.end(), [&](const FootageReader& reader) {
        const FootageReader::Options& open = reader.options();
        return open.path == options.path && open.analysisHeight == height &&
               open.still.cacheKey() == options.still.cacheKey() && open.timelineRate == options.timelineRate &&
               (open.sourceRate == options.sourceRate || !options.sourceRate.isValid()) &&
               open.conversion == options.conversion;
    });
    if (found == readers_.end()) {
        if (readers_.size() >= Maximum) {
            readers_.pop_back();
        }
        readers_.emplace_front();
        FootageReader::Options capped = options;
        capped.analysisHeight = height;
        if (!readers_.front().open(capped, FootageReader::Samples::Color, error)) {
            readers_.pop_front();
            return {};
        }
    } else {
        readers_.splice(readers_.begin(), readers_, found);
    }
    QImage picture = readers_.front().frame(frame);
    if (picture.isNull()) {
        *error = QCoreApplication::translate("FrameAnalysis", "Frame %1 of %2 cannot be decoded.")
                     .arg(frame)
                     .arg(options.path);
    }
    return picture;
}
