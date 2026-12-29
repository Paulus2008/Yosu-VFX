#include "MxfChannelLabels.h"

#include <QFile>
#include <QObject>
#include <QUuid>
#include <QtEndian>

#include <algorithm>
#include <cstring>
#include <optional>
#include <vector>

namespace {

constexpr const char* ReserveName = "YosuLabels"; // the key without comment_

QByteArray hex(const char* digits) {
    return QByteArray::fromHex(digits);
}

template<typename Value>
QByteArray big(Value value) {
    const Value stored = qToBigEndian(value);
    return {reinterpret_cast<const char*>(&stored), sizeof(stored)};
}

QByteArray utf16(const char* text) {
    QByteArray bytes;
    for (; *text != '\0'; ++text) {
        bytes += big<quint16>(static_cast<unsigned char>(*text));
    }
    return bytes;
}

// --- The labels ------------------------------------------------------------------------

struct Label {
    const char* speaker; // Speaker::label
    const char* ul;      // second half; the first is 060e2b34.0401010d
    const char* symbol;
    const char* name;
};
constexpr Label Channels[] = {
    {"L", "0302010100000000", "chL", "Left"},
    {"R", "0302010200000000", "chR", "Right"},
    {"C", "0302010300000000", "chC", "Center"},
    {"LFE", "0302010400000000", "chLFE", "LFE"},
    {"Ls", "0302010500000000", "chLs", "Left Surround"},
    {"Rs", "0302010600000000", "chRs", "Right Surround"},
    {"Lss", "0302010700000000", "chLss", "Left Side Surround"},
    {"Rss", "0302010800000000", "chRss", "Right Side Surround"},
    {"Lb", "0302010900000000", "chLrs", "Left Rear Surround"},
    {"Rb", "0302010a00000000", "chRrs", "Right Rear Surround"},
    {"Ltf", "03020130010a0000", "chLts", "Left Top Surround"},
    {"Rtf", "03020130010b0000", "chRts", "Right Top Surround"},
    {"Lw", "0e09010104010000", "chLw", "Left Wide"},
    {"Rw", "0e09010104020000", "chRw", "Right Wide"}};

struct Group {
    SpeakerLayout layout;
    const char* ul;
    const char* symbol;
    const char* name;
};
constexpr Group Groups[] = {
    {SpeakerLayout::Stereo, "0302022001000000", "sgST", "Standard Stereo"},
    {SpeakerLayout::Surround51, "0302020100000000", "sg51", "5.1"},
    {SpeakerLayout::Surround71, "0302020200000000", "sg71", "7.1DS"},
    {SpeakerLayout::Surround712, "0302023001030000", "sg91OH", "9.1 Overhead"},
    {SpeakerLayout::Surround90, "0302022008000000", "sg70", "7.0DS"},
    {SpeakerLayout::Surround91, "0302020200000000", "sg71", "7.1DS"}};

QByteArray labelId(const char* ul) {
    // The labels registered by Dolby (0e) are of version 5 of the register.
    return hex(ul[1] == 'e' ? "060e2b3404010105" : "060e2b340401010d") + hex(ul);
}

// --- Header metadata ----------------------------------------------------------------------

struct Klv {
    QByteArray key;
    QByteArray value;
};

// Items of a local set: tag, value.
struct Item {
    quint16 tag = 0;
    QByteArray value;
};

QByteArray encoded(const Klv& klv) {
    QByteArray bytes = klv.key;
    bytes += big<quint32>(0x83000000U | static_cast<quint32>(klv.value.size()));
    return bytes + klv.value;
}

// The next KLV of `bytes`; nullopt at its end or when it is broken.
std::optional<Klv> readKlv(const QByteArray& bytes, qsizetype* position) {
    qsizetype at = *position;
    if (at + 17 > bytes.size()) {
        return std::nullopt;
    }
    Klv klv{bytes.mid(at, 16), {}};
    at += 16;
    quint64 length = static_cast<unsigned char>(bytes[at++]);
    if (length > 0x80) {
        const auto count = static_cast<int>(length & 0x7F);
        if (count > 8 || at + count > bytes.size()) {
            return std::nullopt;
        }
        length = 0;
        for (int index = 0; index < count; ++index) {
            length = length << 8 | static_cast<unsigned char>(bytes[at++]);
        }
    }
    if (length > static_cast<quint64>(bytes.size() - at)) {
        return std::nullopt;
    }
    klv.value = bytes.mid(at, static_cast<qsizetype>(length));
    *position = at + static_cast<qsizetype>(length);
    return klv;
}

std::vector<Item> itemsOf(const QByteArray& set) {
    std::vector<Item> items;
    for (qsizetype at = 0; at + 4 <= set.size();) {
        const auto size = qFromBigEndian<quint16>(set.constData() + at + 2);
        items.push_back({qFromBigEndian<quint16>(set.constData() + at), set.mid(at + 4, size)});
        at += 4 + size;
    }
    return items;
}

QByteArray setOf(const std::vector<Item>& items) {
    QByteArray bytes;
    for (const Item& item : items) {
        bytes += big<quint16>(item.tag);
        bytes += big<quint16>(static_cast<quint16>(item.value.size()));
        bytes += item.value;
    }
    return bytes;
}

QByteArray* valueOf(std::vector<Item>& items, quint16 tag) {
    const auto found = std::find_if(items.begin(), items.end(),
                                    [tag](const Item& item) { return item.tag == tag; });
    return found != items.end() ? &found->value : nullptr;
}

// Array of 16-byte references: count, size, values.
QByteArray references(const QByteArray& ids) {
    return big<quint32>(static_cast<quint32>(ids.size() / 16)) + big<quint32>(16) + ids;
}

// The table of the header from two-byte tags to the ULs of properties.
class Primer {
public:
    explicit Primer(QByteArray* value) : value_(value) {}

    // `fixed`: the tag the standard gives the property, 0: any free one.
    quint16 tagOf(const char* ul, quint16 fixed = 0) {
        constexpr int EntryBytes = 18;
        const QByteArray id = hex("060e2b34010101") + hex(ul);
        std::vector<quint16> used;
        for (qsizetype at = 8; at + EntryBytes <= value_->size(); at += EntryBytes) {
            const auto tag = qFromBigEndian<quint16>(value_->constData() + at);
            // The version (byte 7) does not make another property.
            if (value_->mid(at + 2, 7) == id.left(7) && value_->mid(at + 10, 8) == id.mid(8)) {
                return tag;
            }
            used.push_back(tag);
        }
        quint16 free = fixed != 0 ? fixed : 0xFFFF; // from 0x8000 on they are free to take
        while (fixed == 0 && std::find(used.begin(), used.end(), free) != used.end()) {
            --free;
        }
        *value_ += big<quint16>(free) + id;
        const quint32 entries = qFromBigEndian<quint32>(value_->constData()) + 1;
        value_->replace(0, 4, big<quint32>(entries));
        return free;
    }

private:
    QByteArray* value_;
};

const QByteArray& fillKey() {
    static const QByteArray key = hex("060e2b34010101020301021001000000");
    return key;
}

// The last bytes of a structural metadata set, which say what it is.
bool isSet(const Klv& klv, const char* kind) {
    return klv.key.startsWith(hex("060e2b34025301010d01010101")) &&
           klv.key.mid(13) == hex(kind);
}

bool isFill(const Klv& klv) {
    // Byte 7 is a version, which writers do not agree on.
    return klv.key.left(7) == fillKey().left(7) && klv.key.mid(8) == fillKey().mid(8);
}

// The label sets of `layout`; `ids` receives their references.
std::vector<Klv> labelSets(SpeakerLayout layout, Primer& primer, QByteArray* ids) {
    constexpr quint16 InstanceUid = 0x3C0A;
    const quint16 dictionary = primer.tagOf("0e0103070101000000");
    const quint16 symbol = primer.tagOf("0e0103070102000000");
    const quint16 name = primer.tagOf("0e0103070103000000");
    const quint16 link = primer.tagOf("0e0103070105000000");
    const quint16 channelId = primer.tagOf("0e0103040a00000000");
    const quint16 groupLink = primer.tagOf("0e0103070106000000");
    std::vector<Klv> sets;
    const auto append = [&](const char* key, const char* ul, const char* tagSymbol,
                            const char* tagName, const std::vector<Item>& more) {
        const QByteArray instance = QUuid::createUuid().toRfc4122();
        *ids += instance;
        std::vector<Item> items{{InstanceUid, instance},
                                {dictionary, labelId(ul)},
                                {symbol, utf16(tagSymbol)},
                                {name, utf16(tagName)}};
        items.insert(items.end(), more.begin(), more.end());
        sets.push_back({hex(key), setOf(items)});
    };
    const Group& group = *std::find_if(std::begin(Groups), std::end(Groups),
                                       [layout](const Group& each) { return each.layout == layout; });
    const QByteArray groupId = QUuid::createUuid().toRfc4122();
    append("060e2b34025301010d01010101016c00", group.ul, group.symbol, group.name, {{link, groupId}});
    const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
    for (int channel = 0; channel < info.channels; ++channel) {
        const char* speaker = info.speakers[static_cast<std::size_t>(channel)].label;
        const Label& label =
            *std::find_if(std::begin(Channels), std::end(Channels), [speaker](const Label& each) {
                return std::strcmp(each.speaker, speaker) == 0;
            });
        std::vector<Item> items{{link, QUuid::createUuid().toRfc4122()},
                                {channelId, big<quint32>(static_cast<quint32>(channel + 1))}};
        if (label.speaker[1] != 'w') {
            items.push_back({groupLink, groupId});
        }
        append("060e2b34025301010d01010101016b00", label.ul, label.symbol, label.name, items);
    }
    return sets;
}

// The metadata with the labels in place of the reserve; empty when something
// is not as FFmpeg writes it.
QByteArray labelled(const QByteArray& metadata, SpeakerLayout layout) {
    constexpr quint16 CommentReferences = 0x4406;
    constexpr quint16 InstanceUid = 0x3C0A;
    constexpr quint16 CommentName = 0x5001;
    std::vector<Klv> sets;
    qsizetype at = 0;
    while (at < metadata.size()) {
        std::optional<Klv> klv = readKlv(metadata, &at);
        if (!klv) {
            return {};
        }
        if (!isFill(*klv)) {
            sets.push_back(std::move(*klv));
        }
    }
    if (sets.empty() || sets.front().key != hex("060e2b34020501010d01020101050100")) {
        return {};
    }
    Primer primer(&sets.front().value);

    QByteArray reserve; // its instance
    for (auto set = sets.begin(); set != sets.end(); ++set) {
        std::vector<Item> items = itemsOf(set->value);
        const QByteArray* name = isSet(*set, "013f00") ? valueOf(items, CommentName) : nullptr;
        if (name && name->startsWith(utf16(ReserveName))) {
            reserve = *valueOf(items, InstanceUid);
            sets.erase(set);
            break;
        }
    }
    const auto sound = std::find_if(sets.begin(), sets.end(), [](const Klv& set) {
        return isSet(set, "014200") || isSet(set, "014700") || isSet(set, "014800");
    });
    if (reserve.isEmpty() || sound == sets.end()) {
        return {};
    }
    for (Klv& set : sets) {
        std::vector<Item> items = itemsOf(set.value);
        QByteArray* comments = isSet(set, "013600") ? valueOf(items, CommentReferences) : nullptr;
        if (comments) {
            QByteArray left;
            for (qsizetype id = 8; id + 16 <= comments->size(); id += 16) {
                left += comments->mid(id, 16) == reserve ? QByteArray() : comments->mid(id, 16);
            }
            *comments = references(left);
            set.value = setOf(items);
        }
    }

    QByteArray ids;
    const std::vector<Klv> labels = labelSets(layout, primer, &ids);
    std::vector<Item> descriptor = itemsOf(sound->value);
    descriptor.push_back({primer.tagOf("090601010406100000"), references(ids)}); // SubDescriptors
    // ChannelAssignment: Constrained Multichannel Audio Labeling Framework.
    descriptor.push_back({primer.tagOf("070402010105000000", 0x3D32), hex("060e2b34040101010d01080102010000")});
    sound->value = setOf(descriptor);
    sets.insert(sound + 1, labels.begin(), labels.end());

    QByteArray result;
    for (const Klv& set : sets) {
        result += encoded(set);
    }
    constexpr qsizetype SmallestFill = 20;
    const qsizetype room = metadata.size() - result.size();
    if (room != 0 && room < SmallestFill) {
        return {};
    }
    if (room > 0) {
        result += encoded({fillKey(), QByteArray(room - SmallestFill, '\0')});
    }
    return result;
}

} // namespace

QByteArray mxfLabelReserve() {
    return QByteArray(2048, ' '); // two bytes each in the file
}

bool writeMxfChannelLabels(const QString& path, SpeakerLayout layout, QString* error) {
    constexpr qint64 MostHeaderBytes = 16 << 20;
    QFile file(path);
    const auto fail = [&] {
        *error = QObject::tr("Could not write the channel labels of %1.").arg(path);
        return false;
    };
    if (!file.open(QIODevice::ReadWrite)) {
        return fail();
    }
    // Partition pack, fill, then the metadata, whose length the pack has.
    const QByteArray head = file.peek(4096);
    qsizetype at = 0;
    const std::optional<Klv> partition = readKlv(head, &at);
    if (!partition || partition->value.size() < 40 ||
        !partition->key.startsWith(hex("060e2b34020501010d010201"))) {
        return fail();
    }
    const auto bytes = qFromBigEndian<qint64>(partition->value.constData() + 32);
    qsizetype start = at;
    if (const std::optional<Klv> fill = readKlv(head, &at); fill && isFill(*fill)) {
        start = at;
    }
    if (bytes <= 0 || bytes > MostHeaderBytes || !file.seek(start)) {
        return fail();
    }
    const QByteArray metadata = file.read(bytes);
    const QByteArray result = metadata.size() == bytes ? labelled(metadata, layout) : QByteArray();
    if (result.size() != bytes || !file.seek(start) || file.write(result) != bytes || !file.flush()) {
        return fail();
    }
    return true;
}
