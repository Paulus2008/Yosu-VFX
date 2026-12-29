#pragma once

#include "AudioSourceRef.h"
#include "backend/Audio/Spatial/SpeakerLayout.h"

#include <QString>

#include <memory>

// Seekable decoder of the audio of one media file: interleaved float at a
// fixed output rate, read in pieces. It is the one place that decodes
// audio; AudioFileDecoder::decode() reads a whole source through it, the
// streaming layer (AudioStream) a few seconds ahead of the playhead.
//
// Positions are output frames on the media's own timeline: frame 0 is the
// first video frame when there is a video stream, otherwise the first audio
// sample. Audio that starts later (phone recordings, edit lists) is preceded
// by silence, audio before frame 0 is dropped. Encoder priming (AAC) is
// removed by FFmpeg. Mono goes to both channels at full level. Sources with
// more channels are downmixed to stereo, or keep their channels (Native) in
// the order of their speaker positions, or of their ambisonic components
// (AmbiX: ACN, SN3D). What has more than MaxSourceChannels, or other channels
// beside a sound field, is downmixed in any case.
//
// seek() lands sample-accurately: it seeks the demuxer a little before the
// target (SeekPrerollMs, so the codec has settled), decodes from there and
// drops what lies before the target. Targets close ahead of the current
// position are reached by decoding forward. Containers whose timestamps are
// coarser than a sample (Matroska: 1 ms) place a seek only as exactly as
// their timestamps allow.
//
// Not thread-safe: one thread uses a reader at a time.
class AudioSourceReader final {
public:
    enum class ChannelMode { Stereo, Native };
    // Decoded before a seek target and dropped: covers the MDCT overlap of
    // AAC/AC-3 and the pre-roll of Opus (80 ms).
    static constexpr int SeekPrerollMs = 100;

    AudioSourceReader();
    ~AudioSourceReader();
    AudioSourceReader(const AudioSourceReader&) = delete;
    AudioSourceReader& operator=(const AudioSourceReader&) = delete;

    // Opens the audio of `source` for output at `sampleRate`; positioned at
    // frame 0. False with error() set on failure.
    bool open(const AudioSourceRef& source, int sampleRate, ChannelMode mode = ChannelMode::Stereo);
    void close();
    bool isOpen() const noexcept;
    QString path() const;
    int sampleRate() const noexcept;
    // What read() delivers; valid while open.
    const SourceChannels& channels() const noexcept;
    // Empty while everything works. Set when opening fails, when nothing in
    // the stream can be decoded, or when a seek cannot be carried out.
    QString error() const;

    // Next frame read() delivers.
    qint64 position() const noexcept;
    // Moves to `frame` (clamped to >= 0). False (error() set) when the file
    // cannot be positioned at all.
    bool seek(qint64 frame);
    // Writes up to `frames` frames from position() on into `output`
    // (interleaved, channels().count values each) and advances; fewer only at
    // the end of the audio (or on an error). Returns the frames written.
    int read(float* output, int frames);
    // The last read() reached the end of the audio.
    bool atEnd() const noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
};
