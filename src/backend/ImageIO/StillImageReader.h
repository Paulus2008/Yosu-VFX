#pragma once

#include <QImage>
#include <QSize>
#include <QString>
#include <QStringList>

// Still pictures for the media bin: every format of QImageReader plus
// OpenEXR (ExrFile). The single entry point for the file dialog filter, the
// import and the project reload, so a picture that the dialog offers also
// loads.
//
// Paths are QString end to end (as the Explorer dialog returns them, any
// Unicode file name); EXR receives them as UTF-8, which OpenEXR converts
// to the wide Windows API itself.
//
// EXR: the beauty layer (R, G, B, A) as Format_RGBA32FPx4, scene-linear and
// unclamped (HDR values survive). EXR stores premultiplied alpha; the
// picture is returned straight like every other QImage of the pipeline.
namespace StillImageReader {

struct Picture {
    QImage image;   // null on failure
    QRect display;  // the format within an EXR with overscan; empty = all of it
    QString format; // "PNG", "EXR" ... (upper case)
    QString error;
    bool ok() const noexcept { return !image.isNull(); }
};

// File extensions without the dot, lower case, sorted, each once.
QStringList extensions();
// The suffix is one of extensions() (case-insensitive).
bool handles(const QString& path);

Picture read(const QString& path);

// Any pixel lets something through. Looks at all of them until one does.
bool isTransparent(const QImage& image);

// Size and format without decoding the pixels where the format allows it
// (EXR reads the header only). Invalid size if the file is unreadable.
QSize probe(const QString& path, QString* format = nullptr);

} // namespace StillImageReader
