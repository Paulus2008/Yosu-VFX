#pragma once

#include "AudioSourceRef.h"

#include <QString>

#include <atomic>
#include <cstddef>
#include <vector>

// Facts about the audio of a media file, read from the container.
struct AudioSourceInfo {
    bool hasAudio = false;
    bool hasVideo = false;
    int audioStreams = 0;
    QString codec;          // e.g. "aac", "pcm_s16le"
    int sampleRate = 0;     // of the stream
    int channels = 0;       // of the stream
    // Length of the media timeline in microseconds (see AudioFileDecoder:
    // with a video stream it starts at the first video frame).
    qint64 durationUs = 0;
    qint64 startUs = 0; // clock at the start, of a Broadcast WAV; 0: not stated
};

// One decoded audio source: interleaved stereo float at `sampleRate`.
struct DecodedAudio {
    std::vector<float> samples;
    int sampleRate = 0;
    QString error;           // empty on success
    bool truncated = false;  // longer than the limit; the start was kept
    bool cancelled = false;

    bool ok() const noexcept { return error.isEmpty() && !cancelled; }
    qint64 frames() const noexcept { return static_cast<qint64>(samples.size() / 2); }
};

// Decodes the whole audio of any media file FFmpeg reads (wav, mp3, m4a, mp4,
// mov, mkv, ...) into interleaved stereo float at a given rate, by reading
// it through AudioSourceReader (the one decoder; the streaming layer reads
// through it too, so both give the same samples). The program itself streams;
// decode() is the reference its tests compare that with.
//
// Sample 0 is the start of the media's own timeline, the point a timeline
// clip with source offset 0 starts at: the first video frame when there is
// a video stream (as for the picture), otherwise the first audio sample.
// Audio that starts after it (phone recordings, edit lists) is preceded by
// silence; audio before it is dropped. Encoder priming (AAC) is removed by
// FFmpeg. Mono goes to both channels at full level, more than two channels
// are downmixed to stereo.
//
// Synchronous and thread-safe: call it from a worker thread.
class AudioFileDecoder final {
public:
    static constexpr int Channels = 2;

    static AudioSourceInfo probe(const QString& path);
    // `maximumValues`: limit of interleaved values (memory bound); 0 = none.
    // `cancel`: polled between packets.
    static DecodedAudio decode(const AudioSourceRef& source, int sampleRate,
                               std::size_t maximumValues = 0,
                               const std::atomic<bool>* cancel = nullptr);
};
