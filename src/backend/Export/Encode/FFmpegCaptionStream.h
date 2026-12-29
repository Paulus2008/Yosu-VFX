#pragma once

#include "backend/Captions/TimedText.h"

#include <QString>

#include <cstddef>

struct AVFormatContext;
struct AVStream;

// The subtitle stream of a video file: 3GPP timed text in MP4 and MOV, SubRip in MKV.
// Its packets go in as the picture gets to them, so the muxer never has to hold much
// back. Closed (the default) it writes nothing.
class FFmpegCaptionStream final {
public:
    // Before the header is written. `height`: of the picture.
    bool open(AVFormatContext* format, TimedTexts captions, const QString& language, int height, QString* error);
    // Those that begin up to `seconds`.
    bool writeUntil(double seconds, QString* error);
    bool finish(QString* error);

private:
    bool write(const QByteArray& data, double start, double end, QString* error);

    AVFormatContext* format_ = nullptr; // of the encoder
    AVStream* stream_ = nullptr;
    TimedTexts captions_;
    std::size_t next_ = 0;
    double written_ = 0.0; // timed text has no gaps: up to here
    bool timedText_ = false;
};
