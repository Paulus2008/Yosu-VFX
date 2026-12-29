#include "CodedClip.h"

#include "backend/Export/Encode/FFmpegVideoEncoder.h"
#include "backend/ImageRendering/CpuVideoFrameRenderer.h"

#include <QColor>
#include <QImage>
#include <QPainter>

#include <cstdio>

namespace fxtest {

bool writeCodedClip(const QString& path, ExportCodec codec, const QSize& size, int frames, int bitDepth) {
    FFmpegVideoEncoder encoder;
    ExportFormat format;
    format.codec = codec;
    format.resolution = size;
    format.bitDepth = bitDepth;
    QString error;
    bool written = encoder.open(path, format, FrameRate(24, 1), false, &error);
    for (int index = 0; written && index < frames; ++index) {
        QImage image(size, QImage::Format_RGB32);
        const int left = 30 + index / 10 * 20;
        const int right = 30 + index % 10 * 20;
        image.fill(QColor(left, left, left));
        QPainter(&image).fillRect(size.width() / 2, 0, size.width() / 2, size.height(), QColor(right, right, right));
        written = encoder.encodeVideoFrame(image, index, &error);
    }
    written = written && encoder.finish(&error);
    if (!written) {
        std::fprintf(stderr, "coded clip: %s\n", qPrintable(error));
    }
    return written;
}

int codedIndex(const VideoFrameDescriptor& frame) {
    const QImage image = CpuVideoFrameRenderer::renderVideoFrame(frame);
    if (image.isNull()) {
        return -1;
    }
    const auto digit = [&](int x) {
        return qRound((image.pixelColor(x, image.height() / 2).green() - 30) / 20.0);
    };
    return digit(image.width() / 4) * 10 + digit(image.width() * 3 / 4);
}

qint64 codedTimeUs(int frame) {
    return FrameRate(24, 1).timeOfFrame(frame).toMicroseconds();
}

} // namespace fxtest
