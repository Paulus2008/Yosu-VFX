#include "PartedVideoEncoder.h"

#include "FFmpegVideoEncoder.h"

#include <QDir>
#include <QFileInfo>
#include <QObject>
#include <QRegularExpression>
#include <QSaveFile>

#include <algorithm>
#include <utility>

#if defined(Q_OS_WIN)
#include <io.h>
#else
#include <unistd.h>
#endif

namespace {

constexpr int SampleRate = 48000;
const QString KeyFile = QStringLiteral("key");
const QString Unfinished = QStringLiteral("unfinished");

// "00000024-00000047.mov"
const QRegularExpression& partName() {
    static const QRegularExpression name(QStringLiteral("^(\\d{8})-(\\d{8})\\.(mov|mp4|mkv|mxf)$"));
    return name;
}

// Past the caches of the system: what has the name of a finished part is one, also after the
// power went.
bool toDrive(const QFile& file) {
#if defined(Q_OS_WIN)
    return _commit(file.handle()) == 0;
#else
    return ::fsync(file.handle()) == 0;
#endif
}

} // namespace

PartedVideoEncoder::PartedVideoEncoder(QByteArray key, Limits limits) : key_(std::move(key)), limits_(limits) {}
PartedVideoEncoder::~PartedVideoEncoder() = default;

void PartedVideoEncoder::shareDevice(const std::array<std::uint8_t, 16>& uuid) { device_ = uuid; }
void PartedVideoEncoder::setDelivery(ExportDelivery delivery) { delivery_ = std::move(delivery); }

std::unique_ptr<FFmpegVideoEncoder> PartedVideoEncoder::encoder(bool whole) const {
    auto made = std::make_unique<FFmpegVideoEncoder>();
    if (device_ && !whole) {
        made->shareDevice(*device_);
    }
    ExportDelivery delivery = delivery_;
    if (!whole) {
        delivery.timecode.clear();
        delivery.captions = {};
    }
    made->setDelivery(std::move(delivery));
    return made;
}

std::vector<PartedVideoEncoder::Part> PartedVideoEncoder::finished() const {
    std::vector<Part> parts;
    qint64 next = 0;
    for (const QString& name : QDir(directory_).entryList(QDir::Files, QDir::Name)) {
        const QRegularExpressionMatch match = partName().match(name);
        if (!match.hasMatch()) {
            continue;
        }
        Part part{match.capturedView(1).toLongLong(), match.capturedView(2).toLongLong(), pathOf(name), pathOf(name + QStringLiteral(".pcm"))};
        if (part.first != next || part.last < part.first || (audio_ && !QFileInfo::exists(part.sound))) {
            break;
        }
        next = part.last + 1;
        parts.push_back(std::move(part));
    }
    return parts;
}

void PartedVideoEncoder::remove(const Part& part) const {
    QFile::remove(part.picture);
    QFile::remove(part.sound);
}

void PartedVideoEncoder::clean() const {
    QDir directory(directory_);
    for (const QString& name : directory.entryList(QDir::Files)) {
        const QString picture = name.endsWith(QLatin1String(".pcm")) ? name.chopped(4) : name;
        if (name == KeyFile || picture.startsWith(Unfinished) || partName().match(picture).hasMatch()) {
            directory.remove(name);
        }
    }
    QDir().rmdir(directory_); // stays if somebody else put something there
}

bool PartedVideoEncoder::open(const QString& path, const ExportFormat& format, const FrameRate& frameRate, bool includeAudio, QString* error) {
    path_ = path;
    directory_ = directoryOf(path);
    format_ = format.normalized();
    frameRate_ = frameRate;
    audio_ = includeAudio;
    QFile known(pathOf(KeyFile));
    if (!known.open(QIODevice::ReadOnly) || known.readAll() != key_) {
        known.close();
        clean();
        QSaveFile key(pathOf(KeyFile));
        if (!QDir().mkpath(directory_) || !key.open(QIODevice::WriteOnly) || key.write(key_) != key_.size() || !key.commit()) {
            *error = QObject::tr("Could not write to %1.").arg(QDir::toNativeSeparators(directory_));
            return false;
        }
    }
    const std::vector<Part> parts = finished();
    // What lies behind a gap would not fit to the parts that are made now.
    for (const QString& name : QDir(directory_).entryList(QDir::Files)) {
        const QString picture = name.endsWith(QLatin1String(".pcm")) ? name.chopped(4) : name;
        const auto same = [&](const Part& part) { return part.picture == pathOf(picture); };
        if (partName().match(picture).hasMatch() && std::none_of(parts.begin(), parts.end(), same)) {
            QFile::remove(pathOf(name));
        }
    }
    start_ = parts.empty() ? 0 : parts.back().last + 1;
    // What the pipeline has to know of the encoder, it learns from the next part.
    return begin(start_, error);
}

bool PartedVideoEncoder::begin(qint64 frame, QString* error) {
    first_ = next_ = frame;
    const QString name = pathOf(Unfinished + QLatin1Char('.') + format_.container);
    part_ = encoder(false);
    if (!part_->open(name, format_, frameRate_, false, error)) {
        return false;
    }
    if (audio_) {
        sound_.setFileName(name + QStringLiteral(".pcm"));
        if (!sound_.open(QIODevice::WriteOnly)) {
            *error = QObject::tr("Could not write to %1.").arg(QDir::toNativeSeparators(sound_.fileName()));
            return false;
        }
    }
    clock_.start();
    return true;
}

bool PartedVideoEncoder::end(QString* error) {
    if (!part_->finish(error)) {
        return false;
    }
    part_.reset();
    const QString from = pathOf(Unfinished + QLatin1Char('.') + format_.container);
    const QString to = pathOf(QStringLiteral("%1-%2.%3").arg(first_, 8, 10, QLatin1Char('0')).arg(next_ - 1, 8, 10, QLatin1Char('0')).arg(format_.container));
    // The sound first: a picture with its name is a finished part.
    if (audio_) {
        const bool written = sound_.flush() && sound_.error() == QFileDevice::NoError && toDrive(sound_);
        sound_.close();
        QFile::remove(to + QStringLiteral(".pcm"));
        if (!written || !sound_.rename(to + QStringLiteral(".pcm"))) {
            *error = QObject::tr("Could not write to %1.").arg(QDir::toNativeSeparators(directory_));
            return false;
        }
    }
    QFile::remove(to);
    QFile picture(from);
    if (!picture.open(QIODevice::ReadWrite) || !toDrive(picture)) {
        *error = QObject::tr("Could not write to %1.").arg(QDir::toNativeSeparators(from));
        return false;
    }
    picture.close();
    if (!QFile::rename(from, to)) {
        *error = QObject::tr("Could not write to %1.").arg(QDir::toNativeSeparators(directory_));
        return false;
    }
    return true;
}

bool PartedVideoEncoder::reach(qint64 frame, QString* error) {
    if (!part_) {
        *error = QObject::tr("The export encoder is not ready for video frames.");
        return false;
    }
    if (frame - first_ >= limits_.frames && static_cast<double>(clock_.elapsed()) >= limits_.seconds * 1000.0 && (!end(error) || !begin(frame, error))) {
        return false;
    }
    next_ = frame + 1;
    return true;
}

std::optional<ExportPixelLayout> PartedVideoEncoder::pixelLayout() const { return part_ ? part_->pixelLayout() : std::nullopt; }
bool PartedVideoEncoder::readsDeviceMemory() const { return part_ && part_->readsDeviceMemory(); }
int PartedVideoEncoder::heldFrames() const { return part_ ? part_->heldFrames() : 0; }
QString PartedVideoEncoder::encoderName() const { return part_ ? part_->encoderName() : QString(); }

bool PartedVideoEncoder::encodePlanes(const ExportPlanes& planes, qint64 frameIndex, std::function<void()> release, QString* error) {
    if (!reach(frameIndex, error)) {
        release();
        return false;
    }
    return part_->encodePlanes(planes, frameIndex - first_, std::move(release), error);
}
bool PartedVideoEncoder::encodeVideoFrame(const QImage& image, qint64 frameIndex, QString* error) {
    return reach(frameIndex, error) && part_->encodeVideoFrame(image, frameIndex - first_, error);
}
bool PartedVideoEncoder::encodeAudioSamples(const float* samples, qint64 sampleCount, QString* error) {
    const qint64 bytes = sampleCount * speakerCount(format_.audio.layout) * static_cast<qint64>(sizeof(float));
    if (sound_.write(reinterpret_cast<const char*>(samples), bytes) != bytes) {
        *error = QObject::tr("Could not write to %1.").arg(QDir::toNativeSeparators(sound_.fileName()));
        return false;
    }
    return true;
}

bool PartedVideoEncoder::finish(QString* error) {
    if (next_ > first_) {
        if (!end(error)) {
            return false;
        }
    } else { // all of it was there already
        part_->discard();
        part_.reset();
        sound_.close();
    }
    if (!join(error)) {
        return false;
    }
    clean();
    return true;
}

bool PartedVideoEncoder::join(QString* error) {
    const std::vector<Part> parts = finished();
    if (parts.empty() || parts.back().last + 1 != next_) {
        *error = QObject::tr("A finished part of the export is missing in %1.").arg(QDir::toNativeSeparators(directory_));
        return false;
    }
    const std::unique_ptr<FFmpegVideoEncoder> file = encoder(true);
    if (!FFmpegVideoEncoder::isReadable(parts.front().picture, error)) {
        remove(parts.front());
        return false;
    }
    file->setPictures(parts.front().picture);
    // At its place only once it is whole.
    const QString whole = pathOf(Unfinished + QStringLiteral("-whole.") + format_.container);
    if (!file->open(whole, format_, frameRate_, audio_, error)) {
        return false;
    }
    const auto sampleOf = [this](qint64 frame) { return frameRate_.timeOfFrame(frame).roundScaled(SampleRate); };
    const qint64 frameBytes = speakerCount(format_.audio.layout) * static_cast<qint64>(sizeof(float));
    std::vector<float> samples;
    for (const Part& part : parts) {
        QFile sound(part.sound);
        if (audio_ && !sound.open(QIODevice::ReadOnly)) {
            *error = QObject::tr("Could not read %1.").arg(QDir::toNativeSeparators(part.sound));
            file->discard();
            return false;
        }
        // The sound of each frame before its picture, so the muxer has little to hold back.
        qint64 heard = part.first;
        const auto hear = [&](qint64 until, QString* why) {
            for (; audio_ && heard < until; ++heard) {
                const qint64 count = sampleOf(heard + 1) - sampleOf(heard);
                samples.resize(static_cast<std::size_t>(count * frameBytes) / sizeof(float));
                if (sound.read(reinterpret_cast<char*>(samples.data()), count * frameBytes) != count * frameBytes) {
                    *why = QObject::tr("Could not read %1.").arg(QDir::toNativeSeparators(part.sound));
                    return false;
                }
                if (!file->encodeAudioSamples(samples.data(), count, why)) {
                    return false;
                }
            }
            return true;
        };
        qint64 pictures = 0;
        const bool copied = file->appendPictures(part.picture, part.first, [&](qint64 packets, QString* why) {
            return hear(std::min(part.first + packets, part.last + 1), why);
        }, &pictures, error);
        if (copied ? pictures != part.last - part.first + 1 : pictures < 0) {
            // Damaged: it is made again when the export goes on.
            remove(part);
            if (copied) {
                *error = QObject::tr("A part of the export is damaged: %1").arg(QDir::toNativeSeparators(part.picture));
            }
            file->discard();
            return false;
        }
        if (!copied || !hear(part.last + 1, error)) {
            file->discard();
            return false;
        }
    }
    if (!file->finish(error)) {
        file->discard();
        return false;
    }
    if (QFile::exists(path_) && !QFile::remove(path_)) {
        *error = QObject::tr("Could not replace %1: another program has it open.").arg(QDir::toNativeSeparators(path_));
        return false;
    }
    if (!QFile::rename(whole, path_)) {
        *error = QObject::tr("Could not write to %1.").arg(QDir::toNativeSeparators(path_));
        return false;
    }
    return true;
}

void PartedVideoEncoder::discard() {
    if (part_) {
        part_->discard();
        part_.reset();
    }
    if (sound_.isOpen()) {
        sound_.close();
    }
    if (!directory_.isEmpty()) {
        for (const QString& name : QDir(directory_).entryList({Unfinished + QStringLiteral("*")}, QDir::Files)) {
            QFile::remove(pathOf(name));
        }
        if (finished().empty()) {
            clean();
        }
    }
}
