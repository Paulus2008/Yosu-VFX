#include "CompoundFile.h"

#include <QtEndian>

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>

namespace {

constexpr std::array<char, 8> Magic{'\xD0', '\xCF', '\x11', '\xE0', '\xA1', '\xB1', '\x1A', '\xE1'};
constexpr quint32 FreeSector = 0xFFFFFFFF;
constexpr quint32 EndOfChain = 0xFFFFFFFE;
constexpr quint32 FatSector = 0xFFFFFFFD;
constexpr quint32 DifatSector = 0xFFFFFFFC;
constexpr quint32 NoEntry = 0xFFFFFFFF;
constexpr qsizetype HeaderBytes = 512;
constexpr qsizetype EntryBytes = 128;
constexpr qsizetype MiniSector = 64;
constexpr qsizetype MiniLimit = 4096; // smaller files lie in mini sectors
constexpr qsizetype HeaderDifat = 109;
constexpr int DeepestNesting = 64;

template <typename Int>
Int get(const char* at) { return qFromLittleEndian<Int>(at); }
template <typename Int>
void put(char* at, Int value) { qToLittleEndian<Int>(value, at); }

// How folders order their children: shorter names first, then by letters.
bool before(const QString& a, const QString& b) {
    return a.size() != b.size() ? a.size() < b.size() : a.toUpper() < b.toUpper();
}

class Parser {
public:
    explicit Parser(const QByteArray& bytes) : bytes_(bytes) {}

    std::optional<CompoundFile::Entry> parse() {
        if (bytes_.size() < HeaderBytes || std::memcmp(bytes_.constData(), Magic.data(), Magic.size()) != 0) {
            return std::nullopt;
        }
        const char* header = bytes_.constData();
        const int shift = get<quint16>(header + 0x1E);
        if ((shift != 9 && shift != 12) || get<quint16>(header + 0x20) != 6) {
            return std::nullopt;
        }
        sector_ = qsizetype(1) << shift;
        count_ = (bytes_.size() + sector_ - 1) / sector_ - 1;
        if (!readFat(header)) {
            return std::nullopt;
        }
        directory_ = chain(fat_, get<quint32>(header + 0x30), -1);
        const QByteArray mini = chain(fat_, get<quint32>(header + 0x3C), -1);
        miniFat_.resize(static_cast<std::size_t>(mini.size() / 4));
        for (std::size_t index = 0; index < miniFat_.size(); ++index) {
            miniFat_[index] = get<quint32>(mini.constData() + 4 * index);
        }
        if (directory_.size() < EntryBytes) {
            return std::nullopt;
        }
        ministream_ = chain(fat_, get<quint32>(directory_.constData() + 0x74), get<qint64>(directory_.constData() + 0x78));
        seen_.resize(static_cast<std::size_t>(directory_.size() / EntryBytes), false);
        CompoundFile::Entry root;
        if (!readEntry(0, root, 0) || damaged_) {
            return std::nullopt;
        }
        return root;
    }

private:
    const char* sectorAt(quint32 index) const { // null: outside
        const qsizetype at = (static_cast<qsizetype>(index) + 1) * sector_;
        return index < count_ && at + sector_ <= bytes_.size() ? bytes_.constData() + at : nullptr;
    }

    bool readFat(const char* header) {
        std::vector<quint32> sectors;
        for (qsizetype index = 0; index < HeaderDifat; ++index) {
            sectors.push_back(get<quint32>(header + 0x4C + 4 * index));
        }
        quint32 next = get<quint32>(header + 0x44);
        const qsizetype perSector = sector_ / 4;
        for (qsizetype guard = 0; next < DifatSector && guard <= count_; ++guard) {
            const char* data = sectorAt(next);
            if (!data) {
                return false;
            }
            for (qsizetype index = 0; index + 1 < perSector; ++index) {
                sectors.push_back(get<quint32>(data + 4 * index));
            }
            next = get<quint32>(data + 4 * (perSector - 1));
        }
        for (const quint32 each : sectors) {
            if (each >= DifatSector) {
                continue;
            }
            const char* data = sectorAt(each);
            if (!data || static_cast<qsizetype>(fat_.size()) > count_ + perSector) {
                return false;
            }
            for (qsizetype index = 0; index < perSector; ++index) {
                fat_.push_back(get<quint32>(data + 4 * index));
            }
        }
        return !fat_.empty();
    }

    // The sectors of a chain; without a copy where they follow each other.
    QByteArray chain(const std::vector<quint32>& table, quint32 first, qint64 size) {
        std::vector<quint32> sectors;
        for (quint32 next = first; next < DifatSector; next = table[next]) {
            if (next >= table.size() || sectors.size() > table.size() || !sectorAt(next)) {
                damaged_ = true;
                return {};
            }
            sectors.push_back(next);
        }
        const qsizetype available = static_cast<qsizetype>(sectors.size()) * sector_;
        const qsizetype length = size < 0 ? available : static_cast<qsizetype>(std::min<qint64>(size, available));
        if (sectors.empty() || length == 0) {
            return {};
        }
        if (sectors.back() - sectors.front() + 1 == sectors.size() && std::is_sorted(sectors.begin(), sectors.end())) {
            return QByteArray::fromRawData(sectorAt(sectors.front()), length);
        }
        QByteArray result;
        result.reserve(available);
        for (const quint32 each : sectors) {
            result.append(sectorAt(each), sector_);
        }
        result.truncate(length);
        return result;
    }

    QByteArray miniChain(quint32 first, qsizetype size) {
        QByteArray result;
        result.reserve(size);
        std::size_t guard = 0;
        for (quint32 next = first; next < DifatSector && result.size() < size; next = miniFat_[next]) {
            const qsizetype at = static_cast<qsizetype>(next) * MiniSector;
            if (next >= miniFat_.size() || ++guard > miniFat_.size() || at >= ministream_.size()) {
                damaged_ = true;
                return {};
            }
            result.append(ministream_.constData() + at, std::min({MiniSector, size - result.size(), ministream_.size() - at}));
        }
        return result;
    }

    bool readEntry(quint32 id, CompoundFile::Entry& entry, int depth) {
        if (id >= seen_.size() || seen_[id] || depth > DeepestNesting) {
            return false; // a circle
        }
        seen_[id] = true;
        const char* raw = directory_.constData() + static_cast<qsizetype>(id) * EntryBytes;
        const int nameBytes = std::clamp<int>(get<quint16>(raw + 0x40), 2, 64);
        entry.name = QString::fromUtf16(reinterpret_cast<const char16_t*>(raw), nameBytes / 2 - 1);
        const int type = static_cast<uchar>(raw[0x42]);
        entry.folder = type == 1 || type == 5;
        if (!entry.folder) {
            const qint64 size = sector_ == 512 ? get<quint32>(raw + 0x78) : get<qint64>(raw + 0x78);
            const quint32 first = get<quint32>(raw + 0x74);
            if (size < 0 || size > bytes_.size()) {
                return false;
            }
            entry.data = size == 0 ? QByteArray() : size < MiniLimit ? miniChain(first, size) : chain(fat_, first, size);
            return entry.data.size() == size;
        }
        entry.classId = QByteArray(raw + 0x50, 16);
        return readChildren(get<quint32>(raw + 0x4C), entry, depth);
    }

    // The children are a tree of their own; walked without recursion, as a
    // plain list of thousands is allowed.
    bool readChildren(quint32 first, CompoundFile::Entry& folder, int depth) {
        std::vector<quint32> open;
        std::vector<quint32> found;
        for (quint32 id = first; id != NoEntry || !open.empty();) {
            if (id != NoEntry) {
                if (id >= seen_.size() || open.size() > seen_.size()) {
                    return false;
                }
                open.push_back(id);
                id = get<quint32>(directory_.constData() + static_cast<qsizetype>(id) * EntryBytes + 0x44);
                continue;
            }
            const quint32 here = open.back();
            open.pop_back();
            if (found.size() > seen_.size()) {
                return false;
            }
            found.push_back(here);
            id = get<quint32>(directory_.constData() + static_cast<qsizetype>(here) * EntryBytes + 0x48);
        }
        folder.children.resize(found.size());
        for (std::size_t index = 0; index < found.size(); ++index) {
            if (!readEntry(found[index], folder.children[index], depth + 1)) {
                return false;
            }
        }
        return true;
    }

    const QByteArray& bytes_;
    qsizetype sector_ = 0;
    qsizetype count_ = 0;
    std::vector<quint32> fat_;
    std::vector<quint32> miniFat_;
    QByteArray directory_;
    QByteArray ministream_;
    std::vector<bool> seen_;
    bool damaged_ = false;
};

class Writer {
public:
    QByteArray write(const CompoundFile::Entry& root, const QByteArray& headerId) {
        directory_.push_back(row(root, 5));
        children(root, 0);
        // Everything is known now: how long, then where.
        QByteArray mini; // the small files, one after the other
        std::vector<quint32> miniFat;
        std::vector<std::size_t> large;
        for (std::size_t index = 0; index < directory_.size(); ++index) {
            const QByteArray* data = directory_[index].data;
            if (!data || data->isEmpty()) {
                continue;
            }
            if (data->size() >= MiniLimit) {
                large.push_back(index);
                continue;
            }
            directory_[index].first = static_cast<quint32>(miniFat.size());
            const qsizetype sectors = (data->size() + MiniSector - 1) / MiniSector;
            for (qsizetype each = 0; each < sectors; ++each) {
                miniFat.push_back(each + 1 < sectors ? static_cast<quint32>(miniFat.size() + 1) : EndOfChain);
            }
            mini.append(*data);
            mini.resize(static_cast<qsizetype>(miniFat.size()) * MiniSector, '\0');
        }
        std::vector<quint32> fat;
        const auto place = [&fat](qsizetype bytes) {
            const qsizetype sectors = (bytes + Sector - 1) / Sector;
            const auto first = static_cast<quint32>(fat.size());
            for (qsizetype each = 0; each < sectors; ++each) {
                fat.push_back(each + 1 < sectors ? static_cast<quint32>(fat.size() + 1) : EndOfChain);
            }
            return sectors > 0 ? first : EndOfChain;
        };
        while (directory_.size() % (Sector / EntryBytes) != 0) {
            directory_.emplace_back(); // unused
        }
        const quint32 directoryAt = place(static_cast<qsizetype>(directory_.size()) * EntryBytes);
        const quint32 miniFatAt = place(static_cast<qsizetype>(miniFat.size()) * 4);
        directory_[0].first = place(mini.size());
        directory_[0].size = mini.size();
        for (const std::size_t index : large) {
            directory_[index].first = place(directory_[index].data->size());
        }
        // The table holds itself, and past 109 sectors the list of its sectors.
        const qsizetype data = static_cast<qsizetype>(fat.size());
        qsizetype fatSectors = 0;
        qsizetype difat = 0;
        for (qsizetype before = -1; before != fatSectors + difat;) {
            before = fatSectors + difat;
            fatSectors = (data + fatSectors + difat + Sector / 4 - 1) / (Sector / 4);
            difat = std::max<qsizetype>(0, fatSectors - HeaderDifat + Sector / 4 - 2) / (Sector / 4 - 1);
        }
        fat.insert(fat.end(), static_cast<std::size_t>(fatSectors), FatSector);
        fat.insert(fat.end(), static_cast<std::size_t>(difat), DifatSector);

        QByteArray file(static_cast<qsizetype>(fat.size() + 1) * Sector, '\0');
        const auto at = [&file](quint32 sector) { return file.data() + (static_cast<qsizetype>(sector) + 1) * Sector; };
        char* header = file.data();
        std::memcpy(header, Magic.data(), Magic.size());
        std::memcpy(header + 8, headerId.constData(), static_cast<std::size_t>(std::min<qsizetype>(16, headerId.size())));
        put<quint16>(header + 0x18, 0x3E);
        put<quint16>(header + 0x1A, 4);
        put<quint16>(header + 0x1C, 0xFFFE);
        put<quint16>(header + 0x1E, 12);
        put<quint16>(header + 0x20, 6);
        put<quint32>(header + 0x28, static_cast<quint32>(directory_.size() * EntryBytes / Sector));
        put<quint32>(header + 0x2C, static_cast<quint32>(fatSectors));
        put<quint32>(header + 0x30, directoryAt);
        put<quint32>(header + 0x38, MiniLimit);
        put<quint32>(header + 0x3C, miniFatAt);
        put<quint32>(header + 0x40, static_cast<quint32>((miniFat.size() * 4 + Sector - 1) / Sector));
        put<quint32>(header + 0x44, difat > 0 ? static_cast<quint32>(data + fatSectors) : EndOfChain);
        put<quint32>(header + 0x48, static_cast<quint32>(difat));
        for (qsizetype index = 0; index < HeaderDifat; ++index) {
            put<quint32>(header + 0x4C + 4 * index, index < fatSectors ? static_cast<quint32>(data + index) : FreeSector);
        }
        for (qsizetype list = 0, next = HeaderDifat; list < difat; ++list) {
            char* sector = at(static_cast<quint32>(data + fatSectors + list));
            for (qsizetype index = 0; index + 1 < Sector / 4; ++index, ++next) {
                put<quint32>(sector + 4 * index, next < fatSectors ? static_cast<quint32>(data + next) : FreeSector);
            }
            put<quint32>(sector + Sector - 4, list + 1 < difat ? static_cast<quint32>(data + fatSectors + list + 1) : EndOfChain);
        }
        char* table = at(static_cast<quint32>(data));
        for (qsizetype index = 0; index < fatSectors * Sector / 4; ++index) {
            put<quint32>(table + 4 * index, index < static_cast<qsizetype>(fat.size()) ? fat[static_cast<std::size_t>(index)] : FreeSector);
        }
        char* rows = at(directoryAt);
        for (std::size_t index = 0; index < directory_.size(); ++index) {
            directory_[index].store(rows + static_cast<qsizetype>(index) * EntryBytes);
        }
        if (!miniFat.empty()) {
            char* small = at(miniFatAt);
            std::memset(small, 0xFF, static_cast<std::size_t>((static_cast<qsizetype>(miniFat.size()) * 4 + Sector - 1) / Sector * Sector));
            for (std::size_t index = 0; index < miniFat.size(); ++index) {
                put<quint32>(small + 4 * index, miniFat[index]);
            }
            std::memcpy(at(directory_[0].first), mini.constData(), static_cast<std::size_t>(mini.size()));
        }
        for (const std::size_t index : large) {
            std::memcpy(at(directory_[index].first), directory_[index].data->constData(), static_cast<std::size_t>(directory_[index].data->size()));
        }
        return file;
    }

private:
    static constexpr qsizetype Sector = 4096;

    struct Row {
        const QString* name = nullptr;
        int type = 0; // 0: unused, 1: folder, 2: file, 5: the root
        bool red = false;
        quint32 left = NoEntry, right = NoEntry, child = NoEntry;
        const QByteArray* classId = nullptr;
        const QByteArray* data = nullptr;
        quint32 first = 0;
        qint64 size = 0;

        void store(char* at) const {
            put<quint32>(at + 0x44, left);
            put<quint32>(at + 0x48, right);
            put<quint32>(at + 0x4C, child);
            if (type == 0) {
                return;
            }
            const QString cut = name->left(31);
            for (qsizetype index = 0; index < cut.size(); ++index) {
                put<quint16>(at + 2 * index, cut[index].unicode());
            }
            put<quint16>(at + 0x40, static_cast<quint16>(2 * (cut.size() + 1)));
            at[0x42] = static_cast<char>(type);
            at[0x43] = red ? 0 : 1;
            if (classId && classId->size() == 16) {
                std::memcpy(at + 0x50, classId->constData(), 16);
            }
            put<quint32>(at + 0x74, first);
            put<qint64>(at + 0x78, size);
        }
    };

    static Row row(const CompoundFile::Entry& entry, int type) {
        Row result;
        result.name = &entry.name;
        result.type = type;
        result.classId = &entry.classId;
        result.data = type == 2 ? &entry.data : nullptr;
        result.size = type == 2 ? entry.data.size() : 0;
        return result;
    }

    void children(const CompoundFile::Entry& folder, std::size_t parent) {
        std::vector<const CompoundFile::Entry*> sorted;
        sorted.reserve(folder.children.size());
        for (const CompoundFile::Entry& each : folder.children) {
            sorted.push_back(&each);
        }
        std::sort(sorted.begin(), sorted.end(), [](const auto* a, const auto* b) { return before(a->name, b->name); });
        const std::size_t first = directory_.size();
        for (const CompoundFile::Entry* each : sorted) {
            directory_.push_back(row(*each, each->folder ? 1 : 2));
        }
        // A balanced tree; only its last, unfilled level is red.
        int full = 0;
        while ((std::size_t(2) << full) - 1 <= sorted.size()) {
            ++full;
        }
        const std::function<quint32(std::size_t, std::size_t, int)> middle = [&](std::size_t from, std::size_t to, int level) {
            if (from >= to) {
                return NoEntry;
            }
            const std::size_t at = from + (to - from) / 2;
            directory_[at].red = level >= full;
            directory_[at].left = middle(from, at, level + 1);
            directory_[at].right = middle(at + 1, to, level + 1);
            return static_cast<quint32>(at);
        };
        directory_[parent].child = middle(first, first + sorted.size(), 0);
        for (std::size_t index = 0; index < sorted.size(); ++index) {
            if (sorted[index]->folder) {
                children(*sorted[index], first + index);
            }
        }
    }

    std::vector<Row> directory_;
};

} // namespace

const CompoundFile::Entry* CompoundFile::Entry::find(const QString& child) const noexcept {
    const auto found = std::find_if(children.begin(), children.end(), [&child](const Entry& each) { return each.name == child; });
    return found == children.end() ? nullptr : &*found;
}

CompoundFile::Entry* CompoundFile::Entry::find(const QString& child) noexcept {
    return const_cast<Entry*>(static_cast<const Entry*>(this)->find(child));
}

std::optional<CompoundFile::Entry> CompoundFile::parse(const QByteArray& bytes) { return Parser(bytes).parse(); }
QByteArray CompoundFile::serialize(const Entry& root, const QByteArray& headerId) { return Writer().write(root, headerId); }
