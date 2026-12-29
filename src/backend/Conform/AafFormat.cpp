// AAF, for Avid and Pro Tools: a compound file (CompoundFile) of objects, each
// a folder with a "properties" stream. The class and type tables every file
// carries come from resources/conform; only the mobs (composition, master
// clips, files, tapes) are made here.
//
//   CompositionMob  slot per track -> Sequence of clips, fillers, transitions
//   MasterMob       what the bin shows    -> SourceMob (file, its path)
//                                         -> SourceMob (tape: reel, timecode)

#include "CompoundFile.h"
#include "ExchangeFormat.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QHash>
#include <QRegularExpression>
#include <QUuid>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <functional>

namespace {

using CompoundFile::Entry;

constexpr int DeepestNesting = 24;
constexpr int SoundRate = 48000;
constexpr quint16 Data = 0x82, StrongRef = 0x22, StrongVector = 0x32, StrongSet = 0x3A, WeakRef = 0x02;

QString tr(const char* text) { return QCoreApplication::translate("Conform", text); }
QString key(const char* text) { return QString::fromLatin1(text); }

// As the file stores ids: the first three fields little-endian.
QByteArray idOf(const QUuid& uuid) {
    QByteArray bytes = uuid.toRfc4122();
    std::reverse(bytes.begin(), bytes.begin() + 4);
    std::reverse(bytes.begin() + 4, bytes.begin() + 6);
    std::reverse(bytes.begin() + 6, bytes.begin() + 8);
    return bytes;
}
QByteArray id(const char* text) { return idOf(QUuid(QString::fromLatin1(text))); }
// "0d010101-0101-XXXX-060e-2b3402060101"
QByteArray classId(quint16 number) { return id(QByteArray("0d010101-0101-" + QByteArray::number(number, 16).rightJustified(4, '0') + "-060e-2b3402060101").constData()); }

enum Class : quint16 {
    OperationGroupClass = 0x0a00, NestedScopeClass = 0x0b00, SelectorClass = 0x0e00, SequenceClass = 0x0f00, SourceClipClass = 0x1100, TimecodeClass = 0x1400,
    TransitionClass = 0x1700, ContentStorageClass = 0x1800, FillerClass = 0x0900, EssenceGroupClass = 0x0500, CdciClass = 0x2800, TapeClass = 0x2e00, LocatorClass = 0x3200,
    CompositionClass = 0x3500, MasterClass = 0x3600, SourceMobClass = 0x3700, EventSlotClass = 0x3900, TimelineSlotClass = 0x3b00, ConstantClass = 0x3d00,
    VaryingClass = 0x3e00, TaggedClass = 0x3f00, MarkerClass = 0x4100, PcmClass = 0x4800, CommentMarkerClass = 0x0800
};

const char PictureKind[] = "01030202-0100-0000-060e-2b3404010101";
const char SoundKind[] = "01030202-0200-0000-060e-2b3404010101";
const char TimecodeKind[] = "01030201-0100-0000-060e-2b3404010101";
const char MetadataKind[] = "01030201-1000-0000-060e-2b3404010101";
const char TopLevel[] = "0d010102-0101-0700-060e-2b3404010101";
const char Dissolve[] = "0c3bea40-fc05-11d2-8a29-0050040ef7d2";
const char SoundDissolve[] = "0c3bea41-fc05-11d2-8a29-0050040ef7d2";
const char SpeedControl[] = "9d2ea890-0968-11d3-8a38-0050040ef7d2";
const char SoundGain[] = "9d2ea894-0968-11d3-8a38-0050040ef7d2";
const char SpeedRatio[] = "72559a80-24d7-11d3-8a50-0050040ef7d2";
const char Amplitude[] = "e4962321-2267-11d3-8a4c-0050040ef7d2";
const char RationalType[] = "03010100-0000-0000-060e-2b3401040101";
const char StringType[] = "01100200-0000-0000-060e-2b3401040101";
const char OurComment[] = "yosuvfx";

template <typename Int>
QByteArray number(Int value) {
    QByteArray bytes(sizeof(Int), Qt::Uninitialized);
    qToLittleEndian(value, bytes.data());
    return bytes;
}
QByteArray rational(std::int64_t num, std::int64_t den) {
    // 32 bits each: a finer fraction loses its last digits.
    while (std::abs(num) > 0x7FFFFFFF || den > 0x7FFFFFFF) {
        num /= 2;
        den = std::max<std::int64_t>(1, den / 2);
    }
    return number<qint32>(static_cast<qint32>(num)) + number<qint32>(static_cast<qint32>(den));
}
QByteArray words(const QString& text) {
    QByteArray bytes(2 * (text.size() + 1), '\0');
    for (qsizetype index = 0; index < text.size(); ++index) {
        qToLittleEndian<quint16>(text[index].unicode(), bytes.data() + 2 * index);
    }
    return bytes;
}
QString textOf(const QByteArray& bytes) {
    QString text;
    text.reserve(bytes.size() / 2);
    for (qsizetype at = 0; at + 1 < bytes.size(); at += 2) {
        const auto unit = qFromLittleEndian<quint16>(bytes.constData() + at);
        if (unit == 0) {
            break;
        }
        text.append(QChar(unit));
    }
    return text;
}

struct Property {
    quint16 pid = 0;
    quint16 format = Data;
    QByteArray data;
};

std::vector<Property> propertiesOf(const Entry& folder) {
    std::vector<Property> result;
    const Entry* stream = folder.find(key("properties"));
    if (!stream || stream->data.size() < 4 || stream->data[0] != 0x4C) {
        return result;
    }
    const QByteArray& bytes = stream->data;
    const int count = qFromLittleEndian<quint16>(bytes.constData() + 2);
    qsizetype at = 4 + 6 * static_cast<qsizetype>(count);
    for (int index = 0; index < count && 4 + 6 * (index + 1) <= bytes.size(); ++index) {
        const char* row = bytes.constData() + 4 + 6 * index;
        const auto size = qFromLittleEndian<quint16>(row + 4);
        if (at + size > bytes.size()) {
            break;
        }
        result.push_back({qFromLittleEndian<quint16>(row), qFromLittleEndian<quint16>(row + 2), QByteArray::fromRawData(bytes.constData() + at, size)});
        at += size;
    }
    return result;
}

// --- Writing ----------------------------------------------------------------------

// An object that is put together: properties, and the objects it holds.
class Object {
public:
    explicit Object(QByteArray classOf) {
        entry_.folder = true;
        entry_.classId = std::move(classOf);
    }
    explicit Object(quint16 classNumber) : Object(classId(classNumber)) {}
    explicit Object(Entry entry) : entry_(std::move(entry)), properties_(propertiesOf(entry_)) {}

    Object& set(quint16 pid, QByteArray data, quint16 format = Data) {
        const auto found = std::find_if(properties_.begin(), properties_.end(), [pid](const Property& each) { return each.pid == pid; });
        Property& property = found == properties_.end() ? properties_.emplace_back() : *found;
        property = {pid, format, std::move(data)};
        return *this;
    }
    // One object, under the name the property has already or a new one.
    Object& hold(quint16 pid, const char* name, Object child) {
        const QString folder = nameOf(pid, name);
        set(pid, words(folder), StrongRef);
        put(std::move(child).finish(folder));
        return *this;
    }
    Object& hold(quint16 pid, const char* name, std::vector<Object> children) {
        const QString folder = nameOf(pid, name);
        QByteArray index = number<quint32>(static_cast<quint32>(children.size())) + number<quint32>(static_cast<quint32>(children.size())) + number<quint32>(0xFFFFFFFF);
        entry_.children.reserve(entry_.children.size() + children.size() + 2);
        for (std::size_t each = 0; each < children.size(); ++each) {
            index += number<quint32>(static_cast<quint32>(each));
            entry_.children.push_back(std::move(children[each]).finish(QStringLiteral("%1{%2}").arg(folder).arg(each, 0, 16)));
        }
        set(pid, words(folder), StrongVector);
        put({folder + key(" index"), false, {}, std::move(index), {}});
        return *this;
    }
    // Objects with a key each, sorted by it.
    Object& hold(quint16 pid, const char* name, std::vector<std::pair<QByteArray, Object>> children, quint16 keyPid) {
        const QString folder = nameOf(pid, name);
        const qsizetype keyBytes = children.empty() ? 32 : children.front().first.size();
        std::sort(children.begin(), children.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        QByteArray index = number<quint32>(static_cast<quint32>(children.size())) + number<quint32>(static_cast<quint32>(children.size())) + number<quint32>(0xFFFFFFFF) +
                           number<quint16>(keyPid) + number<quint8>(static_cast<quint8>(keyBytes));
        entry_.children.reserve(entry_.children.size() + children.size() + 2);
        for (std::size_t each = 0; each < children.size(); ++each) {
            index += number<quint32>(static_cast<quint32>(each)) + number<quint32>(1) + children[each].first;
            entry_.children.push_back(std::move(children[each].second).finish(QStringLiteral("%1{%2}").arg(folder).arg(each, 0, 16)));
        }
        set(pid, words(folder), StrongSet);
        put({folder + key(" index"), false, {}, std::move(index), {}});
        return *this;
    }
    Entry finish(const QString& name) && {
        std::sort(properties_.begin(), properties_.end(), [](const Property& a, const Property& b) { return a.pid < b.pid; });
        QByteArray stream = number<quint8>(0x4C) + number<quint8>(0x20) + number<quint16>(static_cast<quint16>(properties_.size()));
        for (const Property& each : properties_) {
            stream += number<quint16>(each.pid) + number<quint16>(each.format) + number<quint16>(static_cast<quint16>(each.data.size()));
        }
        for (const Property& each : properties_) {
            stream += each.data;
        }
        put({key("properties"), false, {}, std::move(stream), {}});
        entry_.name = name;
        return std::move(entry_);
    }
    const Entry& entry() const noexcept { return entry_; }
    const std::vector<Property>& properties() const noexcept { return properties_; }

private:
    QString nameOf(quint16 pid, const char* name) const {
        const auto found = std::find_if(properties_.begin(), properties_.end(), [pid](const Property& each) { return each.pid == pid; });
        return found != properties_.end() ? textOf(found->data) : QStringLiteral("%1-%2").arg(QLatin1String(name)).arg(pid, 0, 16);
    }
    void put(Entry child) {
        if (Entry* present = entry_.find(child.name)) {
            *present = std::move(child);
        } else {
            entry_.children.push_back(std::move(child));
        }
    }

    Entry entry_;
    std::vector<Property> properties_;
};

// Where weak references point: paths of properties from the root, by number.
class ReferenceTable {
public:
    explicit ReferenceTable(const QByteArray& stream) {
        std::vector<quint16> path;
        for (qsizetype at = 7; at + 1 < stream.size(); at += 2) {
            const auto pid = qFromLittleEndian<quint16>(stream.constData() + at);
            if (pid != 0) {
                path.push_back(pid);
            } else {
                paths_.push_back(std::move(path));
                path.clear();
            }
        }
    }
    QByteArray to(const std::vector<quint16>& path, const QByteArray& target) {
        auto found = std::find(paths_.begin(), paths_.end(), path);
        if (found == paths_.end()) {
            paths_.push_back(path);
            found = paths_.end() - 1;
        }
        return number<quint16>(static_cast<quint16>(found - paths_.begin())) + number<quint16>(0x1B01) + number<quint8>(16) + target;
    }
    QByteArray stream() const {
        QByteArray list;
        for (const std::vector<quint16>& path : paths_) {
            for (const quint16 pid : path) {
                list += number<quint16>(pid);
            }
            list += number<quint16>(0);
        }
        return number<quint8>(0x4C) + number<quint16>(static_cast<quint16>(paths_.size())) + number<quint32>(static_cast<quint32>(list.size() / 2)) + list;
    }

private:
    std::vector<std::vector<quint16>> paths_;
};

class Writer {
public:
    explicit Writer(ExchangeTimeline& timeline) : timeline_(timeline), references_({}) {
        const QDateTime now = QDateTime::currentDateTimeUtc();
        now_ = number<qint16>(static_cast<qint16>(now.date().year())) + number<quint8>(static_cast<quint8>(now.date().month())) +
               number<quint8>(static_cast<quint8>(now.date().day())) + number<quint8>(static_cast<quint8>(now.time().hour())) +
               number<quint8>(static_cast<quint8>(now.time().minute())) + number<quint8>(static_cast<quint8>(now.time().second())) + number<quint8>(0);
    }

    QByteArray write() {
        QFile file(key(":/conform/aaf-dictionary.aaf"));
        const QByteArray empty = file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        std::optional<Entry> root = CompoundFile::parse(empty);
        Entry* table = root ? root->find(key("referenced properties")) : nullptr;
        Entry* header = root ? root->find(key("Header-2")) : nullptr;
        if (!table || !header) {
            return {}; // the resource is missing
        }
        references_ = ReferenceTable(table->data);
        composition();

        Object storage(static_cast<quint16>(ContentStorageClass));
        storage.hold(0x1901, "Mobs", std::move(mobs_), 0x4401);
        Object identification(classId(0x3000));
        identification.set(0x3C01, words(key("Yosu VFX"))).set(0x3C02, words(key("Yosu VFX"))).set(0x3C04, words(key("1"))).set(0x3C05, id("6f0c8c1e-59d5-4a7e-9d4f-2f6a90b7c1d4"))
            .set(0x3C06, now_).set(0x3C08, words(key("Qt"))).set(0x3C09, idOf(QUuid::createUuid()));
        Object top(std::move(*header));
        std::vector<Object> made;
        made.push_back(std::move(identification));
        top.hold(0x3B03, "Content", std::move(storage)).hold(0x3B06, "Identification", std::move(made)).set(0x3B02, now_);
        *header = std::move(top).finish(key("Header-2"));
        table->data = references_.stream();
        return CompoundFile::serialize(*root, empty.mid(8, 16));
    }

private:
    struct Media {
        QByteArray master; // its id
        const ExchangeClip* clip = nullptr;
        std::vector<const ExchangeClip*> users;
        bool picture = false;
        bool sound = false;
        RationalTime end;
    };
    enum : quint32 { PictureSlot = 1, SoundSlot = 2, TimecodeSlot = 3 };

    static QByteArray newMob() {
        return QByteArray::fromHex("060a2b340101010501010f0013000000") + idOf(QUuid::createUuid());
    }
    QByteArray kind(const char* which) { return references_.to({2, 0x3B04, 0x2605}, id(which)); }
    Object component(quint16 classNumber, const char* which, std::int64_t length) {
        Object object(classNumber);
        object.set(0x0201, kind(which), WeakRef).set(0x0202, number<qint64>(length));
        return object;
    }
    Object sourceClip(const char* which, std::int64_t length, const QByteArray& mob, quint32 slot, std::int64_t start) {
        Object object = component(SourceClipClass, which, length);
        object.set(0x1101, mob).set(0x1102, number<quint32>(slot)).set(0x1201, number<qint64>(start));
        return object;
    }
    Object timecode(std::int64_t start, const FrameRate& rate, bool drop, std::int64_t length) {
        Object object = component(TimecodeClass, TimecodeKind, length);
        object.set(0x1501, number<qint64>(start)).set(0x1502, number<quint16>(static_cast<quint16>(rate.nominalFramesPerSecond()))).set(0x1503, number<quint8>(drop ? 1 : 0));
        return object;
    }
    Object slot(quint32 number32, const QString& name, const FrameRate& rate, Object segment, quint32 track = 0) {
        Object object(static_cast<quint16>(TimelineSlotClass));
        object.set(0x4801, number<quint32>(number32)).set(0x4802, words(name)).set(0x4B01, rational(rate.num, rate.den)).set(0x4B02, number<qint64>(0));
        if (track > 0) {
            object.set(0x4804, number<quint32>(track));
        }
        object.hold(0x4803, "Segment", std::move(segment));
        return object;
    }
    void addMob(quint16 classNumber, const QByteArray& mob, const QString& name, std::vector<Object> slotList, std::optional<Object> descriptor = {}) {
        Object object(classNumber);
        object.set(0x4401, mob).set(0x4402, words(name)).set(0x4404, now_).set(0x4405, now_);
        if (classNumber == CompositionClass) {
            object.set(0x4408, id(TopLevel));
        }
        object.hold(0x4403, "Slots", std::move(slotList));
        if (descriptor) {
            object.hold(0x4701, "EssenceDescription", std::move(*descriptor));
        }
        mobs_.emplace_back(mob, std::move(object));
    }
    static QByteArray indirect(const char* type, const QByteArray& value) { return number<quint8>(0x4C) + id(type) + value; }
    Object operation(const char* which, const char* data, std::int64_t length, std::vector<Object> inputs, const char* parameter = nullptr, const QByteArray& value = {}) {
        Object object = component(OperationGroupClass, data, length);
        object.set(0x0B01, references_.to({2, 0x3B04, 0x2603}, id(which)), WeakRef);
        if (!inputs.empty()) {
            object.hold(0x0B02, "InputSegments", std::move(inputs));
        }
        if (parameter) {
            Object constant(static_cast<quint16>(ConstantClass));
            constant.set(0x4C01, id(parameter)).set(0x4D01, indirect(RationalType, value));
            std::vector<Object> parameters;
            parameters.push_back(std::move(constant));
            object.hold(0x0B03, "Parameters", std::move(parameters));
        }
        return object;
    }

    void collectMedia() {
        for (const ExchangeClip& clip : timeline_.clips) {
            const bool sound = timeline_.tracks[static_cast<std::size_t>(clip.track)].audio;
            Media& media = media_[mediaKey(clip)];
            if (!media.clip) {
                media.master = newMob();
                order_.push_back(mediaKey(clip));
            }
            media.clip = !media.clip || (!sound && !media.picture) ? &clip : media.clip;
            (sound ? media.sound : media.picture) = true;
            media.end = std::max(media.end, clip.in + clip.shown(timeline_.rate) + timeline_.rate.timeOfFrame(clip.transition.frames()), [](const auto& a, const auto& b) { return a < b; });
        }
        for (const QString& each : order_) {
            const Media& media = media_[each];
            const ExchangeClip& clip = *media.clip;
            const bool video = media.picture;
            const FrameRate rate = video && clip.sourceRate.isValid() ? clip.sourceRate : timeline_.rate;
            const RationalTime length = clip.sourceFrames > 0 && clip.sourceRate.isValid() ? clip.sourceRate.timeOfFrame(clip.sourceFrames) : media.end;
            const std::int64_t frames = std::max<std::int64_t>(1, rate.nearestFrame(length));
            const FrameRate ticks(SoundRate, 1);
            const QByteArray file = newMob();
            const QByteArray tape = clip.fileStart || !clip.reel.isEmpty() ? newMob() : QByteArray(32, '\0');
            const bool onTape = tape != QByteArray(32, '\0');

            const auto slotsTo = [&](const QByteArray& target) {
                std::vector<Object> slotList;
                if (media.picture) {
                    slotList.push_back(slot(PictureSlot, key("V1"), rate, sourceClip(PictureKind, frames, target, target == QByteArray(32, '\0') ? 0 : PictureSlot, 0), 1));
                }
                if (media.sound) {
                    slotList.push_back(slot(SoundSlot, key("A1"), ticks, sourceClip(SoundKind, ticks.nearestFrame(length), target, target == QByteArray(32, '\0') ? 0 : SoundSlot, 0), 1));
                }
                return slotList;
            };
            addMob(MasterClass, media.master, clip.name, slotsTo(file));

            Object descriptor(static_cast<quint16>(media.picture ? CdciClass : PcmClass));
            descriptor.set(0x3001, media.picture ? rational(rate.num, rate.den) : rational(SoundRate, 1)).set(0x3002, number<qint64>(media.picture ? frames : ticks.nearestFrame(length)));
            if (media.picture) {
                const QSize size = timeline_.size.isEmpty() ? QSize(1920, 1080) : timeline_.size;
                descriptor.set(0x3202, number<quint32>(static_cast<quint32>(size.height()))).set(0x3203, number<quint32>(static_cast<quint32>(size.width()))).set(0x320C, number<quint8>(0))
                    .set(0x320D, number<qint32>(0) + number<qint32>(0)).set(0x320E, rational(size.width(), size.height())).set(0x3301, number<quint32>(10)).set(0x3302, number<quint32>(2));
            } else {
                descriptor.set(0x3D01, number<quint32>(24)).set(0x3D03, rational(SoundRate, 1)).set(0x3D07, number<quint32>(1)).set(0x3D09, number<quint32>(SoundRate * 3)).set(0x3D0A, number<quint16>(3));
            }
            if (!clip.file.isEmpty()) {
                Object locator(static_cast<quint16>(LocatorClass));
                locator.set(0x4001, words(Conform::urlOfPath(clip.file)));
                std::vector<Object> locators;
                locators.push_back(std::move(locator));
                descriptor.hold(0x2F01, "Locator", std::move(locators));
            }
            addMob(SourceMobClass, file, clip.name, slotsTo(tape), std::move(descriptor));

            if (onTape) {
                std::vector<Object> slotList = slotsTo(QByteArray(32, '\0'));
                const std::int64_t start = Conform::relabel(clip.fileStart.value_or(0), clip.sourceRate, rate);
                slotList.push_back(slot(TimecodeSlot, key("TC"), rate, timecode(start, rate, false, frames)));
                addMob(SourceMobClass, tape, clip.reel.isEmpty() ? clip.name : clip.reel, std::move(slotList), Object(static_cast<quint16>(TapeClass)));
            }
        }
    }
    static QString mediaKey(const ExchangeClip& clip) { return clip.file.isEmpty() ? QStringLiteral("name:") + clip.name + QLatin1Char('/') + clip.reel : clip.file; }

    // With what the transitions beside it need of the source.
    Object clipOf(const ExchangeClip& clip, bool sound, int before, int after) {
        const char* data = sound ? SoundKind : PictureKind;
        const std::int64_t length = clip.frames + before + after;
        const auto scaled = [&clip](std::int64_t frames) { return static_cast<std::int64_t>(std::llround(static_cast<double>(frames) * clip.speedPermille / 1000.0)); };
        const std::int64_t in = std::max<std::int64_t>(0, timeline_.rate.nearestFrame(clip.in) - scaled(clip.reverse ? after : before));
        const bool retimed = clip.speedPermille != 1000 || clip.reverse;
        Object source = sourceClip(data, retimed ? scaled(length) : length, media_[mediaKey(clip)].master, sound ? SoundSlot : PictureSlot, in);
        if (sound && clip.fadeIn > 0) {
            source.set(0x1202, number<qint64>(clip.fadeIn)).set(0x1203, number<quint8>(1));
        }
        if (sound && clip.fadeOut > 0) {
            source.set(0x1204, number<qint64>(clip.fadeOut)).set(0x1205, number<quint8>(1));
        }
        const auto wrap = [](Object object) { std::vector<Object> list; list.push_back(std::move(object)); return list; };
        if (retimed) { // SpeedRatio: length on the timeline to length of the source
            source = operation(SpeedControl, data, length, wrap(std::move(source)), SpeedRatio, rational(clip.reverse ? -1000 : 1000, clip.speedPermille));
        }
        if (sound && clip.gainDb != 0.0) {
            source = operation(SoundGain, data, length, wrap(std::move(source)), Amplitude, rational(std::llround(std::pow(10.0, clip.gainDb / 20.0) * 1.0e6), 1000000));
        }
        Object tagged(static_cast<quint16>(TaggedClass));
        const QString ours = QStringList{QString::number(clip.colour), QString::number(clip.link), QString::number(clip.disabled ? 1 : 0), clip.transition.kind,
                                         QString::number(clip.in.num), QString::number(clip.in.den)}.join(QLatin1Char(';'));
        tagged.set(0x5001, words(QString::fromLatin1(OurComment))).set(0x5003, indirect(StringType, words(ours)));
        source.hold(0x0204, "UserComments", wrap(std::move(tagged)));
        return source;
    }

    void composition() {
        collectMedia();
        std::vector<Object> slotList;
        std::int64_t end = 1;
        for (const ExchangeClip& clip : timeline_.clips) {
            end = std::max(end, clip.end());
            if (clip.disabled) {
                timeline_.note(tr("Other programs show clips of an AAF that are disabled here."));
            }
        }
        quint32 next = 1;
        slotList.push_back(slot(next++, key("TC1"), timeline_.rate, timecode(timeline_.start, timeline_.rate, timeline_.dropFrame, end), 1));
        const int tracks = static_cast<int>(timeline_.tracks.size());
        std::vector<int> order; // V1 is the lowest
        for (int track = tracks - 1; track >= 0; --track) {
            if (!timeline_.tracks[static_cast<std::size_t>(track)].audio) {
                order.push_back(track);
            }
        }
        const std::size_t pictures = order.size();
        for (int track = 0; track < tracks; ++track) {
            if (timeline_.tracks[static_cast<std::size_t>(track)].audio) {
                order.push_back(track);
            }
        }
        for (std::size_t index = 0; index < order.size(); ++index) {
            const ExchangeTrack& track = timeline_.tracks[static_cast<std::size_t>(order[index])];
            const std::size_t place = track.audio ? index - pictures : index;
            const QString name = !track.name.isEmpty() ? track.name : QStringLiteral("%1%2").arg(track.audio ? key("A") : key("V")).arg(place + 1);
            slotList.push_back(slot(next++, name, timeline_.rate, sequence(order[index], end), static_cast<quint32>(place + 1)));
        }
        markers(slotList, next);
        addMob(CompositionClass, newMob(), timeline_.name, std::move(slotList));
    }

    Object sequence(int track, std::int64_t end) {
        const bool sound = timeline_.tracks[static_cast<std::size_t>(track)].audio;
        const char* data = sound ? SoundKind : PictureKind;
        std::vector<Object> parts;
        const auto transition = [&](const QString& kind, int frames, int cut) {
            if (!sound && kind != QLatin1String("crossDissolve")) {
                timeline_.note(tr("Other programs show every transition of this file as a dissolve."));
            }
            Object object = component(TransitionClass, data, frames);
            object.set(0x1802, number<qint64>(cut));
            object.hold(0x1801, "OperationGroup", operation(sound ? SoundDissolve : Dissolve, data, frames, {}));
            parts.push_back(std::move(object));
        };
        const auto first = std::lower_bound(timeline_.clips.begin(), timeline_.clips.end(), track, [](const ExchangeClip& clip, int of) { return clip.track < of; });
        std::int64_t at = 0;
        for (auto clip = first; clip != timeline_.clips.end() && clip->track == track; ++clip) {
            const auto following = clip + 1;
            const bool meets = following != timeline_.clips.end() && following->track == track && following->start == clip->end();
            const int after = meets ? following->transition.after : 0;
            const int fadeIn = sound || clip->transition.frames() > 0 ? 0 : clip->fadeIn;
            const int fadeOut = sound || (meets && following->transition.frames() > 0) ? 0 : clip->fadeOut;
            // A transition lies over the ends of both its neighbours.
            if (clip->start > at || fadeIn > 0) {
                parts.push_back(component(FillerClass, data, clip->start - at + fadeIn));
            }
            if (clip->transition.frames() > 0) {
                transition(clip->transition.kind, clip->transition.frames(), clip->transition.before);
            } else if (fadeIn > 0) {
                transition(key("crossDissolve"), fadeIn, 0);
            }
            parts.push_back(clipOf(*clip, sound, clip->transition.before, after));
            at = clip->end();
            if (fadeOut > 0) {
                transition(key("crossDissolve"), fadeOut, fadeOut);
                parts.push_back(component(FillerClass, data, fadeOut));
            }
        }
        if (end > at) {
            parts.push_back(component(FillerClass, data, end - at));
        }
        Object object = component(SequenceClass, data, end);
        object.hold(0x1001, "Components", std::move(parts));
        return object;
    }

    void markers(std::vector<Object>& slotList, quint32 number32) {
        std::vector<ExchangeMarker> all = timeline_.markers;
        if (all.empty()) {
            return;
        }
        std::sort(all.begin(), all.end(), [](const ExchangeMarker& a, const ExchangeMarker& b) { return a.frame < b.frame; });
        std::vector<Object> parts;
        for (const ExchangeMarker& each : all) {
            Object object = component(MarkerClass, MetadataKind, each.frames);
            const QString colour = ExchangeTimeline::colourNames().value(each.colour - 1);
            object.set(0x0601, number<qint64>(each.frame)).set(0x0602, words(colour.isEmpty() ? each.label : each.label + key(" [") + colour + QLatin1Char(']')))
                .set(0x6102, number<quint32>(2)); // on the first track; slot 1 is the timecode
            parts.push_back(std::move(object));
        }
        Object sequence = component(SequenceClass, MetadataKind, 0);
        sequence.hold(0x1001, "Components", std::move(parts));
        Object slot(static_cast<quint16>(EventSlotClass));
        slot.set(0x4801, number<quint32>(number32)).set(0x4802, words(key("Markers"))).set(0x4901, rational(timeline_.rate.num, timeline_.rate.den));
        slot.hold(0x4803, "Segment", std::move(sequence));
        slotList.push_back(std::move(slot));
    }

    ExchangeTimeline& timeline_;
    ReferenceTable references_;
    QByteArray now_;
    QHash<QString, Media> media_;
    std::vector<QString> order_;
    std::vector<std::pair<QByteArray, Object>> mobs_;
};

// --- Reading ----------------------------------------------------------------------

// An object of the file.
class View {
public:
    View() = default;
    explicit View(const Entry* entry) : entry_(entry), properties_(entry ? propertiesOf(*entry) : std::vector<Property>()) {}

    explicit operator bool() const noexcept { return entry_ != nullptr; }
    bool is(Class which) const { return entry_ && entry_->classId == classId(which); }
    QByteArray bytes(quint16 pid) const {
        const auto found = std::find_if(properties_.begin(), properties_.end(), [pid](const Property& each) { return each.pid == pid; });
        return found == properties_.end() ? QByteArray() : found->data;
    }
    QString text(quint16 pid) const { return textOf(bytes(pid)); }
    template <typename Int>
    Int integer(quint16 pid, Int fallback = 0) const {
        const QByteArray data = bytes(pid);
        return data.size() >= static_cast<qsizetype>(sizeof(Int)) ? qFromLittleEndian<Int>(data.constData()) : fallback;
    }
    FrameRate rate(quint16 pid) const {
        const QByteArray data = bytes(pid);
        return data.size() >= 8 ? FrameRate(qFromLittleEndian<qint32>(data.constData()), qFromLittleEndian<qint32>(data.constData() + 4)) : FrameRate(0, 1);
    }
    QByteArray target(quint16 pid) const { // of a weak reference
        const QByteArray data = bytes(pid);
        return data.size() >= 21 ? data.mid(5, 16) : QByteArray();
    }
    View child(quint16 pid) const { return entry_ && !bytes(pid).isEmpty() ? View(entry_->find(text(pid))) : View(); }
    std::vector<View> children(quint16 pid, qsizetype keyBytes = 0) const {
        std::vector<View> result;
        const QString name = text(pid);
        const Entry* index = entry_ && !name.isEmpty() ? entry_->find(name + key(" index")) : nullptr;
        if (!index) {
            return result;
        }
        const QByteArray& data = index->data;
        const qsizetype head = keyBytes > 0 ? 15 : 12;
        const qsizetype row = keyBytes > 0 ? 8 + keyBytes : 4;
        QHash<QString, const Entry*> byName; // find() walks the list: too slow for thousands
        byName.reserve(static_cast<qsizetype>(entry_->children.size()));
        for (const Entry& each : entry_->children) {
            byName.insert(each.name, &each);
        }
        for (qsizetype at = head; at + row <= data.size(); at += row) {
            const auto number32 = qFromLittleEndian<quint32>(data.constData() + at);
            if (const Entry* found = byName.value(QStringLiteral("%1{%2}").arg(name).arg(number32, 0, 16))) {
                result.emplace_back(found);
            }
        }
        return result;
    }

private:
    const Entry* entry_ = nullptr;
    std::vector<Property> properties_;
};

class Reader {
public:
    explicit Reader(QString* error) : error_(error) {}

    std::optional<ExchangeTimeline> read(const QByteArray& data) {
        const std::optional<Entry> root = CompoundFile::parse(data);
        const View header = root ? View(&*root).child(0x0002) : View();
        const View content = header.child(0x3B03);
        if (!content) {
            *error_ = root ? tr("There is no content in this AAF file.") : tr("This is no AAF file, or it is damaged.");
            return std::nullopt;
        }
        const View dictionary = header.child(0x3B04);
        for (const View& each : dictionary.children(0x2604, 16)) {
            parameterNames_.insert(each.bytes(0x1B01), each.text(0x1B02));
        }
        for (View& each : content.children(0x1901, 32)) {
            const QByteArray mob = each.bytes(0x4401);
            order_.append(mob);
            mobs_.insert(mob, std::move(each));
        }
        const View* top = nullptr;
        for (const QByteArray& mob : order_) { // the last one that says so; else the first composition
            const View& each = mobs_[mob];
            if (each.is(CompositionClass) && (!top || each.bytes(0x4408) == id(TopLevel))) {
                top = &each;
            }
        }
        if (!top) {
            *error_ = tr("There is no sequence in this AAF file.");
            return std::nullopt;
        }
        result_.name = top->text(0x4402);
        const std::vector<View> slotList = top->children(0x4403);
        std::vector<const View*> pictures;
        std::vector<const View*> sounds;
        FrameRate soundRate(0, 1);
        result_.rate = FrameRate(0, 1);
        for (const View& slot : slotList) {
            const QByteArray kind = slot.child(0x4803).target(0x0201);
            const FrameRate rate = slot.rate(0x4B01);
            if (isPicture(kind)) {
                pictures.push_back(&slot);
                result_.rate = result_.rate.isValid() ? result_.rate : rate;
            } else if (isSound(kind)) {
                sounds.push_back(&slot);
                soundRate = soundRate.isValid() ? soundRate : rate;
            }
        }
        for (const View& slot : slotList) { // the start; for sound alone also the rate
            if (const View code = timecodeOf(slot); code && !timecode_) {
                timecode_ = true;
                if (!result_.rate.isValid()) {
                    result_.rate = slot.rate(0x4B01).framesPerSecond() < 1000.0 ? slot.rate(0x4B01) : FrameRate(code.integer<quint16>(0x1502), 1);
                }
                result_.start = Conform::relabel(code.integer<qint64>(0x1501), FrameRate(std::max<int>(1, code.integer<quint16>(0x1502)), 1), result_.rate);
                result_.dropFrame = code.integer<quint8>(0x1503) != 0;
            }
        }
        if (!result_.rate.isValid()) {
            result_.rate = soundRate;
        }
        if (!result_.rate.isValid() || result_.rate.framesPerSecond() > 1000.0) {
            *error_ = tr("The timeline states no usable frame rate.");
            return std::nullopt;
        }
        const auto byNumber = [](const View* a, const View* b) { return a->integer<quint32>(0x4804) < b->integer<quint32>(0x4804); };
        std::stable_sort(pictures.begin(), pictures.end(), byNumber);
        std::stable_sort(sounds.begin(), sounds.end(), byNumber);
        std::reverse(pictures.begin(), pictures.end());
        for (const std::vector<const View*>& group : {pictures, sounds}) {
            for (const View* slot : group) {
                const bool audio = isSound(slot->child(0x4803).target(0x0201));
                const QString name = slot->text(0x4802);
                static const QString digits = QStringLiteral("0123456789");
                const bool plain = name.size() >= 2 && (name[0] == QLatin1Char('V') || name[0] == QLatin1Char('A')) && digits.contains(name[1]);
                result_.tracks.push_back({plain ? QString() : name, audio, false});
                const FrameRate rate = slot->rate(0x4B01);
                if (rate.isValid()) {
                    segment(slot->child(0x4803), {static_cast<int>(result_.tracks.size()) - 1, audio, rate, 0, 1.0, false, 0.0}, 0);
                }
            }
        }
        for (const View& slot : slotList) {
            if (slot.is(EventSlotClass)) {
                readMarkers(slot);
            }
        }
        // What was one clip in the bin and lies side by side belongs together.
        QHash<QString, int> links;
        int next = 1 << 20;
        for (ExchangeClip& clip : result_.clips) {
            if (clip.link == 0) {
                int& link = links[QStringLiteral("%1|%2|%3|%4|%5").arg(clip.file, clip.name).arg(clip.start).arg(clip.frames).arg(result_.rate.nearestFrame(clip.in))];
                link = link > 0 ? link : next++;
                clip.link = link;
            }
        }
        return std::move(result_);
    }

private:
    struct Place {
        int track = 0;
        bool audio = false;
        FrameRate rate;      // of the numbers in the segment
        std::int64_t at = 0; // in them
        double speed = 1.0;  // of the operations around it, below 0 backwards
        bool nested = false;
        double gainDb = 0.0;
    };

    static bool isPicture(const QByteArray& kind) {
        static const QByteArray now = id(PictureKind), legacy = id("6f3c8ce1-6cef-11d2-807d-006008143e6f"), matte = id("05cba732-1daa-11d3-80ad-006008143e6f");
        return kind == now || kind == legacy || kind == matte;
    }
    static bool isSound(const QByteArray& kind) {
        static const QByteArray now = id(SoundKind), legacy = id("78e1ebe1-6cef-11d2-807d-006008143e6f");
        return kind == now || kind == legacy;
    }
    static View timecodeOf(const View& slot) {
        const View segment = slot.child(0x4803);
        if (segment.is(TimecodeClass)) {
            return segment;
        }
        if (segment.is(SequenceClass)) {
            for (const View& each : segment.children(0x1001)) {
                if (each.is(TimecodeClass)) {
                    return each;
                }
            }
        }
        return {};
    }
    std::int64_t frame(std::int64_t units, const FrameRate& rate) const { return result_.rate.nearestFrame(rate.timeOfFrame(units)); }

    // The clips of a segment; the index of the first one it made, or -1.
    std::ptrdiff_t segment(const View& view, const Place& place, int depth) {
        if (!view || depth > DeepestNesting) {
            return -1;
        }
        if (view.is(SequenceClass)) {
            sequence(view, place, depth);
            return -1;
        }
        if (view.is(SourceClipClass)) {
            return sourceClip(view, place, depth);
        }
        if (view.is(OperationGroupClass)) {
            return operation(view, place, depth);
        }
        if (view.is(SelectorClass)) {
            return segment(view.child(0x0F01), place, depth + 1);
        }
        if (view.is(EssenceGroupClass) || view.is(NestedScopeClass)) {
            const std::vector<View> inside = view.children(view.is(EssenceGroupClass) ? 0x0501 : 0x0C01);
            if (view.is(NestedScopeClass) && inside.size() > 1) {
                result_.note(tr("Nested tracks were left out but for the top one."));
            }
            return inside.empty() ? -1 : segment(view.is(EssenceGroupClass) ? inside.front() : inside.back(), place, depth + 1);
        }
        return -1; // a filler, or nothing with a picture
    }

    void sequence(const View& view, Place place, int depth) {
        const std::vector<View> parts = view.children(0x1001);
        std::ptrdiff_t previous = -1;
        const View* pending = nullptr;
        std::int64_t pendingAt = 0;
        for (const View& part : parts) {
            const std::int64_t length = std::max<std::int64_t>(0, part.integer<qint64>(0x0202));
            if (part.is(TransitionClass)) {
                place.at = std::max<std::int64_t>(0, place.at - length);
                pending = &part;
                pendingAt = place.at;
                continue;
            }
            const std::size_t before = result_.clips.size();
            const std::ptrdiff_t made = segment(part, place, depth + 1);
            const std::ptrdiff_t next = made >= 0 && result_.clips.size() > before ? made : -1;
            if (pending) {
                const std::int64_t frames = std::max<std::int64_t>(1, frame(pending->integer<qint64>(0x0202), place.rate));
                const std::int64_t start = frame(pendingAt, place.rate);
                const std::int64_t cut = std::clamp<std::int64_t>(frame(pending->integer<qint64>(0x1802), place.rate), 0, frames);
                join(previous, next, start, frames, cut);
            }
            pending = nullptr;
            previous = result_.clips.size() > before ? static_cast<std::ptrdiff_t>(result_.clips.size()) - 1 : -1;
            place.at += length;
        }
    }

    // Both clips cover all of the transition; here they meet at its cut.
    void join(std::ptrdiff_t previous, std::ptrdiff_t next, std::int64_t start, std::int64_t frames, std::int64_t cut) {
        ExchangeClip* before = previous >= 0 ? &result_.clips[static_cast<std::size_t>(previous)] : nullptr;
        ExchangeClip* after = next >= 0 ? &result_.clips[static_cast<std::size_t>(next)] : nullptr;
        const auto speed = [this](const ExchangeClip& clip, std::int64_t count) {
            const RationalTime time = result_.rate.timeOfFrame(count) * clip.speedPermille;
            return RationalTime(time.num, time.den * 1000);
        };
        if (before && after) {
            const std::int64_t off = std::max<std::int64_t>(0, before->end() - (start + cut));
            before->frames -= off;
            if (before->reverse) {
                before->in = before->in + speed(*before, off);
            }
            const std::int64_t late = std::max<std::int64_t>(0, start + cut - after->start);
            after->start += late;
            after->frames -= late;
            if (!after->reverse) {
                after->in = after->in + speed(*after, late);
            }
            for (ExchangeMarker& marker : after->markers) {
                marker.frame -= late;
            }
            after->transition = {after->transition.kind.isEmpty() ? QStringLiteral("crossDissolve") : after->transition.kind, static_cast<int>(cut), static_cast<int>(frames - cut)};
        } else if (after) {
            after->fadeIn = static_cast<int>(frames);
            after->transition = {};
        } else if (before) {
            before->fadeOut = static_cast<int>(frames);
        }
    }

    std::ptrdiff_t operation(const View& view, Place place, int depth) {
        const std::vector<View> inputs = view.children(0x0B02);
        if (inputs.empty()) {
            return -1;
        }
        const QByteArray which = view.target(0x0B01);
        std::vector<Conform::SpeedPiece> pieces;
        bool speed = false;
        for (const View& parameter : view.children(0x0B03)) {
            const QByteArray definition = parameter.bytes(0x4C01);
            const QString name = parameterNames_.value(definition);
            if (definition == id(SpeedRatio) || name == QLatin1String("SpeedRatio")) {
                const double ratio = value(parameter.bytes(0x4D01));
                speed = true;
                if (ratio != 0.0) {
                    place.speed *= 1.0 / ratio;
                }
            } else if (name == QLatin1String("PARAM_SPEED_OFFSET_MAP_U") && parameter.is(VaryingClass)) {
                pieces = curve(parameter, place.rate);
            } else if (definition == id(Amplitude) || name == QLatin1String("Amplitude")) {
                if (const double level = value(parameter.is(VaryingClass) ? first(parameter) : parameter.bytes(0x4D01)); level > 0.0) {
                    place.gainDb += 20.0 * std::log10(level);
                }
            }
        }
        const bool known = speed || !pieces.empty() || which == id(SoundGain) || which == id(SpeedControl);
        if (!known) {
            result_.note(tr("Effects of another program were left out."));
        }
        const std::size_t before = result_.clips.size();
        const std::ptrdiff_t made = segment(inputs.front(), place, depth + 1);
        if (made < 0 || result_.clips.size() == before) {
            return made;
        }
        ExchangeClip& clip = result_.clips.back();
        // The operation says how long it is on the timeline.
        clip.frames = frame(place.at + view.integer<qint64>(0x0202), place.rate) - clip.start;
        readOurs(view, clip);
        if (pieces.size() > 1) {
            const ExchangeClip whole = clip;
            result_.clips.pop_back();
            std::int64_t frames = 0;
            for (Conform::SpeedPiece& piece : pieces) {
                piece.from = piece.from + whole.in;
                piece.to = piece.to + whole.in;
                piece.frames = std::min(piece.frames, whole.frames - frames);
                frames += piece.frames;
            }
            Conform::addPieces(result_, whole, pieces);
        } else if (pieces.size() == 1) {
            const RationalTime length = pieces[0].to - pieces[0].from;
            const double slope = static_cast<double>(length.num) / static_cast<double>(length.den) * result_.rate.framesPerSecond() / static_cast<double>(std::max<std::int64_t>(1, pieces[0].frames));
            clip.reverse = slope < 0.0;
            clip.speedPermille = static_cast<int>(std::clamp(std::round(std::abs(slope) * 1000.0), 10.0, 100000.0));
        }
        return static_cast<std::ptrdiff_t>(before);
    }
    // A number behind the id of its type: a fraction, or a double.
    static double value(const QByteArray& indirect) {
        const char* at = indirect.constData() + 17;
        if (indirect.size() >= 25 && indirect.mid(1, 16) == id(RationalType)) {
            const auto den = qFromLittleEndian<qint32>(at + 4);
            return den != 0 ? static_cast<double>(qFromLittleEndian<qint32>(at)) / den : 0.0;
        }
        return indirect.size() == 25 ? qFromLittleEndian<double>(at) : indirect.size() == 21 ? static_cast<double>(qFromLittleEndian<qint32>(at)) : 0.0;
    }
    static QByteArray first(const View& varying) {
        const std::vector<View> points = varying.children(0x4E02);
        return points.empty() ? QByteArray() : points.front().bytes(0x1A02);
    }
    // Points of (frame of the clip, frame of the source); straight between them.
    std::vector<Conform::SpeedPiece> curve(const View& varying, const FrameRate& rate) const {
        std::vector<Conform::SpeedPiece> pieces;
        double lastTime = 0.0;
        double lastValue = 0.0;
        double firstValue = 0.0;
        bool any = false;
        const auto source = [&rate](double frames) { return RationalTime(std::llround(frames * 1000.0) * rate.den, rate.num * 1000); };
        for (const View& point : varying.children(0x4E02)) {
            const FrameRate at = point.rate(0x1A03);
            const double time = at.den != 0 ? static_cast<double>(at.num) / static_cast<double>(at.den) : 0.0;
            const double shown = value(point.bytes(0x1A02));
            if (any && time > lastTime) {
                pieces.push_back({frame(std::llround(time), rate) - frame(std::llround(lastTime), rate), source(lastValue - firstValue), source(shown - firstValue)});
            } else if (!any) {
                firstValue = shown;
            }
            any = true;
            lastTime = time;
            lastValue = shown;
        }
        return pieces;
    }

    void readOurs(const View& view, ExchangeClip& clip) const {
        for (const View& each : view.children(0x0204)) {
            if (each.text(0x5001) != QLatin1String(OurComment)) {
                continue;
            }
            const QStringList parts = textOf(each.bytes(0x5003).mid(17)).split(QLatin1Char(';'));
            if (parts.size() == 6) {
                clip.colour = std::clamp(parts[0].toInt(), 0, static_cast<int>(ExchangeTimeline::colourNames().size()));
                clip.link = std::clamp(parts[1].toInt(), 0, (1 << 20) - 1);
                clip.disabled = parts[2] == QLatin1String("1");
                clip.transition.kind = parts[3].isEmpty() ? QString() : Conform::transitionKind(parts[3]);
                // `in` to the last digit, if nobody moved it.
                const RationalTime exact(parts[4].toLongLong(), std::max<qlonglong>(1, parts[5].toLongLong()));
                if (result_.rate.nearestFrame(exact) == result_.rate.nearestFrame(clip.in)) {
                    clip.in = exact;
                }
            }
        }
    }

    std::ptrdiff_t sourceClip(const View& view, const Place& place, int depth) {
        const QByteArray mob = view.bytes(0x1101);
        const auto found = mobs_.constFind(mob);
        const std::int64_t length = view.integer<qint64>(0x0202);
        ExchangeClip clip;
        clip.track = place.track;
        clip.start = frame(place.at, place.rate);
        clip.frames = frame(place.at + length, place.rate) - clip.start;
        clip.gainDb = std::abs(place.gainDb) < 0.001 ? 0.0 : std::round(place.gainDb * 1000.0) / 1000.0;
        clip.speedPermille = static_cast<int>(std::clamp(std::round(std::abs(place.speed) * 1000.0), 10.0, 100000.0));
        clip.reverse = place.speed < 0.0;
        clip.fadeIn = static_cast<int>(frame(view.integer<qint64>(0x1202), place.rate));
        clip.fadeOut = static_cast<int>(frame(view.integer<qint64>(0x1204), place.rate));
        if (found == mobs_.cend()) {
            result_.note(tr("Clips without media were left out."));
            return -1;
        }
        const RationalTime start = place.rate.timeOfFrame(view.integer<qint64>(0x1201));
        if (found->is(CompositionClass)) {
            return nested(*found, view.integer<quint32>(0x1102), start, clip, place, depth);
        }
        resolve(*found, view.integer<quint32>(0x1102), start, clip);
        readOurs(view, clip);
        result_.clips.push_back(std::move(clip));
        return static_cast<std::ptrdiff_t>(result_.clips.size()) - 1;
    }

    // Another sequence used as a clip: its clips within the range.
    std::ptrdiff_t nested(const View& mob, quint32 slotId, const RationalTime& start, const ExchangeClip& range, const Place& place, int depth) {
        result_.note(tr("Nested timelines were unpacked into their clips."));
        for (const View& slot : mob.children(0x4403)) {
            if (slot.integer<quint32>(0x4801) != slotId || !slot.rate(0x4B01).isValid()) {
                continue;
            }
            const std::size_t first = result_.clips.size();
            Place inside = place;
            inside.rate = slot.rate(0x4B01);
            inside.at = 0;
            segment(slot.child(0x4803), inside, depth + 1);
            const std::int64_t from = result_.rate.nearestFrame(start);
            for (std::size_t index = result_.clips.size(); index-- > first;) {
                ExchangeClip& each = result_.clips[index];
                const std::int64_t cut = std::max<std::int64_t>(0, from - each.start);
                const std::int64_t end = std::min(each.end(), from + range.frames);
                if (each.start + cut >= end) {
                    result_.clips.erase(result_.clips.begin() + static_cast<std::ptrdiff_t>(index));
                    continue;
                }
                each.start += cut;
                each.frames = end - each.start;
                each.in = each.reverse ? each.in : each.in + result_.rate.timeOfFrame(cut);
                each.start += range.start - from;
            }
            return result_.clips.size() > first ? static_cast<std::ptrdiff_t>(first) : -1;
        }
        return -1;
    }

    // Along the chain master clip - file - tape.
    void resolve(const View& from, quint32 slotId, RationalTime time, ExchangeClip& clip) {
        const View* mob = &from;
        clip.name = from.text(0x4402);
        clip.sourceRate = result_.rate;
        bool file = false;
        RationalTime atFile;
        for (int hop = 0; hop < DeepestNesting && mob; ++hop) {
            const std::vector<View> slotList = mob->children(0x4403);
            const View descriptor = mob->child(0x4701);
            const auto slot = std::find_if(slotList.begin(), slotList.end(), [slotId](const View& each) { return each.integer<quint32>(0x4801) == slotId; });
            const FrameRate rate = slot == slotList.end() ? result_.rate : slot->rate(0x4B01);
            const bool tape = descriptor.is(TapeClass);
            if (descriptor && !tape && !file) {
                file = true;
                atFile = time;
                clip.sourceRate = rate.isValid() ? rate : result_.rate;
                const FrameRate sample = descriptor.rate(0x3001);
                const std::int64_t length = descriptor.integer<qint64>(0x3002);
                clip.sourceFrames = sample.isValid() && length > 0 ? clip.sourceRate.nearestFrame(sample.timeOfFrame(length)) : 0;
                for (const View& locator : descriptor.children(0x2F01)) {
                    if (const QString url = locator.text(0x4001); clip.file.isEmpty() && !url.isEmpty()) {
                        clip.file = Conform::pathOfUrl(url);
                    }
                }
            }
            // A timecode here counts from the start of this mob.
            for (const View& each : slotList) {
                if (const View code = timecodeOf(each); code && !clip.fileStart && (tape || file)) {
                    const FrameRate count(std::max<int>(1, code.integer<quint16>(0x1502)), 1);
                    const FrameRate exact = each.rate(0x4B01).isValid() && each.rate(0x4B01).nominalFramesPerSecond() == count.num ? each.rate(0x4B01) : count;
                    const RationalTime begins = file ? time - atFile : RationalTime();
                    clip.fileStart = Conform::relabel(code.integer<qint64>(0x1501) + exact.nearestFrame(begins), count, clip.sourceRate);
                }
            }
            if (tape) {
                clip.reel = mob->text(0x4402);
            }
            View next = slot == slotList.end() ? View() : slot->child(0x4803);
            for (int inside = 0; inside < DeepestNesting && next && !next.is(SourceClipClass); ++inside) {
                std::vector<View> parts = next.children(next.is(SequenceClass) ? 0x1001 : next.is(EssenceGroupClass) ? 0x0501 : 0x0B02);
                std::int64_t at = 0; // the part that runs at `time`
                std::size_t which = 0;
                while (next.is(SequenceClass) && which + 1 < parts.size() && rate.isValid() && at + parts[which].integer<qint64>(0x0202) <= rate.frameAt(time)) {
                    at += parts[which++].integer<qint64>(0x0202);
                }
                time = at > 0 ? time - rate.timeOfFrame(at) : time;
                next = parts.empty() ? View() : parts[which];
            }
            if (!next || !rate.isValid()) {
                break;
            }
            const auto target = mobs_.constFind(next.bytes(0x1101));
            if (target == mobs_.cend()) {
                break;
            }
            time = time + rate.timeOfFrame(next.integer<qint64>(0x1201));
            slotId = next.integer<quint32>(0x1102);
            mob = &*target;
        }
        clip.in = file ? atFile : time;
        if (clip.reel == clip.name && file) {
            clip.reel.clear(); // written because a timecode needs a tape
        }
    }

    void readMarkers(const View& slot) {
        const FrameRate rate = slot.rate(0x4901);
        static const QRegularExpression named(QStringLiteral(R"(^(.*) \[([A-Z]+)\]$)"), QRegularExpression::DotMatchesEverythingOption);
        for (const View& each : slot.child(0x4803).children(0x1001)) {
            if (!rate.isValid() || !(each.is(MarkerClass) || each.is(CommentMarkerClass))) {
                continue;
            }
            ExchangeMarker marker{frame(each.integer<qint64>(0x0601), rate), std::max<std::int64_t>(1, frame(each.integer<qint64>(0x0202), rate)), each.text(0x0602), 0};
            if (const auto match = named.match(marker.label); match.hasMatch() && ExchangeTimeline::colourOf(match.captured(2)) > 0) {
                marker.label = match.captured(1);
                marker.colour = ExchangeTimeline::colourOf(match.captured(2));
            }
            result_.markers.push_back(marker);
        }
    }

    QString* error_;
    ExchangeTimeline result_;
    QHash<QByteArray, View> mobs_;
    QList<QByteArray> order_;
    QHash<QByteArray, QString> parameterNames_;
    bool timecode_ = false;
};

} // namespace

std::optional<ExchangeTimeline> ExchangeFormat::readAaf(const QByteArray& data, QString* error) { return Reader(error).read(data); }
QByteArray ExchangeFormat::writeAaf(ExchangeTimeline& timeline) { return Writer(timeline).write(); }
