#pragma once

#include <QByteArray>
#include <QFile>
#include <QString>

// Writes a 24-bit PCM WAV with one or two channels while its length is still
// unknown (a recording). The sizes in the header are brought up to date once a
// second, so a file whose writing was cut off can be read up to there. Beyond
// 4 GB it becomes an RF64 file (EBU Tech 3306). (Exports, with speaker
// positions and metadata: Export/Encode/PcmFileWriter.)
class WaveFileWriter final {
public:
    ~WaveFileWriter() { close(nullptr); }

    // An existing file is not touched: false.
    bool open(const QString& path, int channels, int sampleRate, QString* error);
    bool write(const float* interleaved, qint64 frames, QString* error);
    // The file begins with frame `count` of what was written, or up to one
    // earlier (chunks have even lengths). Nothing is copied: the header moves
    // to there, a JUNK chunk covers what lies before. Before close().
    void dropFront(qint64 count) noexcept;
    bool close(QString* error); // harmless when not open
    qint64 frames() const noexcept { return frames_ - dropped_; }

private:
    bool updateHeader();
    qint64 dataBytes() const noexcept { return frames() * channels_ * 3; }
    qint64 droppedBytes() const noexcept { return dropped_ * channels_ * 3; }

    QFile file_;
    QByteArray block_;
    int channels_ = 0;
    int sampleRate_ = 0;
    qint64 frames_ = 0; // with the dropped ones
    qint64 dropped_ = 0;
    qint64 headerFrames_ = 0; // what the header says
};
