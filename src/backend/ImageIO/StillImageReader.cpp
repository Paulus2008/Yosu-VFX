#include "StillImageReader.h"

#include "ExrFile.h"

#include <QFileInfo>
#include <QImageReader>

#include <algorithm>
#include <string>

namespace StillImageReader {
namespace {

bool isExr(const QString& path) {
    return QFileInfo(path).suffix().compare(QStringLiteral("exr"), Qt::CaseInsensitive) == 0;
}

std::string utf8(const QString& path) { return path.toUtf8().toStdString(); }

Picture readExr(const QString& path) {
    Picture picture;
    picture.format = QStringLiteral("EXR");
    const auto fail = [&picture](const QString& error) {
        picture.image = {};
        picture.error = error;
        return picture;
    };
    ExrInfo info;
    std::string error;
    if (!ExrFile::info(utf8(path), &info, &error)) {
        return fail(QString::fromStdString(error));
    }
    const ExrWindow raster = info.raster();
    picture.image = QImage(raster.width, raster.height, QImage::Format_RGBA32FPx4);
    if (picture.image.isNull()) {
        return fail(QStringLiteral("Not enough memory for a %1 x %2 EXR picture.").arg(raster.width).arg(raster.height));
    }
    const ExrLayer& layer = *info.find({});
    auto* pixels = reinterpret_cast<float*>(picture.image.bits());
    const auto width = static_cast<std::size_t>(raster.width);
    if (!ExrFile::read(utf8(path), info, layer, pixels, width * 4, &error)) {
        return fail(QString::fromStdString(error));
    }
    picture.display = QRect(info.display.x - raster.x, info.display.y - raster.y, info.display.width, info.display.height);
    if (!layer.isData) {
        ExrFile::toStraight(pixels, width * static_cast<std::size_t>(raster.height));
    }
    return picture;
}

} // namespace

QStringList extensions() {
    QStringList result;
    for (const QByteArray& format : QImageReader::supportedImageFormats()) {
        result.append(QString::fromLatin1(format).toLower());
    }
    if (ExrFile::available()) {
        result.append(QStringLiteral("exr"));
    }
    result.removeDuplicates();
    result.sort();
    return result;
}

bool handles(const QString& path) {
    static const QStringList known = extensions();
    return known.contains(QFileInfo(path).suffix().toLower());
}

Picture read(const QString& path) {
    if (isExr(path)) {
        return readExr(path);
    }
    Picture picture;
    QImageReader reader(path);
    reader.setAutoTransform(true);
    picture.image = reader.read();
    picture.format = QString::fromLatin1(reader.format()).toUpper();
    if (picture.image.isNull()) {
        picture.error = reader.errorString();
    }
    return picture;
}

bool isTransparent(const QImage& image) {
    if (!image.hasAlphaChannel()) {
        return false;
    }
    if (image.format() == QImage::Format_RGBA32FPx4) {
        for (int y = 0; y < image.height(); ++y) {
            const auto* line = reinterpret_cast<const float*>(image.constScanLine(y));
            for (int x = 0; x < image.width(); ++x) {
                if (line[x * 4 + 3] < 1.0F) {
                    return true;
                }
            }
        }
        return false;
    }
    const QImage alpha = image.convertToFormat(QImage::Format_Alpha8);
    for (int y = 0; y < alpha.height(); ++y) {
        const uchar* line = alpha.constScanLine(y);
        if (std::any_of(line, line + alpha.width(), [](uchar value) { return value < 255; })) {
            return true;
        }
    }
    return false;
}

QSize probe(const QString& path, QString* format) {
    if (isExr(path)) {
        if (format) *format = QStringLiteral("EXR");
        ExrInfo info;
        return ExrFile::info(utf8(path), &info, nullptr) ? QSize(info.raster().width, info.raster().height) : QSize();
    }
    QImageReader reader(path);
    reader.setAutoTransform(true);
    if (format && !reader.format().isEmpty()) {
        *format = QString::fromLatin1(reader.format()).toUpper();
    }
    return reader.size();
}

} // namespace StillImageReader
