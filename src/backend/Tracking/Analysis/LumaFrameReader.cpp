#include "LumaFrameReader.h"

#include <QFileInfo>

bool LumaFrameReader::open(const Options& options, QString* error) {
    const bool opened = reader_.open(options, FootageReader::Samples::Luma, error);
    const QFileInfo info(options.path);
    const Options& used = reader_.options();
    TrackHash hash;
    const QByteArray path = info.absoluteFilePath().toUtf8();
    hash.add(path.constData(), static_cast<std::size_t>(path.size()))
        .add(static_cast<std::int64_t>(info.size()))
        .add(static_cast<std::int64_t>(info.lastModified().toMSecsSinceEpoch()))
        .add(used.sourceRate.num)
        .add(used.sourceRate.den)
        .add(static_cast<int>(options.conversion))
        .add(options.retime.reverse ? -options.retime.speedPermille : options.retime.speedPermille)
        .add(options.retime.sampling ? static_cast<int>(*options.retime.sampling) : -1)
        .add(width())
        .add(height())
        .add(rotationDegrees());
    identity_ = hash.value();
    return opened;
}

std::int64_t LumaFrameReader::sourceFrameOf(std::int64_t frame) const {
    return FootageReader::sourceFrameOf(reader_.options(), frame);
}

std::optional<LumaImage> LumaFrameReader::luma(std::int64_t frame) {
    const QImage picture = reader_.frame(frame);
    if (picture.isNull()) {
        return std::nullopt;
    }
    LumaImage image(picture.width(), picture.height());
    float* target = image.pixels.data();
    for (int y = 0; y < image.height; ++y) {
        const auto* row = reinterpret_cast<const quint16*>(picture.constScanLine(y));
        for (int x = 0; x < image.width; ++x) {
            *target++ = static_cast<float>(row[x]) / 65535.0F;
        }
    }
    return image;
}
