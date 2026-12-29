#pragma once

#include <QSize>
#include <QString>

struct AVDictionary;

// Where the proxy of a media file lies and how it names itself.
//
// A proxy is an intra-only copy at half resolution with the same frames at
// the same times: `<folder>/.proxies/<file name>.mov` beside the original.
// It carries the size of its original as metadata, so the decoder can mark
// its pictures (VideoFrameDescriptor::storedScale) and everything after it
// keeps the coordinates of the original.
namespace ProxyFile {

// Width and height of a proxy: 1 / Scale of the original.
constexpr int Scale = 2;
constexpr char SourceSizeKey[] = "yosu_proxy_source";

QString pathFor(const QString& original);
// The proxy exists and is not older than its original.
bool isCurrent(const QString& original);
QSize sizeFor(const QSize& original);

// Size of the original, empty for a file that is no proxy.
QSize sourceSize(const AVDictionary* metadata);
QString sourceSizeText(const QSize& original);

} // namespace ProxyFile
