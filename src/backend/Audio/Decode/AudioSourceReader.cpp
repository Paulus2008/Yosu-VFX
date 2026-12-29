#include "AudioSourceReader.h"

#include "FFmpegAudioMedia.h"
#include "WaveSpeakers.h"

#include "backend/Audio/Spatial/AmbisonicDecoder.h"
#include "backend/Audio/Spatial/BedRouter.h"

#include <QObject>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mathematics.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <cstring>
#include <limits>
#include <numeric>
#include <vector>

using fxaudio::ffmpegError;

namespace {

struct CodecCloser {
    void operator()(AVCodecContext* context) const { avcodec_free_context(&context); }
};
struct ResamplerCloser {
    void operator()(SwrContext* resampler) const { swr_free(&resampler); }
};
struct PacketCloser {
    void operator()(AVPacket* packet) const { av_packet_free(&packet); }
};
struct FrameCloser {
    void operator()(AVFrame* frame) const { av_frame_free(&frame); }
};

// Matroska cannot name all speakers; our exports say the layout in a tag.
void applyLayoutTag(AVStream* stream) {
    AVChannelLayout& layout = stream->codecpar->ch_layout;
    const AVDictionaryEntry* tag = av_dict_get(stream->metadata, SpeakerLayoutTag, nullptr, 0);
    if (layout.order != AV_CHANNEL_ORDER_UNSPEC || !tag) {
        return;
    }
    const SpeakerLayoutInfo& info = speakerLayoutInfo(speakerLayoutFromId(QString::fromUtf8(tag->value)));
    if (info.channels == layout.nb_channels) {
        av_channel_layout_from_mask(&layout, info.channelMask());
    }
}

// Makes a layout one the resampler and BedRouter understand.
//
// FFmpeg knows two side pairs, the usual one and one for files that have
// surrounds at 110 degrees as well (the Lss and Rss labels of MXF). Without the
// usual one the other is it. The one height pair of 7.1.2 is called top side
// there; it is the pair every other format calls top front. A layout with a channel FFmpeg has no name for
// (the wide labels of MXF) says no more than its channel count and that these
// are speakers: true then.
bool settleLayout(AVChannelLayout* layout) {
    const int count = layout->nb_channels;
    if (av_channel_layout_index_from_channel(layout, AV_CHAN_UNKNOWN) >= 0) {
        av_channel_layout_uninit(layout);
        layout->order = AV_CHANNEL_ORDER_UNSPEC;
        layout->nb_channels = count;
        return true;
    }
    const auto has = [layout](AVChannel channel) {
        return av_channel_layout_index_from_channel(layout, channel) >= 0;
    };
    const bool sides = has(AV_CHAN_SIDE_SURROUND_LEFT) && !has(AV_CHAN_SIDE_LEFT);
    const bool heights = has(AV_CHAN_TOP_SIDE_LEFT) && !has(AV_CHAN_TOP_FRONT_LEFT) && !has(AV_CHAN_TOP_BACK_LEFT);
    if ((layout->order != AV_CHANNEL_ORDER_NATIVE && layout->order != AV_CHANNEL_ORDER_CUSTOM) ||
        (!sides && !heights)) {
        return false;
    }
    AVChannelLayout named{};
    if (av_channel_layout_custom_init(&named, count) < 0) {
        return false;
    }
    for (int index = 0; index < count; ++index) {
        const AVChannel channel = av_channel_layout_channel_from_index(layout, static_cast<unsigned>(index));
        named.u.map[index].id = sides && channel == AV_CHAN_SIDE_SURROUND_LEFT    ? AV_CHAN_SIDE_LEFT
                                : sides && channel == AV_CHAN_SIDE_SURROUND_RIGHT ? AV_CHAN_SIDE_RIGHT
                                : heights && channel == AV_CHAN_TOP_SIDE_LEFT     ? AV_CHAN_TOP_FRONT_LEFT
                                : heights && channel == AV_CHAN_TOP_SIDE_RIGHT    ? AV_CHAN_TOP_FRONT_RIGHT
                                                                                  : channel;
    }
    av_channel_layout_uninit(layout);
    *layout = named;
    return false;
}

// Order of the sound field in a source, 0 when it has none. `speakers`: known
// to be speakers. A file that names nothing (WAV has no word for it) and has
// the channels of a whole order is taken for one.
int fieldOrder(const AVChannelLayout& layout, bool speakers) {
    const int named = av_channel_layout_ambisonic_order(&layout);
    if (named >= 0) {
        return named;
    }
    if (layout.order != AV_CHANNEL_ORDER_UNSPEC || speakers) {
        return 0;
    }
    return layout.nb_channels == 4 ? 1 : layout.nb_channels == 9 ? 2 : layout.nb_channels == 16 ? 3 : 0;
}

// Speaker positions of a source as a channel mask, the usual ones when it names
// none; 0 when it cannot be kept apart (one or two channels, or too many).
std::uint64_t bedMask(const AVChannelLayout& layout) {
    const int count = layout.nb_channels;
    if (count <= 2 || count > MaxSourceChannels) {
        return 0;
    }
    if (layout.order == AV_CHANNEL_ORDER_NATIVE) {
        return layout.u.mask;
    }
    if (layout.order == AV_CHANNEL_ORDER_CUSTOM) {
        // The same speakers in another order: the resampler sorts them.
        std::uint64_t mask = 0;
        int named = 0;
        for (int index = 0; index < count; ++index) {
            const AVChannel channel = av_channel_layout_channel_from_index(&layout, index);
            if (channel >= 0 && channel < 64 && (mask >> channel & 1U) == 0) {
                mask |= std::uint64_t{1} << channel;
                ++named;
            }
        }
        if (named == count) {
            return mask;
        }
    }
    // Not said: four channels are a quad recording, 5.1 to 9.1 the layouts
    // of this program (a WAV file cannot name the wide speakers of 9.x).
    switch (count) {
    case 4: return AV_CH_LAYOUT_QUAD;
    case 6: return speakerLayoutInfo(SpeakerLayout::Surround51).channelMask();
    case 8: return speakerLayoutInfo(SpeakerLayout::Surround71).channelMask();
    case 9: return speakerLayoutInfo(SpeakerLayout::Surround90).channelMask();
    case 10: return speakerLayoutInfo(SpeakerLayout::Surround91).channelMask();
    default: break;
    }
    AVChannelLayout usual{};
    av_channel_layout_default(&usual, count);
    return usual.order == AV_CHANNEL_ORDER_NATIVE ? usual.u.mask : 0;
}

// The resampler downmixes the usual layouts by itself (as BS.775 says). It
// knows nothing of wide and little of height speakers, so files with them (or
// with nine and ten channels that name none) take the table of BedRouter.
bool needsOwnDownmix(const AVChannelLayout& layout, std::uint64_t mask) {
    constexpr std::uint64_t Usual = (1U << 11) - 1; // up to the side pair
    return mask != 0 && ((mask & ~Usual) != 0 || layout.nb_channels > 8);
}

// A sound field in stereo: two cardioids (AmbisonicDecoder::StereoGain), and
// what else the file has beside it (a head-locked stereo pair).
int setFieldDownmix(SwrContext* resampler, const AVChannelLayout& layout) {
    const int count = layout.nb_channels;
    std::vector<double> matrix(static_cast<std::size_t>(count) * 2, 0.0);
    for (int index = 0; index < count; ++index) {
        const int channel = layout.order == AV_CHANNEL_ORDER_UNSPEC
            ? AV_CHAN_AMBISONIC_BASE + index
            : av_channel_layout_channel_from_index(&layout, static_cast<unsigned>(index));
        const double field = static_cast<double>(AmbisonicDecoder::StereoGain);
        const std::array<double, 2> gains =
            channel == AV_CHAN_AMBISONIC_BASE       ? std::array{field, field}
            : channel == AV_CHAN_AMBISONIC_BASE + 1 ? std::array{field, -field}
            : channel == AV_CHAN_FRONT_LEFT         ? std::array{1.0, 0.0}
            : channel == AV_CHAN_FRONT_RIGHT        ? std::array{0.0, 1.0}
                                                    : std::array{0.0, 0.0};
        matrix[static_cast<std::size_t>(index)] = gains[0];
        matrix[static_cast<std::size_t>(count + index)] = gains[1];
    }
    return swr_set_matrix(resampler, matrix.data(), count);
}

int setStereoDownmix(SwrContext* resampler, const AVChannelLayout& layout) {
    SourceChannels source;
    source.count = layout.nb_channels;
    for (int index = 0; index < source.count; ++index) {
        source.maskBits[static_cast<std::size_t>(index)] = static_cast<std::uint8_t>(
            av_channel_layout_channel_from_index(&layout, static_cast<unsigned>(index)));
    }
    BedRouter::Gains gains{};
    BedRouter::forLayout(SpeakerLayout::Stereo).route(source, gains);
    std::array<double, 2 * MaxSourceChannels> matrix{};
    for (std::size_t index = 0; index < static_cast<std::size_t>(source.count); ++index) {
        matrix[index] = static_cast<double>(gains[index][0]);
        matrix[MaxSourceChannels + index] = static_cast<double>(gains[index][1]);
    }
    return swr_set_matrix(resampler, matrix.data(), MaxSourceChannels);
}

// Result of decoding one more piece.
enum class Decoded { Frames, End, Error, LandedLate };

} // namespace

struct AudioSourceReader::State {
    QString path;
    int choice = -1; // AudioSourceRef::stream
    int rate = 0;
    ChannelMode mode = ChannelMode::Stereo;
    SourceChannels channels;
    std::uint64_t mask = 0; // channels kept apart; 0: stereo output
    std::uint64_t sourceMask = 0; // what bedMask() says of the file
    int order = 0; // of the sound field in the file
    QString error;

    fxaudio::FormatPtr format;
    std::unique_ptr<AVCodecContext, CodecCloser> context;
    std::unique_ptr<SwrContext, ResamplerCloser> resampler;
    std::unique_ptr<AVPacket, PacketCloser> packet;
    std::unique_ptr<AVFrame, FrameCloser> frame;
    AVStream* stream = nullptr;
    int audioIndex = -1;
    // Time zero of the media timeline in the time base of the audio stream.
    int64_t originTs = 0;
    // First audio frame on the media timeline (container value, refined by
    // the first decoded frame after opening).
    qint64 streamStartFrame = 0;
    bool monoSource = false;

    // Next frame read() delivers.
    qint64 position = 0;
    // Decoded frames [pendingStart + consumed, nextFrame).
    std::vector<float> pending;
    std::size_t consumed = 0;
    qint64 pendingStart = 0;
    qint64 nextFrame = 0;
    std::vector<float> converted;

    // The next decoded frame places the stream on the timeline (its pts).
    bool anchored = false;
    bool afterSeek = false;
    qint64 seekTarget = 0;
    // A seek that landed behind its target is replaced by decoding from the
    // start; only once per seek.
    bool linear = false;
    bool flushSent = false;
    bool resamplerFlushed = false;
    bool finished = false;
    bool decodedAny = false;
    bool atEnd = false;

    bool openStreams();
    void resetDecoding(qint64 frame);
    bool reopenAt(qint64 frame);
    bool setUpResampler(const AVFrame* input);
    bool convert(const AVFrame* input);
    Decoded anchor(const AVFrame* input);
    Decoded decodeMore();
    qint64 pendingEnd() const {
        return pendingStart + static_cast<qint64>(pending.size() / width());
    }
    std::size_t width() const { return static_cast<std::size_t>(channels.count); }
};

bool AudioSourceReader::State::openStreams() {
    context.reset();
    resampler.reset();
    stream = nullptr;
    format = fxaudio::openMedia(path, &error);
    if (!format) {
        return false;
    }
    const AVCodec* codec = nullptr;
    audioIndex = fxaudio::audioStreamIndex(format.get(), choice, &codec);
    if (audioIndex < 0 || !codec) {
        error = audioIndex == AVERROR_DECODER_NOT_FOUND
            ? QObject::tr("No decoder for the audio of %1.").arg(path)
            : QObject::tr("%1 has no audio stream.").arg(path);
        format.reset();
        return false;
    }
    stream = format->streams[audioIndex];
    // Only the audio packets are needed: the demuxer skips the rest cheaply.
    for (unsigned int index = 0; index < format->nb_streams; ++index) {
        format->streams[index]->discard =
            static_cast<int>(index) == audioIndex ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
    }
    if (stream->codecpar->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC) {
        applyWaveSpeakers(path, &stream->codecpar->ch_layout);
        applyLayoutTag(stream);
    }
    const bool speakers = settleLayout(&stream->codecpar->ch_layout);
    context.reset(avcodec_alloc_context3(codec));
    if (!context || avcodec_parameters_to_context(context.get(), stream->codecpar) < 0) {
        error = QObject::tr("Could not set up the audio decoder for %1.").arg(path);
        format.reset();
        return false;
    }
    context->pkt_timebase = stream->time_base;
    channels = SourceChannels();
    channels.mono = stream->codecpar->ch_layout.nb_channels == 1;
    sourceMask = bedMask(stream->codecpar->ch_layout);
    order = fieldOrder(stream->codecpar->ch_layout, speakers);
    const bool wholeField = order >= 1 && order <= MaxAmbisonicOrder &&
                            stream->codecpar->ch_layout.nb_channels == (order + 1) * (order + 1) &&
                            stream->codecpar->ch_layout.order != AV_CHANNEL_ORDER_CUSTOM;
    mask = mode == ChannelMode::Native && (order == 0 || wholeField) ? sourceMask : 0;
    if (mask != 0) {
        channels.count = 0;
        channels.ambisonicOrder = order;
        for (std::uint8_t bit = 0; bit < 64; ++bit) {
            if ((mask >> bit & 1U) != 0) {
                channels.maskBits[static_cast<std::size_t>(channels.count++)] = bit;
            }
        }
    }
    const int status = avcodec_open2(context.get(), codec, nullptr);
    if (status < 0) {
        error = QObject::tr("Could not open the audio decoder for %1: %2").arg(path, ffmpegError(status));
        format.reset();
        return false;
    }

    // Time zero of the media: first video frame, else first audio sample.
    const int video = fxaudio::videoStreamIndex(format.get());
    if (video >= 0 && format->streams[video]->start_time != AV_NOPTS_VALUE) {
        const AVStream* videoStream = format->streams[video];
        originTs = av_rescale_q(videoStream->start_time, videoStream->time_base, stream->time_base);
    } else {
        originTs = stream->start_time == AV_NOPTS_VALUE ? 0 : stream->start_time;
    }
    streamStartFrame = stream->start_time == AV_NOPTS_VALUE
        ? 0
        : av_rescale_q_rnd(stream->start_time - originTs, stream->time_base, AVRational{1, rate},
                           static_cast<AVRounding>(AV_ROUND_NEAR_INF | AV_ROUND_PASS_MINMAX));
    if (!packet) {
        packet.reset(av_packet_alloc());
        frame.reset(av_frame_alloc());
    }
    return true;
}

void AudioSourceReader::State::resetDecoding(qint64 frame) {
    resampler.reset();
    pending.clear();
    consumed = 0;
    pendingStart = nextFrame = frame;
    position = frame;
    anchored = false;
    afterSeek = false;
    flushSent = false;
    resamplerFlushed = false;
    finished = false;
    atEnd = false;
}

// Opens the file again and decodes from its start up to `frame`: exact for
// every container, used near the start and when a seek is not possible.
bool AudioSourceReader::State::reopenAt(qint64 frame) {
    if (!openStreams()) {
        return false;
    }
    resetDecoding(0);
    position = frame;
    return true;
}

bool AudioSourceReader::State::setUpResampler(const AVFrame* input) {
    AVChannelLayout inputLayout{};
    const bool sameCount = input->ch_layout.nb_channels == stream->codecpar->ch_layout.nb_channels;
    const bool field = order > 0 && sameCount;
    const bool ownDownmix = !field && mask == 0 && sameCount && needsOwnDownmix(input->ch_layout, sourceMask);
    if (field && mask != 0) {
        // Any speakers will do: the channels pass as they are.
        av_channel_layout_from_mask(&inputLayout, mask);
    } else if (field) {
        inputLayout.order = AV_CHANNEL_ORDER_UNSPEC;
        inputLayout.nb_channels = input->ch_layout.nb_channels;
    } else if (input->ch_layout.order != AV_CHANNEL_ORDER_UNSPEC && input->ch_layout.nb_channels > 0) {
        av_channel_layout_copy(&inputLayout, &input->ch_layout);
    } else if (sameCount && (mask != 0 || ownDownmix)) {
        av_channel_layout_from_mask(&inputLayout, sourceMask);
    } else {
        av_channel_layout_default(&inputLayout, std::max(1, input->ch_layout.nb_channels));
    }
    monoSource = inputLayout.nb_channels == 1;
    AVChannelLayout outputLayout{};
    if (mask != 0 && !monoSource) {
        av_channel_layout_from_mask(&outputLayout, mask);
    } else {
        av_channel_layout_default(&outputLayout, monoSource ? 1 : 2);
    }
    SwrContext* raw = nullptr;
    int status = swr_alloc_set_opts2(&raw, &outputLayout, AV_SAMPLE_FMT_FLT, rate, &inputLayout,
                                     static_cast<AVSampleFormat>(input->format),
                                     input->sample_rate, 0, nullptr);
    if (status >= 0 && ownDownmix) {
        status = setStereoDownmix(raw, inputLayout);
    } else if (status >= 0 && field && mask == 0) {
        status = setFieldDownmix(raw, stream->codecpar->ch_layout);
    }
    av_channel_layout_uninit(&inputLayout);
    av_channel_layout_uninit(&outputLayout);
    resampler.reset(raw);
    if (status < 0 || (status = swr_init(raw)) < 0) {
        error = QObject::tr("Could not convert the audio of %1: %2").arg(path, ffmpegError(status));
        resampler.reset();
        return false;
    }
    return true;
}

// Converts `input` (null: flush the resampler) and appends it to pending.
bool AudioSourceReader::State::convert(const AVFrame* input) {
    const int inputFrames = input ? input->nb_samples : 0;
    const int capacity = swr_get_out_samples(resampler.get(), inputFrames);
    if (capacity <= 0) {
        return true;
    }
    const std::size_t sourceChannels = monoSource ? 1 : width();
    converted.resize(static_cast<std::size_t>(capacity) * sourceChannels);
    uint8_t* output[1] = {reinterpret_cast<uint8_t*>(converted.data())};
    const int produced = swr_convert(
        resampler.get(), output, capacity,
        input ? const_cast<const uint8_t**>(input->extended_data) : nullptr, inputFrames);
    if (produced < 0) {
        error = QObject::tr("Audio conversion failed for %1: %2").arg(path, ffmpegError(produced));
        return false;
    }
    if (produced == 0) {
        return true;
    }
    if (consumed * width() >= pending.size()) {
        pending.clear();
        consumed = 0;
        pendingStart = nextFrame;
    }
    const std::size_t offset = pending.size();
    pending.resize(offset + static_cast<std::size_t>(produced) * width());
    float* destination = pending.data() + offset;
    if (monoSource) {
        for (int index = 0; index < produced; ++index) {
            destination = std::fill_n(destination, width(), converted[static_cast<std::size_t>(index)]);
        }
    } else {
        std::memcpy(destination, converted.data(),
                    static_cast<std::size_t>(produced) * width() * sizeof(float));
    }
    nextFrame += produced;
    decodedAny = true;
    return true;
}

// Places the first frame after opening or seeking on the media timeline.
Decoded AudioSourceReader::State::anchor(const AVFrame* input) {
    anchored = true;
    const int64_t pts = input->best_effort_timestamp != AV_NOPTS_VALUE
        ? input->best_effort_timestamp : input->pts;
    if (pts == AV_NOPTS_VALUE) {
        // No timestamp: only a decode from the start knows where this is.
        if (afterSeek) {
            return Decoded::LandedLate;
        }
        pendingStart = nextFrame = 0;
        return Decoded::Frames;
    }
    // Resampling grid: output frame k of a conversion lies at input time
    // start + k / rate. A conversion that starts on an input sample whose
    // index (from time zero) is a multiple of inputRate / gcd starts exactly
    // on an output frame, so every open and every seek produce the same
    // samples at the same frames. The input is padded with silence back to
    // the previous grid point (before the audio, or in the dropped pre-roll).
    const int inputRate = std::max(1, input->sample_rate);
    const qint64 divisor = std::gcd(inputRate, rate);
    const qint64 inputStep = inputRate / divisor;
    const qint64 outputStep = rate / divisor;
    const qint64 inputIndex =
        av_rescale_q_rnd(pts - originTs, stream->time_base, AVRational{1, inputRate},
                         static_cast<AVRounding>(AV_ROUND_NEAR_INF | AV_ROUND_PASS_MINMAX));
    const qint64 remainder = ((inputIndex % inputStep) + inputStep) % inputStep;
    if (remainder > 0 && swr_inject_silence(resampler.get(), static_cast<int>(remainder)) < 0) {
        error = QObject::tr("Audio conversion failed for %1.").arg(path);
        return Decoded::Error;
    }
    const qint64 start = (inputIndex - remainder) / inputStep * outputStep;
    if (afterSeek) {
        // Behind the target and not in the lead-in before the audio starts:
        // the demuxer could not seek far enough back.
        if (start > seekTarget && start > streamStartFrame + rate / 1000) {
            return Decoded::LandedLate;
        }
    } else {
        streamStartFrame = start;
    }
    pending.clear();
    consumed = 0;
    pendingStart = nextFrame = start;
    return Decoded::Frames;
}

Decoded AudioSourceReader::State::decodeMore() {
    while (true) {
        int status = avcodec_receive_frame(context.get(), frame.get());
        if (status == 0) {
            if (!resampler && !setUpResampler(frame.get())) {
                av_frame_unref(frame.get());
                return Decoded::Error;
            }
            if (!anchored) {
                const Decoded placed = anchor(frame.get());
                if (placed != Decoded::Frames) {
                    av_frame_unref(frame.get());
                    return placed;
                }
            }
            const qint64 before = nextFrame;
            const bool ok = convert(frame.get());
            av_frame_unref(frame.get());
            if (!ok) {
                return Decoded::Error;
            }
            if (nextFrame > before) {
                return Decoded::Frames;
            }
            continue;
        }
        if (status == AVERROR_EOF) {
            if (resampler && !resamplerFlushed) {
                resamplerFlushed = true;
                const qint64 before = nextFrame;
                if (!convert(nullptr)) {
                    return Decoded::Error;
                }
                if (nextFrame > before) {
                    return Decoded::Frames;
                }
            }
            return Decoded::End;
        }
        if (flushSent) {
            if (status == AVERROR(EAGAIN)) {
                return Decoded::End;
            }
            continue; // draining: a damaged frame, the next one follows
        }
        // Needs input (EAGAIN), or skipped a damaged packet like a player would.
        status = av_read_frame(format.get(), packet.get());
        if (status < 0) {
            // End of file (or an unreadable tail: keep what was decoded).
            avcodec_send_packet(context.get(), nullptr);
            flushSent = true;
            continue;
        }
        if (packet->stream_index == audioIndex) {
            avcodec_send_packet(context.get(), packet.get());
        }
        av_packet_unref(packet.get());
    }
}

AudioSourceReader::AudioSourceReader() : state_(std::make_unique<State>()) {}

AudioSourceReader::~AudioSourceReader() = default;

bool AudioSourceReader::open(const AudioSourceRef& source, int sampleRate, ChannelMode mode) {
    close();
    State& state = *state_;
    state.mode = mode;
    state.path = source.path;
    state.choice = source.stream;
    state.rate = sampleRate;
    if (sampleRate <= 0) {
        state.error = QObject::tr("Invalid decode sample rate %1.").arg(sampleRate);
        return false;
    }
    if (!state.openStreams()) {
        return false;
    }
    state.resetDecoding(0);
    return true;
}

void AudioSourceReader::close() {
    State& state = *state_;
    state.context.reset();
    state.resampler.reset();
    state.format.reset();
    state.stream = nullptr;
    state.error.clear();
    state.decodedAny = false;
    state.linear = false;
    state.resetDecoding(0);
}

bool AudioSourceReader::isOpen() const noexcept {
    return state_->format != nullptr;
}

QString AudioSourceReader::path() const {
    return state_->path;
}

int AudioSourceReader::sampleRate() const noexcept {
    return state_->rate;
}

const SourceChannels& AudioSourceReader::channels() const noexcept {
    return state_->channels;
}

QString AudioSourceReader::error() const {
    return state_->error;
}

qint64 AudioSourceReader::position() const noexcept {
    return state_->position;
}

bool AudioSourceReader::atEnd() const noexcept {
    return state_->atEnd;
}

bool AudioSourceReader::seek(qint64 frame) {
    State& state = *state_;
    if (!isOpen()) {
        return false;
    }
    frame = std::max<qint64>(0, frame);
    state.linear = false;
    // Close ahead: decoding forward is cheaper than a demuxer seek and exact.
    const qint64 decodedUpTo = std::max(state.position, state.nextFrame);
    if (frame >= state.position && frame <= decodedUpTo + state.rate / 2) {
        state.position = frame;
        state.atEnd = false;
        return true;
    }
    const qint64 preroll = static_cast<qint64>(state.rate) * SeekPrerollMs / 1000;
    if (frame - preroll <= state.streamStartFrame) {
        // Near the start: open again, exactly as a fresh decode.
        return state.reopenAt(frame);
    }
    const int64_t timestamp = state.originTs +
        av_rescale_q_rnd(frame - preroll, AVRational{1, state.rate}, state.stream->time_base,
                         AV_ROUND_DOWN);
    const int status = avformat_seek_file(state.format.get(), state.audioIndex,
                                          std::numeric_limits<int64_t>::min(), timestamp,
                                          timestamp, 0);
    if (status < 0) {
        state.linear = true;
        return state.reopenAt(frame);
    }
    avcodec_flush_buffers(state.context.get());
    state.resetDecoding(frame);
    state.afterSeek = true;
    state.seekTarget = frame;
    return true;
}

int AudioSourceReader::read(float* output, int frames) {
    State& state = *state_;
    if (!isOpen() || frames <= 0) {
        return 0;
    }
    const std::size_t width = state.width();
    int written = 0;
    while (written < frames) {
        const qint64 available = state.pendingStart + static_cast<qint64>(state.consumed);
        const qint64 end = state.pendingEnd();
        if (available < end) {
            if (state.position >= end) {
                state.consumed = state.pending.size() / width; // all before the position
                continue;
            }
            if (state.position < available) {
                // Before the first sample of the audio (it starts late).
                const int count = static_cast<int>(
                    std::min<qint64>(frames - written, available - state.position));
                std::fill_n(output + static_cast<std::size_t>(written) * width,
                            static_cast<std::size_t>(count) * width, 0.0F);
                written += count;
                state.position += count;
                continue;
            }
            const int count =
                static_cast<int>(std::min<qint64>(frames - written, end - state.position));
            const std::size_t from =
                static_cast<std::size_t>(state.position - state.pendingStart) * width;
            std::memcpy(output + static_cast<std::size_t>(written) * width,
                        state.pending.data() + from,
                        static_cast<std::size_t>(count) * width * sizeof(float));
            written += count;
            state.position += count;
            state.consumed = static_cast<std::size_t>(state.position - state.pendingStart);
            continue;
        }
        if (state.finished) {
            break;
        }
        const Decoded result = state.decodeMore();
        if (result == Decoded::Frames) {
            continue;
        }
        if (result == Decoded::LandedLate && !state.linear) {
            state.linear = true;
            if (state.reopenAt(state.position)) {
                continue;
            }
        }
        state.finished = true;
        if (result == Decoded::End && !state.decodedAny && state.error.isEmpty()) {
            state.error = QObject::tr("The audio of %1 could not be decoded.").arg(state.path);
        }
    }
    state.atEnd = written < frames;
    return written;
}
