#include "ImageSequence.h"

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

#include <algorithm>

// A file name around its number.
struct ImageSequence::Parts {
    QString before;
    QString after;
    int digits = 0;
    bool tiles = false;
    bool pattern = false; // else one file of it
};

std::optional<ImageSequence::Parts> ImageSequence::split(const QString& path) {
    static const QRegularExpression pattern(QStringLiteral("%(?:0(\\d+))?d|(#+)|<UDIM>"),
                                            QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression number(QStringLiteral("(\\d+)(?=\\.[^.]+$)"));
    const qsizetype name = path.lastIndexOf(QLatin1Char('/')) + 1; // no numbers of folders
    if (const QRegularExpressionMatch match = pattern.match(path, name); match.hasMatch()) {
        Parts parts;
        parts.before = path.left(match.capturedStart());
        parts.after = path.mid(match.capturedEnd());
        parts.tiles = match.captured(0).startsWith(QLatin1Char('<'));
        parts.digits = parts.tiles ? 4 : match.hasCaptured(2) ? static_cast<int>(match.capturedLength(2))
                                                              : std::max(1, match.captured(1).toInt());
        parts.pattern = true;
        return parts;
    }
    if (const QRegularExpressionMatch match = number.match(path, name); match.hasMatch() && match.capturedLength() <= 9) {
        return Parts{path.left(match.capturedStart()), path.mid(match.capturedEnd()),
                     static_cast<int>(match.capturedLength()), false, false};
    }
    return std::nullopt;
}

ImageSequence ImageSequence::of(const Parts& parts) {
    ImageSequence result;
    result.before_ = parts.before;
    result.after_ = parts.after;
    result.digits_ = parts.digits;
    result.tiles_ = parts.tiles;
    return result;
}

bool ImageSequence::handles(const QString& path) {
    static const QStringList suffixes{QStringLiteral("exr"), QStringLiteral("dpx"), QStringLiteral("tif"),
                                      QStringLiteral("tiff"), QStringLiteral("png"), QStringLiteral("jpg"),
                                      QStringLiteral("jpeg"), QStringLiteral("tga"), QStringLiteral("bmp")};
    return suffixes.contains(QFileInfo(path).suffix().toLower());
}

ImageSequence ImageSequence::single(const QString& path) {
    ImageSequence result;
    result.before_ = path;
    result.numbers_ = {0};
    return result;
}

ImageSequence ImageSequence::toWrite(const QString& path) {
    if (const std::optional<Parts> parts = split(path); parts && (parts->pattern || parts->digits >= 3)) {
        return of(*parts);
    }
    const qsizetype dot = path.lastIndexOf(QLatin1Char('.'));
    const qsizetype end = dot > path.lastIndexOf(QLatin1Char('/')) ? dot : path.size();
    return of({path.left(end) + QLatin1Char('.'), path.mid(end), 4, false, true});
}

bool ImageSequence::isPattern(const QString& path) {
    const std::optional<Parts> parts = split(path);
    return parts && parts->pattern;
}

bool ImageSequence::isOnDisk(const QString& address) {
    const QString path = MediaAddress::parse(address).path;
    return isPattern(path) ? !find(path).isEmpty() : QFileInfo::exists(path);
}

ImageSequence ImageSequence::find(const QString& path) {
    const std::optional<Parts> parts = split(QDir::fromNativeSeparators(path));
    if (!parts) {
        return {};
    }
    ImageSequence result = of(*parts);
    const qsizetype slash = parts->before.lastIndexOf(QLatin1Char('/'));
    const QString prefix = parts->before.mid(slash + 1);
    QDirIterator files(slash < 0 ? QStringLiteral(".") : parts->before.left(slash + 1), QDir::Files);
    while (files.hasNext()) {
        files.next();
        const QString name = files.fileName();
        if (!name.startsWith(prefix, Qt::CaseInsensitive) || !name.endsWith(parts->after, Qt::CaseInsensitive)) {
            continue;
        }
        const qsizetype length = name.size() - prefix.size() - parts->after.size();
        // %04d is at least four digits wide, and wider only without zeros.
        if (length < parts->digits || length > 9 || (length > parts->digits && name.at(prefix.size()) == QLatin1Char('0'))) {
            continue;
        }
        const QStringView digits = QStringView(name).mid(prefix.size(), length);
        if (std::all_of(digits.begin(), digits.end(), [](QChar c) { return c >= QLatin1Char('0') && c <= QLatin1Char('9'); })) {
            result.numbers_.push_back(digits.toInt());
        }
    }
    if (!parts->pattern && result.numbers_.size() < 2) {
        return {}; // a single picture whose name ends in a number
    }
    std::sort(result.numbers_.begin(), result.numbers_.end());
    return result;
}

QStringList ImageSequence::grouped(const QStringList& paths) {
    QStringList result;
    QSet<QString> covered;
    for (const QString& path : paths) {
        if (covered.contains(QDir::fromNativeSeparators(path))) {
            continue;
        }
        const ImageSequence sequence = handles(path) ? find(path) : ImageSequence();
        // Two files side by side are chosen as such more often than meant as
        // a shot; the pattern itself always counts.
        if (sequence.isEmpty() || (!isPattern(path) && sequence.numbers_.size() < 3)) {
            result.append(path);
            continue;
        }
        for (const int number : sequence.numbers_) {
            covered.insert(sequence.fileOf(number));
        }
        result.append(sequence.pattern());
    }
    result.removeDuplicates();
    return result;
}

QString ImageSequence::pattern() const {
    return digits_ == 0 ? before_ : before_ + (tiles_ ? QStringLiteral("<UDIM>") : QLatin1String("%0") + QString::number(digits_) + QLatin1Char('d')) + after_;
}

QString ImageSequence::fileOf(int number) const {
    return digits_ == 0 ? before_ : before_ + QStringLiteral("%1").arg(number, digits_, 10, QLatin1Char('0')) + after_;
}

bool ImageSequence::contains(int number) const {
    return std::binary_search(numbers_.begin(), numbers_.end(), number);
}

int ImageSequence::held(int number) const {
    const auto after = std::upper_bound(numbers_.begin(), numbers_.end(), number);
    return after == numbers_.begin() ? first() : *(after - 1);
}
