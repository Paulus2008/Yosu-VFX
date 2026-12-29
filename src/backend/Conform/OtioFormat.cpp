// OpenTimelineIO, its own JSON (Timeline.1 / Clip.2; Clip.1 is read as well).
// What the format has no word for lies in "metadata" under OurKey, so a file of
// this program comes back whole, also after another one changed its cuts.

#include "ExchangeFormat.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <map>

namespace {

constexpr int DeepestNesting = 16;

QString tr(const char* text) { return QCoreApplication::translate("Conform", text); }
QString key(const char* text) { return QString::fromLatin1(text); }
const QString OurKey = QStringLiteral("yosuvfx");
const QString Schema = QStringLiteral("OTIO_SCHEMA");
const QString DefaultMedia = QStringLiteral("DEFAULT_MEDIA");

// --- Writing ----------------------------------------------------------------------

QJsonObject timeOf(double value, const FrameRate& rate) {
    return {{Schema, key("RationalTime.1")}, {key("rate"), rate.framesPerSecond()}, {key("value"), value}};
}

QJsonObject rangeOf(double start, double duration, const FrameRate& rate) {
    return {{Schema, key("TimeRange.1")}, {key("start_time"), timeOf(start, rate)}, {key("duration"), timeOf(duration, rate)}};
}

QJsonArray markersOf(const std::vector<ExchangeMarker>& markers, double from, const FrameRate& rate) {
    QJsonArray array;
    for (const ExchangeMarker& marker : markers) {
        array.append(QJsonObject{{Schema, key("Marker.2")},
                                 {key("name"), marker.label},
                                 {key("color"), ExchangeTimeline::colourNames().value(marker.colour - 1, key("WHITE"))},
                                 {key("comment"), QString()},
                                 {key("marked_range"), rangeOf(from + static_cast<double>(marker.frame), static_cast<double>(marker.frames), rate)},
                                 {key("metadata"), QJsonObject()}});
    }
    return array;
}

QJsonObject gapOf(std::int64_t frames, const FrameRate& rate) {
    return {{Schema, key("Gap.1")},         {key("name"), QString()},          {key("source_range"), rangeOf(0, static_cast<double>(frames), rate)},
            {key("effects"), QJsonArray()}, {key("markers"), QJsonArray()},    {key("enabled"), true},
            {key("metadata"), QJsonObject()}};
}

QJsonObject transitionOf(const QString& kind, int before, int after, const FrameRate& rate) {
    const bool dissolve = kind == QLatin1String("crossDissolve");
    return {{Schema, key("Transition.1")},
            {key("name"), kind},
            {key("transition_type"), dissolve ? key("SMPTE_Dissolve") : key("Custom_Transition")},
            {key("in_offset"), timeOf(before, rate)},
            {key("out_offset"), timeOf(after, rate)},
            {key("metadata"), QJsonObject{{OurKey, QJsonObject{{key("kind"), kind}}}}}};
}

QJsonObject clipOf(const ExchangeClip& clip, const FrameRate& rate) {
    const double base = static_cast<double>(Conform::relabel(clip.fileStart.value_or(0), clip.sourceRate, rate));
    const double in = base + static_cast<double>(clip.in.num) / static_cast<double>(clip.in.den) * rate.framesPerSecond();
    QJsonArray effects;
    if (clip.speedPermille != 1000 || clip.reverse) {
        effects.append(QJsonObject{{Schema, key("LinearTimeWarp.1")},
                                   {key("name"), QString()},
                                   {key("effect_name"), key("LinearTimeWarp")},
                                   {key("time_scalar"), (clip.reverse ? -1.0 : 1.0) * clip.speedPermille / 1000.0},
                                   {key("metadata"), QJsonObject()}});
    }
    QJsonObject media{{Schema, clip.file.isEmpty() ? key("MissingReference.1") : key("ExternalReference.1")},
                      {key("name"), clip.name},
                      {key("metadata"), clip.reel.isEmpty() ? QJsonObject() : QJsonObject{{key("reel"), clip.reel}}},
                      {key("available_range"), QJsonValue::Null},
                      {key("available_image_bounds"), QJsonValue::Null}};
    if (!clip.file.isEmpty()) {
        media.insert(key("target_url"), Conform::urlOfPath(clip.file));
    }
    if (clip.sourceRate.isValid() && clip.fileStart) {
        media.insert(key("available_range"),
                     rangeOf(static_cast<double>(*clip.fileStart), static_cast<double>(clip.sourceFrames), clip.sourceRate));
    }
    QJsonObject ours{{key("in"), QString::fromStdString(FrameRate(clip.in.num, clip.in.den).id())}};
    if (clip.link > 0) {
        ours.insert(key("link"), clip.link);
    }
    if (clip.colour > 0) {
        ours.insert(key("colour"), clip.colour);
    }
    if (clip.gainDb != 0.0) {
        ours.insert(key("gainDb"), clip.gainDb);
    }
    if (!clip.native.isEmpty()) {
        ours.insert(key("clip"), clip.native);
    }
    return {{Schema, key("Clip.2")},
            {key("name"), clip.name},
            {key("source_range"), rangeOf(in, static_cast<double>(clip.frames), rate)},
            {key("effects"), effects},
            {key("markers"), markersOf(clip.markers, in, rate)},
            {key("enabled"), !clip.disabled},
            {key("media_references"), QJsonObject{{DefaultMedia, media}}},
            {key("active_media_reference_key"), DefaultMedia},
            {key("metadata"), QJsonObject{{OurKey, ours}}}};
}

// --- Reading ----------------------------------------------------------------------

class Reader {
public:
    explicit Reader(QString* error) : error_(error) {}

    std::optional<ExchangeTimeline> read(const QByteArray& data) {
        QJsonParseError parse;
        const QJsonDocument document = QJsonDocument::fromJson(data, &parse);
        QJsonObject root = document.object();
        if (parse.error != QJsonParseError::NoError) {
            *error_ = tr("This is no OpenTimelineIO file: %1").arg(parse.errorString());
            return std::nullopt;
        }
        if (is(root, "SerializableCollection")) { // the first timeline in it
            const QJsonArray children = root.value(key("children")).toArray();
            const auto found = std::find_if(children.begin(), children.end(), [](const QJsonValue& each) { return is(each.toObject(), "Timeline"); });
            root = found == children.end() ? QJsonObject() : found->toObject();
        }
        const QJsonObject stack = root.value(key("tracks")).toObject();
        if (!is(root, "Timeline") || !is(stack, "Stack")) {
            *error_ = tr("There is no timeline in this OpenTimelineIO file.");
            return std::nullopt;
        }
        result_.name = root.value(key("name")).toString();
        const QJsonObject global = root.value(key("global_start_time")).toObject();
        const double rate = global.isEmpty() ? commonRate(stack) : global.value(key("rate")).toDouble();
        result_.rate = FrameRate::fromDouble(rate);
        if (!(rate >= 1.0 && rate <= 1000.0) || !result_.rate.isValid()) {
            *error_ = tr("The timeline states no usable frame rate.");
            return std::nullopt;
        }
        result_.start = std::llround(global.value(key("value")).toDouble());
        const QJsonObject ours = metadata(root);
        result_.dropFrame = ours.value(key("dropFrame")).toBool();
        result_.size = QSize(ours.value(key("width")).toInt(), ours.value(key("height")).toInt());
        result_.native = ours.value(key("project")).toObject();

        const QJsonArray children = stack.value(key("children")).toArray();
        // The stack counts from the bottom, this program's pictures from the top.
        for (const bool audio : {false, true}) {
            for (qsizetype step = 0; step < children.size(); ++step) {
                const QJsonObject child = children[audio ? step : children.size() - 1 - step].toObject();
                if ((child.value(key("kind")).toString() == QLatin1String("Audio")) != audio) {
                    continue;
                }
                const QString name = child.value(key("name")).toString();
                result_.tracks.push_back({metadata(child).value(key("unnamed")).toBool() ? QString() : name, audio, !child.value(key("enabled")).toBool(true),
                                          metadata(child).value(key("track")).toInt(-1)});
                place(child, static_cast<int>(result_.tracks.size()) - 1, 0.0, 0.0, 1.0e12, 0);
            }
        }
        readMarkers(stack.value(key("markers")).toArray(), 0.0, &result_.markers);
        return std::move(result_);
    }

private:
    static bool is(const QJsonObject& object, const char* schema) {
        return object.value(Schema).toString().section(QLatin1Char('.'), 0, 0) == QLatin1String(schema);
    }
    static QJsonObject metadata(const QJsonObject& object) {
        return object.value(key("metadata")).toObject().value(OurKey).toObject();
    }
    // In frames of the timeline.
    double frames(const QJsonValue& time) const {
        const QJsonObject object = time.toObject();
        const double rate = object.value(key("rate")).toDouble();
        return rate > 0.0 ? object.value(key("value")).toDouble() * result_.rate.framesPerSecond() / rate : 0.0;
    }
    // Of the lengths of the clips; the first track that has some decides.
    static double commonRate(const QJsonObject& stack) {
        for (const QJsonValue& track : stack.value(key("children")).toArray()) {
            std::map<double, int> rates;
            for (const QJsonValue& child : track.toObject().value(key("children")).toArray()) {
                const QJsonObject duration = child.toObject().value(key("source_range")).toObject().value(key("duration")).toObject();
                if (!duration.isEmpty()) {
                    ++rates[duration.value(key("rate")).toDouble()];
                }
            }
            if (!rates.empty()) {
                return std::max_element(rates.begin(), rates.end(), [](const auto& a, const auto& b) { return a.second < b.second; })->first;
            }
        }
        return 24.0;
    }

    static QJsonObject referenceOf(const QJsonObject& clip) {
        const QJsonObject references = clip.value(key("media_references")).toObject();
        return references.isEmpty() ? clip.value(key("media_reference")).toObject()
                                    : references.value(clip.value(key("active_media_reference_key")).toString(DefaultMedia)).toObject();
    }

    // Length of an item in frames of the timeline.
    double lengthOf(const QJsonObject& item, int depth) const {
        const QJsonObject range = item.value(key("source_range")).toObject();
        if (!range.isEmpty()) {
            return std::max(0.0, frames(range.value(key("duration"))));
        }
        if (is(item, "Clip")) {
            return std::max(0.0, frames(referenceOf(item).value(key("available_range")).toObject().value(key("duration"))));
        }
        double length = 0.0;
        if (depth < DeepestNesting) {
            for (const QJsonValue& child : item.value(key("children")).toArray()) {
                const QJsonObject each = child.toObject();
                if (!is(each, "Transition")) {
                    length = is(item, "Stack") ? std::max(length, lengthOf(each, depth + 1)) : length + lengthOf(each, depth + 1);
                }
            }
        }
        return length;
    }

    // The part [from, to) of a composition (its own time) from `at` on.
    void place(const QJsonObject& item, int track, double at, double from, double to, int depth) {
        if (depth > DeepestNesting) {
            return;
        }
        if (depth > 0) {
            result_.note(tr("Nested timelines were unpacked into their clips."));
        }
        const bool stack = is(item, "Stack");
        if (const QJsonObject range = item.value(key("source_range")).toObject(); !range.isEmpty() && depth > 0) {
            const double first = frames(range.value(key("start_time")));
            from += first;
            to = std::min(to + first, first + frames(range.value(key("duration"))));
        }
        const QJsonArray children = item.value(key("children")).toArray();
        double time = 0.0;
        for (qsizetype index = 0; index < children.size(); ++index) {
            const QJsonObject child = children[index].toObject();
            if (is(child, "Transition")) {
                continue; // with the clips beside it
            }
            const double length = lengthOf(child, depth);
            const double first = std::max(from, stack ? 0.0 : time);
            const double last = std::min(to, (stack ? 0.0 : time) + length);
            const double cut = first - (stack ? 0.0 : time); // off its beginning
            if (first < last && !is(child, "Gap")) {
                if (is(child, "Clip")) {
                    const auto neighbour = [&](qsizetype place) { return place >= 0 && place < children.size() ? children[place].toObject() : QJsonObject(); };
                    addClip(child, track, at + first - from, cut, last - first, neighbour(index - 1), neighbour(index - 2), neighbour(index + 1), neighbour(index + 2));
                } else {
                    place(child, track, at + first - from, cut, cut + last - first, depth + 1);
                }
            }
            time += length;
        }
    }

    void addClip(const QJsonObject& item, int track, double at, double cut, double length, const QJsonObject& before, const QJsonObject& beforeThat,
                 const QJsonObject& after, const QJsonObject& afterThat) {
        ExchangeClip clip;
        const QJsonObject ours = metadata(item);
        const QJsonObject media = referenceOf(item);
        clip.track = track;
        clip.start = std::llround(at);
        clip.frames = std::llround(at + length) - clip.start;
        clip.name = item.value(key("name")).toString();
        clip.file = Conform::pathOfUrl(media.value(key("target_url")).toString());
        clip.reel = media.value(key("metadata")).toObject().value(key("reel")).toString();
        clip.disabled = !item.value(key("enabled")).toBool(true);
        clip.link = ours.value(key("link")).toInt(item.value(key("metadata")).toObject().value(key("Resolve_OTIO")).toObject().value(key("Link Group ID")).toInt());
        clip.colour = std::clamp(ours.value(key("colour")).toInt(), 0, static_cast<int>(ExchangeTimeline::colourNames().size()));
        clip.gainDb = ours.value(key("gainDb")).toDouble();
        clip.native = ours.value(key("clip")).toObject();

        const QJsonObject available = media.value(key("available_range")).toObject();
        const QJsonObject range = item.value(key("source_range")).toObject();
        const QJsonObject start = (range.isEmpty() ? available : range).value(key("start_time")).toObject();
        FrameRate startRate = FrameRate::fromDouble(start.value(key("rate")).toDouble(result_.rate.framesPerSecond()));
        startRate = startRate.isValid() ? startRate : result_.rate;
        clip.sourceRate = startRate;
        double from = start.value(key("value")).toDouble();
        if (!available.isEmpty()) {
            const QJsonObject first = available.value(key("start_time")).toObject();
            if (const FrameRate rate = FrameRate::fromDouble(first.value(key("rate")).toDouble()); rate.isValid()) {
                clip.sourceRate = rate;
                clip.fileStart = std::llround(first.value(key("value")).toDouble());
                clip.sourceFrames = std::max<std::int64_t>(0, std::llround(available.value(key("duration")).toObject().value(key("value")).toDouble()));
                from -= static_cast<double>(Conform::relabel(*clip.fileStart, rate, startRate));
            }
        }
        if (std::abs(from) > 1.0e10) {
            result_.note(tr("A clip with an impossible source time was left out."));
            return;
        }
        for (const QJsonValue& value : item.value(key("effects")).toArray()) {
            const QJsonObject effect = value.toObject();
            if (is(effect, "FreezeFrame")) {
                clip.speedPermille = 10;
                result_.note(tr("Frozen pictures move at 1 % speed: this program has no freeze frame."));
            } else if (is(effect, "LinearTimeWarp")) {
                const double scalar = effect.value(key("time_scalar")).toDouble(1.0);
                clip.reverse = scalar < 0.0;
                clip.speedPermille = static_cast<int>(std::clamp(std::round(std::abs(scalar) * 1000.0), 10.0, 100000.0));
            } else if (clip.native.isEmpty()) {
                result_.note(tr("Effects of another program were left out: %1").arg(effect.value(key("effect_name")).toString(effect.value(key("name")).toString())));
            }
        }
        const auto rational = [&startRate](double count) { return RationalTime(std::llround(count * 1000.0) * startRate.den, startRate.num * 1000); };
        clip.in = rational(from);
        // Exactly, if nobody changed it since.
        const FrameRate exact = FrameRate::fromId(ours.value(key("in")).toString().toStdString(), FrameRate(0, 1));
        if (const RationalTime noted(exact.num, std::max<std::int64_t>(1, exact.den));
            ours.contains(key("in")) && std::abs(static_cast<double>(noted.num) / static_cast<double>(noted.den) -
                                                 static_cast<double>(clip.in.num) / static_cast<double>(clip.in.den)) < 1.0e-4) {
            clip.in = noted;
        }
        if (cut > 0.0 && !clip.reverse) {
            const RationalTime off = result_.rate.timeOfFrame(std::llround(cut)) * clip.speedPermille;
            clip.in = clip.in + RationalTime(off.num, off.den * 1000);
        }
        if (clip.in < RationalTime()) {
            clip.in = {};
        }
        const auto takes = [](const QJsonObject& neighbour) { return is(neighbour, "Clip") || is(neighbour, "Stack") || is(neighbour, "Track"); };
        if (cut == 0.0 && is(before, "Transition")) {
            const int in = static_cast<int>(std::lround(frames(before.value(key("in_offset")))));
            const int out = static_cast<int>(std::lround(frames(before.value(key("out_offset")))));
            if (takes(beforeThat)) {
                clip.transition = {kindOf(before), std::max(0, in), std::max(0, out)};
            } else {
                clip.fadeIn = std::max(0, out);
            }
        }
        if (is(after, "Transition") && !takes(afterThat)) {
            clip.fadeOut = std::max(0, static_cast<int>(std::lround(frames(after.value(key("in_offset"))))));
        }
        readMarkers(item.value(key("markers")).toArray(), start.value(key("value")).toDouble() * result_.rate.framesPerSecond() / startRate.framesPerSecond() + cut, &clip.markers);
        result_.clips.push_back(std::move(clip));
    }

    static QString kindOf(const QJsonObject& transition) {
        const QString ours = metadata(transition).value(key("kind")).toString();
        const QString type = transition.value(key("transition_type")).toString();
        return Conform::transitionKind(!ours.isEmpty() ? ours : type == QLatin1String("SMPTE_Dissolve") ? key("crossDissolve") : transition.value(key("name")).toString());
    }

    void readMarkers(const QJsonArray& array, double from, std::vector<ExchangeMarker>* markers) const {
        for (const QJsonValue& value : array) {
            const QJsonObject marker = value.toObject();
            const QJsonObject range = marker.value(key("marked_range")).toObject();
            const QString label = marker.value(key("name")).toString();
            markers->push_back({std::llround(frames(range.value(key("start_time"))) - from), std::max<std::int64_t>(1, std::llround(frames(range.value(key("duration"))))),
                                label.isEmpty() ? marker.value(key("comment")).toString() : label, ExchangeTimeline::colourOf(marker.value(key("color")).toString())});
        }
    }

    QString* error_;
    ExchangeTimeline result_;
};

} // namespace

std::optional<ExchangeTimeline> ExchangeFormat::readOtio(const QByteArray& data, QString* error) { return Reader(error).read(data); }

QByteArray ExchangeFormat::writeOtio(const ExchangeTimeline& timeline) {
    const FrameRate& rate = timeline.rate;
    std::vector<QJsonObject> tracks(timeline.tracks.size());
    std::size_t next = 0;
    for (std::size_t track = 0; track < timeline.tracks.size(); ++track) {
        const ExchangeTrack& of = timeline.tracks[track];
        QJsonArray children;
        std::int64_t at = 0;
        for (; next < timeline.clips.size() && timeline.clips[next].track == static_cast<int>(track); ++next) {
            const ExchangeClip& clip = timeline.clips[next];
            if (clip.start > at) {
                children.append(gapOf(clip.start - at, rate));
            }
            if (clip.transition.frames() > 0) {
                children.append(transitionOf(clip.transition.kind, clip.transition.before, clip.transition.after, rate));
            } else if (clip.fadeIn > 0) {
                children.append(transitionOf(key("crossDissolve"), 0, clip.fadeIn, rate));
            }
            children.append(clipOf(clip, rate));
            const bool met = next + 1 < timeline.clips.size() && timeline.clips[next + 1].track == clip.track &&
                             timeline.clips[next + 1].start == clip.end() && (timeline.clips[next + 1].transition.frames() > 0 || timeline.clips[next + 1].fadeIn > 0);
            if (clip.fadeOut > 0 && !met) { // two transitions never touch each other
                children.append(transitionOf(key("crossDissolve"), clip.fadeOut, 0, rate));
            }
            at = clip.end();
        }
        const QString type = of.audio ? key("Audio") : key("Video");
        QJsonObject ours{{key("track"), of.id}};
        if (of.name.isEmpty()) {
            ours.insert(key("unnamed"), true);
        }
        tracks[track] = QJsonObject{{Schema, key("Track.1")},         {key("name"), of.name.isEmpty() ? type : of.name},
                                    {key("kind"), type},              {key("source_range"), QJsonValue::Null},
                                    {key("effects"), QJsonArray()},   {key("markers"), QJsonArray()},
                                    {key("enabled"), !of.muted},      {key("metadata"), QJsonObject{{OurKey, ours}}},
                                    {key("children"), children}};
    }
    QJsonArray stacked;
    for (std::size_t track = tracks.size(); track-- > 0;) {
        if (!timeline.tracks[track].audio) {
            stacked.append(tracks[track]);
        }
    }
    for (std::size_t track = 0; track < tracks.size(); ++track) {
        if (timeline.tracks[track].audio) {
            stacked.append(tracks[track]);
        }
    }
    const QJsonObject ours{{key("dropFrame"), timeline.dropFrame}, {key("width"), timeline.size.width()}, {key("height"), timeline.size.height()}, {key("project"), timeline.native}};
    const QJsonObject root{{Schema, key("Timeline.1")},
                           {key("name"), timeline.name},
                           {key("global_start_time"), timeOf(static_cast<double>(timeline.start), rate)},
                           {key("metadata"), QJsonObject{{OurKey, ours}}},
                           {key("tracks"), QJsonObject{{Schema, key("Stack.1")},
                                                       {key("name"), key("tracks")},
                                                       {key("source_range"), QJsonValue::Null},
                                                       {key("effects"), QJsonArray()},
                                                       {key("markers"), markersOf(timeline.markers, 0.0, rate)},
                                                       {key("enabled"), true},
                                                       {key("metadata"), QJsonObject()},
                                                       {key("children"), stacked}}}};
    return QJsonDocument(root).toJson();
}
