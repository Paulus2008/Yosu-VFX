#include "AdmDocument.h"

#include "backend/Audio/Spatial/AdmSpeakers.h"

#include <QObject>
#include <QXmlStreamWriter>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

// Type definitions of BS.2076.
constexpr int DirectSpeakers = 1;
constexpr int Objects = 3;
// Numbers below are taken by the common definitions (BS.2094).
constexpr int FirstOwn = 0x1001;
// The bed takes a number per channel, ten at most; objects start behind it.
constexpr int FirstObject = 0x100B;

QString hex(int number, int digits = 4) {
    return QStringLiteral("%1").arg(number, digits, 16, QLatin1Char('0'));
}
QString id(const char* prefix, int type, int number) {
    return QLatin1String(prefix) + QLatin1Char('_') + hex(type) + hex(number);
}
QString trackId(int type, int number) {
    return id("AT", type, number) + QStringLiteral("_01");
}
QString plainId(const char* prefix, int number) {
    return QLatin1String(prefix) + QLatin1Char('_') + hex(number);
}
QString uid(std::size_t channel) {
    return QStringLiteral("ATU_") + hex(static_cast<int>(channel) + 1, 8);
}

// hh:mm:ss.zzzzz from units of 10 us. All times are rounded before they are
// subtracted, so that the blocks of a channel join without a gap.
QString timeText(qint64 units) {
    const qint64 seconds = units / 100000;
    return QStringLiteral("%1:%2:%3.%4")
        .arg(seconds / 3600, 2, 10, QLatin1Char('0'))
        .arg(seconds / 60 % 60, 2, 10, QLatin1Char('0'))
        .arg(seconds % 60, 2, 10, QLatin1Char('0'))
        .arg(units % 100000, 5, 10, QLatin1Char('0'));
}

QString number(double value) {
    return QString::number(std::abs(value) < 5e-7 ? 0.0 : value, 'f', 6);
}

struct ChnaEntry {
    QString uid;
    QString track;
    QString pack;
};

QByteArray chnaContent(const std::vector<ChnaEntry>& entries) {
    QByteArray bytes;
    const auto word = [&bytes](std::size_t value) {
        const quint16 stored = qToLittleEndian(static_cast<quint16>(value));
        bytes.append(reinterpret_cast<const char*>(&stored), 2);
    };
    word(entries.size());
    word(entries.size());
    for (std::size_t index = 0; index < entries.size(); ++index) {
        word(index + 1);
        bytes.append(entries[index].uid.toLatin1().leftJustified(12, '\0'));
        bytes.append(entries[index].track.toLatin1().leftJustified(14, '\0'));
        bytes.append(entries[index].pack.toLatin1().leftJustified(11, '\0'));
        bytes.append('\0');
    }
    return bytes;
}

class Writer final : public QXmlStreamWriter {
public:
    explicit Writer(QByteArray* target) : QXmlStreamWriter(target) {
        setAutoFormatting(true);
        setAutoFormattingIndent(1);
        writeStartDocument();
        start("ebuCoreMain");
        writeDefaultNamespace(QStringLiteral("urn:ebu:metadata-schema:ebuCore_2016"));
        start("coreMetadata");
        start("format");
        start("audioFormatExtended");
    }
    void start(const char* name) { writeStartElement(QLatin1String(name)); }
    void attribute(const char* name, const QString& value) {
        writeAttribute(QLatin1String(name), value);
    }
    void element(const char* name, const QString& value) {
        writeTextElement(QLatin1String(name), value);
    }
    void coordinates(double x, double y, double z) {
        element("cartesian", QStringLiteral("1"));
        const std::pair<const char*, double> values[] = {{"X", x}, {"Y", y}, {"Z", z}};
        for (const auto& [name, value] : values) {
            start("position");
            attribute("coordinate", QLatin1String(name));
            writeCharacters(number(value));
            writeEndElement();
        }
    }
    void typed(int type) {
        attribute("typeLabel", hex(type));
        attribute("typeDefinition",
                  type == DirectSpeakers ? QStringLiteral("DirectSpeakers") : QStringLiteral("Objects"));
    }
    void startFormat(const char* element, const char* prefix, int type, int number, const QString& name) {
        start(element);
        attribute((QByteArray(element) + "ID").constData(), id(prefix, type, number));
        attribute((QByteArray(element) + "Name").constData(), name);
        typed(type);
    }
    // Stream and track format share the number of their channel.
    void streamAndTrack(int type, int number, int pack, const QString& name) {
        const auto pcm = [this] {
            attribute("formatLabel", QStringLiteral("0001"));
            attribute("formatDefinition", QStringLiteral("PCM"));
        };
        start("audioStreamFormat");
        attribute("audioStreamFormatID", id("AS", type, number));
        attribute("audioStreamFormatName", QStringLiteral("PCM_") + name);
        pcm();
        element("audioChannelFormatIDRef", id("AC", type, number));
        element("audioPackFormatIDRef", id("AP", type, pack));
        element("audioTrackFormatIDRef", trackId(type, number));
        writeEndElement();
        start("audioTrackFormat");
        attribute("audioTrackFormatID", trackId(type, number));
        attribute("audioTrackFormatName", QStringLiteral("PCM_") + name);
        pcm();
        element("audioStreamFormatIDRef", id("AS", type, number));
        writeEndElement();
    }
};

struct Block {
    qint64 start = 0; // samples
    SpatialPosition position;
};

// A new block wherever the object has moved by Step since the last one, and
// where it comes to rest.
std::vector<Block> blocksOf(const SpatialTrack& track, ObjectPart part, qint64 frames,
                            int sampleRate, double timelineFramesPerSample) {
    constexpr float Step = 0.002F;
    const qint64 grid = 512LL * sampleRate / 48000;
    const qint64 ramp = 250LL * sampleRate / 48000; // InterpolationLength
    const auto at = [&](qint64 sample) {
        return objectPosition(track.at(static_cast<double>(sample) * timelineFramesPerSample), part)
            .clamped();
    };
    std::vector<Block> blocks{{0, at(0)}};
    if (!track.isAnimated()) {
        return blocks;
    }
    SpatialPosition before = blocks.front().position;
    // No block is shorter than the grid.
    for (qint64 sample = grid; sample + grid <= frames; sample += grid) {
        const SpatialPosition now = at(sample + ramp); // where the ramp arrives
        float moved = 0.0F;
        for (std::size_t value = 0; value < SpatialPosition::Values; ++value) {
            moved = std::max(moved, std::abs(now.values()[value] -
                                             blocks.back().position.values()[value]));
        }
        if (moved > Step || (moved > 0.0F && now == before)) {
            blocks.push_back({sample, now});
        }
        before = now;
    }
    return blocks;
}

} // namespace

AdmChunks speakerChunks(SpeakerLayout layout) {
    const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
    const QString pack = id("AP", DirectSpeakers, FirstOwn);
    AdmChunks chunks;
    std::vector<ChnaEntry> entries;
    // The common definitions have the speakers, but no pack of 9.x.
    Writer xml(&chunks.axml);
    xml.startFormat("audioPackFormat", "AP", DirectSpeakers, FirstOwn, QLatin1String(info.id));
    for (int channel = 0; channel < info.channels; ++channel) {
        const int speaker =
            admSpeakerNumber(info.speakers[static_cast<std::size_t>(channel)].maskBit);
        xml.element("audioChannelFormatIDRef", id("AC", DirectSpeakers, speaker));
        entries.push_back({uid(static_cast<std::size_t>(channel)), trackId(DirectSpeakers, speaker), pack});
    }
    xml.writeEndDocument();
    chunks.chna = chnaContent(entries);
    return chunks;
}

AdmDocument::AdmDocument(const AudioMixPlan& plan, const std::vector<OfflineMix::Object>& objects,
                         const std::map<int, QString>& trackNames, int bitDepth)
    : layout_(plan.layout), frameRate_(plan.frameRate), sampleRate_(plan.sampleRate),
      bitDepth_(bitDepth) {
    const SpeakerLayoutInfo& info = speakerLayoutInfo(layout_);
    for (int speaker = 0; speaker < AtmosBedSpeakers; ++speaker) {
        for (int channel = 0; channel < info.channels; ++channel) {
            if (std::strcmp(info.speakers[static_cast<std::size_t>(channel)].label,
                            atmosBedSpeaker(speaker).label) == 0) {
                sources_.push_back(channel);
                bed_.push_back(speaker);
            }
        }
    }
    for (int channel = 0; channel < info.channels; ++channel) {
        if (std::find(sources_.begin(), sources_.end(), channel) != sources_.end()) {
            continue;
        }
        // On the wall, in the direction of the speaker.
        const Speaker& speaker = info.speakers[static_cast<std::size_t>(channel)];
        const float radians = speaker.azimuth * 3.14159265F / 180.0F;
        const float far = std::max(std::abs(std::sin(radians)), std::abs(std::cos(radians)));
        Object object;
        object.name = QStringLiteral("Bed ") + QLatin1String(speaker.label);
        object.track.edit(0, {std::sin(radians) / far, std::cos(radians) / far, 0.0F, 0.0F}, false);
        objects_.push_back(std::move(object));
        sources_.push_back(channel);
    }
    for (std::size_t index = 0; index < objects.size(); ++index) {
        const AudioMixdownTrack& track = plan.tracks[objects[index].track];
        const auto name = trackNames.find(track.trackId);
        Object object;
        object.name = name != trackNames.end() ? name->second : QObject::tr("Track %1").arg(track.trackId);
        object.track = track.spatial;
        object.part = objects[index].part;
        if (object.part != ObjectPart::Centre) {
            object.name += object.part == ObjectPart::Left ? QStringLiteral(" L") : QStringLiteral(" R");
        }
        objects_.push_back(std::move(object));
        sources_.push_back(info.channels + static_cast<int>(index));
    }
}

QByteArray AdmDocument::chna() const {
    std::vector<ChnaEntry> entries;
    for (std::size_t channel = 0; channel < sources_.size(); ++channel) {
        const bool isBed = channel < bed_.size();
        const int own = FirstOwn + static_cast<int>(isBed ? channel : channel - bed_.size());
        const int type = isBed ? DirectSpeakers : Objects;
        entries.push_back({uid(channel), trackId(type, own), id("AP", type, isBed ? FirstOwn : own)});
    }
    return chnaContent(entries);
}

QByteArray AdmDocument::axml(qint64 frames) const {
    const auto units = [this](qint64 sample) {
        return static_cast<qint64>(std::llround(static_cast<double>(sample) * 100000.0 / sampleRate_));
    };
    const qint64 end = units(frames);
    const double timelineFramesPerSample = static_cast<double>(frameRate_.num) /
        (static_cast<double>(frameRate_.den) * sampleRate_);
    const QString bedName = QStringLiteral("Bed ") + QLatin1String(speakerLayoutInfo(layout_).id);
    const auto nameOf = [&](std::size_t object) {
        return object == 0 ? bedName : objects_[object - 1].name;
    };
    const auto objectId = [](std::size_t object) {
        return plainId("AO", object == 0 ? FirstOwn : FirstObject + static_cast<int>(object) - 1);
    };

    QByteArray result;
    Writer xml(&result);
    xml.start("audioProgramme");
    xml.attribute("audioProgrammeID", plainId("APR", FirstOwn));
    xml.attribute("audioProgrammeName", QStringLiteral("Atmos_Master")); // asked for by the profile
    xml.attribute("start", timeText(0));
    xml.attribute("end", timeText(end));
    for (std::size_t object = 0; object <= objects_.size(); ++object) {
        xml.element("audioContentIDRef", plainId("ACO", FirstOwn + static_cast<int>(object)));
    }
    xml.writeEndElement();

    // The bed is object 0, the others follow.
    for (std::size_t object = 0; object <= objects_.size(); ++object) {
        xml.start("audioContent");
        xml.attribute("audioContentID", plainId("ACO", FirstOwn + static_cast<int>(object)));
        xml.attribute("audioContentName", nameOf(object));
        xml.element("audioObjectIDRef", objectId(object));
        xml.start("dialogue");
        xml.attribute("mixedContentKind", QStringLiteral("0"));
        xml.writeCharacters(QStringLiteral("2")); // neither dialogue nor without
        xml.writeEndElement();
        xml.writeEndElement();
    }
    for (std::size_t object = 0; object <= objects_.size(); ++object) {
        const bool isBed = object == 0;
        xml.start("audioObject");
        xml.attribute("audioObjectID", objectId(object));
        xml.attribute("audioObjectName", nameOf(object));
        xml.attribute("start", timeText(0));
        xml.attribute("duration", timeText(end));
        xml.element("audioPackFormatIDRef",
                    isBed ? id("AP", DirectSpeakers, FirstOwn)
                          : id("AP", Objects, FirstOwn + static_cast<int>(object) - 1));
        const std::size_t first = isBed ? 0 : bed_.size() + object - 1;
        for (std::size_t channel = first; channel < (isBed ? bed_.size() : first + 1); ++channel) {
            xml.element("audioTrackUIDRef", uid(channel));
        }
        xml.writeEndElement();
    }

    xml.startFormat("audioPackFormat", "AP", DirectSpeakers, FirstOwn, bedName);
    for (std::size_t channel = 0; channel < bed_.size(); ++channel) {
        xml.element("audioChannelFormatIDRef",
                    id("AC", DirectSpeakers, FirstOwn + static_cast<int>(channel)));
    }
    xml.writeEndElement();
    for (std::size_t channel = 0; channel < bed_.size(); ++channel) {
        const int own = FirstOwn + static_cast<int>(channel);
        const AtmosBedSpeaker& speaker = atmosBedSpeaker(bed_[channel]);
        xml.startFormat("audioChannelFormat", "AC", DirectSpeakers, own, QLatin1String(speaker.name));
        xml.start("audioBlockFormat");
        xml.attribute("audioBlockFormatID", id("AB", DirectSpeakers, own) + QStringLiteral("_00000001"));
        xml.element("speakerLabel", QLatin1String(speaker.roomLabel));
        xml.coordinates(speaker.x, speaker.y, speaker.z);
        xml.writeEndElement();
        xml.writeEndElement();
        xml.streamAndTrack(DirectSpeakers, own, FirstOwn, QLatin1String(speaker.name));
    }

    for (std::size_t object = 0; object < objects_.size(); ++object) {
        const int own = FirstOwn + static_cast<int>(object);
        const Object& each = objects_[object];
        xml.startFormat("audioPackFormat", "AP", Objects, own, each.name);
        xml.element("audioChannelFormatIDRef", id("AC", Objects, own));
        xml.writeEndElement();
        xml.startFormat("audioChannelFormat", "AC", Objects, own, each.name);
        const std::vector<Block> blocks =
            blocksOf(each.track, each.part, frames, sampleRate_, timelineFramesPerSample);
        for (std::size_t block = 0; block < blocks.size(); ++block) {
            const qint64 start = units(blocks[block].start);
            const qint64 stop = block + 1 < blocks.size() ? units(blocks[block + 1].start) : end;
            const SpatialPosition& at = blocks[block].position;
            xml.start("audioBlockFormat");
            xml.attribute("audioBlockFormatID", id("AB", Objects, own) + QLatin1Char('_') +
                                                    hex(static_cast<int>(block) + 1, 8));
            xml.attribute("rtime", timeText(start));
            xml.attribute("duration", timeText(stop - start));
            xml.coordinates(static_cast<double>(at.x), static_cast<double>(at.y),
                            static_cast<double>(at.z));
            for (const char* size : {"width", "depth", "height"}) {
                xml.element(size, number(static_cast<double>(at.radius)));
            }
            xml.start("jumpPosition");
            xml.attribute("interpolationLength",
                          block == 0 ? QStringLiteral("0") : QStringLiteral("0.005208"));
            xml.writeCharacters(QStringLiteral("1"));
            xml.writeEndElement();
            xml.writeEndElement();
        }
        xml.writeEndElement();
        xml.streamAndTrack(Objects, own, own, each.name);
    }

    for (std::size_t channel = 0; channel < sources_.size(); ++channel) {
        const bool isBed = channel < bed_.size();
        const int own = FirstOwn + static_cast<int>(isBed ? channel : channel - bed_.size());
        const int type = isBed ? DirectSpeakers : Objects;
        xml.start("audioTrackUID");
        xml.attribute("UID", uid(channel));
        xml.attribute("sampleRate", QString::number(sampleRate_));
        xml.attribute("bitDepth", QString::number(bitDepth_));
        xml.element("audioTrackFormatIDRef", trackId(type, own));
        xml.element("audioPackFormatIDRef", id("AP", type, isBed ? FirstOwn : own));
        xml.writeEndElement();
    }
    xml.writeEndDocument();
    return result;
}
