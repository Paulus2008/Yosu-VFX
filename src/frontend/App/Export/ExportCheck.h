#pragma once

#include "VideoExportRequest.h"

#include <QString>

#include <atomic>
#include <functional>
#include <vector>

// What would go wrong in an export, looked for before it begins.
struct ExportIssue {
    enum class Kind { OfflineMedia, OpenGraph, UnbakedSimulation, PictureGap, Timecode, TruePeak, Captions };
    // Error: the export would fail. Warning: it runs, but likely not as meant.
    enum class Level { Error, Warning };
    Kind kind = Kind::OfflineMedia;
    Level level = Level::Warning;
    QString text;
    int frame = -1; // of the timeline, where it is; -1: nowhere in particular
};

// Every look only reads the request, so it runs on any thread (files on a slow drive and
// the whole mix take their time).
namespace ExportCheck {

inline constexpr float HighestTruePeak = -1.0F; // dBTP, EBU R 128

std::vector<ExportIssue> offlineMedia(const VideoExportRequest& request);
// Clips whose graph shows nothing, because a wire is missing on the way to Media Out.
std::vector<ExportIssue> openGraphs(const VideoExportRequest& request);
// Frames without a picture between or behind the clips.
std::vector<ExportIssue> gaps(const VideoExportRequest& request);
std::vector<ExportIssue> timecode(const VideoExportRequest& request);
std::vector<ExportIssue> captions(const VideoExportRequest& request);
// Mixes the whole sound, unless a limiter keeps it below anyway; `progress` 0 .. 1.
std::vector<ExportIssue> truePeak(const VideoExportRequest& request, const std::atomic<bool>& cancelled,
                                  const std::function<void(double)>& progress);

// All of them, errors first; `unbaked`: simulations without a bake.
std::vector<ExportIssue> run(const VideoExportRequest& request, int unbaked, const std::atomic<bool>& cancelled,
                             const std::function<void(double)>& progress);

} // namespace ExportCheck
