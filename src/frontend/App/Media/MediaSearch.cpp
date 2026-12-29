#include "MediaSearch.h"

#include "backend/ImageIO/ImageSequence.h"
#include "backend/ImageIO/MediaAddress.h"
#include "backend/Viewer/Decode/VideoProbe.h"

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>

#include <algorithm>

namespace {

struct Candidate {
    QString path;
    qint64 bytes = 0;
    int folders = 0; // named like the old ones, counted from the file up
    bool named = false;
};

QString fileKey(const QString& path) { return path.mid(path.lastIndexOf(QLatin1Char('/')) + 1).toLower(); }

int foldersAlike(const QString& a, const QString& b) {
    const QStringList left = a.split(QLatin1Char('/'));
    const QStringList right = b.split(QLatin1Char('/'));
    int count = 0;
    for (qsizetype i = left.size() - 2, j = right.size() - 2; i >= 0 && j >= 0 && left[i].compare(right[j], Qt::CaseInsensitive) == 0; --i, --j) {
        ++count;
    }
    return count;
}

enum class Match { Same, Unknown, Other };

// Only what cannot be told by the size costs a look into the file.
Match compare(const MissingMedia& missing, const Candidate& candidate) {
    const MediaIdentity& wanted = missing.identity;
    if (ImageSequence::isPattern(candidate.path)) {
        return Match::Unknown; // frames may have been added
    }
    if (wanted.bytes > 0 && wanted.bytes == candidate.bytes && candidate.named) {
        return Match::Same;
    }
    if (missing.type != QStringLiteral("video") || (wanted.frames == 0 && wanted.timecode.isEmpty())) {
        return wanted.bytes == 0 ? Match::Unknown : wanted.bytes == candidate.bytes ? Match::Same : Match::Other;
    }
    VideoMetadata found;
    if (!VideoProbe::read(candidate.path, &found)) {
        return Match::Other;
    }
    return found.frameCount == wanted.frames && found.startTimecode == wanted.timecode && (wanted.reel.isEmpty() || found.reel == wanted.reel)
               ? Match::Same
               : Match::Other;
}

// The new address: the options of the old one stay.
QString moved(const QString& address, const QString& path) {
    MediaAddress changed = MediaAddress::parse(address);
    changed.path = path;
    return changed.toString();
}

} // namespace

namespace MediaSearch {

Found inFolder(const std::vector<MissingMedia>& missing, const QString& folder, const std::atomic<bool>& cancelled,
                                         std::atomic<int>* files) {
    // Each file of the folder is looked up once, however many are missing.
    QMultiHash<QString, int> byName;
    QMultiHash<qint64, int> bySize;
    bool sequences = false;
    std::vector<QString> paths;
    for (int index = 0; index < static_cast<int>(missing.size()); ++index) {
        const MissingMedia& each = missing[static_cast<std::size_t>(index)];
        paths.push_back(MediaAddress::parse(each.path).path);
        byName.insert(fileKey(paths.back()), index);
        sequences = sequences || ImageSequence::isPattern(paths.back());
        if (each.identity.bytes > 0) {
            bySize.insert(each.identity.bytes, index);
        }
    }
    std::vector<std::vector<Candidate>> candidates(missing.size());
    Found result;
    QString lastPattern; // the files of a sequence follow each other
    QDirIterator walk(folder, QDir::Files, QDirIterator::Subdirectories);
    while (walk.hasNext() && !cancelled) {
        const QFileInfo file = walk.nextFileInfo();
        ++result.files;
        if (files) {
            files->store(result.files, std::memory_order_relaxed);
        }
        const QString path = file.filePath();
        const auto add = [&](const QString& place, int index, bool named) {
            candidates[static_cast<std::size_t>(index)].push_back(
                {place, file.size(), foldersAlike(paths[static_cast<std::size_t>(index)], place), named});
        };
        for (auto found = byName.constFind(fileKey(path)), end = byName.cend(); found != end && found.key() == fileKey(path); ++found) {
            add(path, *found, true);
        }
        if (!bySize.isEmpty()) {
            const QString suffix = file.suffix();
            for (auto found = bySize.constFind(file.size()); found != bySize.cend() && found.key() == file.size(); ++found) {
                const QString& wanted = paths[static_cast<std::size_t>(*found)];
                if (fileKey(wanted) != fileKey(path) && wanted.endsWith(QLatin1Char('.') + suffix, Qt::CaseInsensitive)) {
                    add(path, *found, false);
                }
            }
        }
        if (sequences && ImageSequence::handles(path)) {
            const QString pattern = ImageSequence::toWrite(path).pattern();
            if (pattern != lastPattern) {
                lastPattern = pattern;
                for (auto found = byName.constFind(fileKey(pattern)); found != byName.cend() && found.key() == fileKey(pattern); ++found) {
                    add(pattern, *found, true);
                }
            }
        }
    }
    for (std::size_t index = 0; index < missing.size() && !cancelled; ++index) {
        std::vector<Candidate>& of = candidates[index];
        std::sort(of.begin(), of.end(), [](const Candidate& a, const Candidate& b) {
            return a.named != b.named ? a.named : a.folders != b.folders ? a.folders > b.folders : a.path < b.path;
        });
        const Candidate* best = nullptr;
        bool other = false;
        for (const Candidate& each : of) {
            const Match match = compare(missing[index], each);
            other = other || (match == Match::Other && each.named);
            if (match == Match::Same) {
                best = &each;
                break;
            }
            if (match == Match::Unknown && each.named && !best) {
                best = &each;
            }
        }
        if (best) {
            result.names.insert(missing[index].path, moved(missing[index].path, best->path));
        } else if (other) {
            result.different.append(missing[index].path);
        }
    }
    return result;
}

Found movedAlike(const std::vector<MissingMedia>& missing, const QString& from, const QString& to,
                                           const std::atomic<bool>& cancelled) {
    const QString before = MediaAddress::parse(from).path;
    const QString now = MediaAddress::parse(to).path;
    // "D:/show/day1/a.mov" -> "E:/raid/show/day1/a.mov": what is equal at the
    // end stays, "D:/" becomes "E:/raid/".
    qsizetype same = 0;
    if (fileKey(before) == fileKey(now)) {
        const qsizetype most = std::min(before.size(), now.size());
        qsizetype slash = 0;
        while (same < most && before[before.size() - 1 - same].toLower() == now[now.size() - 1 - same].toLower()) {
            ++same;
            slash = before[before.size() - same] == QLatin1Char('/') ? same : slash;
        }
        same = slash;
    }
    const QString oldRoot = before.left(before.size() - same);
    const QString newRoot = now.left(now.size() - same);
    Found result;
    result.names.insert(from, moved(from, now));
    for (const MissingMedia& each : missing) {
        if (cancelled) {
            break;
        }
        const QString path = MediaAddress::parse(each.path).path;
        if (each.path == from || same == 0 || !path.startsWith(oldRoot, Qt::CaseInsensitive)) {
            continue;
        }
        const QString place = newRoot + path.mid(oldRoot.size());
        if (!ImageSequence::isOnDisk(place)) {
            continue;
        }
        if (compare(each, {place, QFileInfo(place).size(), 0, true}) == Match::Other) {
            result.different.append(each.path);
        } else {
            result.names.insert(each.path, moved(each.path, place));
        }
    }
    return result;
}

} // namespace MediaSearch
