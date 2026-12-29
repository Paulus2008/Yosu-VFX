#pragma once

#include <QHashFunctions>
#include <QString>

#include <tuple>
#include <utility>

// One sound of a media file: the file, and which of its audio streams (from 0;
// -1: the one FFmpeg takes for its main one). Cameras and mixers write several
// mono streams into one file; each can be heard on a track of its own.
struct AudioSourceRef {
    QString path;
    int stream = -1;

    AudioSourceRef() = default;
    AudioSourceRef(QString file, int which = -1) : path(std::move(file)), stream(which) {} // a path is its main sound

    bool operator==(const AudioSourceRef& other) const { return stream == other.stream && path == other.path; }
    bool operator!=(const AudioSourceRef& other) const { return !(*this == other); }
    bool operator<(const AudioSourceRef& other) const {
        return std::tie(path, stream) < std::tie(other.path, other.stream);
    }
};

inline std::size_t qHash(const AudioSourceRef& source, std::size_t seed = 0) noexcept {
    return qHashMulti(seed, source.path, source.stream);
}
