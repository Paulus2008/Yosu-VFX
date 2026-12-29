#include "CubeLut.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QSaveFile>
#include <QtEndian>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <string_view>
#include <vector>

namespace {

QString tr(const char* text) { return QCoreApplication::translate("CubeLut", text); }

constexpr qint64 MaximumFileBytes = 256LL * 1024 * 1024;

int columnsOf(int points) { return std::max(1, static_cast<int>(std::ceil(std::sqrt(static_cast<double>(points))))); }

QSize tableSize(int points) {
    const int columns = columnsOf(points);
    return {columns * points, (points + columns - 1) / columns * points};
}

// Pixel of the table for entry `index` of a 3D file (red runs fastest).
QPoint placeOf(int index, int points, int columns) {
    const int red = index % points;
    const int green = index / points % points;
    const int blue = index / (points * points);
    return {blue % columns * points + red, blue / columns * points + green};
}

void put(QImage* table, const QPoint& at, const CubeLut::Rgb& value) {
    auto* pixel = reinterpret_cast<float*>(table->scanLine(at.y())) + at.x() * 4;
    std::copy(value.begin(), value.end(), pixel);
    pixel[3] = 1.0F;
}

CubeLut::Rgb pixelOf(const QImage& table, const QPoint& at) {
    const auto* pixel = reinterpret_cast<const float*>(table.constScanLine(at.y())) + at.x() * 4;
    return {pixel[0], pixel[1], pixel[2]};
}

// The words of a line.
std::vector<std::string_view> wordsOf(std::string_view line) {
    std::vector<std::string_view> words;
    std::size_t at = 0;
    const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    while (at < line.size()) {
        while (at < line.size() && blank(line[at])) {
            ++at;
        }
        const std::size_t start = at;
        while (at < line.size() && !blank(line[at])) {
            ++at;
        }
        if (at > start) {
            words.push_back(line.substr(start, at - start));
        }
    }
    return words;
}

bool readNumber(std::string_view word, float* value) {
    if (!word.empty() && word.front() == '+') {
        word.remove_prefix(1);
    }
    const auto result = std::from_chars(word.data(), word.data() + word.size(), *value);
    return result.ec == std::errc() && result.ptr == word.data() + word.size() && std::isfinite(*value);
}

bool readRgb(const std::vector<std::string_view>& words, std::size_t first, CubeLut::Rgb* rgb) {
    return words.size() == first + 3 && readNumber(words[first], &(*rgb)[0]) && readNumber(words[first + 1], &(*rgb)[1]) &&
           readNumber(words[first + 2], &(*rgb)[2]);
}

} // namespace

CubeLut::Handle CubeLut::finished(CubeLut lut) {
    // The rows of an RGBA32F picture have no padding.
    const QByteArray numbers = QByteArray::fromRawData(reinterpret_cast<const char*>(lut.table_->constBits()), lut.table_->sizeInBytes());
    // Without the fourth float of every pixel, which says nothing.
    QByteArray rgb;
    rgb.resize(numbers.size() / 4 * 3);
    for (qsizetype pixel = 0; pixel < numbers.size() / 16; ++pixel) {
        std::memcpy(rgb.data() + pixel * 12, numbers.constData() + pixel * 16, 12);
    }
    lut.identity_ = QStringLiteral("cube:%1x%2:%3").arg(lut.table_->width()).arg(lut.table_->height())
                        .arg(QString::fromLatin1(QCryptographicHash::hash(rgb, QCryptographicHash::Sha256).left(16).toHex()));
    lut.packed_ = QString::fromLatin1(qCompress(rgb).toBase64());
    return std::make_shared<const CubeLut>(std::move(lut));
}

CubeLut::Handle CubeLut::parse(const QByteArray& text, const QString& name, QString* error) {
    const auto fail = [error](const QString& reason) {
        if (error) {
            *error = reason;
        }
        return Handle();
    };
    CubeLut lut;
    lut.name_ = name;
    int cube = 0;
    int curve = 0;
    std::vector<Rgb> entries;
    std::string_view rest(text.constData(), static_cast<std::size_t>(text.size()));
    if (rest.substr(0, 3) == "\xEF\xBB\xBF") {
        rest.remove_prefix(3);
    }
    for (int number = 1; !rest.empty(); ++number) {
        const std::size_t end = rest.find('\n');
        const std::string_view line = rest.substr(0, end);
        rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
        const std::vector<std::string_view> words = wordsOf(line);
        if (words.empty()) {
            continue;
        }
        const std::string_view first = words.front();
        const auto bad = [&] { return fail(tr("Line %1 cannot be read.").arg(number)); };
        const auto readSize = [&](int smallest, int largest, int* size) {
            const auto result = words.size() == 2 ? std::from_chars(words[1].data(), words[1].data() + words[1].size(), *size)
                                                  : std::from_chars_result{nullptr, std::errc::invalid_argument};
            return result.ec == std::errc() && *size >= smallest && *size <= largest;
        };
        if (first.front() == '#') {
            if (lut.comment_.isEmpty() && line.size() > 1) {
                const std::size_t start = line.find('#') + 1;
                lut.comment_ = QString::fromUtf8(line.data() + start, static_cast<qsizetype>(line.size() - start)).trimmed();
            }
        } else if (first == "TITLE") {
            const QString title = QString::fromUtf8(line.data(), static_cast<qsizetype>(line.size())).section(QLatin1Char('"'), 1, 1);
            lut.name_ = title.trimmed().isEmpty() ? lut.name_ : title.trimmed();
        } else if (first == "LUT_3D_SIZE") {
            if (cube + curve > 0 || !readSize(2, 256, &cube)) {
                return bad();
            }
            if (cube > MaximumPoints) {
                return fail(tr("The table has %1 points per axis; up to %2 are supported.").arg(cube).arg(MaximumPoints));
            }
            entries.reserve(static_cast<std::size_t>(cube) * static_cast<std::size_t>(cube) * static_cast<std::size_t>(cube));
        } else if (first == "LUT_1D_SIZE") {
            if (cube + curve > 0 || !readSize(2, 65536, &curve)) {
                return bad();
            }
        } else if (first == "DOMAIN_MIN") {
            if (!readRgb(words, 1, &lut.low_)) {
                return bad();
            }
        } else if (first == "DOMAIN_MAX") {
            if (!readRgb(words, 1, &lut.high_)) {
                return bad();
            }
        } else if (first == "LUT_3D_INPUT_RANGE" || first == "LUT_1D_INPUT_RANGE") {
            float low = 0.0F;
            float high = 1.0F;
            if (words.size() != 3 || !readNumber(words[1], &low) || !readNumber(words[2], &high)) {
                return bad();
            }
            lut.low_ = {low, low, low};
            lut.high_ = {high, high, high};
        } else {
            Rgb value{};
            if (!readRgb(words, 0, &value)) {
                return bad();
            }
            entries.push_back(value);
        }
    }
    const std::size_t expected = cube > 0 ? static_cast<std::size_t>(cube) * static_cast<std::size_t>(cube) * static_cast<std::size_t>(cube)
                                          : static_cast<std::size_t>(curve);
    if (expected == 0) {
        return fail(tr("The size of the table is missing (LUT_3D_SIZE or LUT_1D_SIZE)."));
    }
    if (entries.size() != expected) {
        return fail(tr("The table has %1 entries instead of %2.").arg(entries.size()).arg(expected));
    }
    for (std::size_t channel = 0; channel < 3; ++channel) {
        if (!(lut.high_[channel] > lut.low_[channel])) {
            return fail(tr("The highest value of the table is not above the lowest."));
        }
    }
    QImage table;
    if (cube > 0) {
        lut.points_ = cube;
        lut.columns_ = columnsOf(cube);
        table = QImage(tableSize(cube), QImage::Format_RGBA32FPx4);
        table.fill(Qt::transparent);
        for (int index = 0; index < static_cast<int>(entries.size()); ++index) {
            put(&table, placeOf(index, cube, lut.columns_), entries[static_cast<std::size_t>(index)]);
        }
    } else {
        const int size = std::min(curve, MaximumCurvePoints);
        table = QImage(size, 1, QImage::Format_RGBA32FPx4);
        for (int index = 0; index < size; ++index) {
            const double at = static_cast<double>(index) * (curve - 1) / (size - 1);
            const auto left = std::min(static_cast<std::size_t>(at), entries.size() - 2);
            const auto share = static_cast<float>(at - static_cast<double>(left));
            Rgb value{};
            for (std::size_t c = 0; c < 3; ++c) {
                value[c] = entries[left][c] + (entries[left + 1][c] - entries[left][c]) * share;
            }
            put(&table, {index, 0}, value);
        }
    }
    lut.table_ = std::make_shared<const QImage>(std::move(table));
    return finished(std::move(lut));
}

CubeLut::Handle CubeLut::load(const QString& path, QString* error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > MaximumFileBytes) {
        if (error) {
            *error = file.isOpen() ? tr("The file is too large for a table.") : file.errorString();
        }
        return {};
    }
    return parse(file.readAll(), QFileInfo(path).completeBaseName(), error);
}

QImage CubeLut::lattice(int points) {
    QImage picture(tableSize(points), QImage::Format_RGBA32FPx4);
    picture.fill(Qt::transparent);
    const auto step = 1.0F / static_cast<float>(points - 1);
    for (int index = 0; index < points * points * points; ++index) {
        put(&picture, placeOf(index, points, columnsOf(points)),
            {static_cast<float>(index % points) * step, static_cast<float>(index / points % points) * step,
             static_cast<float>(index / (points * points)) * step});
    }
    return picture;
}

CubeLut::Handle CubeLut::fromLattice(const QString& name, int points, const QImage& lattice, const QString& comment) {
    if (points < 2 || points > MaximumPoints || lattice.size() != tableSize(points)) {
        return {};
    }
    CubeLut lut;
    lut.name_ = name;
    lut.comment_ = comment;
    lut.points_ = points;
    lut.columns_ = columnsOf(points);
    lut.table_ = std::make_shared<const QImage>(lattice.convertToFormat(QImage::Format_RGBA32FPx4));
    return finished(std::move(lut));
}

CubeLut::Rgb CubeLut::entry(int index) const {
    return pixelOf(*table_, isCurves() ? QPoint(index, 0) : placeOf(index, points_, columns_));
}

QByteArray CubeLut::toText() const {
    QByteArray text;
    const int count = isCurves() ? size() : points_ * points_ * points_;
    text.reserve(count * 30 + 256);
    const auto rgb = [&text](const Rgb& value) {
        for (std::size_t c = 0; c < 3; ++c) {
            text += (c > 0 ? " " : "") + QByteArray::number(static_cast<double>(value[c]), 'f', 7);
        }
        text += '\n';
    };
    const auto oneLine = [](QString words) { return words.replace(QLatin1Char('"'), QLatin1Char('\'')).simplified().toUtf8(); };
    text += "TITLE \"" + oneLine(name_) + "\"\n";
    if (!comment_.isEmpty()) {
        text += "# " + oneLine(comment_) + '\n';
    }
    text += (isCurves() ? "LUT_1D_SIZE " : "LUT_3D_SIZE ") + QByteArray::number(size()) + '\n';
    text += "DOMAIN_MIN ";
    rgb(low_);
    text += "DOMAIN_MAX ";
    rgb(high_);
    for (int index = 0; index < count; ++index) {
        rgb(entry(index));
    }
    return text;
}

bool CubeLut::save(const QString& path, QString* error) const {
    QSaveFile file(path);
    const QByteArray text = toText();
    if (!file.open(QIODevice::WriteOnly) || file.write(text) != text.size() || !file.commit()) {
        if (error) {
            *error = file.errorString();
        }
        return false;
    }
    return true;
}

QJsonObject CubeLut::toJson() const {
    const auto rgb = [](const Rgb& value) { return QJsonArray{value[0], value[1], value[2]}; };
    return {{QStringLiteral("name"), name_}, {QStringLiteral("comment"), comment_}, {QStringLiteral("points"), points_},
            {QStringLiteral("size"), size()}, {QStringLiteral("low"), rgb(low_)}, {QStringLiteral("high"), rgb(high_)},
            {QStringLiteral("numbers"), packed_}};
}

CubeLut::Handle CubeLut::fromJson(const QJsonObject& object) {
    CubeLut lut;
    lut.name_ = object.value(QStringLiteral("name")).toString();
    lut.comment_ = object.value(QStringLiteral("comment")).toString();
    lut.points_ = object.value(QStringLiteral("points")).toInt();
    const int length = object.value(QStringLiteral("size")).toInt();
    if (lut.points_ == 1 || lut.points_ < 0 || lut.points_ > MaximumPoints ||
        (lut.points_ == 0 && (length < 2 || length > MaximumCurvePoints))) {
        return {};
    }
    const QSize size = lut.points_ > 0 ? tableSize(lut.points_) : QSize(length, 1);
    const qsizetype pixels = static_cast<qsizetype>(size.width()) * size.height();
    const QByteArray packed = QByteArray::fromBase64(object.value(QStringLiteral("numbers")).toString().toLatin1());
    // The first four bytes say how large it gets: a damaged one asks for nothing.
    if (packed.size() < 4 || qFromBigEndian<quint32>(packed.constData()) != static_cast<quint32>(pixels * 12)) {
        return {};
    }
    const QByteArray numbers = qUncompress(packed);
    if (numbers.size() != pixels * 12) {
        return {};
    }
    for (int c = 0; c < 3; ++c) {
        const auto channel = static_cast<std::size_t>(c);
        lut.low_[channel] = static_cast<float>(object.value(QStringLiteral("low")).toArray().at(c).toDouble(0.0));
        lut.high_[channel] = static_cast<float>(object.value(QStringLiteral("high")).toArray().at(c).toDouble(1.0));
        if (!(lut.high_[channel] > lut.low_[channel])) {
            return {};
        }
    }
    QImage table(size, QImage::Format_RGBA32FPx4);
    auto* out = reinterpret_cast<float*>(table.bits());
    for (qsizetype pixel = 0; pixel < pixels; ++pixel) {
        std::memcpy(out + pixel * 4, numbers.constData() + pixel * 12, 12);
        for (int c = 0; c < 3; ++c) {
            float& value = out[pixel * 4 + c];
            value = std::isfinite(value) ? value : 0.0F;
        }
        out[pixel * 4 + 3] = 1.0F;
    }
    lut.columns_ = lut.points_ > 0 ? columnsOf(lut.points_) : 1;
    lut.table_ = std::make_shared<const QImage>(std::move(table));
    return finished(std::move(lut));
}
