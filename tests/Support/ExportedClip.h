#pragma once

#include "Support/CodedClip.h"
#include "Support/StartingTracks.h"
#include "Support/TestCheck.h"

#include "App/Export/VideoExport.h"
#include "backend/Viewer/Decode/VideoStreamDecoder.h"

// A timeline of coded clips, its export, and which frames are in the file.
namespace fxtest {

inline TimelineClip videoClip(int id, const QString& path, int start, int frames, int sourceStart, int sourceFrames) {
    TimelineClip clip;
    clip.id = id;
    clip.sourcePath = path.toStdString();
    clip.trackId = FirstVideoTrack;
    clip.startFrame = start;
    clip.durationFrames = frames;
    clip.sourceStartFrame = sourceStart;
    clip.sourceRate = FrameRate(24, 1);
    clip.sourceFrameCount = sourceFrames;
    return clip;
}

inline VideoExportRequest requestFor(std::vector<TimelineClip> clips, int frames, ExportCodec codec, int bits,
                              const QSize& size) {
    VideoExportRequest request;
    for (const TimelineClip& clip : clips) {
        request.mediaTypes.insert(QString::fromStdString(clip.sourcePath), QStringLiteral("video"));
    }
    request.timeline = TimelineModel::of(std::move(clips));
    request.totalFrames = frames;
    request.frameRate = FrameRate(24, 1);
    request.format.codec = codec;
    request.format.bitDepth = bits;
    request.format.resolution = size;
    request.format = request.format.normalized();
    return request;
}

inline std::vector<int> indicesOf(const QString& path, int frames) {
    std::vector<int> indices;
    VideoStreamDecoder decoder(VideoStreamDecoder::Options{});
    QString error;
    if (!check(decoder.open(path, &error), error)) {
        return indices;
    }
    for (int frame = 0; frame < frames; ++frame) {
        DecodedFrame decoded;
        if (!decoder.frameAt(codedTimeUs(frame), &decoded, &error)) {
            break;
        }
        indices.push_back(codedIndex(decoded.picture));
    }
    return indices;
}

} // namespace fxtest
