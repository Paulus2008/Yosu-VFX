#pragma once

#include "ExchangeTimeline.h"

#include <QSet>
#include <QString>

#include <vector>

// Finds the camera originals an imported cut means: by timecode, reel and file
// name. Plain data; any thread.
namespace MediaMatcher {

// A file in the Media Bin, as it was probed.
struct Original {
    QString path;
    FrameRate rate{0, 1};
    std::int64_t frames = 0;
    std::optional<std::int64_t> start; // timecode of the first frame, in frames
    QString reel;
    bool picture = true;
    bool sound = true;
};

enum Reason : unsigned { SamePath = 1, SameName = 2, SameReel = 4, SameTimecode = 8 };

struct Candidate {
    int original = -1;
    int score = 0;
    unsigned reasons = 0;
};

struct Match {
    std::vector<Candidate> candidates; // the best first
    // The first one is meant without doubt: none other is as good.
    bool certain() const noexcept { return !candidates.empty() && (candidates.size() == 1 || candidates[0].score > candidates[1].score); }
};

// One per clip. A name counts without folders and endings (a proxy "A001.mov"
// means "A001.mxf"); a timecode that is not within the file rules it out,
// unless the list says the whole path.
std::vector<Match> match(const ExchangeTimeline& timeline, const std::vector<Original>& originals);

// Where the clip begins in the file, from its first frame on.
RationalTime startIn(const ExchangeClip& clip, const Original& original);

} // namespace MediaMatcher
