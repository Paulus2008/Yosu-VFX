#include "FFmpegCaptionStream.h"

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/mem.h>
}

#include <QObject>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace {

// The sample description of 3GPP TS 26.245 without its first fields, which the muxer
// writes: centred at the bottom, white letters, the font "Sans-Serif".
QByteArray timedTextDescription(int height) {
    QByteArray data;
    const auto number = [&data](quint32 value, int bytes) {
        for (int shift = 8 * (bytes - 1); shift >= 0; shift -= 8) {
            data.append(static_cast<char>(value >> shift & 0xFFU));
        }
    };
    number(0, 4);    // display flags
    number(1, 1);    // centred
    number(0xFF, 1); // at the bottom
    number(0, 4);    // no background
    number(0, 4);    // text box
    number(0, 4);
    number(0, 4); // style: all characters
    number(1, 2); // font 1
    number(0, 1); // plain
    number(static_cast<quint32>(std::clamp(height / 20, 10, 255)), 1);
    number(0xFFFFFFFFU, 4);
    const QByteArray font = "Sans-Serif";
    number(static_cast<quint32>(8 + 2 + 2 + 1 + font.size()), 4);
    data.append("ftab");
    number(1, 2);
    number(1, 2);
    number(static_cast<quint32>(font.size()), 1);
    return data + font;
}

// QuickTime files know some languages only by their older, bibliographic code.
QByteArray quickTimeLanguage(const QByteArray& language) {
    static constexpr std::pair<const char*, const char*> Codes[] = {
        {"deu", "ger"}, {"fra", "fre"}, {"nld", "dut"}, {"ell", "gre"}, {"zho", "chi"}, {"ces", "cze"}, {"slk", "slo"}, {"isl", "ice"},
        {"ron", "rum"}, {"fas", "per"}, {"sqi", "alb"}, {"hye", "arm"}, {"kat", "geo"}, {"mkd", "mac"}, {"msa", "may"}, {"eus", "baq"}};
    for (const auto& [code, older] : Codes) {
        if (language == code) {
            return older;
        }
    }
    return language;
}

} // namespace

bool FFmpegCaptionStream::open(AVFormatContext* format, TimedTexts captions, const QString& language, int height, QString* error) {
    timedText_ = QByteArrayView(format->oformat->name) != "matroska";
    stream_ = avformat_new_stream(format, nullptr);
    const QByteArray description = timedText_ ? timedTextDescription(height) : QByteArray();
    if (stream_ && !description.isEmpty()) {
        stream_->codecpar->extradata = static_cast<std::uint8_t*>(av_mallocz(static_cast<std::size_t>(description.size()) + AV_INPUT_BUFFER_PADDING_SIZE));
    }
    if (!stream_ || (!description.isEmpty() && !stream_->codecpar->extradata)) {
        *error = QObject::tr("Could not create the subtitle stream.");
        return false;
    }
    if (!description.isEmpty()) {
        std::copy(description.begin(), description.end(), stream_->codecpar->extradata);
        stream_->codecpar->extradata_size = static_cast<int>(description.size());
    }
    stream_->codecpar->codec_type = AVMEDIA_TYPE_SUBTITLE;
    stream_->codecpar->codec_id = timedText_ ? AV_CODEC_ID_MOV_TEXT : AV_CODEC_ID_SUBRIP;
    stream_->time_base = {1, 1000};
    stream_->disposition = AV_DISPOSITION_DEFAULT;
    const bool quickTime = QByteArrayView(format->oformat->name) == "mov";
    av_dict_set(&stream_->metadata, "language", (quickTime ? quickTimeLanguage(language.toLatin1()) : language.toLatin1()).constData(), 0);
    // A stream with little in it: the others do not wait for it longer than this.
    format->max_interleave_delta = AV_TIME_BASE;
    format_ = format;
    captions_ = std::move(captions);
    return true;
}

bool FFmpegCaptionStream::writeUntil(double seconds, QString* error) {
    for (; format_ && next_ < captions_.size() && captions_[next_].start <= seconds; ++next_) {
        const TimedText& caption = captions_[next_];
        QByteArray text = caption.text.toUtf8();
        if (timedText_) {
            if (caption.start > written_ && !write(QByteArray(2, '\0'), written_, caption.start, error)) {
                return false;
            }
            text.truncate(std::numeric_limits<quint16>::max());
            QByteArray sized(2, '\0');
            qToBigEndian(static_cast<quint16>(text.size()), sized.data());
            text.prepend(sized);
        }
        if (!write(text, caption.start, caption.end, error)) {
            return false;
        }
        written_ = caption.end;
    }
    return true;
}

bool FFmpegCaptionStream::finish(QString* error) { return writeUntil(std::numeric_limits<double>::max(), error); }

bool FFmpegCaptionStream::write(const QByteArray& data, double start, double end, QString* error) {
    AVPacket* packet = av_packet_alloc();
    int result = packet ? av_new_packet(packet, static_cast<int>(data.size())) : AVERROR(ENOMEM);
    if (result >= 0) {
        std::copy(data.begin(), data.end(), packet->data);
        packet->stream_index = stream_->index;
        packet->flags |= AV_PKT_FLAG_KEY;
        packet->pts = packet->dts = std::llround(start * 1000.0);
        packet->duration = std::llround(end * 1000.0) - packet->pts;
        av_packet_rescale_ts(packet, {1, 1000}, stream_->time_base);
        result = av_interleaved_write_frame(format_, packet);
    }
    av_packet_free(&packet);
    if (result < 0) {
        *error = QObject::tr("Could not write a caption.");
    }
    return result >= 0;
}
