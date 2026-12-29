#include "ChannelView.h"

#include <algorithm>

QImage renderChannelView(const QImage& image, const ChannelView& view) {
    if (image.isNull() || view.isDefault()) {
        return image;
    }
    // Straight alpha, 8 bit per channel is enough for display.
    const QImage source = image.convertToFormat(QImage::Format_RGBA8888);
    QImage output(source.size(), QImage::Format_RGB32);
    const int cell = std::max(1, ChannelView::CheckerCellPixels);
    for (int y = 0; y < source.height(); ++y) {
        const uchar* in = source.constScanLine(y);
        auto* out = reinterpret_cast<QRgb*>(output.scanLine(y));
        for (int x = 0; x < source.width(); ++x) {
            const uchar* pixel = in + x * 4;
            int red = pixel[0];
            int green = pixel[1];
            int blue = pixel[2];
            const int alpha = pixel[3];
            switch (view.channel) {
            case ViewerChannel::Alpha: red = green = blue = alpha; break;
            case ViewerChannel::Red: green = blue = red; break;
            case ViewerChannel::Green: red = blue = green; break;
            case ViewerChannel::Blue: red = green = blue; break;
            case ViewerChannel::Rgb:
                if (view.checkerboard) {
                    const int checker = ((x / cell + y / cell) & 1) == 0 ? 107 : 158;
                    red = (red * alpha + checker * (255 - alpha) + 127) / 255;
                    green = (green * alpha + checker * (255 - alpha) + 127) / 255;
                    blue = (blue * alpha + checker * (255 - alpha) + 127) / 255;
                }
                break;
            }
            out[x] = qRgb(red, green, blue);
        }
    }
    return output;
}
