#include "SceneFilePictures.h"

#include "backend/ImageIO/StillImageReader.h"
#include "backend/Scene3D/Model/Hash64.h"

#include <QObject>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace {

constexpr QImage::Format Numbers = QImage::Format_RGBA32FPx4;

const float* rowOf(const QImage& image, int y) { return reinterpret_cast<const float*>(image.constScanLine(y)); }
float* rowOf(QImage& image, int y) { return reinterpret_cast<float*>(image.scanLine(y)); }

QImage readFile(const std::string& path, QString* error) {
    StillImageReader::Picture picture = StillImageReader::read(QString::fromStdString(path));
    if (!picture.ok()) {
        *error = QObject::tr("%1: %2").arg(QString::fromStdString(path), picture.error);
    }
    return picture.image;
}

// Grey, but for what a lossy file adds.
bool isGrey(const QImage& image) {
    double apart = 0.0;
    int seen = 0;
    const int step = std::max(1, std::max(image.width(), image.height()) / 64);
    for (int y = 0; y < image.height(); y += step) {
        const float* row = rowOf(image, y);
        for (int x = 0; x < image.width(); x += step, ++seen) {
            const float* p = row + 4 * x;
            apart += std::max({p[0], p[1], p[2]}) - std::min({p[0], p[1], p[2]});
        }
    }
    return apart < 0.05 * seen;
}

// Slopes of the heights as tangent space normals; the picture goes on at its edges.
QImage normalsOf(const QImage& heights, float strength) {
    QImage out(heights.size(), Numbers);
    const int w = heights.width();
    const int h = heights.height();
    for (int y = 0; y < h; ++y) {
        const float* here = rowOf(heights, y);
        const float* above = rowOf(heights, (y + h - 1) % h);
        const float* below = rowOf(heights, (y + 1) % h);
        float* to = rowOf(out, y);
        for (int x = 0; x < w; ++x, to += 4) {
            const float dx = (here[4 * ((x + 1) % w)] - here[4 * ((x + w - 1) % w)]) * 2.0F * strength;
            const float dy = (above[4 * x] - below[4 * x]) * 2.0F * strength; // up is +v
            const float scale = 0.5F / std::sqrt(dx * dx + dy * dy + 1.0F);
            to[0] = 0.5F - dx * scale;
            to[1] = 0.5F - dy * scale;
            to[2] = 0.5F + scale;
            to[3] = 1.0F;
        }
    }
    return out;
}

void spread(QImage& image, int channel) {
    for (int y = 0; y < image.height(); ++y) {
        float* p = rowOf(image, y);
        for (int x = 0; x < image.width(); ++x, p += 4) {
            p[0] = p[1] = p[2] = p[channel];
            p[3] = 1.0F;
        }
    }
}

// The brightness of `mask`, fitted to the picture, as its opacity.
QImage withOpacity(QImage image, const QImage& mask) {
    const bool wide = image.depth() > 32;
    image = std::move(image).convertToFormat(wide ? QImage::Format_RGBA64 : QImage::Format_RGBA8888);
    const QImage fitted = mask.scaled(image.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_Grayscale16);
    for (int y = 0; y < image.height(); ++y) {
        const auto* from = reinterpret_cast<const quint16*>(fitted.constScanLine(y));
        if (wide) {
            auto* to = reinterpret_cast<quint16*>(image.scanLine(y));
            for (int x = 0; x < image.width(); ++x) {
                to[4 * x + 3] = from[x];
            }
        } else {
            uchar* to = image.scanLine(y);
            for (int x = 0; x < image.width(); ++x) {
                to[4 * x + 3] = static_cast<uchar>(from[x] / 257);
            }
        }
    }
    return image;
}

} // namespace

std::uint64_t SceneFilePictures::identityOf(const SceneFile& file) {
    Hasher64 hasher;
    hasher.addString(file.path);
    hasher.addString(file.alpha);
    hasher.add(file.channel);
    hasher.add(file.data);
    hasher.add(file.relief);
    hasher.add(file.version);
    return hasher.value() | 1U;
}

SceneFilePictures::Picture SceneFilePictures::read(const SceneFile& file) {
    Picture out;
    QImage image;
    if (file.bytes) {
        image = QImage::fromData(file.bytes->data(), static_cast<int>(file.bytes->size()));
        if (image.isNull()) {
            out.error = QObject::tr("%1 cannot be read.").arg(QString::fromStdString(file.path));
        }
    } else if (!file.path.empty()) {
        image = readFile(file.path, &out.error);
    }
    if (!file.alpha.empty()) {
        const QImage mask = readFile(file.alpha, &out.error);
        if (image.isNull() && file.path.empty()) {
            image = QImage(mask.isNull() ? QSize(1, 1) : mask.size(), QImage::Format_RGBA8888);
            image.fill(Qt::white);
        }
        if (!mask.isNull() && !image.isNull()) {
            image = withOpacity(std::move(image), mask);
        }
    }
    if (image.isNull()) {
        return out;
    }
    out.small = image.depth() <= 32 && image.pixelFormat().redSize() <= 8 && file.relief == 0.0F;
    if (file.channel >= 0 || file.relief != 0.0F) {
        image = std::move(image).convertToFormat(Numbers);
        if (file.channel >= 0) {
            spread(image, std::min(file.channel, 3));
        }
        if (file.relief != 0.0F && isGrey(image)) { // many files call their normals bump
            image = normalsOf(image, file.relief);
        }
    }
    out.frame = VideoFrameDescriptor::fromImage(image);
    return out;
}

void SceneFilePictures::start(const std::vector<SceneFile>& files, const std::function<void()>& ready) {
    for (const SceneFile& file : files) {
        const std::uint64_t identity = identityOf(file);
        if (std::none_of(entries_.begin(), entries_.end(), [identity](const Entry& entry) { return entry.identity == identity; })) {
            auto made = std::make_shared<std::promise<Picture>>();
            entries_.push_back({identity, made->get_future(), std::async(std::launch::async, [file, ready, made] {
                                    made->set_value(read(file)); // there before anybody is told
                                    if (ready) {
                                        ready();
                                    }
                                })});
        }
    }
}

bool SceneFilePictures::take(const SceneFile& file, bool waits, Picture* out) {
    const std::uint64_t identity = identityOf(file);
    const auto entry = std::find_if(entries_.begin(), entries_.end(), [identity](const Entry& e) { return e.identity == identity; });
    if (entry == entries_.end() || (!waits && entry->picture.wait_for(std::chrono::seconds(0)) != std::future_status::ready)) {
        return false;
    }
    *out = entry->picture.get();
    entries_.erase(entry);
    return true;
}
