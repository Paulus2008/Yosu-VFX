#include "ProxyFile.h"

extern "C" {
#include <libavutil/dict.h>
}

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QStringList>

namespace ProxyFile {

QString pathFor(const QString& original) {
    const QFileInfo info(original);
    return info.absoluteDir().filePath(QStringLiteral(".proxies/%1.mov").arg(info.fileName()));
}

bool isCurrent(const QString& original) {
    const QFileInfo proxy(pathFor(original));
    return proxy.isFile() && proxy.size() > 0 && proxy.lastModified() >= QFileInfo(original).lastModified();
}

QSize sizeFor(const QSize& original) {
    // Even sizes: the chroma of 4:2:2 covers two pixels.
    const auto half = [](int length) { return ((length + Scale - 1) / Scale + 1) & ~1; };
    return {half(original.width()), half(original.height())};
}

QSize sourceSize(const AVDictionary* metadata) {
    const AVDictionaryEntry* entry = av_dict_get(metadata, SourceSizeKey, nullptr, 0);
    const QStringList parts = entry ? QString::fromLatin1(entry->value).split(QLatin1Char('x')) : QStringList();
    return parts.size() == 2 ? QSize(parts[0].toInt(), parts[1].toInt()) : QSize();
}

QString sourceSizeText(const QSize& original) {
    return QStringLiteral("%1x%2").arg(original.width()).arg(original.height());
}

} // namespace ProxyFile
