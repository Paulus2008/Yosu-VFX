#include "CaptionReader.h"

#include "CaptionText.h"
#include "Cea708Decoder.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#include <QFile>
#include <QFileInfo>
#include <QObject>

#include <algorithm>
#include <memory>

namespace {

constexpr qint64 LargestTextFile = 64 * 1024 * 1024;

struct Free {
    void operator()(AVFormatContext* context) const { avformat_close_input(&context); }
    void operator()(AVCodecContext* context) const { avcodec_free_context(&context); }
    void operator()(AVPacket* packet) const { av_packet_free(&packet); }
    void operator()(AVFrame* frame) const { av_frame_free(&frame); }
};
template<typename T>
using Owned = std::unique_ptr<T, Free>;

// The text of an ASS event as decoders hand it out (eight fields before it).
QString fromAss(const char* event) {
    QString text = QString::fromUtf8(event).section(QLatin1Char(','), 8);
    for (qsizetype open = text.indexOf(QLatin1Char('{')); open >= 0; open = text.indexOf(QLatin1Char('{'), open)) {
        const qsizetype close = text.indexOf(QLatin1Char('}'), open);
        text.remove(open, close < 0 ? text.size() : close - open + 1);
    }
    text.replace(QLatin1String("\\N"), QLatin1String("\n")).replace(QLatin1String("\\n"), QLatin1String("\n")).replace(QLatin1String("\\h"), QLatin1String(" "));
    QStringList lines;
    for (const QString& line : text.split(QLatin1Char('\n'))) {
        if (const QString words = line.simplified(); !words.isEmpty()) {
            lines.append(words);
        }
    }
    return lines.join(QLatin1Char('\n'));
}

// A text decoder of FFmpeg.
class TextStream final {
public:
    bool open(const AVCodecParameters* parameters) {
        const AVCodec* codec = avcodec_find_decoder(parameters->codec_id);
        decoder_.reset(codec ? avcodec_alloc_context3(codec) : nullptr);
        if (!decoder_ || avcodec_parameters_to_context(decoder_.get(), parameters) < 0) {
            return false;
        }
        decoder_->pkt_timebase = AVRational{1, AV_TIME_BASE};
        return avcodec_open2(decoder_.get(), codec, nullptr) >= 0;
    }
    bool openClosedCaptions() {
        AVCodecParameters* parameters = avcodec_parameters_alloc();
        parameters->codec_type = AVMEDIA_TYPE_SUBTITLE;
        parameters->codec_id = AV_CODEC_ID_EIA_608;
        const bool ok = open(parameters);
        avcodec_parameters_free(&parameters);
        return ok;
    }

    // Times in seconds; `packet` keeps its own. A null packet ends the stream.
    void decode(AVPacket* packet, double start, double duration) {
        packet->pts = packet->dts = static_cast<std::int64_t>(start * AV_TIME_BASE);
        packet->duration = static_cast<std::int64_t>(duration * AV_TIME_BASE);
        AVSubtitle subtitle{};
        int got = 0;
        if (avcodec_decode_subtitle2(decoder_.get(), &subtitle, &got, packet) < 0 || got == 0) {
            return;
        }
        QStringList lines;
        for (unsigned int i = 0; i < subtitle.num_rects; ++i) {
            const AVSubtitleRect& rect = *subtitle.rects[i];
            const QString text = rect.ass ? fromAss(rect.ass) : QString::fromUtf8(rect.text).trimmed();
            if (!text.isEmpty()) {
                lines.append(text);
            }
        }
        const double from = subtitle.pts == AV_NOPTS_VALUE ? start : static_cast<double>(subtitle.pts) / AV_TIME_BASE;
        const bool timed = subtitle.end_display_time > 0 && subtitle.end_display_time != UINT32_MAX;
        const double begin = from + subtitle.start_display_time / 1000.0;
        // Without an end it stays until the next one (closed captions).
        const double end = timed ? from + subtitle.end_display_time / 1000.0 : duration > 0.0 ? start + duration : -1.0;
        avsubtitle_free(&subtitle);
        if (!texts_.empty() && texts_.back().end < 0.0) {
            texts_.back().end = begin;
        }
        if (!lines.isEmpty()) {
            texts_.push_back({begin, end, lines.join(QLatin1Char('\n'))});
        }
    }

    TimedTexts take(double last) {
        TimedTexts result;
        for (TimedText& entry : texts_) {
            entry.end = entry.end < 0.0 ? std::max(last, entry.start + 2.0) : entry.end;
            if (entry.end > entry.start) {
                result.push_back(std::move(entry));
            }
        }
        return result;
    }

private:
    Owned<AVCodecContext> decoder_;
    TimedTexts texts_;
};

// CEA-608 through FFmpeg and CEA-708 through ours, from the same triplets.
class ClosedCaptions final {
public:
    ClosedCaptions() { hasOld_ = old_.openClosedCaptions(); }

    void add(const std::uint8_t* triplets, std::size_t size, double seconds) {
        last_ = std::max(last_, seconds);
        new_.add(triplets, size, seconds);
        if (hasOld_ && av_new_packet(packet_.get(), static_cast<int>(size)) >= 0) {
            std::copy_n(triplets, size, packet_->data);
            old_.decode(packet_.get(), seconds, 0.0);
            av_packet_unref(packet_.get());
        }
    }
    TimedTexts take() {
        if (hasOld_) {
            old_.decode(packet_.get(), last_ + 1.0, 0.0); // what waits for its end
        }
        TimedTexts texts = old_.take(last_ + 1.0);
        TimedTexts digital = new_.finish(last_ + 1.0);
        return texts.empty() ? digital : texts;
    }

private:
    TextStream old_;
    Cea708Decoder new_;
    bool hasOld_ = false;
    double last_ = 0.0;
    Owned<AVPacket> packet_{av_packet_alloc()};
};

double secondsOf(std::int64_t time, const AVStream& stream) {
    const std::int64_t start = stream.start_time == AV_NOPTS_VALUE || stream.codecpar->codec_type != AVMEDIA_TYPE_VIDEO ? 0 : stream.start_time;
    return time == AV_NOPTS_VALUE ? 0.0 : static_cast<double>(time - start) * av_q2d(stream.time_base);
}

TimedTexts fromStream(AVFormatContext* file, int index, const std::atomic<bool>& cancelled) {
    const AVStream& stream = *file->streams[index];
    const bool closed = stream.codecpar->codec_id == AV_CODEC_ID_EIA_608;
    ClosedCaptions captions;
    TextStream texts;
    if (!closed && !texts.open(stream.codecpar)) {
        return {};
    }
    const Owned<AVPacket> packet(av_packet_alloc());
    double last = 0.0;
    while (!cancelled.load(std::memory_order_relaxed) && av_read_frame(file, packet.get()) >= 0) {
        if (packet->stream_index == index) {
            const double start = secondsOf(packet->pts, stream);
            last = std::max(last, start);
            if (closed) {
                captions.add(packet->data, static_cast<std::size_t>(packet->size), start);
            } else {
                texts.decode(packet.get(), start, static_cast<double>(packet->duration) * av_q2d(stream.time_base));
            }
        }
        av_packet_unref(packet.get());
    }
    return closed ? captions.take() : texts.take(last);
}

// The captions broadcast video carries in its pictures (ATSC A/53).
TimedTexts fromPictures(AVFormatContext* file, int index, const std::atomic<bool>& cancelled) {
    const AVStream& stream = *file->streams[index];
    const AVCodec* codec = avcodec_find_decoder(stream.codecpar->codec_id);
    const Owned<AVCodecContext> decoder(codec ? avcodec_alloc_context3(codec) : nullptr);
    if (!decoder || avcodec_parameters_to_context(decoder.get(), stream.codecpar) < 0) {
        return {};
    }
    decoder->thread_count = 0;
    decoder->skip_loop_filter = AVDISCARD_ALL; // nobody sees them
    if (avcodec_open2(decoder.get(), codec, nullptr) < 0) {
        return {};
    }
    ClosedCaptions captions;
    const Owned<AVPacket> packet(av_packet_alloc());
    const Owned<AVFrame> frame(av_frame_alloc());
    const auto drain = [&](const AVPacket* next) {
        if (avcodec_send_packet(decoder.get(), next) < 0) {
            return;
        }
        while (avcodec_receive_frame(decoder.get(), frame.get()) >= 0) {
            if (const AVFrameSideData* data = av_frame_get_side_data(frame.get(), AV_FRAME_DATA_A53_CC)) {
                captions.add(data->data, data->size, secondsOf(frame->best_effort_timestamp, stream));
            }
        }
    };
    while (!cancelled.load(std::memory_order_relaxed) && av_read_frame(file, packet.get()) >= 0) {
        if (packet->stream_index == index) {
            drain(packet.get());
        }
        av_packet_unref(packet.get());
    }
    drain(nullptr);
    return captions.take();
}

} // namespace

CaptionReader::Result CaptionReader::read(const QString& path, const std::atomic<bool>& cancelled) {
    Result result;
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QLatin1String("srt") || suffix == QLatin1String("vtt")) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly) || file.size() > LargestTextFile) {
            result.error = QObject::tr("%1 cannot be read.").arg(QFileInfo(path).fileName());
            return result;
        }
        result.texts = CaptionText::parse(file.readAll()).value_or(TimedTexts());
    } else {
        AVFormatContext* opened = nullptr;
        if (avformat_open_input(&opened, path.toUtf8().constData(), nullptr, nullptr) < 0) {
            result.error = QObject::tr("%1 cannot be opened.").arg(QFileInfo(path).fileName());
            return result;
        }
        const Owned<AVFormatContext> file(opened);
        if (avformat_find_stream_info(file.get(), nullptr) >= 0) {
            const int text = av_find_best_stream(file.get(), AVMEDIA_TYPE_SUBTITLE, -1, -1, nullptr, 0);
            const int video = av_find_best_stream(file.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
            result.texts = text >= 0    ? fromStream(file.get(), text, cancelled)
                           : video >= 0 ? fromPictures(file.get(), video, cancelled)
                                        : TimedTexts();
        }
        std::stable_sort(result.texts.begin(), result.texts.end(), [](const TimedText& a, const TimedText& b) { return a.start < b.start; });
    }
    if (cancelled.load(std::memory_order_relaxed)) {
        result = {{}, QObject::tr("Canceled.")};
    } else if (result.texts.empty()) {
        result.error = QObject::tr("%1 has no captions.").arg(QFileInfo(path).fileName());
    }
    return result;
}

QStringList CaptionReader::fileSuffixes() {
    return {QStringLiteral("srt"), QStringLiteral("vtt"), QStringLiteral("scc"), QStringLiteral("mcc"), QStringLiteral("ass"), QStringLiteral("ssa"),
            QStringLiteral("mp4"), QStringLiteral("mov"), QStringLiteral("mkv"), QStringLiteral("mxf"), QStringLiteral("ts"), QStringLiteral("m2ts"), QStringLiteral("mpg")};
}
