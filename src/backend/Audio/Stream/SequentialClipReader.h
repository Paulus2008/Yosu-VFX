#pragma once

#include "backend/Audio/Decode/AudioSourceReader.h"
#include "backend/Audio/Mix/AudioMixdown.h"

#include <QString>

#include <memory>
#include <vector>

// Offline AudioClipReader (export): one AudioSourceReader per clip, read in
// timeline order on the calling thread, no ring and no real-time deadline.
// A clip's reader opens on its first read() and seeks to the requested
// source frame (the in-point) exactly as a playback stream does, then reads
// on without seeking: export and playback get the same samples. Readers of
// clips that have ended are closed (releaseBefore), so open files and memory
// stay bounded however long the timeline is.
class SequentialClipReader final : public AudioClipReader {
public:
    // `clips` of the plan that is mixed (same order), at `sampleRate`.
    SequentialClipReader(const std::vector<AudioMixdownClip>& clips, int sampleRate);
    ~SequentialClipReader() override;

    // Checks every source once (opens and closes it): a missing file or a
    // file without audio fails here, before the export starts. False with
    // `error` set.
    bool checkSources(QString* error);
    // Channels of a clip's source, known after checkSources().
    const SourceChannels& channels(std::size_t clip) const { return clips_[clip].channels; }
    SourceChannels read(std::size_t clip, qint64 sourceFrame, int frames, float* output) override;
    // Closes the readers of the clips that end at or before `timelineSample`.
    void releaseBefore(qint64 timelineSample);
    // The first decode error while reading (empty: none).
    QString error() const;
    // Readers open now.
    int openReaderCount() const noexcept;

private:
    struct Clip {
        AudioSourceRef source;
        qint64 endSample = 0;
        SourceChannels channels;
        std::unique_ptr<AudioSourceReader> reader;
    };
    std::vector<Clip> clips_;
    int sampleRate_ = 0;
    QString error_;
};
