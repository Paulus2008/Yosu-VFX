#pragma once

#include <QByteArray>
#include <QImage>
#include <QMetaType>
#include <QSize>

#include "DeviceImage.h"
#include "FrameBufferAllocator.h"
#include "backend/Deep/DeepImage.h"
#include "backend/Geometry/PictureWindow.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>

struct AVFrame;
struct VideoFrameProcessing;

struct VideoFrameDescriptor {
    enum class PixelLayout : std::uint8_t {
        // YUV in planes, 8-bit samples: NV12 (chromaStep 2, vOffset =
        // uOffset + 1) and planar 4:2:0 / 4:2:2 / 4:4:4 (chromaStep 1).
        Yuv8,
        // YUV in planes, 16-bit little-endian samples with sampleBits
        // significant bits: P010 (chromaStep 4, sampleShift 6) and planar
        // 10..16 bit (chromaStep 2), with an optional alpha plane.
        Yuv16,
        // Packed RGBA rows (yStride bytes each) in planeData, or from
        // externalPlanes[0] in planeBlock (EXR sequences), straight alpha,
        // sampleBits 8 (RGBA8888), 16 (RGBA64) or 32 (float): stills and
        // frames without a YUV layout, so they take the GPU path as well.
        PackedRgba
    };

    // Colour state of the pixels, the contract with the colour management:
    //  Input   in the media's input colour space; the viewer and the export
    //          convert it into the working space first (stage 0),
    //  Working already in the OCIO working space, linear and unclamped (a
    //          3D render, an EXR converted on load): stage 0 is skipped, so
    //          nothing is transformed twice,
    //  Display already display-referred (not produced yet; reserved so the
    //          state is explicit when such sources arrive).
    enum class ColorState : std::uint8_t { Input, Working, Display };

    QSize size;
    QByteArray planeData;
    ColorState colorState = ColorState::Input;
    // Set when the picture already lives on the GPU (DeviceImage.h, a 3D
    // render): the viewer and the export read the image directly, without
    // upload and conversion. size = deviceImage->size(), no planes.
    std::shared_ptr<const DeviceImage> deviceImage;
    // The samples of a deep EXR instead of a picture (MediaAddress::DeepLayer), no
    // planes: only a deep graph reads them.
    std::shared_ptr<const DeepImage> deep;
    std::shared_ptr<const AVFrame> avFrame;
    // Set when the decoder wrote the planes into allocator memory; the GPU
    // uploader then reads them in place (zero-copy).
    std::shared_ptr<const FrameBufferBlock> planeBlock;
    std::array<const std::uint8_t*, 3> externalPlanes{};
    // Optional straight alpha (sampleBits, full range, full resolution) of
    // Yuv16 frames from sources with alpha (ProRes 4444). Uploaded to the GPU
    // at aOffset and read by the CPU renderer.
    const std::uint8_t* alphaPlane = nullptr;
    int aStride = 0;
    int aOffset = 0;
    int sampleBits = 8;
    // Yuv16: right shift of each sample before masking to sampleBits (P010: 6).
    int sampleShift = 0;
    // Bytes between horizontally adjacent chroma samples of one plane.
    int chromaStep = 1;
    // log2 chroma subsampling (4:2:0 = 1/1, 4:2:2 = 1/0, 4:4:4 = 0/0).
    int chromaShiftX = 1;
    int chromaShiftY = 1;
    int yStride = 0;
    int uStride = 0;
    int vStride = 0;
    int uOffset = 0;
    int vOffset = 0;
    int rotationDegrees = 0;
    // Width of the stored pixels in heights (2.0 = 2:1 anamorphic). The planes
    // are never stretched; the composition or the display does it.
    double pixelAspect = 1.0;
    // Viewer resolution 1, 2 or 4: the GPU conversion averages blocks of
    // pixels, so every effect after it runs on 1/4 or 1/16 of them. The
    // planes stay complete unless storedScale says so; the export always
    // uses 1.
    int previewScale = 1;
    // Pictures of a proxy (ProxyFile) or scaled by the decoder
    // (VideoStreamDecoder::Options::scale): the planes are 1 / storedScale of the
    // original, whose size is sourceSize. Otherwise 1 and empty.
    int storedScale = 1;
    QSize sourceSize;
    PixelLayout pixelLayout = PixelLayout::Yuv8;
    int colorSpace = 0; // 0 BT.601, 1 BT.709, 2 BT.2020 NCL
    bool fullRange = false;
    bool bottomToTop = false;
    quint64 sequence = 0;
    // Presentation timestamp of the decoded frame in microseconds, relative
    // to the stream start (source time). -1 = unknown. Basis for comparing
    // the shown frame against a playback/audio clock.
    qint64 ptsUs = -1;
    // Effects and composition of exactly this frame (VideoFrameProcessing.h):
    // clip and timeline effects for its timeline frame, a cross-dissolve
    // partner. Null = the viewer's global effects (VulkanVideoSettings).
    std::shared_ptr<const VideoFrameProcessing> processing;

    bool isYuv() const { return pixelLayout != PixelLayout::PackedRgba; }

    bool hasGpuData() const {
        if (size.isEmpty()) {
            return false;
        }
        return deviceImage || !planeData.isEmpty() ||
               ((avFrame || planeBlock) && externalPlanes[0] &&
                (!isYuv() || (externalPlanes[1] && externalPlanes[2])));
    }

    // Cb and Cr share one plane (NV12, P010).
    bool interleavedChroma() const {
        return chromaStep == (pixelLayout == PixelLayout::Yuv16 ? 4 : 2);
    }

    qint64 uploadSizeBytes() const {
        if (deep) {
            return static_cast<qint64>(deep->bytes());
        }
        if (!planeData.isEmpty()) {
            return planeData.size();
        }
        if (deviceImage || !hasGpuData()) {
            return 0;
        }
        if (!isYuv()) {
            return static_cast<qint64>(yStride) * size.height();
        }
        const qint64 chromaBytes = static_cast<qint64>(uStride) * chromaHeight();
        const qint64 sizeBytes = alphaPlane
            ? static_cast<qint64>(aOffset) + static_cast<qint64>(aStride) * size.height()
            : interleavedChroma() ? std::min(uOffset, vOffset) + chromaBytes
                                  : vOffset + static_cast<qint64>(vStride) * chromaHeight();
        return (sizeBytes + 3) & ~qint64(3);
    }

    int chromaHeight() const {
        return (size.height() + (1 << chromaShiftY) - 1) >> chromaShiftY;
    }

    // The picture as shown (turned) at the resolution of the original.
    QSize pictureSize() const { return turned(sourceSize.isEmpty() ? size : sourceSize); }

    // The same with the width of its pixels, as shown.
    PictureShape shape() const { return {pictureSize(), turned(QSize(1, 2)) == QSize(1, 2) ? pixelAspect : 1.0 / pixelAspect}; }

    // Edge of the blocks the conversion averages: what the viewer resolution
    // asks for beyond the scale the planes already have.
    int conversionScale() const { return deviceImage ? 1 : std::max(1, previewScale / std::max(1, storedScale)); }

    // The picture the conversion produces, at the viewer resolution. Pictures
    // already on the GPU keep their size.
    QSize outputSize() const {
        const QSize picture = turned(size);
        const int scale = conversionScale();
        return {(picture.width() + scale - 1) / scale, (picture.height() + scale - 1) / scale};
    }

    QSize turned(const QSize& stored) const {
        return rotationDegrees == 90 || rotationDegrees == 270 ? stored.transposed() : stored;
    }

    QImage toCpuImage() const;
    // Packed-RGBA descriptor of an image (8, 16 or 32-bit float samples,
    // whichever keeps the image's precision); null for a null image.
    static std::shared_ptr<const VideoFrameDescriptor> fromImage(const QImage& image);
};

Q_DECLARE_METATYPE(VideoFrameDescriptor)
