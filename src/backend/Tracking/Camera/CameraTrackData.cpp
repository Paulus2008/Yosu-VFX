#include "CameraTrackData.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

// Contiguous, sorted frame tables: index = frame - first.
template <typename Frame>
const Frame* frameAt(const std::vector<Frame>& frames, std::int64_t frame) {
    if (frames.empty() || frame < frames.front().frame || frame > frames.back().frame) {
        return nullptr;
    }
    const Frame& candidate = frames[static_cast<std::size_t>(frame - frames.front().frame)];
    return candidate.frame == frame ? &candidate : nullptr;
}

QString hex(std::uint64_t value) {
    return QString::number(value, 16);
}

std::uint64_t unhex(const QJsonValue& value) {
    return value.toString().toULongLong(nullptr, 16);
}

bool finite(const QJsonArray& array, int count) {
    if (array.size() < count) {
        return false;
    }
    for (int i = 0; i < count; ++i) {
        if (!std::isfinite(array[i].toDouble(NAN))) {
            return false;
        }
    }
    return true;
}

QJsonObject lensJson(const CameraLens& lens) {
    return QJsonObject{{QStringLiteral("focal"), lens.focalMm},
                       {QStringLiteral("filmbackWidth"), lens.filmbackWidthMm},
                       {QStringLiteral("filmbackHeight"), lens.filmbackHeightMm},
                       {QStringLiteral("pixelAspect"), lens.pixelAspect},
                       {QStringLiteral("k1"), lens.k1},
                       {QStringLiteral("k2"), lens.k2},
                       {QStringLiteral("p1"), lens.p1},
                       {QStringLiteral("p2"), lens.p2}};
}

CameraLens lensFromJson(const QJsonObject& object) {
    CameraLens lens;
    const auto positive = [&object](const char* key, double fallback) {
        const double value = object.value(QLatin1String(key)).toDouble(fallback);
        return std::isfinite(value) && value > 0.0 ? value : fallback;
    };
    const auto any = [&object](const char* key) {
        const double value = object.value(QLatin1String(key)).toDouble(0.0);
        return std::isfinite(value) ? value : 0.0;
    };
    lens.focalMm = positive("focal", 35.0);
    lens.filmbackWidthMm = positive("filmbackWidth", 36.0);
    lens.filmbackHeightMm = positive("filmbackHeight", 24.0);
    lens.pixelAspect = positive("pixelAspect", 1.0);
    lens.k1 = any("k1");
    lens.k2 = any("k2");
    lens.p1 = any("p1");
    lens.p2 = any("p2");
    return lens;
}

// Feature points of one frame as one base64 block: per point the id
// (difference to the previous id) and x, y in 1/1000 px, each a zigzag
// varint. About half the size of a number array and parsed in one go.
void putVarint(QByteArray* out, std::int64_t value) {
    auto zigzag = static_cast<std::uint64_t>((value << 1) ^ (value >> 63));
    while (zigzag >= 0x80) {
        out->append(static_cast<char>((zigzag & 0x7F) | 0x80));
        zigzag >>= 7;
    }
    out->append(static_cast<char>(zigzag));
}

bool getVarint(const QByteArray& in, int* at, std::int64_t* value) {
    std::uint64_t result = 0;
    for (int shift = 0; shift < 64; shift += 7) {
        if (*at >= in.size()) {
            return false;
        }
        const auto byte = static_cast<std::uint8_t>(in[(*at)++]);
        result |= static_cast<std::uint64_t>(byte & 0x7F) << shift;
        if ((byte & 0x80) == 0) {
            *value = static_cast<std::int64_t>(result >> 1) ^ -static_cast<std::int64_t>(result & 1);
            return true;
        }
    }
    return false;
}

std::int64_t gridUnits(float value) {
    return std::llround(static_cast<double>(value) * 1000.0);
}

QString packPoints(const std::vector<FeatureObservation>& points) {
    QByteArray bytes;
    bytes.reserve(static_cast<int>(points.size()) * 7);
    std::int64_t previous = 0;
    for (const FeatureObservation& point : points) {
        putVarint(&bytes, point.id - previous);
        putVarint(&bytes, gridUnits(point.x));
        putVarint(&bytes, gridUnits(point.y));
        previous = point.id;
    }
    return QString::fromLatin1(bytes.toBase64(QByteArray::OmitTrailingEquals));
}

bool unpackPoints(const QString& text, std::vector<FeatureObservation>* points) {
    const QByteArray bytes = QByteArray::fromBase64(text.toLatin1(), QByteArray::OmitTrailingEquals);
    std::int64_t id = 0;
    for (int at = 0; at < bytes.size();) {
        std::int64_t step = 0;
        std::int64_t x = 0;
        std::int64_t y = 0;
        if (!getVarint(bytes, &at, &step) || !getVarint(bytes, &at, &x) || !getVarint(bytes, &at, &y)) {
            return false;
        }
        id += step;
        if (id < 0 || id > std::numeric_limits<std::int32_t>::max()) {
            return false;
        }
        points->push_back({static_cast<std::int32_t>(id), static_cast<float>(static_cast<double>(x) / 1000.0),
                           static_cast<float>(static_cast<double>(y) / 1000.0)});
    }
    return true;
}

} // namespace

float featureGrid(float value) {
    return static_cast<float>(static_cast<double>(gridUnits(value)) / 1000.0);
}

const FeatureFrame* FeatureTrackCache::at(std::int64_t frame) const {
    return frameAt(frames, frame);
}

QJsonObject FeatureTrackCache::toJson() const {
    QJsonArray array;
    for (const FeatureFrame& frame : frames) {
        // [frame, key, flags, segment, packed points] (packPoints; positions
        // on the 1/1000 px grid the tracker measures on: exact round trip).
        array.append(QJsonArray{static_cast<double>(frame.frame), hex(frame.key), static_cast<double>(frame.flags),
                                frame.segment, packPoints(frame.points)});
    }
    return QJsonObject{{QStringLiteral("width"), width},
                       {QStringLiteral("height"), height},
                       {QStringLiteral("nextId"), nextId},
                       {QStringLiteral("frames"), array}};
}

FeatureTrackCache FeatureTrackCache::fromJson(const QJsonObject& object) {
    FeatureTrackCache cache;
    cache.width = std::max(0, object.value(QStringLiteral("width")).toInt());
    cache.height = std::max(0, object.value(QStringLiteral("height")).toInt());
    cache.nextId = std::max(0, object.value(QStringLiteral("nextId")).toInt());
    for (const QJsonValue& value : object.value(QStringLiteral("frames")).toArray()) {
        const QJsonArray entry = value.toArray();
        // Packed (5 entries, a string) or the older number list
        // [frame, key, flags, segment, id, x, y, ...].
        const bool packed = entry.size() == 5 && entry[4].isString();
        if (entry.size() < 4 || (!packed && (entry.size() - 4) % 3 != 0)) {
            continue;
        }
        FeatureFrame frame;
        frame.frame = static_cast<std::int64_t>(entry[0].toDouble());
        frame.key = unhex(entry[1]);
        frame.flags = static_cast<std::uint32_t>(entry[2].toDouble());
        frame.segment = entry[3].toInt();
        if (!cache.frames.empty() && frame.frame != cache.frames.back().frame + 1) {
            break; // damaged: keep the contiguous prefix (the rest is re-tracked)
        }
        if (packed) {
            if (!unpackPoints(entry[4].toString(), &frame.points)) {
                break; // damaged: keep the contiguous prefix
            }
        } else {
            for (int i = 4; i + 2 < entry.size(); i += 3) {
                frame.points.push_back({entry[i].toInt(), featureGrid(static_cast<float>(entry[i + 1].toDouble())),
                                        featureGrid(static_cast<float>(entry[i + 2].toDouble()))});
            }
        }
        for (const FeatureObservation& point : frame.points) {
            cache.nextId = std::max(cache.nextId, point.id + 1);
        }
        cache.frames.push_back(std::move(frame));
    }
    return cache;
}

const CameraTrackFrame* CameraTrackData::at(std::int64_t frame) const {
    return frameAt(frames, frame);
}

const CameraTrackFrame* CameraTrackData::solvedAt(std::int64_t frame) const {
    const CameraTrackFrame* found = at(frame);
    return found && found->solved() ? found : nullptr;
}

bool CameraTrackData::hasSolution() const {
    return std::any_of(frames.begin(), frames.end(), [](const CameraTrackFrame& frame) { return frame.solved(); });
}

const CameraTrackFrame* CameraTrackData::nearestSolved(std::int64_t frame) const {
    const CameraTrackFrame* best = nullptr;
    std::int64_t distance = 0;
    for (const CameraTrackFrame& candidate : frames) {
        const std::int64_t d = candidate.frame > frame ? candidate.frame - frame : frame - candidate.frame;
        if (candidate.solved() && (!best || d < distance)) {
            best = &candidate;
            distance = d;
        }
    }
    return best;
}

const CameraTrackPoint* CameraTrackData::point(std::int32_t id) const {
    const auto found = std::lower_bound(points.begin(), points.end(), id,
                                        [](const CameraTrackPoint& point, std::int32_t key) { return point.id < key; });
    return found != points.end() && found->id == id ? &*found : nullptr;
}

int CameraTrackData::solvedFrames() const {
    return static_cast<int>(std::count_if(frames.begin(), frames.end(),
                                          [](const CameraTrackFrame& frame) { return frame.solved(); }));
}

QJsonObject CameraTrackData::toJson() const {
    QJsonArray frameArray;
    for (const CameraTrackFrame& frame : frames) {
        // [frame, flags, segment, confidence, error, tracks, focal, r0..r8, px, py, pz]
        QJsonArray entry{static_cast<double>(frame.frame), static_cast<double>(frame.flags), frame.segment,
                         static_cast<double>(frame.confidence), static_cast<double>(frame.error), frame.tracks,
                         frame.focalMm};
        for (const double value : frame.rotation) {
            entry.append(value);
        }
        for (const double value : frame.position) {
            entry.append(value);
        }
        frameArray.append(entry);
    }
    QJsonArray pointArray;
    for (const CameraTrackPoint& point : points) {
        QJsonArray entry{point.id, point.segment, static_cast<double>(point.error), point.observations};
        for (const double value : point.position) {
            entry.append(value);
        }
        pointArray.append(entry);
    }
    QJsonArray segmentArray;
    for (const CameraTrackSegment& segment : segments) {
        segmentArray.append(QJsonArray{static_cast<double>(segment.first), static_cast<double>(segment.last),
                                       segment.solved, segment.error, segment.keyframes, segment.points,
                                       segment.nodal, static_cast<int>(segment.focal), segment.focalMm,
                                       segment.rotationDegrees});
    }
    return QJsonObject{{QStringLiteral("version"), 1},
                       {QStringLiteral("rate"), QString::fromStdString(rate.id())},
                       {QStringLiteral("width"), width},
                       {QStringLiteral("height"), height},
                       {QStringLiteral("lens"), lensJson(lens)},
                       {QStringLiteral("error"), error},
                       {QStringLiteral("frames"), frameArray},
                       {QStringLiteral("points"), pointArray},
                       {QStringLiteral("segments"), segmentArray}};
}

CameraTrackData CameraTrackData::fromJson(const QJsonObject& object) {
    CameraTrackData data;
    data.rate = FrameRate::fromId(object.value(QStringLiteral("rate")).toString().toStdString(), FrameRate{24, 1});
    data.width = std::max(0, object.value(QStringLiteral("width")).toInt());
    data.height = std::max(0, object.value(QStringLiteral("height")).toInt());
    data.lens = lensFromJson(object.value(QStringLiteral("lens")).toObject());
    data.error = object.value(QStringLiteral("error")).toDouble(0.0);
    for (const QJsonValue& value : object.value(QStringLiteral("frames")).toArray()) {
        const QJsonArray entry = value.toArray();
        if (!finite(entry, 19)) {
            continue;
        }
        CameraTrackFrame frame;
        frame.frame = static_cast<std::int64_t>(entry[0].toDouble());
        frame.flags = static_cast<std::uint32_t>(entry[1].toDouble());
        frame.segment = entry[2].toInt();
        frame.confidence = static_cast<float>(entry[3].toDouble());
        frame.error = static_cast<float>(entry[4].toDouble());
        frame.tracks = entry[5].toInt();
        frame.focalMm = entry[6].toDouble();
        for (int i = 0; i < 9; ++i) {
            frame.rotation[static_cast<std::size_t>(i)] = entry[7 + i].toDouble();
        }
        for (int i = 0; i < 3; ++i) {
            frame.position[static_cast<std::size_t>(i)] = entry[16 + i].toDouble();
        }
        if (!data.frames.empty() && frame.frame != data.frames.back().frame + 1) {
            break;
        }
        data.frames.push_back(frame);
    }
    for (const QJsonValue& value : object.value(QStringLiteral("points")).toArray()) {
        const QJsonArray entry = value.toArray();
        if (!finite(entry, 7)) {
            continue;
        }
        CameraTrackPoint point;
        point.id = entry[0].toInt();
        point.segment = entry[1].toInt();
        point.error = static_cast<float>(entry[2].toDouble());
        point.observations = entry[3].toInt();
        for (int i = 0; i < 3; ++i) {
            point.position[static_cast<std::size_t>(i)] = entry[4 + i].toDouble();
        }
        if (!data.points.empty() && point.id <= data.points.back().id) {
            continue; // must stay sorted for point()
        }
        data.points.push_back(point);
    }
    for (const QJsonValue& value : object.value(QStringLiteral("segments")).toArray()) {
        const QJsonArray entry = value.toArray();
        if (entry.size() < 6) {
            continue;
        }
        CameraTrackSegment segment;
        segment.first = static_cast<std::int64_t>(entry[0].toDouble());
        segment.last = static_cast<std::int64_t>(entry[1].toDouble());
        segment.solved = entry[2].toBool();
        segment.error = entry[3].toDouble();
        segment.keyframes = entry[4].toInt();
        segment.points = entry[5].toInt();
        segment.nodal = entry.size() > 6 && entry[6].toBool();
        // Older packages: the focal origin was not stored (solved or fixed).
        segment.focal = static_cast<CameraFocalOrigin>(std::clamp(entry.size() > 7 ? entry[7].toInt() : 0, 0, 2));
        segment.focalMm = entry.size() > 8 ? entry[8].toDouble() : 0.0;
        segment.rotationDegrees = entry.size() > 9 ? entry[9].toDouble() : 0.0;
        data.segments.push_back(segment);
    }
    return data;
}

QJsonObject CameraTrackAnalysis::toJson() const {
    return QJsonObject{{QStringLiteral("version"), 1},
                       {QStringLiteral("source"), source},
                       {QStringLiteral("features"), features.toJson()},
                       {QStringLiteral("raw"), raw.toJson()},
                       {QStringLiteral("solve"), solve.toJson()},
                       {QStringLiteral("solveKey"), hex(solveKey)},
                       {QStringLiteral("alignKey"), hex(alignKey)}};
}

CameraTrackAnalysis CameraTrackAnalysis::fromJson(const QJsonObject& object) {
    CameraTrackAnalysis analysis;
    analysis.source = object.value(QStringLiteral("source")).toString();
    analysis.features = FeatureTrackCache::fromJson(object.value(QStringLiteral("features")).toObject());
    analysis.raw = CameraTrackData::fromJson(object.value(QStringLiteral("raw")).toObject());
    analysis.solve = CameraTrackData::fromJson(object.value(QStringLiteral("solve")).toObject());
    analysis.solveKey = unhex(object.value(QStringLiteral("solveKey")));
    analysis.alignKey = unhex(object.value(QStringLiteral("alignKey")));
    return analysis;
}
