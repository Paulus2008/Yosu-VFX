#include "CpuVideoFrameRenderer.h"

#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <QPainter>
#include <QRect>
#include <QTransform>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

namespace {

QImage rotateFrame(QImage image, int degrees) {
    if (image.isNull() || degrees == 0) {
        return image;
    }
    QTransform transform;
    transform.rotate(degrees);
    return image.transformed(transform);
}

int colorChannel(float value) {
    return static_cast<int>(std::lround(std::clamp(value, 0.0F, 1.0F) * 255.0F));
}

// Sample at byte column `byteX`, shifted and masked like video_convert.comp.
int readSample(const std::uint8_t* plane, int stride, int byteX, int y, bool wide, int shift, int mask) {
    const std::uint8_t* sample = plane + static_cast<std::ptrdiff_t>(y) * stride + byteX;
    return wide ? ((static_cast<int>(sample[0]) | (static_cast<int>(sample[1]) << 8)) >> shift) & mask
                : static_cast<int>(sample[0]);
}

struct YuvMatrix {
    float redV, greenU, greenV, blueU;
};

// Coefficients by VideoFrameDescriptor::colorSpace, as in the shader.
constexpr YuvMatrix Matrices[] = {{1.4020F, -0.344136F, -0.714136F, 1.7720F},
                                  {1.5748F, -0.187324F, -0.468124F, 1.8556F},
                                  {1.4746F, -0.164553F, -0.571353F, 1.8814F}};

} // namespace

QImage CpuVideoFrameRenderer::renderVideoFrame(const VideoFrameDescriptor& frame,
                                               bool deep) {
    if (frame.conversionScale() > 1) {
        // The viewer resolution, as the GPU conversion produces it.
        VideoFrameDescriptor full = frame;
        full.previewScale = 1;
        const QImage image = renderVideoFrame(full, deep);
        return image.isNull() ? image
                              : image.scaled(frame.outputSize(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    if (frame.deviceImage) {
        // A picture on the GPU (3D render): its pixels, read back once.
        return frame.deviceImage->readback();
    }
    if (!frame.hasGpuData()) {
        return {};
    }
    if (frame.pixelLayout == VideoFrameDescriptor::PixelLayout::PackedRgba) {
        const QImage::Format format = frame.sampleBits == 32 ? QImage::Format_RGBA32FPx4
                                      : frame.sampleBits == 16 ? QImage::Format_RGBA64
                                                               : QImage::Format_RGBA8888;
        const QImage view(frame.planeData.isEmpty() ? frame.externalPlanes[0]
                                                    : reinterpret_cast<const uchar*>(frame.planeData.constData()),
                          frame.size.width(), frame.size.height(), frame.yStride, format);
        QImage image = view.copy();
        if (frame.bottomToTop) {
            image = image.flipped(Qt::Vertical);
        }
        return rotateFrame(std::move(image), frame.rotationDegrees);
    }
    return convert(frame, deep, 1);
}

QImage CpuVideoFrameRenderer::renderReduced(const VideoFrameDescriptor& frame, const QSize& room) {
    const QSize within = frame.turned(room);
    const int step = room.isEmpty() ? 1 : std::max({1, frame.size.width() / within.width(), frame.size.height() / within.height()});
    if (frame.isYuv() && !frame.deviceImage && frame.hasGpuData()) {
        return convert(frame, false, step);
    }
    const QImage whole = renderVideoFrame(frame);
    return step == 1 ? whole : whole.scaled(whole.size() / step, Qt::KeepAspectRatio, Qt::FastTransformation);
}

QImage CpuVideoFrameRenderer::convert(const VideoFrameDescriptor& frame, bool deep, int step) {
    // Only 16-bit samples carry more than 8 bit; 8-bit layouts ignore deep.
    // Deep output is RGBA32FPx4 and unclamped: super-whites and out-of-range
    // values reach the working space intact.
    const bool wide = frame.pixelLayout == VideoFrameDescriptor::PixelLayout::Yuv16;
    deep = deep && wide;
    const QSize size(std::max(1, frame.size.width() / step), std::max(1, frame.size.height() / step));
    QImage image(size, deep ? QImage::Format_RGBA32FPx4 : QImage::Format_RGBA8888);
    if (image.isNull()) {
        return {};
    }
    // Planes in decoder memory or in one packed copy.
    const auto* packed = reinterpret_cast<const std::uint8_t*>(frame.planeData.constData());
    const bool inPackedCopy = !frame.planeData.isEmpty();
    const auto* yPlane = inPackedCopy ? packed : frame.externalPlanes[0];
    const auto* uPlane = inPackedCopy ? packed + frame.uOffset : frame.externalPlanes[1];
    const auto* vPlane = inPackedCopy ? packed + frame.vOffset : frame.externalPlanes[2];
    const YuvMatrix& matrix = Matrices[std::clamp(frame.colorSpace, 0, 2)];
    const int bits = wide ? std::clamp(frame.sampleBits, 8, 16) : 8;
    const int shift = std::clamp(frame.sampleShift, 0, 15);
    const int mask = (1 << bits) - 1;
    const int bytesPerSample = wide ? 2 : 1;
    const float maximum = static_cast<float>(mask);
    const float scale = static_cast<float>(1 << (bits - 8));
    const float lumaOffset = frame.fullRange ? 0.0F : 16.0F * scale;
    const float lumaRange = frame.fullRange ? maximum : 219.0F * scale;
    const float chromaRange = frame.fullRange ? maximum : 224.0F * scale;
    // A reduced pixel: the mean of four lumas, as far apart as pixels are.
    const int near = step / 4;
    const int far = step - 1 - near;
    for (int y = 0; y < size.height(); ++y) {
        auto* output = image.scanLine(y);
        const int row = (frame.bottomToTop ? size.height() - 1 - y : y) * step;
        const int sourceY = row + step / 2;
        const int chromaY = sourceY >> frame.chromaShiftY;
        for (int index = 0; index < size.width(); ++index) {
            const int x = index * step + step / 2;
            // Chroma at its native resolution (4:4:4 is not subsampled).
            const int chromaX = (x >> frame.chromaShiftX) * frame.chromaStep;
            const auto luma = [&](int column, int line) {
                return static_cast<float>(readSample(yPlane, frame.yStride, column * bytesPerSample, line, wide, shift, mask));
            };
            const int left = index * step;
            const float yCode = step == 1 ? luma(x, sourceY)
                                          : 0.25F * (luma(left + near, row + near) + luma(left + far, row + near) +
                                                     luma(left + near, row + far) + luma(left + far, row + far));
            const float yValue = (yCode - lumaOffset) / lumaRange;
            const float uValue =
                (static_cast<float>(readSample(uPlane, frame.uStride, chromaX, chromaY, wide, shift, mask)) -
                 128.0F * scale) / chromaRange;
            const float vValue =
                (static_cast<float>(readSample(vPlane, frame.vStride, chromaX, chromaY, wide, shift, mask)) -
                 128.0F * scale) / chromaRange;
            // Alpha is full range and full resolution (yuva layouts).
            const float pixel[4] = {
                yValue + matrix.redV * vValue, yValue + matrix.greenU * uValue + matrix.greenV * vValue,
                yValue + matrix.blueU * uValue,
                frame.alphaPlane ? static_cast<float>(readSample(frame.alphaPlane, frame.aStride,
                                                                 x * bytesPerSample, sourceY, wide, 0, mask)) / maximum
                                 : 1.0F};
            if (deep) {
                std::copy_n(pixel, 4, reinterpret_cast<float*>(output) + index * 4);
            } else {
                for (int channel = 0; channel < 4; ++channel) {
                    output[index * 4 + channel] = static_cast<uchar>(colorChannel(pixel[channel]));
                }
            }
        }
    }
    return rotateFrame(std::move(image), frame.rotationDegrees);
}

QImage CpuVideoFrameRenderer::emptyExportFrame(const QSize& outputSize, bool deep,
                                               bool alpha) {
    // Premultiplied formats are what QPainter composes fastest and exactly;
    // the encoder converts to straight alpha.
    // Deep frames compose in 32-bit float: working-space values above 1.0
    // survive until the output transform quantizes them.
    const QImage::Format format = deep
        ? (alpha ? QImage::Format_RGBA32FPx4_Premultiplied : QImage::Format_RGBA32FPx4)
        : (alpha ? QImage::Format_ARGB32_Premultiplied : QImage::Format_RGB32);
    QImage output(outputSize, format);
    if (!output.isNull()) {
        output.fill(alpha ? Qt::transparent : Qt::black);
    }
    return output;
}

QImage CpuVideoFrameRenderer::renderExportFrame(const QImage& source,
                                                const QSize& outputSize, bool deep,
                                                bool alpha) {
    if (source.isNull() || outputSize.isEmpty()) {
        return {};
    }

    QImage output = emptyExportFrame(outputSize, deep, alpha);
    if (output.isNull()) {
        return {};
    }
    QPainter painter(&output);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, deep);
    const QSize fittedSize = source.size().scaled(outputSize, Qt::KeepAspectRatio);
    const QRect target((outputSize.width() - fittedSize.width()) / 2,
                       (outputSize.height() - fittedSize.height()) / 2,
                       fittedSize.width(), fittedSize.height());
    painter.drawImage(target, source);
    return output;
}

QImage VideoFrameDescriptor::toCpuImage() const {
    return CpuVideoFrameRenderer::renderVideoFrame(*this);
}

std::shared_ptr<const VideoFrameDescriptor> VideoFrameDescriptor::fromImage(const QImage& image) {
    if (image.isNull()) {
        return {};
    }
    // Keep float (HDR, values above 1) and 16-bit precision; everything
    // else is 8 bit.
    const QImage::Format sourceFormat = image.format();
    int bits = 8;
    QImage::Format format = QImage::Format_RGBA8888;
    if (sourceFormat == QImage::Format_RGBA32FPx4 || sourceFormat == QImage::Format_RGBX32FPx4 ||
        sourceFormat == QImage::Format_RGBA32FPx4_Premultiplied ||
        sourceFormat == QImage::Format_RGBA16FPx4 || sourceFormat == QImage::Format_RGBX16FPx4 ||
        sourceFormat == QImage::Format_RGBA16FPx4_Premultiplied) {
        bits = 32;
        format = QImage::Format_RGBA32FPx4;
    } else if (image.depth() > 32 || sourceFormat == QImage::Format_Grayscale16) {
        bits = 16;
        format = QImage::Format_RGBA64;
    }
    const QImage packed = image.convertToFormat(format);
    auto frame = std::make_shared<VideoFrameDescriptor>();
    frame->size = packed.size();
    frame->pixelLayout = PixelLayout::PackedRgba;
    frame->sampleBits = bits;
    frame->yStride = static_cast<int>(packed.bytesPerLine());
    frame->planeData = QByteArray(reinterpret_cast<const char*>(packed.constBits()),
                                  static_cast<qsizetype>(packed.sizeInBytes()));
    frame->fullRange = true;
    if (bits == 32) {
        frame->colorState = ColorState::Working; // float pictures (EXR) are scene-linear
    }
    return frame;
}

QImage CpuVideoFrameRenderer::blendFrames(const QImage& a, const QImage& b, double weight) {
    if (a.isNull() || b.isNull() || weight <= 0.0) {
        return a;
    }
    if (weight >= 1.0) {
        return b.size() == a.size() ? b : b.scaled(a.size(), Qt::IgnoreAspectRatio,
                                                   Qt::SmoothTransformation);
    }
    const bool deep = a.depth() > 32 || b.depth() > 32;
    const QImage::Format format =
        deep ? QImage::Format_RGBA32FPx4_Premultiplied : QImage::Format_RGBA8888_Premultiplied;
    QImage first = a.convertToFormat(format);
    QImage second = (b.size() == a.size() ? b
                                          : b.scaled(a.size(), Qt::IgnoreAspectRatio,
                                                     Qt::SmoothTransformation))
                        .convertToFormat(format);
    const float w = static_cast<float>(weight);
    for (int y = 0; y < first.height(); ++y) {
        if (deep) {
            auto* out = reinterpret_cast<float*>(first.scanLine(y));
            const auto* in = reinterpret_cast<const float*>(second.constScanLine(y));
            for (int x = 0; x < first.width() * 4; ++x) {
                out[x] += (in[x] - out[x]) * w;
            }
        } else {
            uchar* out = first.scanLine(y);
            const uchar* in = second.constScanLine(y);
            for (int x = 0; x < first.width() * 4; ++x) {
                out[x] = static_cast<uchar>(
                    std::lround(out[x] + (static_cast<float>(in[x]) - out[x]) * w));
            }
        }
    }
    return first;
}
