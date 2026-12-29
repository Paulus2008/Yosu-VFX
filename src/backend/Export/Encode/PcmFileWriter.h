#pragma once

#include "AudioFileEncoder.h"

#include <QByteArray>
#include <QFile>

class AdmDocument;

// Uncompressed files, written here and not by FFmpeg, because the header is
// what matters: every channel must name its speaker.
//
//   WAV    WAVE_FORMAT_EXTENSIBLE with the exact dwChannelMask, whatever the
//          channel count; a bext chunk (EBU Tech 3285 v2) with loudness and
//          true peak; RF64 (EBU Tech 3306) beyond 4 GB
//   ADM    a WAV with chna, axml and dbmd (ITU-R BS.2088, AdmDocument), plain
//          PCM without a mask; BW64 beyond 4 GB
//   AIFF   AIFF-C with a CHAN chunk (Core Audio layout tag or descriptions);
//          the format ends at 4 GB
//
// Lw and Rw have no bit in dwChannelMask. 9.x has the bits of the others, and
// a chna chunk that names every channel.
//
// Integer samples are rounded and clamped, floats written as they are.
class PcmFileWriter final : public AudioFileEncoder {
public:
    PcmFileWriter() = default;

    bool open(const QString& path, const AudioExportFormat& format, QString* error) override;
    // The metadata of `document`, which must outlive the writer; write() takes
    // the channels of OfflineMix and puts them in the order of the document.
    bool openAdm(const QString& path, const AudioExportFormat& format,
                 const AdmDocument& document, QString* error);
    bool write(const float* interleaved, qint64 frames, QString* error) override;
    bool finish(const Loudness& loudness, QString* error) override;

    // Tests move the 4 GB border down.
    void setRiffLimitForTesting(qint64 bytes) { riffLimit_ = bytes; }
    // Whether `frames` fit into the container (AIFF ends at 4 GB).
    static bool fits(const AudioExportFormat& format, qint64 frames);

private:
    bool begin(const QString& path, QString* error);
    QByteArray waveHeader(const Loudness& loudness, qint64 fileBytes) const;
    QByteArray aiffHeader() const;
    bool put(const QByteArray& bytes, QString* error);

    QFile file_;
    AudioExportFormat format_;
    const AdmDocument* adm_ = nullptr;
    int channels_ = 0;
    qint64 frames_ = 0;
    qint64 headerBytes_ = 0;
    qint64 riffLimit_ = 0xFFFFFFFFLL;
    QByteArray block_;
    std::vector<float> ordered_; // ADM: a block in the channel order of the file
};
