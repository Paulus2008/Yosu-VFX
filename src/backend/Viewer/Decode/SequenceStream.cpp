#include "SequenceStream.h"

#include "VideoProbe.h"
#include "backend/ImageIO/Cryptomatte.h"
#include "backend/ImageIO/ExrFile.h"
#include "backend/ImageIO/StillImageReader.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <cstring>
#include <utility>

namespace {

constexpr FrameRate DefaultRate{24, 1};
// Frames ahead that count as going on (VideoStreamDecoder::continuesTo).
constexpr int AdjoiningFrames = 8;
constexpr int CheckerEdge = 32;

QString text(const char* source) { return QCoreApplication::translate("SequenceStream", source); }

bool isExr(const QString& path) { return path.endsWith(QLatin1String(".exr"), Qt::CaseInsensitive); }

std::string utf8(const QString& path) { return path.toUtf8().toStdString(); }

struct FrameDeleter {
    void operator()(AVFrame* frame) const { av_frame_free(&frame); }
};
using FramePointer = std::unique_ptr<AVFrame, FrameDeleter>;

// A DPX file through FFmpeg.
FramePointer decodeDpx(const QString& path, QString* error) {
    const AVCodec* decoder = avcodec_find_decoder(AV_CODEC_ID_DPX);
    QFile file(path);
    if (!decoder || !file.open(QIODevice::ReadOnly)) {
        *error = decoder ? text("Could not read %1: %2").arg(path, file.errorString())
                         : text("There is no decoder for %1.").arg(path);
        return {};
    }
    AVCodecContext* context = avcodec_alloc_context3(decoder);
    AVPacket* packet = av_packet_alloc();
    FramePointer frame(av_frame_alloc());
    const auto size = static_cast<int>(file.size());
    const bool decoded = context && packet && frame && size > 0 && av_new_packet(packet, size) == 0 &&
                         file.read(reinterpret_cast<char*>(packet->data), size) == size &&
                         avcodec_open2(context, decoder, nullptr) == 0 && avcodec_send_packet(context, packet) == 0 &&
                         avcodec_send_packet(context, nullptr) == 0 && avcodec_receive_frame(context, frame.get()) == 0;
    av_packet_free(&packet);
    avcodec_free_context(&context);
    if (!decoded) {
        *error = text("Could not decode %1.").arg(path);
        frame.reset();
    }
    return frame;
}

// The picture of a file that is no EXR, as packed RGBA. `allocate`: memory for a
// size and 8, 16 or 32 bits, with its bytes per row.
template <typename Allocate>
bool readPicture(const QString& file, QString* format, Allocate allocate, QString* error) {
    if (file.endsWith(QLatin1String(".dpx"), Qt::CaseInsensitive)) {
        const FramePointer frame = decodeDpx(file, error);
        if (!frame) {
            return false;
        }
        const auto pixels = static_cast<AVPixelFormat>(frame->format);
        *format = QString::fromLatin1(av_get_pix_fmt_name(pixels));
        const bool deep = av_pix_fmt_desc_get(pixels)->comp[0].depth > 8;
        auto [output, stride] = allocate(QSize(frame->width, frame->height), deep ? 16 : 8);
        SwsContext* conversion = sws_getContext(frame->width, frame->height, pixels, frame->width, frame->height,
                                                deep ? AV_PIX_FMT_RGBA64LE : AV_PIX_FMT_RGBA, SWS_POINT, nullptr, nullptr, nullptr);
        const bool done = output && conversion && sws_scale(conversion, frame->data, frame->linesize, 0, frame->height, &output, &stride) == frame->height;
        sws_freeContext(conversion);
        if (!done) {
            *error = text("Could not convert %1.").arg(file);
        }
        return done;
    }
    StillImageReader::Picture picture = StillImageReader::read(file);
    if (!picture.ok()) {
        *error = text("Could not read %1: %2").arg(file, picture.error);
        return false;
    }
    const QPixelFormat pixels = picture.image.pixelFormat();
    const bool isFloat = pixels.typeInterpretation() == QPixelFormat::FloatingPoint;
    const int bits = isFloat ? 32 : pixels.redSize() > 8 || (pixels.colorModel() == QPixelFormat::Grayscale && pixels.bitsPerPixel() > 8) ? 16 : 8;
    *format = QStringLiteral("%1 bit").arg(bits);
    const QImage image = std::move(picture.image).convertToFormat(bits == 32   ? QImage::Format_RGBA32FPx4
                                                                  : bits == 16 ? QImage::Format_RGBA64
                                                                               : QImage::Format_RGBA8888);
    const auto [output, stride] = allocate(image.size(), bits);
    if (!output || image.isNull()) {
        *error = text("Not enough memory for a picture of %1 x %2.").arg(image.width()).arg(image.height());
        return false;
    }
    for (int y = 0; y < image.height(); ++y) {
        std::memcpy(output + static_cast<std::ptrdiff_t>(y) * stride, image.constScanLine(y), static_cast<std::size_t>(stride));
    }
    return true;
}

// Any pixel of packed RGBA lets something through.
bool isTransparent(const QByteArray& pixels, int bits) {
    const auto any = [&](auto opaque) {
        using Sample = decltype(opaque);
        const auto* first = reinterpret_cast<const Sample*>(pixels.constData());
        const auto* last = first + pixels.size() / static_cast<qsizetype>(sizeof(Sample));
        for (const Sample* sample = first + 3; sample < last; sample += 4) {
            if (*sample < opaque) {
                return true;
            }
        }
        return false;
    };
    return bits == 32 ? any(1.0F) : bits == 16 ? any(std::uint16_t{65535}) : any(std::uint8_t{255});
}

// The files `address` names, and what one of them is.
bool resolve(const MediaAddress& address, ImageSequence* sequence, QString* error) {
    *sequence = ImageSequence::isPattern(address.path) ? ImageSequence::find(address.path)
                : QFileInfo::exists(address.path)      ? ImageSequence::single(address.path)
                                                       : ImageSequence();
    if (sequence->isEmpty()) {
        *error = text("No picture of %1 was found.").arg(address.path);
        return false;
    }
    return true;
}

// The samples of a deep part, not a layer that happens to have that name.
bool wantsSamples(const MediaAddress& address, const ExrInfo& info) {
    return address.layer == MediaAddress::DeepLayer && info.hasDeep() && std::none_of(info.layers.begin(), info.layers.end(), [](const ExrLayer& layer) {
               return layer.name == MediaAddress::DeepLayer.data();
           });
}

// The layer of the file, or the first rank of the Cryptomatte the layer is made of.
const ExrLayer* layerOf(const MediaAddress& address, const ExrInfo& info) {
    if (const ExrLayer* layer = info.find(address.layer.toStdString())) {
        return layer;
    }
    const std::optional<Cryptomatte::Request> made = Cryptomatte::Request::parse(address.layer);
    const std::vector<const ExrLayer*> ranks = made ? Cryptomatte::ranksOf(info, made->set.toStdString()) : std::vector<const ExrLayer*>();
    return ranks.empty() ? nullptr : ranks.front();
}

FrameRate rateOf(const MediaAddress& address, const ExrInfo* exr) {
    return address.rate.isValid() ? address.rate
           : exr && exr->rateNumerator > 0 ? FrameRate(exr->rateNumerator, exr->rateDenominator) : DefaultRate;
}

} // namespace

bool SequenceStream::handles(const QString& address) {
    const MediaAddress parsed = MediaAddress::parse(address);
    return ImageSequence::handles(parsed.path) &&
           (!parsed.layer.isEmpty() || ImageSequence::isPattern(parsed.path) ||
            parsed.path.endsWith(QLatin1String(".dpx"), Qt::CaseInsensitive));
}

bool SequenceStream::probe(const QString& path, VideoMetadata* metadata, QString* error) {
    const MediaAddress address = MediaAddress::parse(path);
    ImageSequence sequence;
    if (!resolve(address, &sequence, error)) {
        return false;
    }
    const QString file = sequence.fileOf(sequence.first());
    ExrInfo exr;
    if (isExr(address.path)) {
        std::string message;
        if (!ExrFile::info(utf8(file), &exr, &message)) {
            *error = QString::fromStdString(message);
            return false;
        }
        const bool samples = wantsSamples(address, exr);
        const ExrLayer* layer = samples ? exr.find({}) : layerOf(address, exr);
        if (!layer) {
            *error = text("%1 has no layer \"%2\".").arg(file, address.layer);
            return false;
        }
        const ExrWindow raster = exr.raster();
        metadata->size = QSize(raster.width, raster.height);
        metadata->display = QRect(exr.display.x - raster.x, exr.display.y - raster.y, exr.display.width, exr.display.height);
        metadata->pixelAspect = exr.pixelAspect;
        metadata->codec = QStringLiteral("exr");
        metadata->pixelFormat = QString::fromStdString(layer->letters());
        metadata->colour = layer->isData ? text("Data") : text("Scene-linear");
        metadata->hasAlpha = !layer->channels[3].empty();
        metadata->alpha = VideoMetadata::Alpha::Straight; // read() makes it so
        for (const ExrLayer& entry : exr.layers) {
            metadata->layers.append(QString::fromStdString(entry.name));
        }
    } else {
        QByteArray pixels;
        int bits = 8;
        const auto allocate = [&](const QSize& size, int wanted) {
            metadata->size = size;
            bits = wanted;
            pixels.resize(static_cast<qsizetype>(size.width()) * size.height() * bits / 2);
            return std::pair(reinterpret_cast<std::uint8_t*>(pixels.data()), size.width() * bits / 2);
        };
        if (!readPicture(file, &metadata->pixelFormat, allocate, error)) {
            return false;
        }
        metadata->codec = QFileInfo(file).suffix().toLower();
        metadata->hasAlpha = isTransparent(pixels, bits);
        metadata->alpha = VideoMetadata::Alpha::Straight;
    }
    metadata->frameRate = rateOf(address, &exr);
    metadata->statesRate = address.rate.isValid() || exr.rateNumerator > 0;
    const int first = address.hasRange() ? address.first : sequence.first();
    const int last = address.hasRange() ? address.last : sequence.last();
    metadata->frameCount = last - first + 1;
    metadata->durationMs = metadata->frameRate.timeOfFrame(metadata->frameCount).toMicroseconds() / 1000;
    metadata->firstNumber = first;
    metadata->missingFrames = last - first + 1 -
                              static_cast<int>(std::count_if(sequence.numbers().begin(), sequence.numbers().end(),
                                                             [&](int number) { return number >= first && number <= last; }));
    return true;
}

QString SequenceStream::fileAt(const QString& path, std::int64_t frame) {
    const MediaAddress address = MediaAddress::parse(path);
    ImageSequence sequence;
    QString error;
    if (!resolve(address, &sequence, &error)) {
        return {};
    }
    const int first = address.hasRange() ? address.first : sequence.first();
    const int last = address.hasRange() ? address.last : sequence.last();
    const int number = static_cast<int>(std::clamp<std::int64_t>(first + frame, first, last));
    return sequence.fileOf(sequence.contains(number) ? number : sequence.held(number));
}

SequenceStream::SequenceStream(std::shared_ptr<FrameBufferAllocator> allocator) : allocator_(std::move(allocator)) {}

SequenceStream::~SequenceStream() = default;

bool SequenceStream::open(const QString& path, QString* error) {
    address_ = MediaAddress::parse(path);
    if (!resolve(address_, &sequence_, error)) {
        return false;
    }
    first_ = address_.hasRange() ? address_.first : sequence_.first();
    last_ = address_.hasRange() ? address_.last : sequence_.last();
    if (isExr(address_.path)) {
        auto info = std::make_unique<ExrInfo>();
        std::string message;
        const QString file = sequence_.fileOf(sequence_.first());
        if (!ExrFile::info(utf8(file), info.get(), &message)) {
            *error = text("Could not open %1: %2").arg(file, QString::fromStdString(message));
            return false;
        }
        if (!wantsSamples(address_, *info) && !layerOf(address_, *info)) {
            *error = text("%1 has no layer \"%2\".").arg(file, address_.layer);
            return false;
        }
        size_ = QSize(info->raster().width, info->raster().height);
        exr_ = std::move(info);
    }
    rate_ = rateOf(address_, exr_.get());
    return true;
}

qint64 SequenceStream::frameDurationUs() const noexcept { return rate_.frameDuration().toMicroseconds(); }

int SequenceStream::indexAt(qint64 positionUs) const {
    const std::int64_t index = rate_.nearestFrame(RationalTime::fromMicroseconds(std::max<qint64>(0, positionUs)));
    return static_cast<int>(std::clamp<std::int64_t>(index, 0, count() - 1));
}

bool SequenceStream::continuesTo(qint64 positionUs) const {
    const int index = indexAt(positionUs);
    return index_ >= 0 && index > index_ && index <= index_ + AdjoiningFrames;
}

bool SequenceStream::endsBefore(qint64 positionUs) const {
    return rate_.nearestFrame(RationalTime::fromMicroseconds(positionUs)) >= count();
}

bool SequenceStream::frameAt(qint64 positionUs, DecodedFrame* output, QString* error, const FrameSink&) {
    return deliver(indexAt(positionUs), output, error);
}

bool SequenceStream::next(DecodedFrame* output) {
    QString error;
    return index_ >= 0 && index_ + 1 < count() && deliver(index_ + 1, output, &error);
}

bool SequenceStream::deliver(int index, DecodedFrame* output, QString* error) {
    using Missing = MediaAddress::Missing;
    QElapsedTimer timer;
    timer.start();
    const int number = first_ + index;
    const bool present = sequence_.contains(number);
    VideoFrameDescriptor picture;
    if (!present && address_.missing == Missing::Error) {
        *error = text("%1 is missing.").arg(sequence_.fileOf(number));
        return false;
    }
    if (!present && address_.missing != Missing::Hold && size_.isValid()) {
        picture.pixelAspect = exr_ ? exr_->pixelAspect : 1.0;
        fill(&picture, address_.missing);
    } else {
        const int shown = present ? number : sequence_.held(number);
        if (shown != heldNumber_) {
            const QString file = sequence_.fileOf(shown);
            VideoFrameDescriptor read;
            if (exr_) {
                if (!readExr(file, &read, error)) {
                    return false;
                }
            } else {
                QString format;
                const auto memory = [&](const QSize& size, int bits) {
                    const bool there = allocate(&read, size, bits);
                    return std::pair(there ? const_cast<std::uint8_t*>(read.externalPlanes[0]) : nullptr, read.yStride);
                };
                if (!readPicture(file, &format, memory, error)) {
                    return false;
                }
                size_ = read.size;
            }
            held_ = std::move(read);
            heldNumber_ = shown;
        }
        if (!present && address_.missing != Missing::Hold) {
            fill(&picture, address_.missing); // the size was only known now
        } else {
            picture = held_;
        }
        // Kept only where it is asked for again: a picture of 8K takes half a
        // gigabyte, in every layer that is read.
        const bool again = first_ == last_ || (address_.missing == Missing::Hold && number < last_ && !sequence_.contains(number + 1));
        if (!again) {
            held_ = {};
            heldNumber_ = -1;
        }
    }
    index_ = index;
    output->picture = std::move(picture);
    output->picture.ptsUs = rate_.timeOfFrame(index).toMicroseconds();
    output->durationUs = frameDurationUs();
    output->keyframe = false; // the cache goes on until it is full
    if (present) {
        costUs_ += (timer.nsecsElapsed() / 1000 - costUs_) / 8;
    }
    return true;
}

bool SequenceStream::allocate(VideoFrameDescriptor* picture, const QSize& size, int sampleBits) const {
    picture->size = size;
    picture->pixelLayout = VideoFrameDescriptor::PixelLayout::PackedRgba;
    picture->sampleBits = sampleBits;
    picture->yStride = size.width() * sampleBits / 2;
    const std::size_t bytes = static_cast<std::size_t>(picture->yStride) * static_cast<std::size_t>(size.height());
    if (allocator_) {
        if (const std::shared_ptr<FrameBufferBlock> block = allocator_->allocate(bytes)) {
            picture->externalPlanes[0] = block->data;
            picture->planeBlock = block;
            return true;
        }
    }
    picture->planeData = QByteArray(static_cast<qsizetype>(bytes), Qt::Uninitialized);
    picture->externalPlanes[0] = reinterpret_cast<const std::uint8_t*>(picture->planeData.constData());
    return !picture->planeData.isEmpty();
}

bool SequenceStream::readExr(const QString& file, VideoFrameDescriptor* picture, QString* error) const {
    if (wantsSamples(address_, *exr_)) {
        auto deep = std::make_shared<DeepImage>();
        std::string message;
        if (!ExrFile::readDeep(utf8(file), *exr_, deep.get(), &message)) {
            *error = text("Could not read %1: %2").arg(file, QString::fromStdString(message));
            return false;
        }
        picture->size = size_;
        picture->pixelAspect = exr_->pixelAspect;
        picture->colorState = VideoFrameDescriptor::ColorState::Working;
        picture->deep = std::move(deep);
        return true;
    }
    if (!allocate(picture, size_, 32)) {
        *error = text("Not enough memory for a picture of %1 x %2.").arg(size_.width()).arg(size_.height());
        return false;
    }
    auto* pixels = reinterpret_cast<float*>(const_cast<std::uint8_t*>(picture->externalPlanes[0]));
    std::string message;
    picture->pixelAspect = exr_->pixelAspect;
    picture->colorState = VideoFrameDescriptor::ColorState::Working;
    const ExrLayer& layer = *layerOf(address_, *exr_);
    if (!exr_->find(address_.layer.toStdString())) {
        if (!Cryptomatte::read(utf8(file), *exr_, *Cryptomatte::Request::parse(address_.layer), pixels, &message)) {
            *error = text("Could not read %1: %2").arg(file, QString::fromStdString(message));
            return false;
        }
        return true;
    }
    if (!ExrFile::read(utf8(file), *exr_, layer, pixels, static_cast<std::size_t>(size_.width()) * 4, &message)) {
        *error = text("Could not read %1: %2").arg(file, QString::fromStdString(message));
        return false;
    }
    if (!layer.isData && !layer.channels[3].empty() && !address_.baked) {
        ExrFile::toStraight(pixels, static_cast<std::size_t>(size_.width()) * static_cast<std::size_t>(size_.height()));
    }
    return true;
}

void SequenceStream::fill(VideoFrameDescriptor* picture, MediaAddress::Missing kind) const {
    if (!allocate(picture, size_, 8)) {
        return;
    }
    picture->colorState = VideoFrameDescriptor::ColorState::Working;
    auto* pixels = const_cast<std::uint8_t*>(picture->externalPlanes[0]);
    for (int y = 0; y < size_.height(); ++y) {
        auto* row = reinterpret_cast<std::uint32_t*>(pixels + static_cast<std::ptrdiff_t>(y) * picture->yStride);
        for (int x = 0; x < size_.width(); ++x) {
            const bool light = kind == MediaAddress::Missing::Checkerboard && ((x / CheckerEdge + y / CheckerEdge) & 1) != 0;
            row[x] = light ? 0xFF606060U : kind == MediaAddress::Missing::Checkerboard ? 0xFF202020U : 0xFF000000U;
        }
    }
}
