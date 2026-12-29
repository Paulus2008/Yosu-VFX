#include "PcmFileWriter.h"

#include "backend/Export/Audio/AdmDocument.h"
#include "backend/Export/Audio/MasterMetadata.h"

#include <QDateTime>
#include <QObject>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr qint64 MaximumAiffBytes = 0xFFFFFFFFLL - 65536; // room for the header

// --- Chunks -------------------------------------------------------------------------

template<typename Value>
void little(QByteArray& bytes, Value value) {
    const Value stored = qToLittleEndian(value);
    bytes.append(reinterpret_cast<const char*>(&stored), sizeof(stored));
}

template<typename Value>
void big(QByteArray& bytes, Value value) {
    const Value stored = qToBigEndian(value);
    bytes.append(reinterpret_cast<const char*>(&stored), sizeof(stored));
}

// Fixed-length text field, padded with zeros.
void text(QByteArray& bytes, const QByteArray& value, int length) {
    bytes.append(value.left(length).leftJustified(length, '\0'));
}

void waveChunk(QByteArray& bytes, const char* id, const QByteArray& content) {
    bytes.append(id, 4);
    little<quint32>(bytes, static_cast<quint32>(content.size()));
    bytes.append(content);
    if (content.size() % 2 != 0) {
        bytes.append('\0');
    }
}

void aiffChunk(QByteArray& bytes, const char* id, const QByteArray& content) {
    bytes.append(id, 4);
    big<quint32>(bytes, static_cast<quint32>(content.size()));
    bytes.append(content);
}

// --- WAV ----------------------------------------------------------------------------

// Channels of dwChannelMask: bits 0 to 17 are speakers.
constexpr std::uint64_t WaveSpeakers = 0x3FFFF;

// `extensible`: with the mask; else plain PCM, the form BS.2088 knows.
QByteArray waveFormat(const AudioExportFormat& format, int channels, bool extensible,
                      std::uint64_t mask) {
    const int sampleBytes = format.bitDepth / 8;
    QByteArray bytes;
    little<quint16>(bytes, extensible ? 0xFFFE : 1); // WAVE_FORMAT_EXTENSIBLE, _PCM
    little<quint16>(bytes, static_cast<quint16>(channels));
    little<quint32>(bytes, static_cast<quint32>(format.sampleRate));
    little<quint32>(bytes, static_cast<quint32>(format.sampleRate * channels * sampleBytes));
    little<quint16>(bytes, static_cast<quint16>(channels * sampleBytes));
    little<quint16>(bytes, static_cast<quint16>(format.bitDepth));
    if (!extensible) {
        return bytes;
    }
    little<quint16>(bytes, 22);
    little<quint16>(bytes, static_cast<quint16>(format.bitDepth)); // valid bits
    little<quint32>(bytes, static_cast<quint32>(mask & WaveSpeakers));
    // KSDATAFORMAT_SUBTYPE_PCM (1) or _IEEE_FLOAT (3)
    little<quint16>(bytes, format.isFloat() ? 3 : 1);
    bytes.append("\x00\x00\x00\x00\x10\x00\x80\x00\x00\xAA\x00\x38\x9B\x71", 14);
    return bytes;
}

// EBU Tech 3285 version 2. Values not measured are 0x7FFF, as the standard
// wants it.
QByteArray broadcastExtension(const AudioExportFormat& format, const Loudness& loudness) {
    const SpeakerLayoutInfo& info = speakerLayoutInfo(format.layout);
    QByteArray description = info.label;
    description += ':';
    for (int channel = 0; channel < info.channels; ++channel) {
        description += ' ';
        description += info.speakers[static_cast<std::size_t>(channel)].label;
    }
    const auto hundredths = [](float value) {
        return static_cast<qint16>(Loudness::isValid(value)
            ? std::clamp(std::lround(value * 100.0F), -9999L, 9999L) : 0x7FFF);
    };
    const QDateTime now = QDateTime::currentDateTime();
    QByteArray bytes;
    text(bytes, description, 256);
    text(bytes, "Yosu VFX", 32);
    text(bytes, {}, 32);
    text(bytes, now.toString(QStringLiteral("yyyy-MM-dd")).toLatin1(), 10);
    text(bytes, now.toString(QStringLiteral("HH:mm:ss")).toLatin1(), 8);
    little<quint64>(bytes, 0); // the file starts at midnight of its timeline
    little<quint16>(bytes, 2);
    text(bytes, {}, 64); // UMID
    little<qint16>(bytes, hundredths(loudness.integrated));
    little<qint16>(bytes, 0x7FFF); // range
    little<qint16>(bytes, hundredths(loudness.truePeak));
    little<qint16>(bytes, 0x7FFF); // highest momentary
    little<qint16>(bytes, 0x7FFF); // highest short-term
    text(bytes, {}, 180);
    return bytes;
}

// --- AIFF ---------------------------------------------------------------------------

// The 80-bit float of the COMM chunk, for whole numbers.
void extended(QByteArray& bytes, quint32 value) {
    int exponent = 31;
    while ((value & 0x80000000U) == 0) {
        value <<= 1;
        --exponent;
    }
    big<quint16>(bytes, static_cast<quint16>(16383 + exponent));
    big<quint32>(bytes, value);
    big<quint32>(bytes, 0);
}

// Core Audio's AudioChannelLayout (CoreAudioBaseTypes.h).
QByteArray coreAudioLayout(SpeakerLayout layout) {
    constexpr quint32 Stereo = (101U << 16) | 2;   // kAudioChannelLayoutTag_Stereo
    constexpr quint32 Mpeg51A = (121U << 16) | 6;  // _MPEG_5_1_A: L R C LFE Ls Rs
    constexpr quint32 Wave71 = (189U << 16) | 8;   // _WAVE_7_1: L R C LFE Rls Rrs Ls Rs
    const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
    const quint32 tag = layout == SpeakerLayout::Stereo ? Stereo
        : layout == SpeakerLayout::Surround51 ? Mpeg51A
        : layout == SpeakerLayout::Surround71 ? Wave71 : 0;
    QByteArray bytes;
    big<quint32>(bytes, tag);
    big<quint32>(bytes, 0); // bitmap
    big<quint32>(bytes, tag != 0 ? 0 : static_cast<quint32>(info.channels));
    for (int channel = 0; tag == 0 && channel < info.channels; ++channel) {
        const int bit = info.speakers[static_cast<std::size_t>(channel)].maskBit;
        // The labels follow the mask bits; the wide ones have their own place.
        constexpr quint32 LeftWide = 35;
        big<quint32>(bytes, bit < 18 ? static_cast<quint32>(bit + 1)
                                     : LeftWide + static_cast<quint32>(bit - 31));
        bytes.append(16, '\0'); // flags, coordinates
    }
    return bytes;
}

// --- Samples ------------------------------------------------------------------------

// Full scale is 2^(bits-1), as decoders divide.
qint32 toInteger(float value, float scale) {
    return static_cast<qint32>(std::lround(std::clamp(value * scale, -scale, scale - 1.0F)));
}

// `BigEndian` at compile time: the loops stay free of branches.
template<bool BigEndian>
void convert(const float* samples, qint64 count, int bitDepth, char* target) {
    if (bitDepth == 16) {
        for (qint64 index = 0; index < count; ++index) {
            const auto value = static_cast<quint16>(toInteger(samples[index], 32768.0F));
            target[index * 2] = static_cast<char>(BigEndian ? value >> 8 : value);
            target[index * 2 + 1] = static_cast<char>(BigEndian ? value : value >> 8);
        }
    } else if (bitDepth == 24) {
        for (qint64 index = 0; index < count; ++index) {
            const auto value = static_cast<quint32>(toInteger(samples[index], 8388608.0F));
            target[index * 3] = static_cast<char>(BigEndian ? value >> 16 : value);
            target[index * 3 + 1] = static_cast<char>(value >> 8);
            target[index * 3 + 2] = static_cast<char>(BigEndian ? value : value >> 16);
        }
    } else {
        for (qint64 index = 0; index < count; ++index) {
            quint32 bits = 0;
            std::memcpy(&bits, samples + index, 4);
            bits = BigEndian ? qToBigEndian(bits) : qToLittleEndian(bits);
            std::memcpy(target + index * 4, &bits, 4);
        }
    }
}

} // namespace

bool PcmFileWriter::fits(const AudioExportFormat& format, qint64 frames) {
    return format.codec != AudioExportCodec::Aiff ||
           frames * speakerCount(format.layout) * (format.bitDepth / 8) <= MaximumAiffBytes;
}

bool PcmFileWriter::open(const QString& path, const AudioExportFormat& format, QString* error) {
    format_ = format.normalized();
    adm_ = nullptr;
    channels_ = speakerCount(format_.layout);
    return begin(path, error);
}

bool PcmFileWriter::openAdm(const QString& path, const AudioExportFormat& format,
                            const AdmDocument& document, QString* error) {
    format_ = format.normalized();
    adm_ = &document;
    channels_ = document.channels();
    return begin(path, error);
}

bool PcmFileWriter::begin(const QString& path, QString* error) {
    file_.close();
    file_.setFileName(path);
    frames_ = 0;
    if (!file_.open(QIODevice::WriteOnly)) {
        *error = QObject::tr("Could not open the export file: %1").arg(file_.errorString());
        return false;
    }
    // Rewritten by finish(): its length does not change.
    const QByteArray header =
        format_.codec == AudioExportCodec::Aiff ? aiffHeader() : waveHeader(Loudness(), 0);
    headerBytes_ = header.size();
    return put(header, error);
}

QByteArray PcmFileWriter::waveHeader(const Loudness& loudness, qint64 fileBytes) const {
    const qint64 dataBytes = frames_ * channels_ * (format_.bitDepth / 8);
    const bool large = fileBytes > riffLimit_;
    QByteArray bytes(large ? (adm_ ? "BW64" : "RF64") : "RIFF", 4);
    little<quint32>(bytes, large ? 0xFFFFFFFFU
                                 : static_cast<quint32>(std::max<qint64>(0, fileBytes - 8)));
    bytes.append("WAVE", 4);
    // The place of the 64-bit sizes, which must come first.
    QByteArray sizes;
    if (large) {
        little<quint64>(sizes, static_cast<quint64>(fileBytes - 8));
        little<quint64>(sizes, static_cast<quint64>(dataBytes));
        little<quint64>(sizes, static_cast<quint64>(frames_));
        little<quint32>(sizes, 0);
    } else {
        sizes.fill('\0', 28);
    }
    waveChunk(bytes, large ? "ds64" : "JUNK", sizes);
    waveChunk(bytes, "bext", broadcastExtension(format_, loudness));
    const std::uint64_t mask = speakerLayoutInfo(format_.layout).channelMask();
    waveChunk(bytes, "fmt ", waveFormat(format_, channels_, adm_ == nullptr, mask));
    if (format_.isFloat()) {
        QByteArray fact;
        little<quint32>(fact, static_cast<quint32>(std::min<qint64>(frames_, 0xFFFFFFFFLL)));
        waveChunk(bytes, "fact", fact);
    }
    if (adm_) {
        waveChunk(bytes, "chna", adm_->chna());
        waveChunk(bytes, "dbmd", masterMetadata(channels_, adm_->frameRate()));
    } else if ((mask & ~WaveSpeakers) != 0) {
        const AdmChunks chunks = speakerChunks(format_.layout);
        waveChunk(bytes, "chna", chunks.chna);
        waveChunk(bytes, "axml", chunks.axml);
    }
    bytes.append("data", 4);
    little<quint32>(bytes, large ? 0xFFFFFFFFU : static_cast<quint32>(dataBytes));
    return bytes;
}

QByteArray PcmFileWriter::aiffHeader() const {
    const qint64 dataBytes = frames_ * channels_ * (format_.bitDepth / 8);
    QByteArray chunks("AIFC", 4);
    QByteArray version;
    big<quint32>(version, 0xA2805140U); // AIFF-C version 1
    aiffChunk(chunks, "FVER", version);
    QByteArray common;
    big<quint16>(common, static_cast<quint16>(channels_));
    big<quint32>(common, static_cast<quint32>(frames_));
    big<quint16>(common, static_cast<quint16>(format_.bitDepth));
    extended(common, static_cast<quint32>(format_.sampleRate));
    // Compression type and its name, a Pascal string of even length.
    common.append(format_.isFloat() ? "fl32" : "NONE", 4);
    const QByteArray name = format_.isFloat() ? "32-bit float " : "not compressed ";
    common.append(static_cast<char>(name.size() - 1));
    common.append(name.left(name.size() - 1));
    if (common.size() % 2 != 0) {
        common.append('\0');
    }
    aiffChunk(chunks, "COMM", common);
    aiffChunk(chunks, "CHAN", coreAudioLayout(format_.layout));
    chunks.append("SSND", 4);
    big<quint32>(chunks, static_cast<quint32>(dataBytes + 8));
    big<quint64>(chunks, 0); // offset, block size
    QByteArray bytes("FORM", 4);
    big<quint32>(bytes, static_cast<quint32>(chunks.size() + dataBytes + dataBytes % 2));
    return bytes + chunks;
}

bool PcmFileWriter::put(const QByteArray& bytes, QString* error) {
    if (file_.write(bytes) == bytes.size()) {
        return true;
    }
    *error = QObject::tr("Could not write the export file: %1").arg(file_.errorString());
    return false;
}

bool PcmFileWriter::write(const float* interleaved, qint64 frames, QString* error) {
    if (!file_.isOpen() || !interleaved || frames <= 0) {
        *error = QObject::tr("The export audio encoder is not ready.");
        return false;
    }
    const qint64 values = frames * channels_;
    if (adm_) {
        ordered_.resize(static_cast<std::size_t>(values));
        for (int channel = 0; channel < channels_; ++channel) {
            const float* source = interleaved + adm_->sources()[static_cast<std::size_t>(channel)];
            for (qint64 frame = 0; frame < frames; ++frame) {
                ordered_[static_cast<std::size_t>(frame * channels_ + channel)] = source[frame * channels_];
            }
        }
        interleaved = ordered_.data();
    }
    block_.resize(values * (format_.bitDepth / 8));
    if (format_.codec == AudioExportCodec::Aiff) {
        convert<true>(interleaved, values, format_.bitDepth, block_.data());
    } else {
        convert<false>(interleaved, values, format_.bitDepth, block_.data());
    }
    frames_ += frames;
    return put(block_, error);
}

bool PcmFileWriter::finish(const Loudness& loudness, QString* error) {
    if (!file_.isOpen()) {
        *error = QObject::tr("The export encoder cannot finalize this output.");
        return false;
    }
    if (file_.pos() % 2 != 0 && !put(QByteArray(1, '\0'), error)) {
        return false;
    }
    QByteArray header;
    if (format_.codec == AudioExportCodec::Aiff) {
        header = aiffHeader();
    } else {
        if (adm_) {
            QByteArray axml;
            waveChunk(axml, "axml", adm_->axml(frames_));
            if (!put(axml, error)) {
                return false;
            }
        }
        header = waveHeader(loudness, file_.pos());
    }
    if (header.size() != headerBytes_ || !file_.seek(0) || !put(header, error) || !file_.flush()) {
        *error = QObject::tr("Could not finalize the export file: %1").arg(file_.errorString());
        return false;
    }
    file_.close();
    block_ = QByteArray();
    return true;
}
