#include "WaveFileWriter.h"

#include <QObject>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace {

constexpr qint64 RiffLimit = 0xFFFFFFFFLL;
constexpr int HeaderBytes = 80; // RIFF, JUNK or ds64, fmt, data
constexpr int FormatAt = 48;    // where fmt begins

template <typename Integer>
void put(QByteArray& bytes, Integer value) {
    for (std::size_t byte = 0; byte < sizeof(Integer); ++byte) {
        bytes.append(static_cast<char>(static_cast<std::uint64_t>(value) >> (8 * byte) & 0xFFU));
    }
}

} // namespace

bool WaveFileWriter::open(const QString& path, int channels, int sampleRate, QString* error) {
    file_.setFileName(path);
    channels_ = channels;
    sampleRate_ = sampleRate;
    frames_ = 0;
    dropped_ = 0;
    if (!file_.open(QIODevice::WriteOnly | QIODevice::NewOnly) || !updateHeader()) {
        *error = QObject::tr("Could not write %1: %2").arg(path, file_.errorString());
        return false;
    }
    return true;
}

void WaveFileWriter::dropFront(qint64 count) noexcept {
    dropped_ = std::clamp<qint64>(count, 0, frames_);
    dropped_ -= dropped_ * channels_ % 2;
    if (droppedBytes() < 8) {
        dropped_ = 0; // no room for a chunk
    }
}

bool WaveFileWriter::updateHeader() {
    const qint64 data = dataBytes();
    const qint64 before = droppedBytes();
    const qint64 riff = before + data + data % 2 + HeaderBytes - 8;
    const bool large = riff > RiffLimit;
    QByteArray header;
    header.reserve(HeaderBytes);
    header.append(large ? "RF64" : "RIFF", 4);
    put(header, static_cast<std::uint32_t>(large ? RiffLimit : riff));
    header.append(large ? "WAVEds64" : "WAVEJUNK", 8);
    put(header, std::uint32_t{28});
    put(header, static_cast<std::uint64_t>(large ? riff : 0));
    put(header, static_cast<std::uint64_t>(large ? data : 0));
    put(header, static_cast<std::uint64_t>(large ? frames() : 0));
    put(header, std::uint32_t{0});
    if (before > 0) {
        QByteArray cover("JUNK", 4);
        put(cover, static_cast<std::uint32_t>(before - 8));
        if (before - 8 > RiffLimit || !file_.seek(FormatAt) || file_.write(cover) != cover.size()) {
            return false;
        }
    }
    header.append("fmt ", 4);
    put(header, std::uint32_t{16});
    put(header, std::uint16_t{1});
    put(header, static_cast<std::uint16_t>(channels_));
    put(header, static_cast<std::uint32_t>(sampleRate_));
    put(header, static_cast<std::uint32_t>(sampleRate_ * channels_ * 3));
    put(header, static_cast<std::uint16_t>(channels_ * 3));
    put(header, std::uint16_t{24});
    header.append("data", 4);
    put(header, static_cast<std::uint32_t>(large ? RiffLimit : data));
    headerFrames_ = frames_;
    return header.size() == HeaderBytes && file_.seek(0) && file_.write(header.constData(), FormatAt) == FormatAt &&
           file_.seek(FormatAt + before) &&
           file_.write(header.constData() + FormatAt, HeaderBytes - FormatAt) == HeaderBytes - FormatAt &&
           file_.seek(HeaderBytes + before + data);
}

bool WaveFileWriter::write(const float* interleaved, qint64 frames, QString* error) {
    const qint64 count = frames * channels_;
    block_.resize(count * 3);
    char* out = block_.data();
    for (qint64 index = 0; index < count; ++index) {
        const float value = std::isfinite(interleaved[index]) ? std::clamp(interleaved[index], -1.0F, 1.0F) : 0.0F;
        const auto sample = static_cast<std::int32_t>(std::lround(static_cast<double>(value) * 8388607.0));
        *out++ = static_cast<char>(sample & 0xFF);
        *out++ = static_cast<char>(sample >> 8 & 0xFF);
        *out++ = static_cast<char>(sample >> 16 & 0xFF);
    }
    bool written = file_.write(block_) == block_.size();
    frames_ += written ? frames : 0;
    if (written && frames_ - headerFrames_ >= sampleRate_) {
        written = updateHeader() && file_.flush();
    }
    if (!written) {
        *error = QObject::tr("Could not write %1: %2").arg(file_.fileName(), file_.errorString());
    }
    return written;
}

bool WaveFileWriter::close(QString* error) {
    if (!file_.isOpen()) {
        return true;
    }
    const bool padded = dataBytes() % 2 == 0 || file_.write("\0", 1) == 1;
    const bool written = padded && updateHeader() && file_.flush();
    if (!written && error) {
        *error = QObject::tr("Could not write %1: %2").arg(file_.fileName(), file_.errorString());
    }
    file_.close();
    return written;
}
