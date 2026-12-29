#pragma once

#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"
#include "backend/Scene3D/Model/Scene3D.h"

#include <QImage>
#include <QString>

#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <vector>

// The pictures imported materials name, decoded on threads of their own and put
// together: opacity from another file, one channel for all, heights as normals.
class SceneFilePictures final {
public:
    struct Picture {
        std::shared_ptr<const VideoFrameDescriptor> frame; // null: cannot be read
        bool small = false; // 8 bits a channel hold all of it
        QString error;
    };

    static std::uint64_t identityOf(const SceneFile& file);
    // What makes the picture; any thread.
    static Picture read(const SceneFile& file);

    // Starts reading what is not known. `ready` (another thread) is told when it is there.
    void start(const std::vector<SceneFile>& files, const std::function<void()>& ready);
    // Of a started file; false: not there yet (`waits`: never). Gives it away: whoever
    // asks keeps it.
    bool take(const SceneFile& file, bool waits, Picture* out);

private:
    struct Entry {
        std::uint64_t identity = 0;
        std::future<Picture> picture;
        std::future<void> thread; // its end waits for the thread
    };
    std::vector<Entry> entries_;
};
