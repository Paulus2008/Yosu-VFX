#include "MixSettingsJson.h"

namespace {

constexpr const char* Shapes[] = {"bell", "lowShelf", "highShelf"};
constexpr const char* Rooms[] = {"off", "smallRoom", "scoringStage", "concreteTunnel", "openCanyon"};

// The fields of each part, once for both directions.
template <typename Settings, typename Field>
void eachField(Settings& gate, Field field, const GateSettings*) {
    field("threshold", gate.thresholdDb);
    field("attack", gate.attackMs);
    field("hold", gate.holdMs);
    field("release", gate.releaseMs);
    field("range", gate.rangeDb);
}
template <typename Settings, typename Field>
void eachField(Settings& compressor, Field field, const CompressorSettings*) {
    field("threshold", compressor.thresholdDb);
    field("ratio", compressor.ratio);
    field("knee", compressor.kneeDb);
    field("attack", compressor.attackMs);
    field("release", compressor.releaseMs);
}
template <typename Settings, typename Field>
void eachField(Settings& sub, Field field, const SubSettings*) {
    field("octave1", sub.octave1Db);
    field("octave2", sub.octave2Db);
    field("drive", sub.drive);
    field("crossover", sub.crossoverHz);
    field("mix", sub.mix);
    field("lfe", sub.lfeDb);
}
template <typename Settings, typename Field>
void eachField(Settings& room, Field field, const RoomSettings*) {
    field("preDelay", room.preDelayMs);
    field("decay", room.decaySeconds);
    field("damping", room.damping);
    field("level", room.levelDb);
}

template <typename Settings>
QJsonObject written(const Settings& settings) {
    QJsonObject object;
    eachField(settings, [&object](const char* key, float value) { object.insert(QLatin1String(key), static_cast<double>(value)); },
              static_cast<const Settings*>(nullptr));
    return object;
}

template <typename Settings>
void read(const QJsonObject& object, Settings& settings) {
    eachField(settings, [&object](const char* key, float& value) {
        value = static_cast<float>(object.value(QLatin1String(key)).toDouble(static_cast<double>(value)));
    }, static_cast<const Settings*>(nullptr));
}

template <std::size_t Count>
int indexOf(const char* const (&names)[Count], const QString& name) {
    for (std::size_t index = 0; index < Count; ++index) {
        if (name == QLatin1String(names[index])) {
            return static_cast<int>(index);
        }
    }
    return 0;
}

const QString On = QStringLiteral("on");

} // namespace

namespace mixjson {

QJsonObject toJson(const StripSettings& strip) {
    QJsonObject object;
    if (!(strip.gate == GateSettings{})) {
        QJsonObject gate = written(strip.gate);
        gate.insert(On, strip.gate.on);
        object.insert(QStringLiteral("gate"), gate);
    }
    if (!(strip.eq == EqSettings{})) {
        object.insert(QStringLiteral("eq"), toJson(strip.eq));
    }
    if (!(strip.compressor == CompressorSettings{})) {
        QJsonObject compressor = written(strip.compressor);
        compressor.insert(On, strip.compressor.on);
        compressor.insert(QStringLiteral("autoMakeup"), strip.compressor.autoMakeup);
        object.insert(QStringLiteral("compressor"), compressor);
    }
    if (!(strip.sub == SubSettings{})) {
        QJsonObject sub = written(strip.sub);
        sub.insert(On, strip.sub.on);
        object.insert(QStringLiteral("sub"), sub);
    }
    return object;
}

StripSettings stripFromJson(const QJsonObject& object) {
    StripSettings strip;
    const QJsonObject gate = object.value(QStringLiteral("gate")).toObject();
    read(gate, strip.gate);
    strip.gate.on = gate.value(On).toBool();
    strip.eq = eqFromJson(object.value(QStringLiteral("eq")).toArray());
    const QJsonObject compressor = object.value(QStringLiteral("compressor")).toObject();
    read(compressor, strip.compressor);
    strip.compressor.on = compressor.value(On).toBool();
    strip.compressor.autoMakeup = compressor.value(QStringLiteral("autoMakeup")).toBool(true);
    const QJsonObject sub = object.value(QStringLiteral("sub")).toObject();
    read(sub, strip.sub);
    strip.sub.on = sub.value(On).toBool();
    return strip.clamped();
}

QJsonArray toJson(const EqSettings& eq) {
    QJsonArray bands;
    for (int index = 0; index < EqSettings::Bands; ++index) {
        const EqBand& band = eq.bands[static_cast<std::size_t>(index)];
        QJsonObject object{{On, band.on}, {QStringLiteral("hz"), static_cast<double>(band.hz)}};
        if (EqSettings::isCut(index)) {
            object.insert(QStringLiteral("slope"), band.slope);
        } else {
            object.insert(QStringLiteral("gain"), static_cast<double>(band.gainDb));
            object.insert(QStringLiteral("q"), static_cast<double>(band.q));
            object.insert(QStringLiteral("shape"), QLatin1String(Shapes[static_cast<std::size_t>(band.shape)]));
        }
        bands.append(object);
    }
    return bands;
}

EqSettings eqFromJson(const QJsonArray& array) {
    EqSettings eq;
    for (int index = 0; index < std::min<int>(EqSettings::Bands, static_cast<int>(array.size())); ++index) {
        const QJsonObject object = array[index].toObject();
        EqBand& band = eq.bands[static_cast<std::size_t>(index)];
        band.on = object.value(On).toBool();
        band.hz = static_cast<float>(object.value(QStringLiteral("hz")).toDouble(static_cast<double>(band.hz)));
        band.gainDb = static_cast<float>(object.value(QStringLiteral("gain")).toDouble());
        band.q = static_cast<float>(object.value(QStringLiteral("q")).toDouble(static_cast<double>(band.q)));
        band.slope = object.value(QStringLiteral("slope")).toInt(band.slope);
        band.shape = static_cast<EqBand::Shape>(indexOf(Shapes, object.value(QStringLiteral("shape")).toString()));
    }
    return eq.clamped();
}

QJsonObject toJson(const RoomSettings& room) {
    QJsonObject object = written(room);
    object.insert(QStringLiteral("kind"), QLatin1String(Rooms[static_cast<std::size_t>(room.kind)]));
    return object;
}

RoomSettings roomFromJson(const QJsonObject& object) {
    RoomSettings room = RoomSettings::of(static_cast<RoomKind>(indexOf(Rooms, object.value(QStringLiteral("kind")).toString())));
    read(object, room);
    return object.isEmpty() ? RoomSettings{} : room.clamped();
}

QJsonArray toJson(const SpeakerSends& sends) {
    QJsonArray array;
    for (const SpeakerSends::Send& send : sends.all()) {
        array.append(QJsonObject{{QStringLiteral("speaker"), send.maskBit}, {QStringLiteral("gainDb"), static_cast<double>(send.gainDb)}});
    }
    return array;
}

SpeakerSends sendsFromJson(const QJsonArray& array) {
    SpeakerSends sends;
    for (const QJsonValue& value : array) {
        const QJsonObject object = value.toObject();
        const int bit = object.value(QStringLiteral("speaker")).toInt(-1);
        if (bit >= 0 && bit < SpeakerSends::MaskBits) {
            sends.set(bit, static_cast<float>(object.value(QStringLiteral("gainDb")).toDouble()));
        }
    }
    return sends;
}

} // namespace mixjson
