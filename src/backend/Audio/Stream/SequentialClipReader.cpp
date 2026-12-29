#include "SequentialClipReader.h"

#include <QObject>

#include <algorithm>
#include <map>
#include <utility>

SequentialClipReader::SequentialClipReader(const std::vector<AudioMixdownClip>& clips,
                                           int sampleRate)
    : sampleRate_(sampleRate) {
    clips_.reserve(clips.size());
    for (const AudioMixdownClip& clip : clips) {
        clips_.push_back(Clip{{clip.sourcePath, clip.sourceStream}, clip.endSample, SourceChannels(), nullptr});
    }
}

SequentialClipReader::~SequentialClipReader() = default;

bool SequentialClipReader::checkSources(QString* error) {
    std::map<AudioSourceRef, SourceChannels> checked;
    for (Clip& clip : clips_) {
        const auto known = checked.find(clip.source);
        if (known != checked.end()) {
            clip.channels = known->second;
            continue;
        }
        AudioSourceReader reader;
        if (!reader.open(clip.source, sampleRate_, AudioSourceReader::ChannelMode::Native)) {
            if (error) {
                *error = reader.error();
            }
            return false;
        }
        clip.channels = reader.channels();
        checked.emplace(clip.source, clip.channels);
    }
    return true;
}

SourceChannels SequentialClipReader::read(std::size_t index, qint64 sourceFrame, int frames,
                                          float* output) {
    Clip& clip = clips_[index];
    const auto silence = [&] {
        std::fill_n(output, static_cast<std::size_t>(frames) * 2, 0.0F);
        return SourceChannels();
    };
    if (!clip.reader) {
        clip.reader = std::make_unique<AudioSourceReader>();
        if (!clip.reader->open(clip.source, sampleRate_, AudioSourceReader::ChannelMode::Native)) {
            if (error_.isEmpty()) {
                error_ = clip.reader->error();
            }
            return silence();
        }
    }
    AudioSourceReader& reader = *clip.reader;
    if (!reader.isOpen()) {
        return silence();
    }
    // In order, the next read continues where the last ended: no seek.
    if (reader.position() != sourceFrame && !reader.seek(sourceFrame)) {
        if (error_.isEmpty()) {
            error_ = reader.error();
        }
        return silence();
    }
    const SourceChannels channels = reader.channels();
    const auto width = static_cast<std::size_t>(channels.count);
    const auto got = static_cast<std::size_t>(reader.read(output, frames));
    // Past the end the rest is silent.
    std::fill(output + got * width, output + static_cast<std::size_t>(frames) * width, 0.0F);
    if (error_.isEmpty() && !reader.error().isEmpty()) {
        error_ = reader.error();
    }
    return channels;
}

void SequentialClipReader::releaseBefore(qint64 timelineSample) {
    for (Clip& clip : clips_) {
        if (clip.reader && clip.endSample <= timelineSample) {
            clip.reader.reset();
        }
    }
}

QString SequentialClipReader::error() const {
    return error_;
}

int SequentialClipReader::openReaderCount() const noexcept {
    return static_cast<int>(std::count_if(clips_.begin(), clips_.end(),
                                          [](const Clip& clip) { return clip.reader != nullptr; }));
}
