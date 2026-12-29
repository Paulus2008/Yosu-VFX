#include "MediaMatcher.h"

#include <QFileInfo>
#include <QHash>

#include <algorithm>
#include <cmath>

namespace {

QString stem(const QString& name) {
    const QString last = name.section(QLatin1Char('/'), -1).section(QLatin1Char('\\'), -1).toLower();
    const qsizetype dot = last.lastIndexOf(QLatin1Char('.'));
    // Only a real ending: "A001.C002" is a name.
    return dot > 0 && last.size() - dot <= 6 && last.mid(dot + 1).contains(QLatin1Char('.')) == false && !last.mid(dot + 1, 1).at(0).isDigit() ? last.left(dot) : last;
}

// What an EDL makes of a reel: other letters are "_".
QString plain(const QString& reel) {
    QString result;
    for (const QChar each : reel) {
        result.append(each.isLetterOrNumber() ? each.toLower() : QLatin1Char('_'));
    }
    return result;
}

bool sameReel(const QString& a, const QString& b) {
    if (a.isEmpty() || b.isEmpty()) {
        return false;
    }
    const QString x = plain(a);
    const QString y = plain(b);
    // Tapes have eight letters in an old list.
    return x == y || (x.size() == 8 && y.startsWith(x)) || (y.size() == 8 && x.startsWith(y));
}

double seconds(const RationalTime& time) { return static_cast<double>(time.num) / static_cast<double>(time.den); }

// The originals by the clock on their first frame, for lists that say nothing
// but timecodes. Labels, not time: 23.976 counts like 24.
class ByClock {
public:
    explicit ByClock(const std::vector<MediaMatcher::Original>& originals) {
        for (std::size_t index = 0; index < originals.size(); ++index) {
            const MediaMatcher::Original& each = originals[index];
            if (each.start.value_or(0) > 0 && each.rate.isValid()) {
                const double count = each.rate.nominalFramesPerSecond();
                order_.emplace_back(static_cast<double>(*each.start) / count, static_cast<int>(index));
                longest_ = std::max(longest_, static_cast<double>(each.frames) / count);
            }
        }
        std::sort(order_.begin(), order_.end());
    }
    // All that may hold it, and some that do not.
    void addAround(const ExchangeClip& clip, std::vector<int>& possible) const {
        constexpr double Drift = 90.0; // of 24 hours at 23.976
        const double at = seconds(clip.in) + (clip.fileStart && clip.sourceRate.isValid() ? static_cast<double>(*clip.fileStart) / clip.sourceRate.nominalFramesPerSecond() : 0.0);
        for (auto each = std::lower_bound(order_.begin(), order_.end(), std::pair(at - longest_ - Drift, 0)); each != order_.end() && each->first <= at + Drift; ++each) {
            possible.push_back(each->second);
        }
    }

private:
    std::vector<std::pair<double, int>> order_;
    double longest_ = 0.0;
};

} // namespace

RationalTime MediaMatcher::startIn(const ExchangeClip& clip, const Original& original) {
    if (clip.fileStart) {
        // The list knows the file; does it begin where this one does?
        if (!original.start || !original.rate.isValid() || !clip.sourceRate.isValid()) {
            return clip.in;
        }
        const std::int64_t shift = Conform::relabel(*clip.fileStart, clip.sourceRate, original.rate) - *original.start;
        // Within a minute of the other end it is a shorter copy; else it has no timecode of its own.
        const RationalTime moved = clip.in + original.rate.timeOfFrame(shift);
        return *clip.fileStart != 0 && shift != 0 && !(moved < RationalTime()) ? moved : clip.in;
    }
    const std::int64_t start = original.start && original.rate.isValid() ? Conform::relabel(*original.start, original.rate, clip.sourceRate) : 0;
    return clip.in - clip.sourceRate.timeOfFrame(start);
}

std::vector<MediaMatcher::Match> MediaMatcher::match(const ExchangeTimeline& timeline, const std::vector<Original>& originals) {
    // By name and by reel; timecode is only compared with what those leave, or
    // with everything if the list has neither.
    QHash<QString, std::vector<int>> byStem;
    std::vector<QString> stems;
    stems.reserve(originals.size());
    for (std::size_t index = 0; index < originals.size(); ++index) {
        stems.push_back(stem(originals[index].path));
        byStem[stems.back()].push_back(static_cast<int>(index));
    }
    const ByClock byClock(originals);
    QHash<QString, std::vector<int>> byReel; // the few reels a list has
    std::vector<Match> result(timeline.clips.size());
    for (std::size_t index = 0; index < timeline.clips.size(); ++index) {
        const ExchangeClip& clip = timeline.clips[index];
        const bool audio = timeline.tracks[static_cast<std::size_t>(clip.track)].audio;
        std::vector<int> possible;
        const auto addAll = [&possible](const std::vector<int>& more) { possible.insert(possible.end(), more.begin(), more.end()); };
        QStringList names;
        for (const QString& name : {clip.file, clip.name, clip.reel}) {
            if (const QString each = name.isEmpty() ? QString() : stem(name); !each.isEmpty() && !names.contains(each)) {
                names.append(each);
                addAll(byStem.value(each));
            }
        }
        if (!clip.reel.isEmpty()) {
            auto known = byReel.find(clip.reel);
            if (known == byReel.end()) {
                known = byReel.insert(clip.reel, {});
                for (std::size_t each = 0; each < originals.size(); ++each) {
                    if (sameReel(clip.reel, originals[each].reel) || sameReel(clip.reel, stems[each])) {
                        known->push_back(static_cast<int>(each));
                    }
                }
            }
            addAll(*known);
        }
        const bool nothingElse = possible.empty() && clip.in > RationalTime();
        if (nothingElse && (clip.fileStart.value_or(1) != 0)) {
            byClock.addAround(clip, possible);
        }
        std::sort(possible.begin(), possible.end());
        possible.erase(std::unique(possible.begin(), possible.end()), possible.end());
        for (const int each : possible) {
            const Original& original = originals[static_cast<std::size_t>(each)];
            if (audio ? !original.sound : !original.picture) {
                continue;
            }
            Candidate candidate{each, 0, 0};
            const bool path = !clip.file.isEmpty() && clip.file.compare(original.path, Qt::CaseInsensitive) == 0;
            if (path) {
                candidate.score += 100;
                candidate.reasons |= SamePath;
            }
            if (names.contains(stems[static_cast<std::size_t>(each)])) {
                candidate.score += 20;
                candidate.reasons |= SameName;
            }
            if (sameReel(clip.reel, original.reel)) {
                candidate.score += 10;
                candidate.reasons |= SameReel;
            }
            if (original.rate.isValid() && original.frames > 0) {
                const double frame = 1.0 / original.rate.framesPerSecond();
                const double from = seconds(startIn(clip, original));
                const double to = from + seconds(clip.shown(timeline.rate));
                const double length = seconds(original.rate.timeOfFrame(original.frames));
                const bool inside = from > -1.5 * frame && to < length + 1.5 * frame;
                const bool stated = original.start && (clip.fileStart ? *clip.fileStart != 0 : clip.in > RationalTime()) && *original.start != 0;
                if (inside && stated) {
                    candidate.score += 15;
                    candidate.reasons |= SameTimecode;
                } else if (!inside && !path) {
                    continue;
                }
            }
            if (!nothingElse || (candidate.reasons & SameTimecode)) {
                result[index].candidates.push_back(candidate);
            }
        }
        std::stable_sort(result[index].candidates.begin(), result[index].candidates.end(), [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
    }
    return result;
}
