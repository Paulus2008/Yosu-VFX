#include "ExchangeTimeline.h"

#include "backend/Effects/Composition/TransitionKind.h"

#include <QCoreApplication>
#include <QDir>
#include <QHash>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <string>
#include <tuple>

namespace {

QString tr(const char* text) { return QCoreApplication::translate("Conform", text); }

double seconds(const RationalTime& time) { return static_cast<double>(time.num) / static_cast<double>(time.den); }

} // namespace

RationalTime ExchangeClip::shown(const FrameRate& rate) const {
    const RationalTime length = rate.timeOfFrame(frames) * speedPermille;
    return {length.num, length.den * 1000};
}

const QStringList& ExchangeTimeline::colourNames() {
    static const QStringList names{QStringLiteral("GREEN"),  QStringLiteral("BLUE"), QStringLiteral("CYAN"), QStringLiteral("YELLOW"),
                                   QStringLiteral("ORANGE"), QStringLiteral("RED"),  QStringLiteral("PINK"), QStringLiteral("PURPLE")};
    return names;
}

int ExchangeTimeline::colourOf(const QString& name) {
    const QString upper = name.trimmed().toUpper();
    return upper == QLatin1String("MAGENTA") ? 7 : static_cast<int>(colourNames().indexOf(upper)) + 1;
}

void ExchangeTimeline::tidy() {
    clips.erase(std::remove_if(clips.begin(), clips.end(),
                               [this](const ExchangeClip& clip) {
                                   return clip.frames <= 0 || clip.start < 0 || clip.end() > 1LL << 30 || clip.track < 0 ||
                                          clip.track >= static_cast<int>(tracks.size());
                               }),
                clips.end());
    const auto byPlace = [](const ExchangeClip& a, const ExchangeClip& b) { return std::tie(a.track, a.start) < std::tie(b.track, b.start); };
    std::stable_sort(clips.begin(), clips.end(), byPlace);
    // Overlaps: the later clip moves to a track of its own beside its track.
    std::vector<std::vector<std::int64_t>> ends(tracks.size()); // per track, of its parts
    std::vector<int> part(clips.size(), 0);
    for (std::size_t index = 0; index < clips.size(); ++index) {
        auto& lanes = ends[static_cast<std::size_t>(clips[index].track)];
        std::size_t lane = 0;
        while (lane < lanes.size() && lanes[lane] > clips[index].start) {
            ++lane;
        }
        if (lane == lanes.size()) {
            lanes.push_back(0);
        }
        lanes[lane] = clips[index].end();
        part[index] = static_cast<int>(lane);
    }
    if (std::any_of(ends.begin(), ends.end(), [](const auto& lanes) { return lanes.size() > 1; })) {
        std::vector<ExchangeTrack> wider;
        std::vector<int> first(tracks.size());
        for (std::size_t track = 0; track < tracks.size(); ++track) {
            const int count = std::max<int>(1, static_cast<int>(ends[track].size()));
            // A picture above another one hides it: the later clip on top.
            first[track] = static_cast<int>(wider.size()) + (tracks[track].audio ? 0 : count - 1);
            for (int lane = 0; lane < count; ++lane) {
                const bool original = lane == (tracks[track].audio ? 0 : count - 1);
                wider.push_back(original ? tracks[track] : ExchangeTrack{QString(), tracks[track].audio, tracks[track].muted});
            }
        }
        for (std::size_t index = 0; index < clips.size(); ++index) {
            const auto track = static_cast<std::size_t>(clips[index].track);
            clips[index].track = first[track] + (tracks[track].audio ? part[index] : -part[index]);
        }
        tracks = std::move(wider);
        std::stable_sort(clips.begin(), clips.end(), byPlace);
    }
    QHash<int, int> linked;
    for (const ExchangeClip& clip : clips) {
        ++linked[clip.link];
    }
    for (std::size_t index = 0; index < clips.size(); ++index) {
        ExchangeClip& clip = clips[index];
        clip.link = clip.link > 0 && linked.value(clip.link) > 1 ? clip.link : 0;
        clip.speedPermille = std::clamp(clip.speedPermille, 10, 100000);
        const bool meets = index > 0 && clips[index - 1].track == clip.track && clips[index - 1].end() == clip.start;
        if (clip.transition.frames() > 0 && !meets) {
            clip.fadeIn = std::max(clip.fadeIn, clip.transition.after); // nothing to come from
            clip.transition = {};
        }
        clip.fadeIn = static_cast<int>(std::clamp<std::int64_t>(clip.fadeIn, 0, clip.frames));
        clip.fadeOut = static_cast<int>(std::clamp<std::int64_t>(clip.fadeOut, 0, clip.frames));
    }
}

namespace Conform {

std::int64_t relabel(std::int64_t count, const FrameRate& from, const FrameRate& to) {
    const std::int64_t a = from.isValid() ? from.nominalFramesPerSecond() : 0;
    const std::int64_t b = to.isValid() ? to.nominalFramesPerSecond() : 0;
    return a == b || a == 0 || b == 0 ? count : (count * b + a / 2) / a;
}

ExchangeTransition transitionAt(const QString& kind, std::int64_t start, std::int64_t frames, std::int64_t cut) {
    const std::int64_t before = std::clamp<std::int64_t>(cut - start, 0, frames);
    return {kind, static_cast<int>(before), static_cast<int>(frames - before)};
}

QString transitionKind(const QString& name) {
    const std::string id = name.toStdString();
    for (const TransitionKind kind : transitionKinds) {
        if (transitionKindId(kind) == id) {
            return name;
        }
    }
    const auto is = [&name](const char* word) { return name.contains(QLatin1String(word), Qt::CaseInsensitive); };
    const TransitionKind kind = is("white")                                ? TransitionKind::DipToWhite
                                : is("black") || is("dip") || is("fade")   ? TransitionKind::DipToBlack
                                : is("clock")                              ? TransitionKind::Clock
                                : is("iris") || is("circle")               ? TransitionKind::Iris
                                : is("push")                               ? TransitionKind::Push
                                : is("slide")                              ? TransitionKind::Slide
                                : is("wipe") || is("edge")                 ? TransitionKind::Wipe
                                : is("zoom")                               ? TransitionKind::Zoom
                                                                           : TransitionKind::CrossDissolve;
    return QString::fromLatin1(transitionKindId(kind).data(), static_cast<qsizetype>(transitionKindId(kind).size()));
}

QString pathOfUrl(const QString& url) {
    if (url.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)) {
        QUrl parsed(url);
        if (parsed.host() == QLatin1String("localhost")) {
            parsed.setHost(QString()); // "file://localhost/C:/..."
        }
        QString path = parsed.toLocalFile();
        if (path.size() > 2 && path[0] == QLatin1Char('/') && path[2] == QLatin1Char(':')) {
            path.remove(0, 1);
        }
        return QDir::cleanPath(path);
    }
    return url.contains(QLatin1String("://")) ? QString() : QDir::cleanPath(QDir::fromNativeSeparators(url));
}

QString urlOfPath(const QString& path) { return QString::fromLatin1(QUrl::fromLocalFile(path).toEncoded()); }

void addPieces(ExchangeTimeline& timeline, const ExchangeClip& clip, const std::vector<SpeedPiece>& pieces) {
    std::int64_t at = clip.start;
    std::vector<ExchangeClip> made;
    for (const SpeedPiece& piece : pieces) {
        if (piece.frames <= 0) {
            continue;
        }
        ExchangeClip part = clip;
        const double length = seconds(timeline.rate.timeOfFrame(piece.frames));
        const double speed = seconds(piece.to - piece.from) / length;
        part.start = at;
        part.frames = piece.frames;
        part.reverse = speed < 0.0;
        part.in = part.reverse ? piece.to : piece.from;
        part.speedPermille = static_cast<int>(std::lround(std::min(std::abs(speed), 100.0) * 1000.0));
        if (part.speedPermille < 10) {
            part.speedPermille = 10;
            timeline.note(tr("Frozen pictures move at 1 % speed: this program has no freeze frame."));
        }
        at += piece.frames;
        made.push_back(std::move(part));
    }
    for (std::size_t index = 0; index < made.size(); ++index) {
        ExchangeClip& part = made[index];
        if (index > 0) {
            part.transition = {};
            part.fadeIn = 0;
        }
        if (index + 1 < made.size()) {
            part.fadeOut = 0;
        }
        const std::int64_t shift = part.start - clip.start;
        std::vector<ExchangeMarker> own;
        for (ExchangeMarker marker : clip.markers) {
            marker.frame -= shift;
            if (marker.frame >= 0 && marker.frame < part.frames) {
                own.push_back(std::move(marker));
            }
        }
        part.markers = std::move(own);
        if (made.size() > 1) {
            part.link = 0;
            part.native = {};
        }
        timeline.clips.push_back(std::move(part));
    }
    if (made.size() > 1) {
        timeline.note(tr("Speed ramps became clips of constant speed, one per straight piece of the curve."));
    }
}

} // namespace Conform
