#pragma once

#include "backend/Time/RationalTime.h"

#include <QJsonObject>
#include <QSize>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <optional>
#include <vector>

// A cut as programs exchange it: plain data without widgets, media or files.
// The formats (ExchangeFormat) read and write this; TimelineExchange turns it
// into clips of the timeline and back.

struct ExchangeMarker {
    std::int64_t frame = 0; // of a clip: from its start; of the timeline: from frame 0
    std::int64_t frames = 1;
    QString label;
    int colour = 0; // 0: none; 1 ..: ExchangeTimeline::colourNames()
    bool operator==(const ExchangeMarker& o) const { return frame == o.frame && frames == o.frames && label == o.label && colour == o.colour; }
};

struct ExchangeTransition {
    QString kind; // transitionKindId(); empty: none
    int before = 0; // frames ahead of the cut
    int after = 0;
    int frames() const noexcept { return before + after; }
    bool operator==(const ExchangeTransition& o) const { return frames() == o.frames() && (frames() == 0 || (kind == o.kind && before == o.before)); }
};

struct ExchangeClip {
    int track = 0; // index
    std::int64_t start = 0; // timeline frames
    std::int64_t frames = 0;
    QString name;
    QString file; // local path; empty: the format knows only names
    QString reel;
    // The source: its rate and length, and the timecode of its first frame as
    // a count of frames. `in` is the earliest time shown, from that frame on;
    // without `fileStart` (an EDL never says it) from 00:00:00:00 on.
    FrameRate sourceRate{0, 1};
    std::int64_t sourceFrames = 0; // 0: unknown
    std::optional<std::int64_t> fileStart;
    RationalTime in;
    int speedPermille = 1000;
    bool reverse = false;
    int link = 0; // the same number: picture and sound belong together
    bool disabled = false;
    int colour = 0;
    double gainDb = 0.0;
    ExchangeTransition transition; // from the clip that ends at `start`
    int fadeIn = 0;                // with nothing (or what lies below) before it
    int fadeOut = 0;
    std::vector<ExchangeMarker> markers;
    QJsonObject native; // all of the clip, for this program only (.otio)

    std::int64_t end() const noexcept { return start + frames; }
    // Length of the source it shows.
    RationalTime shown(const FrameRate& rate) const;
};

struct ExchangeTrack {
    QString name; // empty: by its position
    bool audio = false;
    bool muted = false;
    int id = -1; // in this program; -1: made elsewhere
};

struct ExchangeTimeline {
    QString name;
    FrameRate rate{24, 1};
    bool dropFrame = false;
    std::int64_t start = 0; // timecode of frame 0, in frames
    QSize size;             // empty: not said
    std::vector<ExchangeTrack> tracks; // video from the top, then audio
    std::vector<ExchangeClip> clips;   // by track, then start
    std::vector<ExchangeMarker> markers;
    QJsonObject native;
    QStringList notes; // what the format or this program cannot hold

    void note(const QString& text) {
        if (!notes.contains(text)) {
            notes.append(text);
        }
    }
    // Colours as the file formats name them, by index - 1.
    static const QStringList& colourNames();
    static int colourOf(const QString& name); // 0: unknown
    // After reading: clips of no length go, those that overlap get tracks of
    // their own, the rest is sorted; links that hold one clip are dropped.
    void tidy();
};

namespace Conform {

// A count of frames in another rate; the label stays the same where both
// count alike ("01:00:00:00" is that at 24 and at 23.976).
std::int64_t relabel(std::int64_t count, const FrameRate& from, const FrameRate& to);

// The overlap [start, start + frames) of two clips that meet at `cut`.
ExchangeTransition transitionAt(const QString& kind, std::int64_t start, std::int64_t frames, std::int64_t cut);

// A name for a kind of transition: ours, or what other programs call it.
QString transitionKind(const QString& name);

// "file:///C:/a%20b.mov" and back; a plain path stays one.
QString pathOfUrl(const QString& url);
QString urlOfPath(const QString& path);

// A straight piece of a speed curve: `frames` of the timeline show the source
// from `from` to `to`.
struct SpeedPiece {
    std::int64_t frames = 0;
    RationalTime from;
    RationalTime to;
};
// The clip in pieces of constant speed, which this program's clips have. Exact
// where the curve is straight between its points.
void addPieces(ExchangeTimeline& timeline, const ExchangeClip& clip, const std::vector<SpeedPiece>& pieces);

} // namespace Conform
