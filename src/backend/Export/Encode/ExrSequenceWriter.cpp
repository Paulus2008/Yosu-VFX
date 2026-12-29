#include "ExrSequenceWriter.h"

#include "backend/Concurrency/IndexPool.h"
#include "backend/Deep/DeepImage.h"

#include <QFile>
#include <QObject>

#include <algorithm>
#include <utility>

namespace {

// Frames the renderer needs for itself beside those held here.
constexpr std::size_t MaximumHeld = IndexPool::Maximum - 4;

// The compression of `chosen` for these layers: DWAA throws numbers away.
ExrCompression compressionFor(ExrCompression chosen, bool data) {
    return data && chosen == ExrCompression::Dwaa ? ExrCompression::Zip : chosen;
}

} // namespace

ExrSequenceWriter::ExrSequenceWriter(QString colorSpace) : colorSpace_(std::move(colorSpace)) {}

ExrSequenceWriter::~ExrSequenceWriter() { releaseHeld(); }

void ExrSequenceWriter::setLayers(std::vector<ExportLayer> layers) { layers_ = std::move(layers); }

bool ExrSequenceWriter::open(const QString& path, const ExportFormat& format, const FrameRate& frameRate,
                             bool /*includeAudio*/, QString* error) {
    if (!ExrFile::available()) {
        *error = QObject::tr("This build cannot write OpenEXR files.");
        return false;
    }
    names_ = ImageSequence::toWrite(path);
    format_ = format.normalized();
    parts_ = layers_.size() > 1 && (format_.exr.layers == ExportExr::Layers::Parts || layers_.size() > MaximumHeld);
    bool data = false;
    for (ExportLayer& layer : layers_) {
        data = data || layer.data;
        if (!layer.data && !format_.alpha) {
            layer.channels[3].clear(); // rendered over black
        }
    }
    options_.data = {0, 0, format_.resolution.width(), format_.resolution.height()};
    options_.rateNumerator = static_cast<int>(frameRate.num);
    options_.rateDenominator = static_cast<int>(frameRate.den);
    options_.colorSpace = colorSpace_.toStdString();
    options_.compression = compressionFor(format_.exr.compression, data && !parts_);
    return true;
}

std::optional<ExportPixelLayout> ExrSequenceWriter::pixelLayout() const {
    ExportPixelLayout layout;
    layout.model = ExportPixelLayout::Model::Rgba;
    layout.bits = 32;
    layout.alpha = format_.alpha;
    return layout;
}

int ExrSequenceWriter::heldFrames() const { return parts_ ? 0 : static_cast<int>(layers_.size()) - 1; }

ExrPart ExrSequenceWriter::partOf(std::size_t index, const float* rgba) const {
    const ExportLayer& layer = layers_[index];
    const auto rowStride = static_cast<std::size_t>(options_.data.width) * 4;
    ExrPart part;
    part.name = layer.name.isEmpty() ? "rgba" : layer.name.toStdString();
    part.compression = parts_ ? compressionFor(format_.exr.compression, layer.data) : options_.compression;
    for (std::size_t c = 0; c < layer.channels.size(); ++c) {
        if (!layer.channels[c].empty()) {
            const std::string channel = layer.name.isEmpty() ? layer.channels[c] : part.name + "." + layer.channels[c];
            part.planes.push_back({channel, rgba ? rgba + c : nullptr, 4, rowStride, format_.bitDepth == 16 && !layer.data});
        }
    }
    return part;
}

// `pictures` are the layers from `firstLayer`: one part, or all of a frame
// that go into one.
bool ExrSequenceWriter::write(const std::vector<Picture>& pictures, std::size_t firstLayer, const std::string& path, std::string* reason) {
    if (parts_) {
        if (firstLayer == 0) {
            std::vector<ExrPart> parts;
            for (std::size_t layer = 0; layer < layers_.size(); ++layer) {
                parts.push_back(partOf(layer, nullptr));
            }
            if (!file_.open(path, parts, options_, reason)) {
                return false;
            }
        }
        return file_.write(partOf(firstLayer, pictures.front().rgba), reason);
    }
    ExrPart all = partOf(0, pictures.front().rgba);
    for (std::size_t layer = 1; layer < pictures.size(); ++layer) {
        ExrPart more = partOf(layer, pictures[layer].rgba);
        std::move(more.planes.begin(), more.planes.end(), std::back_inserter(all.planes));
    }
    return file_.open(path, {all}, options_, reason) && file_.write(all, reason);
}

// The file of a frame; from now on it is ours to remove.
QString ExrSequenceWriter::beginFile(qint64 frameIndex) {
    written_ = std::max(written_, frameIndex + 1);
    return names_.fileOf(FirstNumber + static_cast<int>(frameIndex));
}

bool ExrSequenceWriter::encodeDeep(const DeepImage& image, qint64 frameIndex, QString* error) {
    ExrWriteOptions options = options_;
    options.data = {0, 0, image.width, image.height};
    const QString path = beginFile(frameIndex);
    std::string reason;
    const bool written = ExrFile::writeDeep(path.toStdString(), image, options, &reason);
    if (!written) {
        *error = QObject::tr("Could not write %1: %2").arg(path, QString::fromStdString(reason));
    }
    return written;
}

bool ExrSequenceWriter::take(Picture picture, qint64 frameIndex, QString* error) {
    held_.push_back(std::move(picture));
    const std::size_t layer = next_;
    next_ = (next_ + 1) % layers_.size();
    if (!parts_ && next_ != 0) {
        return true; // the others come first
    }
    const QString path = beginFile(frameIndex);
    std::string reason;
    const bool written = write(held_, parts_ ? layer : 0, path.toStdString(), &reason);
    releaseHeld();
    if (!written) {
        *error = QObject::tr("Could not write %1: %2").arg(path, QString::fromStdString(reason));
    }
    return written;
}

void ExrSequenceWriter::releaseHeld() {
    for (const Picture& picture : held_) {
        picture.release();
    }
    held_.clear();
}

bool ExrSequenceWriter::encodePlanes(const ExportPlanes& planes, qint64 frameIndex, std::function<void()> release,
                                     QString* error) {
    return take({reinterpret_cast<const float*>(planes.data), std::move(release)}, frameIndex, error);
}

bool ExrSequenceWriter::encodeVideoFrame(const QImage& image, qint64 frameIndex, QString* error) {
    // Rows without gaps. Numbers know no alpha to be multiplied with.
    const QImage pixels = image.convertToFormat(layers_[next_].data ? QImage::Format_RGBA32FPx4 : QImage::Format_RGBA32FPx4_Premultiplied);
    if (pixels.size() != format_.resolution) {
        *error = QObject::tr("Could not convert an export frame.");
        return false;
    }
    return take({reinterpret_cast<const float*>(pixels.constBits()), [pixels] {}}, frameIndex, error);
}

bool ExrSequenceWriter::finish(QString* /*error*/) { return true; } // every file is closed

void ExrSequenceWriter::discard() {
    releaseHeld();
    file_.close();
    for (qint64 frame = 0; frame < written_; ++frame) {
        QFile::remove(names_.fileOf(FirstNumber + static_cast<int>(frame)));
    }
    written_ = 0;
}
