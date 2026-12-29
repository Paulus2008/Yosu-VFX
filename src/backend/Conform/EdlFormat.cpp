// CMX 3600: one video track, up to four sound tracks, whole frames, dissolves
// and constant speeds. What an EDL has no column for stands in comments that
// most programs know (FROM CLIP NAME, SOURCE FILE, LOC).

#include "ExchangeFormat.h"

#include "backend/Time/TimeText.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace {

constexpr int SoundTracks = 4;
constexpr int LongestReel = 32; // "file32"; tapes have 8

QString tr(const char* text) { return QCoreApplication::translate("Conform", text); }

// "A", "A2", then as "AUD" lines give them.
QString channelOf(int sound) { return sound == 0 ? QStringLiteral("A") : sound == 1 ? QStringLiteral("A2") : QStringLiteral("NONE"); }

QString reelOf(const ExchangeClip& clip) {
    QString reel = clip.reel.isEmpty() ? QFileInfo(clip.file).completeBaseName() : clip.reel;
    static const QRegularExpression odd(QStringLiteral("[^A-Za-z0-9_.-]"));
    reel.replace(odd, QStringLiteral("_"));
    return reel.isEmpty() ? QStringLiteral("AX") : reel.left(LongestReel);
}

} // namespace

QByteArray ExchangeFormat::writeEdl(ExchangeTimeline& timeline, int videoTrack) {
    const TimecodeCount record{timeline.rate, timeline.dropFrame && usesDropFrame(timeline.rate), 0};
    QString text = QStringLiteral("TITLE: %1\nFCM: %2\n\n").arg(timeline.name.simplified().left(70), record.dropFrame ? QStringLiteral("DROP FRAME") : QStringLiteral("NON-DROP FRAME"));
    int number = 0;
    std::vector<const ExchangeClip*> events;
    std::vector<int> sounds;
    for (int track = 0; track < static_cast<int>(timeline.tracks.size()); ++track) {
        if (timeline.tracks[static_cast<std::size_t>(track)].audio) {
            sounds.push_back(track);
        }
    }
    for (const ExchangeClip& clip : timeline.clips) {
        const auto sound = std::find(sounds.begin(), sounds.end(), clip.track) - sounds.begin();
        if (clip.disabled) {
            timeline.note(tr("Disabled clips are not in an EDL."));
        } else if (clip.track == videoTrack || (sound < static_cast<std::ptrdiff_t>(sounds.size()) && sound < SoundTracks)) {
            events.push_back(&clip);
        } else if (sound < static_cast<std::ptrdiff_t>(sounds.size())) {
            timeline.note(tr("An EDL holds four sound tracks; the others were left out."));
        }
    }
    const auto place = [videoTrack](const ExchangeClip& clip) { return clip.track == videoTrack ? -1 : clip.track; };
    std::stable_sort(events.begin(), events.end(), [&place](const ExchangeClip* a, const ExchangeClip* b) {
        return std::pair(a->start, place(*a)) < std::pair(b->start, place(*b));
    });
    const auto line = [&](const QString& reel, const QString& channel, const QString& cut, std::int64_t in, std::int64_t out, std::int64_t from, std::int64_t to) {
        text += QStringLiteral("%1  %2 %3 %4 %5 %6 %7 %8\n")
                    .arg(number, 3, 10, QLatin1Char('0'))
                    .arg(reel.leftJustified(8), channel.leftJustified(5), cut.leftJustified(8), record.at(in), record.at(out), record.at(timeline.start + from), record.at(timeline.start + to));
    };
    for (const ExchangeClip* clip : events) {
        const auto sound = std::find(sounds.begin(), sounds.end(), clip->track) - sounds.begin();
        const bool picture = clip->track == videoTrack;
        const QString channel = picture ? QStringLiteral("V") : channelOf(static_cast<int>(sound));
        const std::int64_t base = Conform::relabel(clip->fileStart.value_or(0), clip->sourceRate, timeline.rate);
        const std::int64_t in = base + timeline.rate.nearestFrame(clip->in);
        // A dissolve lies behind its record in: both clips move to where it begins.
        const ExchangeClip* previous = nullptr;
        const ExchangeClip* next = nullptr;
        if (clip != timeline.clips.data() && clip[-1].track == clip->track && clip[-1].end() == clip->start) {
            previous = clip - 1;
        }
        if (clip != &timeline.clips.back() && clip[1].track == clip->track && clip[1].start == clip->end()) {
            next = clip + 1;
        }
        const int before = previous ? clip->transition.before : 0;
        const int shortened = next ? next->transition.before : clip->fadeOut;
        const auto scaled = [clip](std::int64_t frames) { return static_cast<std::int64_t>(std::llround(static_cast<double>(frames) * clip->speedPermille / 1000.0)); };
        const std::int64_t from = clip->start - before;
        const std::int64_t to = clip->end() - shortened;
        const std::int64_t length = scaled(to - from);
        const std::int64_t first = clip->reverse ? in + scaled(shortened) : in - scaled(before);
        const int dissolve = previous && clip->transition.frames() > 0 ? clip->transition.frames() : clip->fadeIn;
        ++number;
        if (dissolve > 0) {
            const QString out = previous && clip->transition.frames() > 0 ? reelOf(*previous) : QStringLiteral("BL");
            const std::int64_t edge = out == QLatin1String("BL") ? 0
                                      : Conform::relabel(previous->fileStart.value_or(0), previous->sourceRate, timeline.rate) +
                                            timeline.rate.nearestFrame(previous->in + previous->shown(timeline.rate));
            line(out, channel, QStringLiteral("C"), edge, edge, from, from);
            const bool wipe = previous && clip->transition.kind == QLatin1String("wipe");
            line(reelOf(*clip), channel, QStringLiteral("%1 %2").arg(wipe ? QStringLiteral("W001") : QStringLiteral("D")).arg(dissolve, 3, 10, QLatin1Char('0')), first, first + length, from, to);
            if (previous && clip->transition.frames() > 0) {
                text += QStringLiteral("* FROM CLIP NAME: %1\n* TO CLIP NAME: %2\n").arg(previous->name.simplified(), clip->name.simplified());
                if (!wipe && clip->transition.kind != QLatin1String("crossDissolve")) {
                    text += QStringLiteral("* TRANSITION: %1\n").arg(clip->transition.kind);
                }
            } else {
                text += QStringLiteral("* TO CLIP NAME: %1\n").arg(clip->name.simplified());
            }
        } else {
            line(reelOf(*clip), channel, QStringLiteral("C"), first, first + length, from, to);
            text += QStringLiteral("* FROM CLIP NAME: %1\n").arg(clip->name.simplified());
        }
        if (clip->speedPermille != 1000 || clip->reverse) {
            const double speed = timeline.rate.framesPerSecond() * clip->speedPermille / 1000.0 * (clip->reverse ? -1.0 : 1.0);
            const QString digits = QString::number(std::abs(speed), 'f', 3).rightJustified(7, QLatin1Char('0'));
            text += QStringLiteral("M2   %1 %2%3 %4\n").arg(reelOf(*clip).leftJustified(8), speed < 0.0 ? QStringLiteral("-") : QStringLiteral(" "), digits,
                                                             record.at(clip->reverse ? std::max(first, first + length - 1) : first));
        }
        if (!picture && sound >= 2) {
            text += QStringLiteral("AUD  %1\n").arg(sound + 1);
        }
        if (!clip->file.isEmpty()) {
            text += QStringLiteral("* SOURCE FILE: %1\n").arg(clip->file);
        }
        for (const ExchangeMarker& marker : clip->markers) {
            text += QStringLiteral("* LOC: %1 %2 %3\n").arg(record.at(timeline.start + clip->start + marker.frame),
                                                            ExchangeTimeline::colourNames().value(marker.colour - 1, QStringLiteral("GREEN")).leftJustified(7), marker.label.simplified());
        }
        if (!next && clip->fadeOut > 0) {
            ++number;
            const std::int64_t edge = clip->reverse ? first : first + length;
            line(reelOf(*clip), channel, QStringLiteral("C"), edge, edge, to, to);
            line(QStringLiteral("BL"), channel, QStringLiteral("D    %1").arg(clip->fadeOut, 3, 10, QLatin1Char('0')), 0, clip->fadeOut, to, clip->end());
            if (!picture && sound >= 2) {
                text += QStringLiteral("AUD  %1\n").arg(sound + 1);
            }
        }
        if (clip->gainDb != 0.0) {
            timeline.note(tr("An EDL holds no levels."));
        }
    }
    if (!timeline.markers.empty()) {
        for (const ExchangeMarker& marker : timeline.markers) {
            text += QStringLiteral("* LOC: %1 %2 %3\n").arg(record.at(timeline.start + marker.frame),
                                                            ExchangeTimeline::colourNames().value(marker.colour - 1, QStringLiteral("GREEN")).leftJustified(7), marker.label.simplified());
        }
    }
    if (std::any_of(events.begin(), events.end(), [&timeline](const ExchangeClip* clip) { return clip->sourceRate.isValid() && clip->sourceRate != timeline.rate; })) {
        timeline.note(tr("An EDL counts every source at the rate of the timeline: sources of another rate may be a frame off."));
    }
    text.replace(QLatin1Char('\n'), QStringLiteral("\r\n"));
    return text.toUtf8();
}

std::optional<ExchangeTimeline> ExchangeFormat::readEdl(const QByteArray& data, const FrameRate& rate, QString* error) {
    ExchangeTimeline result;
    result.rate = rate;
    TimecodeCount count{rate, false, 0};
    static const QRegularExpression event(QStringLiteral(
        R"(^(\d+)\s+(\S+)\s+(V|A\d*|B|AA|AA/V|A\d*/V|NONE|VA\d*)\s+(C|D|W\d*|K\s?[BO]?|KB|KO)\s*(\d+)?\s+(\d\d[:;.]\d\d[:;.]\d\d[:;.]\d\d+)\s+(\d\d[:;.]\d\d[:;.]\d\d[:;.]\d\d+)\s+(\d\d[:;.]\d\d[:;.]\d\d[:;.]\d\d+)\s+(\d\d[:;.]\d\d[:;.]\d\d[:;.]\d\d+))"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression motion(QStringLiteral(R"(^M2\s+(\S+)\s+([-+]?\s*[\d.]+)\s+(\d\d[:;.]\S+))"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression locator(QStringLiteral(R"(^\*\s*LOC:\s*(\d\d[:;.]\d\d[:;.]\d\d[:;.]\d\d+)\s+(\S+)\s*(.*)$)"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression comment(QStringLiteral(R"(^\*\s*(FROM CLIP NAME|TO CLIP NAME|SOURCE FILE|FROM FILE|TRANSITION|FINAL CUT PRO REEL)\s*:\s*(.*)$)"), QRegularExpression::CaseInsensitiveOption);

    struct Event {
        int channel = 0; // 0: picture, 1 ..: sound
        QString reel;
        std::int64_t in = 0, out = 0, from = 0, to = 0; // counts of frames
        int dissolve = 0;
        bool wipe = false;
        QString kind, name, fromName, file;
        double speed = 0.0;    // frames a second; 0: as it is
        int unit = 0;          // events of one line: picture with sound
    };
    std::vector<Event> events;
    std::vector<ExchangeMarker> markers;
    std::size_t current = 0; // the first of the last line
    int unit = 0;
    const auto eachOfCurrent = [&](const auto& set) {
        for (std::size_t index = current; index < events.size(); ++index) {
            set(events[index]);
        }
    };
    int lineNumber = 0;
    for (const QByteArray& raw : data.split('\n')) {
        ++lineNumber;
        const QString line = QString::fromUtf8(raw).trimmed();
        if (line.startsWith(QLatin1String("TITLE:"), Qt::CaseInsensitive)) {
            result.name = line.mid(6).trimmed();
        } else if (line.startsWith(QLatin1String("FCM:"), Qt::CaseInsensitive)) {
            count.dropFrame = !line.contains(QLatin1String("NON"), Qt::CaseInsensitive) && usesDropFrame(rate);
            result.dropFrame = count.dropFrame;
        } else if (const auto match = event.match(line); match.hasMatch()) {
            Event each;
            std::int64_t* const times[] = {&each.in, &each.out, &each.from, &each.to};
            for (int index = 0; index < 4; ++index) {
                const QString written = match.captured(6 + index);
                const std::optional<TimecodeInput> time = count.parse(written);
                // A frame number past the second: the list has another rate.
                if (!time || written.mid(9).toInt() >= rate.nominalFramesPerSecond()) {
                    *error = tr("Line %1: the timecode %2 does not exist at this frame rate.").arg(lineNumber).arg(match.captured(6 + index));
                    return std::nullopt;
                }
                *times[index] = time->frames;
            }
            each.reel = match.captured(2);
            const QString cut = match.captured(4).toUpper();
            each.dissolve = cut.startsWith(QLatin1Char('C')) || cut.startsWith(QLatin1Char('K')) ? 0 : match.captured(5).toInt();
            each.wipe = cut.startsWith(QLatin1Char('W'));
            if (cut.startsWith(QLatin1Char('K'))) {
                result.note(tr("Keys of an EDL were read as cuts."));
            }
            each.unit = ++unit;
            const QString channels = match.captured(3).toUpper();
            current = events.size();
            const auto add = [&](int channel) {
                each.channel = channel;
                events.push_back(each);
            };
            const bool both = channels == QLatin1String("B") || channels == QLatin1String("AA/V");
            if (channels.contains(QLatin1Char('V')) || both) {
                add(0);
            }
            if (channels.contains(QLatin1Char('A')) || both || channels == QLatin1String("NONE")) {
                const int digits = QString(channels).remove(QRegularExpression(QStringLiteral("\\D"))).toInt();
                add(digits >= 1 && digits <= 24 ? digits : 1);
                if (channels.startsWith(QLatin1String("AA"))) {
                    add(2);
                }
            }
        } else if (const auto speed = motion.match(line); speed.hasMatch()) {
            const QString reel = speed.captured(1);
            const double value = speed.captured(2).remove(QLatin1Char(' ')).toDouble();
            // Of a dissolve either clip may move: the reel says which.
            for (std::size_t index = current; index < events.size(); ++index) {
                if (events[index].reel == reel) {
                    events[index].speed = value == 0.0 ? 1.0e-6 : value;
                }
            }
        } else if (const auto loc = locator.match(line); loc.hasMatch()) {
            if (const auto time = count.parse(loc.captured(1))) {
                markers.push_back({time->frames, 1, loc.captured(3).trimmed(), ExchangeTimeline::colourOf(loc.captured(2))});
            }
        } else if (line.startsWith(QLatin1String("AUD"), Qt::CaseInsensitive)) {
            const int channel = line.mid(3).trimmed().section(QLatin1Char(' '), 0, 0).toInt();
            eachOfCurrent([channel](Event& each) { each.channel = each.channel > 0 && channel > 2 && channel <= 24 ? channel : each.channel; });
        } else if (const auto note = comment.match(line); note.hasMatch()) {
            const QString what = note.captured(1).toUpper();
            const QString value = note.captured(2).trimmed();
            eachOfCurrent([&](Event& each) {
                if (what == QLatin1String("FROM CLIP NAME")) {
                    (each.dissolve > 0 ? each.fromName : each.name) = value;
                } else if (what == QLatin1String("TO CLIP NAME")) {
                    each.name = value;
                } else if (what == QLatin1String("TRANSITION")) {
                    each.kind = value;
                } else if (what == QLatin1String("FINAL CUT PRO REEL")) { // "long name REPLACED BY: short"
                    const QStringList names = value.split(QStringLiteral("REPLACED BY:"));
                    if (names.size() == 2 && names[1].trimmed() == each.reel) {
                        each.reel = names[0].trimmed();
                    }
                } else {
                    each.file = Conform::pathOfUrl(value);
                }
            });
        }
    }
    if (events.empty()) {
        *error = tr("There are no events in this EDL.");
        return std::nullopt;
    }
    // The hour a programme begins at is its timecode, not a gap.
    std::int64_t first = events.front().from;
    int sounds = 0;
    for (const Event& each : events) {
        first = std::min(first, each.from);
        sounds = std::max(sounds, each.channel);
    }
    const std::int64_t hour = count.frameOfSecond(3600);
    result.start = first / hour * hour;
    result.tracks.push_back({});
    for (int sound = 0; sound < sounds; ++sound) {
        result.tracks.push_back({QString(), true, false});
    }
    std::vector<int> last(static_cast<std::size_t>(sounds) + 1, -1); // clip ending the channel
    for (const Event& each : events) {
        const std::int64_t length = each.to - each.from;
        if (length < 0) {
            result.note(tr("Events that end before they begin were left out."));
            continue;
        }
        int& before = last[static_cast<std::size_t>(each.channel)];
        const bool black = each.reel.compare(QLatin1String("BL"), Qt::CaseInsensitive) == 0;
        ExchangeClip* outgoing = before >= 0 ? &result.clips[static_cast<std::size_t>(before)] : nullptr;
        const bool meets = outgoing && outgoing->end() == each.from - result.start;
        if (black) {
            if (each.dissolve > 0 && meets) { // out to black: the clip runs on until it is gone
                outgoing->frames += each.dissolve;
                outgoing->fadeOut = each.dissolve;
                if (outgoing->reverse) {
                    outgoing->in = outgoing->in - rate.timeOfFrame(std::llround(each.dissolve * outgoing->speedPermille / 1000.0));
                }
            }
            before = length > each.dissolve ? -1 : before;
            continue;
        }
        if (length == 0) {
            continue; // where a dissolve comes from: the clip before
        }
        ExchangeClip clip;
        clip.track = each.channel;
        clip.start = each.from - result.start;
        clip.frames = length;
        clip.name = each.name;
        clip.file = each.file;
        clip.reel = each.reel.compare(QLatin1String("AX"), Qt::CaseInsensitive) == 0 ? QString() : each.reel;
        clip.sourceRate = rate;
        clip.link = each.unit;
        const std::int64_t low = std::min(each.in, each.out);
        clip.in = rate.timeOfFrame(low);
        const double shown = static_cast<double>(std::abs(each.out - each.in));
        const double speed = each.speed != 0.0 ? std::abs(each.speed) / rate.framesPerSecond() : shown > 0 ? shown / static_cast<double>(length) : 1.0;
        // Lengths off by a frame are rounding, not speed.
        clip.speedPermille = each.speed == 0.0 && std::abs(shown - static_cast<double>(length)) <= 1.0 ? 1000 : static_cast<int>(std::clamp(std::round(speed * 1000.0), 10.0, 100000.0));
        clip.reverse = each.speed < 0.0 || each.out < each.in;
        if (each.dissolve > 0) {
            const int frames = static_cast<int>(std::min<std::int64_t>(each.dissolve, length));
            const QString kind = Conform::transitionKind(!each.kind.isEmpty() ? each.kind : each.wipe ? QStringLiteral("wipe") : QStringLiteral("crossDissolve"));
            if (meets) {
                // It begins at the edit: the clip before runs on to its middle.
                const int half = frames / 2;
                const RationalTime moved = rate.timeOfFrame(half);
                outgoing->frames += half;
                if (outgoing->reverse) {
                    const RationalTime off = moved * outgoing->speedPermille;
                    outgoing->in = outgoing->in - RationalTime(off.num, off.den * 1000);
                }
                clip.start += half;
                clip.frames -= half;
                if (!clip.reverse) {
                    const RationalTime off = moved * clip.speedPermille;
                    clip.in = clip.in + RationalTime(off.num, off.den * 1000);
                }
                clip.transition = {kind, half, frames - half};
                if (!each.fromName.isEmpty() && outgoing->name.isEmpty()) {
                    outgoing->name = each.fromName;
                }
            } else {
                clip.fadeIn = frames;
            }
        }
        if (clip.name.isEmpty()) {
            clip.name = clip.reel;
        }
        result.clips.push_back(std::move(clip));
        before = static_cast<int>(result.clips.size()) - 1;
    }
    for (ExchangeMarker& marker : markers) {
        marker.frame -= result.start;
        result.markers.push_back(marker);
    }
    if (!result.clips.empty() && std::all_of(result.clips.begin(), result.clips.end(), [](const ExchangeClip& clip) { return clip.track != 0; })) {
        // Only sound: no empty picture track.
        result.tracks.erase(result.tracks.begin());
        for (ExchangeClip& clip : result.clips) {
            --clip.track;
        }
    }
    return result;
}
