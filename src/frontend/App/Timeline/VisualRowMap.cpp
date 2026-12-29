#include "VisualRowMap.h"

#include <algorithm>

int VisualRowMap::channelHeight(int trackHeight) noexcept {
    return std::clamp(trackHeight * 5 / 8, 20, 100);
}

void VisualRowMap::rebuild(const TimelineTracks& tracks, std::optional<TimelineTrackType> only,
                           const std::vector<Below>& below, int trackHeight) {
    trackHeight = std::clamp(trackHeight, MinimumTrackHeight, MaximumTrackHeight);
    const int low = channelHeight(trackHeight);
    const int all = static_cast<int>(tracks.size());
    const int videos = static_cast<int>(std::partition_point(tracks.begin(), tracks.end(), [](const TimelineTrack& track) {
                                            return track.type == TimelineTrackType::Video;
                                        }) - tracks.begin());
    top_.assign(1, 0);
    track_.clear();
    channel_.clear();
    rowOfTrack_.assign(tracks.size(), -1);
    const auto add = [this](int track, int channel, int height) {
        track_.push_back(track);
        channel_.push_back(static_cast<std::int8_t>(channel));
        top_.push_back(top_.back() + height);
    };
    for (int place = 0; place < all; ++place) {
        const bool video = place < videos;
        if (only && (*only == TimelineTrackType::Video) != video) {
            continue;
        }
        const int track = video ? place : videos + all - 1 - place;
        const auto index = static_cast<std::size_t>(track);
        rowOfTrack_[index] = count();
        add(track, MainRow, trackHeight);
        const Below rows = index < below.size() ? below[index] : Below{};
        for (int channel = 0; channel < rows.sources; ++channel) {
            add(track, channel, low);
        }
        for (int speaker = 0; speaker < rows.outputs; ++speaker) {
            add(track, FirstOutput + speaker, low);
        }
    }
}

int VisualRowMap::at(int y) const noexcept {
    if (y < 0 || y >= height()) {
        return -1;
    }
    return static_cast<int>(std::upper_bound(top_.begin(), top_.end(), y) - top_.begin()) - 1;
}

TrackRowRange VisualRowMap::visible(int from, int to) const noexcept {
    const int low = std::max(from, 0);
    const int high = std::min(to, height());
    return low >= high ? TrackRowRange{} : TrackRowRange{at(low), at(high - 1) + 1};
}
