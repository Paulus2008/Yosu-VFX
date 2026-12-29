#pragma once

// Test media with a known signal, written with FFmpeg (libavformat/libavcodec).
//
// Every fixture carries a stereo tone with a different frequency per channel
// (left `leftHz`, right `rightHz`), so a decoder that swaps, drops or
// duplicates channels, resamples wrongly or loses samples is visible in the
// analysis. A video stream (small grey H.264 or MPEG-4 frames) is added for
// the containers that are usually imported as video (mp4, mov, mkv).

#include <QString>
#include <QStringList>

#include <vector>

namespace fxtest {

struct ToneFileSpec {
    QString container = QStringLiteral("mp4"); // mp4, mov, m4a, mkv, wav
    // FFmpeg encoder name: aac, pcm_s16le, flac, alac, ac3; empty: no audio
    // stream (video only).
    QString audioCodec = QStringLiteral("aac");
    int sampleRate = 48000;
    int channels = 2;          // 1 (mono: left tone only), 2, or 6 (5.1: L/R tones, rest silent)
    double seconds = 1.0;
    double leftHz = 440.0;
    double rightHz = 660.0;
    double amplitude = 0.5;    // peak, linear
    bool withVideo = true;     // adds a video stream (ignored for wav / m4a)
    // The first audio sample is presented this late after the first video
    // frame (phone recordings start their audio a little after the video).
    double audioStartSeconds = 0.0;
    int videoFrames = 0;       // 0: as long as the audio at 24 fps
    // Width of a video pixel in heights, stated by container and codec.
    double pixelAspect = 1.0;
    QString timecode; // of the first frame (mov); empty: none
};

// Writes the fixture to `path`; returns false and sets `error` when FFmpeg
// cannot write the combination on this machine.
bool writeToneFile(const QString& path, const ToneFileSpec& spec, QString* error);
// All streams of `parts`, in this order and without encoding them again, in one
// file: a video with several separate sounds.
bool joinStreams(const QString& path, const QStringList& parts, QString* error);

// Facts about the first audio stream as the container declares them.
struct AudioStreamInfo {
    bool hasAudio = false;
    bool hasVideo = false;
    QString codec;
    int sampleRate = 0;
    int channels = 0;
    double seconds = 0.0;      // decoded length (all packets summed)
    double startSeconds = 0.0; // start time of the audio stream
};
AudioStreamInfo probeAudio(const QString& path);

// Level and frequency content of one channel of interleaved samples.
struct ToneAnalysis {
    double rms = 0.0;
    double peak = 0.0;
    // Relative energy at the expected frequency (Goertzel power normalised so
    // that a pure tone gives ~1, silence 0).
    double expectedToneRatio = 0.0;
    double otherToneRatio = 0.0;
};
ToneAnalysis analyseChannel(const std::vector<float>& interleaved, int channels, int channel,
                            int sampleRate, double expectedHz, double otherHz,
                            qint64 firstFrame = 0, qint64 frameCount = -1);

// Interleaved float samples of the first audio stream, decoded with FFmpeg
// at their native rate and channel count (reference for the decoder tests).
std::vector<float> decodeAudioReference(const QString& path, int* sampleRate, int* channels);

} // namespace fxtest

namespace fxtest {

// First frame whose absolute value on any channel exceeds `threshold`
// (onset of the tone; -1 if none). Locates where a source starts in a
// decoded or mixed stream.
qint64 firstOnsetFrame(const std::vector<float>& interleaved, int channels, double threshold);

} // namespace fxtest
