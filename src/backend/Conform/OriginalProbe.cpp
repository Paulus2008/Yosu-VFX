#include "OriginalProbe.h"

#include "backend/Audio/Decode/AudioFileDecoder.h"
#include "backend/ImageIO/ImageSequence.h"
#include "backend/ImageIO/MediaKind.h"
#include "backend/Time/TimeText.h"
#include "backend/Viewer/Decode/VideoProbe.h"

#include <QDirIterator>

#include <algorithm>
#include <array>
#include <cmath>

std::optional<MediaMatcher::Original> OriginalProbe::read(const QString& path) {
    if (!ImageSequence::isOnDisk(path)) {
        return std::nullopt;
    }
    MediaMatcher::Original original;
    original.path = path;
    VideoMetadata video;
    if (!MediaKind::isSound(path) && VideoProbe::read(path, &video) && video.valid()) {
        original.rate = video.frameRate;
        original.frames = video.frameCount;
        original.reel = video.reel;
        original.sound = video.hasAudio();
        if (!video.startTimecode.isEmpty()) {
            const bool drop = video.startTimecode.contains(QLatin1Char(';')) && usesDropFrame(video.frameRate);
            if (const auto time = TimecodeCount{video.frameRate, drop, 0}.parse(video.startTimecode)) {
                original.start = time->frames;
            }
        }
        return original;
    }
    if (const AudioSourceInfo sound = AudioFileDecoder::probe(path); sound.hasAudio) {
        original.rate = FrameRate(1000, 1); // as the timeline counts sounds
        original.frames = sound.durationUs / 1000;
        original.picture = false;
        if (sound.startUs > 0) {
            original.start = sound.startUs / 1000;
        }
        return original;
    }
    original.sound = false; // a still: as long as one likes
    return ImageSequence::handles(path) ? std::optional(original) : std::nullopt;
}

std::vector<MediaMatcher::Original> OriginalProbe::read(const QStringList& paths, const std::atomic<bool>& cancelled, std::atomic<int>* done) {
    std::vector<MediaMatcher::Original> originals;
    originals.reserve(static_cast<std::size_t>(paths.size()));
    for (const QString& path : paths) {
        if (cancelled) {
            break;
        }
        if (auto original = read(path)) {
            originals.push_back(std::move(*original));
        }
        ++*done;
    }
    return originals;
}

QStringList OriginalProbe::filesIn(const QString& folder, const std::atomic<bool>& cancelled) {
    QStringList media;
    QStringList pictures;
    for (QDirIterator files(folder, QDir::Files | QDir::Readable, QDirIterator::Subdirectories); files.hasNext() && !cancelled;) {
        const QString path = files.next();
        if (MediaKind::isFilm(path) || MediaKind::isSound(path)) {
            media.append(path);
        } else if (ImageSequence::handles(path)) {
            pictures.append(path);
        }
    }
    pictures.sort();
    media += ImageSequence::grouped(pictures);
    return media;
}

double OriginalProbe::likeness(const QImage& a, const QImage& b) {
    constexpr int Width = 48;
    constexpr int Height = 27;
    if (a.isNull() || b.isNull()) {
        return 0.0;
    }
    // Both as the narrower of the two shows it.
    const double aspect = std::min(static_cast<double>(a.width()) / a.height(), static_cast<double>(b.width()) / b.height());
    const auto small = [aspect](const QImage& image) {
        const int width = std::min(image.width(), static_cast<int>(std::lround(image.height() * aspect)));
        const QImage grey = image.copy((image.width() - width) / 2, 0, std::max(1, width), image.height())
                                .scaled(Width, Height, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                                .convertToFormat(QImage::Format_Grayscale8);
        std::array<double, Width * Height> values{};
        double sum = 0.0;
        for (int y = 0; y < Height; ++y) {
            const uchar* line = grey.constScanLine(y);
            for (int x = 0; x < Width; ++x) {
                sum += values[static_cast<std::size_t>(y * Width + x)] = line[x];
            }
        }
        for (double& value : values) {
            value -= sum / static_cast<double>(values.size());
        }
        return values;
    };
    const auto x = small(a);
    const auto y = small(b);
    double xx = 0.0;
    double yy = 0.0;
    double xy = 0.0;
    for (std::size_t index = 0; index < x.size(); ++index) {
        xx += x[index] * x[index];
        yy += y[index] * y[index];
        xy += x[index] * y[index];
    }
    // Two plain pictures (black) are alike; a plain one and another are not.
    const double plain = static_cast<double>(x.size()); // a deviation of one step
    if (xx < plain || yy < plain) {
        return xx < plain && yy < plain ? 1.0 : 0.0;
    }
    return std::max(0.0, xy / std::sqrt(xx * yy));
}
