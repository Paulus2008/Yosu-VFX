// Final Cut Pro XML, written as 1.10, read from 1.8 on. The written project has
// an empty primary storyline and every track is a connected one with its name,
// so tracks come back as they were and nothing magnetic moves.

#include "ExchangeFormat.h"

#include "backend/Effects/Composition/TransitionKind.h"

#include <QCoreApplication>
#include <QHash>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

#include <algorithm>
#include <cmath>
#include <map>

namespace {

constexpr int DeepestNesting = 64;
constexpr char DissolveUid[] = "FxPlug:4731E73A-8DAC-4113-9A30-AE85B1761265"; // Cross Dissolve

QString tr(const char* text) { return QCoreApplication::translate("Conform", text); }
QString key(const char* text) { return QString::fromLatin1(text); }

// --- Times: "1001/24000s" -----------------------------------------------------------

QString text(const RationalTime& time) {
    return time.den == 1 ? QStringLiteral("%1s").arg(time.num) : QStringLiteral("%1/%2s").arg(time.num).arg(time.den);
}

std::optional<RationalTime> timeOf(const QString& value) {
    QString number = value.trimmed();
    if (!number.endsWith(QLatin1Char('s'))) {
        return std::nullopt;
    }
    number.chop(1);
    bool ok = false;
    bool okay = true;
    if (const qsizetype slash = number.indexOf(QLatin1Char('/')); slash > 0) {
        const qlonglong num = number.left(slash).toLongLong(&ok);
        const qlonglong den = number.mid(slash + 1).toLongLong(&okay);
        return ok && okay && den > 0 && den < (1LL << 40) ? std::optional(RationalTime(num, den)) : std::nullopt;
    }
    const double seconds = number.toDouble(&ok);
    return ok && std::abs(seconds) < 1.0e9 ? std::optional(RationalTime(std::llround(seconds * 720000.0), 720000)) : std::nullopt;
}

double seconds(const RationalTime& time) { return static_cast<double>(time.num) / static_cast<double>(time.den); }

// --- Writing ----------------------------------------------------------------------

class Writer {
public:
    explicit Writer(ExchangeTimeline& timeline) : timeline_(timeline), xml_(&data_) {}

    QByteArray write() {
        xml_.setAutoFormatting(true);
        xml_.setAutoFormattingIndent(1);
        xml_.writeStartDocument();
        xml_.writeDTD(key("<!DOCTYPE fcpxml>"));
        xml_.writeStartElement(key("fcpxml"));
        xml_.writeAttribute(key("version"), key("1.10"));
        resources();
        xml_.writeStartElement(key("library"));
        xml_.writeStartElement(key("event"));
        xml_.writeAttribute(key("name"), timeline_.name);
        xml_.writeStartElement(key("project"));
        xml_.writeAttribute(key("name"), timeline_.name);
        sequence();
        xml_.writeEndDocument();
        return data_;
    }

private:
    RationalTime time(std::int64_t frames) const { return timeline_.rate.timeOfFrame(frames); }

    static RationalTime startOf(const ExchangeClip& clip) {
        return clip.fileStart && clip.sourceRate.isValid() ? clip.sourceRate.timeOfFrame(*clip.fileStart) : RationalTime();
    }

    void format(const QString& id, const FrameRate& rate, const QSize& size) {
        xml_.writeEmptyElement(key("format"));
        xml_.writeAttribute(key("id"), id);
        xml_.writeAttribute(key("frameDuration"), text(rate.frameDuration()));
        if (!size.isEmpty()) {
            xml_.writeAttribute(key("width"), QString::number(size.width()));
            xml_.writeAttribute(key("height"), QString::number(size.height()));
        }
    }

    // One per file; how it is used on all tracks says what it has.
    struct Asset {
        QString id;
        const ExchangeClip* clip = nullptr;
        bool picture = false;
        bool sound = false;
        RationalTime length;
        std::int64_t samples = 0; // a second
    };

    void resources() {
        xml_.writeStartElement(key("resources"));
        format(key("r1"), timeline_.rate, timeline_.size.isEmpty() ? QSize(1920, 1080) : timeline_.size);
        std::map<std::pair<std::int64_t, std::int64_t>, QString> rates{{{timeline_.rate.num, timeline_.rate.den}, key("r1")}};
        int next = 2;
        for (const ExchangeClip& clip : timeline_.clips) {
            const bool sound = timeline_.tracks[static_cast<std::size_t>(clip.track)].audio;
            Asset& asset = assets_[assetKey(clip)];
            if (!asset.clip) {
                asset.id = key("a%1").arg(++assetCount_);
                asset.clip = &clip;
                order_.push_back(assetKey(clip));
            }
            asset.picture |= !sound;
            asset.sound |= sound;
            if (!sound) {
                asset.clip = &clip; // its rate is that of the pictures
            } else if (clip.sourceRate.den == 1 && clip.sourceRate.num >= 8000) {
                asset.samples = clip.sourceRate.num;
            }
            const RationalTime end = clip.in + clip.shown(timeline_.rate);
            asset.length = std::max(asset.length, end, [](const RationalTime& a, const RationalTime& b) { return a < b; });
            if (clip.sourceRate.isValid() && !sound && rates.emplace(std::pair(clip.sourceRate.num, clip.sourceRate.den), QString()).second) {
                QString& id = rates[{clip.sourceRate.num, clip.sourceRate.den}];
                id = key("r%1").arg(next++);
                format(id, clip.sourceRate, {});
            }
        }
        for (const QString& each : order_) {
            const Asset& asset = assets_[each];
            const ExchangeClip& clip = *asset.clip;
            const RationalTime length = clip.sourceFrames > 0 && clip.sourceRate.isValid() ? clip.sourceRate.timeOfFrame(clip.sourceFrames) : asset.length;
            xml_.writeStartElement(key("asset"));
            xml_.writeAttribute(key("id"), asset.id);
            xml_.writeAttribute(key("name"), clip.name);
            xml_.writeAttribute(key("start"), text(startOf(clip)));
            xml_.writeAttribute(key("duration"), text(length));
            if (asset.picture) {
                xml_.writeAttribute(key("hasVideo"), key("1"));
                const auto rate = rates.find({clip.sourceRate.num, clip.sourceRate.den});
                xml_.writeAttribute(key("format"), rate == rates.end() ? key("r1") : rate->second);
            }
            if (asset.sound) {
                xml_.writeAttribute(key("hasAudio"), key("1"));
                xml_.writeAttribute(key("audioSources"), key("1"));
                xml_.writeAttribute(key("audioChannels"), key("2"));
                if (asset.samples > 0) {
                    xml_.writeAttribute(key("audioRate"), QString::number(asset.samples));
                }
            }
            xml_.writeEmptyElement(key("media-rep"));
            xml_.writeAttribute(key("kind"), key("original-media"));
            xml_.writeAttribute(key("src"), clip.file.isEmpty() ? key("file:///offline/%1").arg(QString::fromLatin1(clip.name.toUtf8().toPercentEncoding())) : Conform::urlOfPath(clip.file));
            if (!clip.reel.isEmpty()) {
                metadata({{key("com.apple.proapps.studio.reel"), clip.reel}});
            }
            xml_.writeEndElement();
        }
        xml_.writeEmptyElement(key("effect"));
        xml_.writeAttribute(key("id"), key("t1"));
        xml_.writeAttribute(key("name"), key("Cross Dissolve"));
        xml_.writeAttribute(key("uid"), QString::fromLatin1(DissolveUid));
        xml_.writeEndElement();
    }

    static QString assetKey(const ExchangeClip& clip) { return clip.file.isEmpty() ? QStringLiteral("name:") + clip.name + QLatin1Char('/') + clip.reel : clip.file; }

    void metadata(const std::vector<std::pair<QString, QString>>& entries) {
        xml_.writeStartElement(key("metadata"));
        for (const auto& [name, value] : entries) {
            xml_.writeEmptyElement(key("md"));
            xml_.writeAttribute(key("key"), name);
            xml_.writeAttribute(key("value"), value);
        }
        xml_.writeEndElement();
    }

    void marker(const ExchangeMarker& marker, const RationalTime& start) {
        xml_.writeEmptyElement(key("marker"));
        xml_.writeAttribute(key("start"), text(start));
        xml_.writeAttribute(key("duration"), text(time(marker.frames)));
        xml_.writeAttribute(key("value"), marker.label);
        if (marker.colour > 0) { // free text; the format has no colours
            xml_.writeAttribute(key("note"), ExchangeTimeline::colourNames().value(marker.colour - 1));
        }
    }

    void sequence() {
        std::int64_t end = 1;
        for (const ExchangeClip& clip : timeline_.clips) {
            end = std::max(end, clip.end());
        }
        for (const ExchangeMarker& each : timeline_.markers) {
            end = std::max(end, each.frame + each.frames);
        }
        const RationalTime begin = time(timeline_.start);
        xml_.writeStartElement(key("sequence"));
        xml_.writeAttribute(key("format"), key("r1"));
        xml_.writeAttribute(key("duration"), text(time(end)));
        xml_.writeAttribute(key("tcStart"), text(begin));
        xml_.writeAttribute(key("tcFormat"), timeline_.dropFrame ? key("DF") : key("NDF"));
        xml_.writeAttribute(key("audioLayout"), key("stereo"));
        xml_.writeAttribute(key("audioRate"), key("48k"));
        xml_.writeStartElement(key("spine"));
        xml_.writeStartElement(key("gap"));
        xml_.writeAttribute(key("name"), key("Gap"));
        xml_.writeAttribute(key("offset"), text(begin));
        xml_.writeAttribute(key("start"), text(begin));
        xml_.writeAttribute(key("duration"), text(time(end)));
        int pictures = static_cast<int>(std::count_if(timeline_.tracks.begin(), timeline_.tracks.end(), [](const ExchangeTrack& track) { return !track.audio; }));
        int sounds = 0;
        std::size_t next = 0;
        for (std::size_t track = 0; track < timeline_.tracks.size(); ++track) {
            const int lane = timeline_.tracks[track].audio ? --sounds : pictures--;
            const std::size_t first = next;
            while (next < timeline_.clips.size() && timeline_.clips[next].track == static_cast<int>(track)) {
                ++next;
            }
            if (next > first) {
                storyline(track, lane, first, next, begin);
            }
        }
        for (const ExchangeMarker& each : timeline_.markers) {
            marker(each, begin + time(each.frame));
        }
        xml_.writeEndElement(); // gap
        xml_.writeEndElement(); // spine
        xml_.writeEndElement(); // sequence
    }

    void transition(const QString& kind, std::int64_t offset, int frames, bool sound) {
        xml_.writeStartElement(key("transition"));
        xml_.writeAttribute(key("name"), kind == QLatin1String("crossDissolve") ? key("Cross Dissolve") : kind);
        xml_.writeAttribute(key("offset"), text(time(offset)));
        xml_.writeAttribute(key("duration"), text(time(frames)));
        if (!sound) {
            xml_.writeEmptyElement(key("filter-video"));
            xml_.writeAttribute(key("ref"), key("t1"));
            xml_.writeAttribute(key("name"), key("Cross Dissolve"));
            if (kind != QLatin1String("crossDissolve")) {
                timeline_.note(tr("Other programs show every transition of this file as a dissolve."));
            }
        }
        xml_.writeEndElement();
    }

    void storyline(std::size_t track, int lane, std::size_t first, std::size_t last, const RationalTime& begin) {
        const ExchangeTrack& of = timeline_.tracks[track];
        const std::int64_t zero = timeline_.clips[first].start;
        xml_.writeStartElement(key("spine"));
        xml_.writeAttribute(key("name"), of.name);
        xml_.writeAttribute(key("lane"), QString::number(lane));
        xml_.writeAttribute(key("offset"), text(begin + time(zero)));
        std::int64_t at = zero;
        for (std::size_t index = first; index < last; ++index) {
            const ExchangeClip& clip = timeline_.clips[index];
            if (clip.start > at) {
                xml_.writeEmptyElement(key("gap"));
                xml_.writeAttribute(key("name"), key("Gap"));
                xml_.writeAttribute(key("offset"), text(time(at - zero)));
                xml_.writeAttribute(key("start"), key("0s"));
                xml_.writeAttribute(key("duration"), text(time(clip.start - at)));
            }
            if (clip.transition.frames() > 0) {
                transition(clip.transition.kind, clip.start - clip.transition.before - zero, clip.transition.frames(), of.audio);
            } else if (clip.fadeIn > 0 && !of.audio) {
                transition(key("crossDissolve"), clip.start - zero, clip.fadeIn, false);
            }
            element(clip, clip.start - zero, of);
            const bool met = index + 1 < last && timeline_.clips[index + 1].start == clip.end() &&
                             (timeline_.clips[index + 1].transition.frames() > 0 || timeline_.clips[index + 1].fadeIn > 0);
            if (clip.fadeOut > 0 && !of.audio && !met) {
                transition(key("crossDissolve"), clip.end() - clip.fadeOut - zero, clip.fadeOut, false);
            }
            at = clip.end();
        }
        xml_.writeEndElement();
    }

    void element(const ExchangeClip& clip, std::int64_t offset, const ExchangeTrack& of) {
        const Asset& asset = assets_[assetKey(clip)];
        const RationalTime zero = startOf(*asset.clip);
        const RationalTime in = clip.in;
        const bool retimed = clip.speedPermille != 1000 || clip.reverse;
        // Its own time runs at the speed of the timeline and shows `in` first.
        const RationalTime length = time(clip.frames);
        const auto slowed = [&clip](const RationalTime& source) { const RationalTime product = source * 1000; return RationalTime(product.num, product.den * clip.speedPermille); };
        const RationalTime local = retimed && !clip.reverse ? slowed(in) : retimed ? RationalTime() : in;
        xml_.writeStartElement(key("asset-clip"));
        xml_.writeAttribute(key("ref"), asset.id);
        xml_.writeAttribute(key("name"), clip.name);
        xml_.writeAttribute(key("offset"), text(time(offset)));
        xml_.writeAttribute(key("start"), text(zero + local));
        xml_.writeAttribute(key("duration"), text(length));
        xml_.writeAttribute(key("srcEnable"), of.audio ? key("audio") : key("video"));
        if (clip.disabled || of.muted) {
            xml_.writeAttribute(key("enabled"), key("0"));
        }
        if (clip.sourceRate.isValid() && !of.audio && clip.sourceRate != timeline_.rate) {
            xml_.writeEmptyElement(key("conform-rate"));
            xml_.writeAttribute(key("scaleEnabled"), key("0"));
        }
        if (retimed) {
            const RationalTime shown = clip.shown(timeline_.rate);
            xml_.writeStartElement(key("timeMap"));
            const auto point = [this](const RationalTime& at, const RationalTime& value) {
                xml_.writeEmptyElement(key("timept"));
                xml_.writeAttribute(key("time"), text(at));
                xml_.writeAttribute(key("value"), text(value));
                xml_.writeAttribute(key("interp"), key("linear"));
            };
            point(zero + local, zero + (clip.reverse ? in + shown : in));
            point(zero + local + length, zero + (clip.reverse ? in : in + shown));
            xml_.writeEndElement();
        }
        if (of.audio && (clip.gainDb != 0.0 || clip.fadeIn > 0 || clip.fadeOut > 0)) {
            xml_.writeStartElement(key("adjust-volume"));
            xml_.writeAttribute(key("amount"), QString::number(clip.gainDb, 'g', 6) + key("dB"));
            if (clip.fadeIn > 0 || clip.fadeOut > 0) {
                xml_.writeStartElement(key("param"));
                xml_.writeAttribute(key("name"), key("amount"));
                for (const auto& [name, frames] : {std::pair("fadeIn", clip.fadeIn), std::pair("fadeOut", clip.fadeOut)}) {
                    if (frames > 0) {
                        xml_.writeEmptyElement(key(name));
                        xml_.writeAttribute(key("type"), key("linear"));
                        xml_.writeAttribute(key("duration"), text(time(frames)));
                    }
                }
                xml_.writeEndElement();
            }
            xml_.writeEndElement();
        }
        for (const ExchangeMarker& each : clip.markers) {
            marker(each, zero + local + time(each.frame));
        }
        if (clip.colour > 0 || clip.link > 0) {
            metadata({{key("com.yosuvfx.colour"), QString::number(clip.colour)}, {key("com.yosuvfx.link"), QString::number(clip.link)}});
        }
        xml_.writeEndElement();
    }

    ExchangeTimeline& timeline_;
    QByteArray data_;
    QXmlStreamWriter xml_;
    QHash<QString, Asset> assets_;
    std::vector<QString> order_;
    int assetCount_ = 0;
};

// --- Reading ----------------------------------------------------------------------

struct Node {
    QString name;
    QHash<QString, QString> attributes;
    std::vector<Node> children;

    QString at(const char* attribute) const { return attributes.value(QLatin1String(attribute)); }
    RationalTime time(const char* attribute, const RationalTime& fallback = {}) const { return timeOf(at(attribute)).value_or(fallback); }
    const Node* child(const char* wanted) const {
        const auto found = std::find_if(children.begin(), children.end(), [wanted](const Node& each) { return each.name == QLatin1String(wanted); });
        return found == children.end() ? nullptr : &*found;
    }
    const Node* find(const char* wanted) const { // depth first
        for (const Node& each : children) {
            if (each.name == QLatin1String(wanted)) {
                return &each;
            }
            if (const Node* inside = each.find(wanted)) {
                return inside;
            }
        }
        return nullptr;
    }
    QString note(const char* wanted) const { // of its <metadata>
        if (const Node* metadata = child("metadata")) {
            for (const Node& each : metadata->children) {
                if (each.at("key") == QLatin1String(wanted)) {
                    return each.at("value");
                }
            }
        }
        return {};
    }
};

bool parse(QXmlStreamReader& xml, Node& node, int depth) {
    if (depth > DeepestNesting) {
        xml.raiseError(tr("It is nested too deeply."));
        return false;
    }
    node.name = xml.name().toString();
    for (const QXmlStreamAttribute& attribute : xml.attributes()) {
        node.attributes.insert(attribute.name().toString(), attribute.value().toString());
    }
    while (xml.readNextStartElement()) {
        node.children.emplace_back();
        if (!parse(xml, node.children.back(), depth + 1)) {
            return false;
        }
    }
    return !xml.hasError();
}

class Reader {
public:
    explicit Reader(QString* error) : error_(error) {}

    std::optional<ExchangeTimeline> read(const QByteArray& data) {
        QXmlStreamReader xml(data);
        Node root;
        if (!xml.readNextStartElement() || !parse(xml, root, 0)) {
            *error_ = tr("The XML is damaged in line %1: %2").arg(xml.lineNumber()).arg(xml.errorString());
            return std::nullopt;
        }
        if (root.name == QLatin1String("xmeml")) {
            *error_ = tr("This is the older XML of Final Cut Pro 7 and Premiere. Export FCPXML, OTIO or AAF there instead.");
            return std::nullopt;
        }
        const Node* sequence = root.name == QLatin1String("fcpxml") ? root.find("project") : nullptr;
        sequence = sequence ? sequence->child("sequence") : nullptr;
        const Node* spine = sequence ? sequence->child("spine") : nullptr;
        const Node* resources = root.child("resources");
        if (!spine || !resources) {
            *error_ = tr("There is no project in this Final Cut Pro XML.");
            return std::nullopt;
        }
        for (const Node& each : resources->children) {
            resources_.insert(each.at("id"), &each);
        }
        result_.name = root.find("project")->at("name");
        const Node* format = resources_.value(sequence->at("format"));
        const FrameRate rate = rateOf(format);
        if (!rate.isValid() || rate.framesPerSecond() < 1.0 || rate.framesPerSecond() > 1000.0) {
            *error_ = tr("The timeline states no usable frame rate.");
            return std::nullopt;
        }
        result_.rate = rate;
        result_.size = QSize(format->at("width").toInt(), format->at("height").toInt());
        result_.dropFrame = sequence->at("tcFormat") == QLatin1String("DF");
        begin_ = sequence->time("tcStart");
        result_.start = rate.nearestFrame(begin_);
        // In a primary storyline offsets count from tcStart.
        storyline(*spine, begin_, begin_, 0, 0);
        lanesToTracks();
        return std::move(result_);
    }

private:
    struct Lane {
        int lane = 0;
        bool audio = false;
        QString name;
        bool operator<(const Lane& o) const { // tracks from the top, sound after
            return std::tuple(audio, audio && lane >= 0, audio ? -lane : -lane, name) < std::tuple(o.audio, o.audio && o.lane >= 0, -o.lane, o.name);
        }
    };

    static FrameRate rateOf(const Node* format) {
        const std::optional<RationalTime> duration = format ? timeOf(format->at("frameDuration")) : std::nullopt;
        return duration && duration->num > 0 ? FrameRate(duration->den, duration->num) : FrameRate(0, 1);
    }
    std::int64_t frame(const RationalTime& time) const { return result_.rate.nearestFrame(time - begin_); }

    static bool isItem(const Node& node) {
        static const QStringList items{key("asset-clip"), key("clip"), key("video"), key("audio"), key("title"), key("ref-clip"),
                                       key("sync-clip"),  key("mc-clip"), key("audition"), key("gap"), key("spine")};
        return items.contains(node.name);
    }

    // The items of a spine. Its own time `zero` lies at `at` on the timeline.
    void storyline(const Node& spine, const RationalTime& zero, const RationalTime& at, int lane, int depth) {
        RationalTime end = zero;
        const Node* pending = nullptr; // a transition before the next item
        std::ptrdiff_t previous = -1;  // the clip of the item before, if it is one
        std::int64_t previousEnd = -1;
        for (const Node& child : spine.children) {
            if (child.name == QLatin1String("transition")) {
                pending = &child;
                if (previous >= 0) { // it may be the last thing: a fade
                    finishWith(child, previous, at - zero);
                }
                continue;
            }
            if (!isItem(child)) {
                continue;
            }
            const RationalTime offset = child.time("offset", end);
            const std::size_t before = result_.clips.size();
            item(child, offset - zero + at, lane, spine.at("name"), depth);
            end = offset + child.time("duration");
            const bool gap = child.name == QLatin1String("gap") || result_.clips.size() == before;
            if (!gap && pending) {
                ExchangeClip& clip = result_.clips[before];
                const std::int64_t start = frame(pending->time("offset", offset) - zero + at);
                const std::int64_t frames = std::max<std::int64_t>(1, result_.rate.nearestFrame(pending->time("duration")));
                if (previous >= 0 && previousEnd == clip.start) {
                    clip.transition = Conform::transitionAt(Conform::transitionKind(pending->at("name")), start, frames, clip.start);
                    result_.clips[static_cast<std::size_t>(previous)].fadeOut = 0;
                } else {
                    clip.fadeIn = static_cast<int>(frames);
                }
            }
            pending = nullptr;
            previous = gap ? -1 : static_cast<std::ptrdiff_t>(before);
            previousEnd = gap ? -1 : result_.clips[before].end();
        }
    }
    void finishWith(const Node& transition, std::ptrdiff_t clip, const RationalTime& shift) {
        ExchangeClip& of = result_.clips[static_cast<std::size_t>(clip)];
        const std::int64_t start = frame(transition.time("offset") + shift);
        of.fadeOut = static_cast<int>(std::clamp<std::int64_t>(of.end() - start, 0, of.frames));
    }

    void item(const Node& node, const RationalTime& at, int lane, const QString& track, int depth) {
        if (depth > DeepestNesting) {
            return;
        }
        if (node.name == QLatin1String("audition")) { // the first one is chosen
            for (const Node& child : node.children) {
                if (isItem(child)) {
                    item(child, at, lane, track, depth + 1);
                    return;
                }
            }
            return;
        }
        const RationalTime start = node.time("start");
        if (node.name == QLatin1String("spine")) {
            storyline(node, {}, at, lane, depth + 1);
            return;
        }
        if (node.name == QLatin1String("title")) {
            result_.note(tr("Titles of another program were left out."));
        } else if (node.name == QLatin1String("ref-clip") || node.name == QLatin1String("mc-clip")) {
            result_.note(tr("Compound and multicam clips were left out."));
        } else if (node.name != QLatin1String("gap")) {
            clip(node, at, lane, track);
        } else {
            for (const Node& child : node.children) {
                if (child.name == QLatin1String("marker") || child.name == QLatin1String("chapter-marker")) {
                    result_.markers.push_back(marker(child, frame(child.time("start") - start + at)));
                }
            }
        }
        // What hangs on it lies in its own time.
        for (const Node& child : node.children) {
            if (isItem(child) && child.attributes.contains(key("lane"))) {
                const int own = std::clamp(child.at("lane").toInt(), -500, 500);
                item(child, child.time("offset", start) - start + at, lane + own, child.name == QLatin1String("spine") ? child.at("name") : QString(), depth + 1);
            }
        }
    }

    ExchangeMarker marker(const Node& node, std::int64_t at) const {
        return {at, std::max<std::int64_t>(1, result_.rate.nearestFrame(node.time("duration"))), node.at("value"), ExchangeTimeline::colourOf(node.at("note"))};
    }

    void clip(const Node& node, const RationalTime& at, int lane, const QString& track) {
        // <clip> and <sync-clip> hold the media; the others name it themselves.
        const Node* source = &node;
        if (node.at("ref").isEmpty()) {
            source = node.find("video") ? node.find("video") : node.find("audio") ? node.find("audio") : node.find("asset-clip");
        }
        const Node* asset = source ? resources_.value(source->at("ref")) : nullptr;
        if (!asset || asset->name != QLatin1String("asset")) {
            result_.note(tr("Items without media (generators) were left out."));
            return;
        }
        ExchangeClip clip;
        clip.start = frame(at);
        clip.frames = frame(at + node.time("duration", asset->time("duration"))) - clip.start;
        clip.name = node.at("name").isEmpty() ? asset->at("name") : node.at("name");
        const Node* file = asset->child("media-rep");
        const QString url = file ? file->at("src") : asset->at("src");
        clip.file = url.startsWith(QLatin1String("file:///offline/")) ? QString() : Conform::pathOfUrl(url);
        clip.reel = asset->note("com.apple.proapps.studio.reel");
        clip.disabled = node.at("enabled") == QLatin1String("0");
        clip.colour = std::clamp(node.note("com.yosuvfx.colour").toInt(), 0, static_cast<int>(ExchangeTimeline::colourNames().size()));
        const FrameRate samples(asset->at("audioRate").toInt(), 1);
        const FrameRate assetRate = asset->at("hasVideo") == QLatin1String("1") || !samples.isValid() ? rateOf(resources_.value(asset->at("format"))) : samples;
        clip.sourceRate = assetRate.isValid() ? assetRate : result_.rate;
        const RationalTime zero = asset->time("start");
        clip.fileStart = clip.sourceRate.nearestFrame(zero);
        clip.sourceFrames = clip.sourceRate.nearestFrame(asset->time("duration"));
        const RationalTime start = node.time("start", zero);
        clip.in = start - zero;
        if (const Node* volume = node.child("adjust-volume")) {
            clip.gainDb = QString(volume->at("amount")).remove(key("dB")).toDouble();
            for (const Node& parameter : volume->children) {
                const auto fade = [&](const char* which) { const Node* found = parameter.child(which); return found ? static_cast<int>(result_.rate.nearestFrame(found->time("duration"))) : 0; };
                clip.fadeIn = std::max(clip.fadeIn, fade("fadeIn"));
                clip.fadeOut = std::max(clip.fadeOut, fade("fadeOut"));
            }
        }
        for (const Node& child : node.children) {
            if (child.name == QLatin1String("marker") || child.name == QLatin1String("chapter-marker")) {
                clip.markers.push_back(marker(child, result_.rate.nearestFrame(child.time("start") - start)));
            } else if (child.name.startsWith(QLatin1String("filter-")) || child.name == QLatin1String("adjust-transform")) {
                result_.note(tr("Effects of another program were left out: %1").arg(child.at("name").isEmpty() ? child.name : child.at("name")));
            }
        }

        const QString enable = node.at("srcEnable");
        const bool picture = asset->at("hasVideo") == QLatin1String("1") && enable != QLatin1String("audio") && node.name != QLatin1String("audio");
        const bool sound = asset->at("hasAudio") == QLatin1String("1") && enable != QLatin1String("video") && node.name != QLatin1String("video");
        const int noted = node.note("com.yosuvfx.link").toInt();
        clip.link = noted > 0 ? noted : picture && sound ? nextLink_++ : 0;
        const std::vector<Conform::SpeedPiece> pieces = speedOf(node, start, zero, clip.frames);
        for (const bool audio : {false, true}) {
            if (audio ? !sound : !picture) {
                continue;
            }
            ExchangeClip each = clip;
            const auto of = lanes_.emplace(Lane{lane, audio, track}, static_cast<int>(lanes_.size())).first;
            each.track = of->second;
            if (!audio) {
                each.gainDb = 0.0;
                each.fadeIn = each.fadeOut = 0;
            } else if (samples.isValid() && clip.sourceRate != samples) {
                each.sourceRate = samples;
                each.fileStart = Conform::relabel(*clip.fileStart, clip.sourceRate, samples);
                each.sourceFrames = samples.nearestFrame(asset->time("duration"));
            }
            if (pieces.empty()) {
                result_.clips.push_back(std::move(each));
            } else {
                Conform::addPieces(result_, each, pieces);
            }
        }
    }

    // The straight pieces of <timeMap> within the clip; none: as it is.
    std::vector<Conform::SpeedPiece> speedOf(const Node& node, const RationalTime& start, const RationalTime& zero, std::int64_t frames) {
        std::vector<Conform::SpeedPiece> pieces;
        const Node* map = node.child("timeMap");
        std::vector<std::pair<RationalTime, RationalTime>> points;
        if (map) {
            for (const Node& each : map->children) {
                points.emplace_back(each.time("time"), each.time("value") - zero);
            }
        }
        if (points.size() < 2) {
            return pieces;
        }
        const auto valueAt = [&points](const RationalTime& time) {
            std::size_t after = 1;
            while (after + 1 < points.size() && points[after].first < time) {
                ++after;
            }
            const auto& [t0, v0] = points[after - 1];
            const auto& [t1, v1] = points[after];
            const double share = seconds(t1 - t0) > 0.0 ? seconds(time - t0) / seconds(t1 - t0) : 0.0;
            if (share == 0.0 || share == 1.0) {
                return share == 0.0 ? v0 : v1;
            }
            return v0 + RationalTime::fromMicroseconds(std::llround(seconds(v1 - v0) * share * 1.0e6));
        };
        std::vector<std::int64_t> cuts{0};
        for (const auto& [time, value] : points) {
            if (const std::int64_t at = result_.rate.nearestFrame(time - start); at > cuts.back() && at < frames) {
                cuts.push_back(at);
            }
        }
        cuts.push_back(frames);
        for (std::size_t index = 0; index + 1 < cuts.size(); ++index) {
            pieces.push_back({cuts[index + 1] - cuts[index], valueAt(start + result_.rate.timeOfFrame(cuts[index])),
                              valueAt(start + result_.rate.timeOfFrame(cuts[index + 1]))});
        }
        return pieces;
    }

    void lanesToTracks() {
        std::vector<int> place(lanes_.size());
        for (const auto& [lane, index] : lanes_) {
            place[static_cast<std::size_t>(index)] = static_cast<int>(result_.tracks.size());
            result_.tracks.push_back({lane.name, lane.audio, false});
        }
        for (ExchangeClip& clip : result_.clips) {
            clip.track = place[static_cast<std::size_t>(clip.track)];
        }
    }

    QString* error_;
    ExchangeTimeline result_;
    RationalTime begin_;
    QHash<QString, const Node*> resources_;
    std::map<Lane, int> lanes_;
    int nextLink_ = 1 << 20; // apart from the numbers in the file
};

} // namespace

std::optional<ExchangeTimeline> ExchangeFormat::readFcpXml(const QByteArray& data, QString* error) { return Reader(error).read(data); }
QByteArray ExchangeFormat::writeFcpXml(ExchangeTimeline& timeline) { return Writer(timeline).write(); }
