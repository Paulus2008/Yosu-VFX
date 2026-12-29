#pragma once

#include "backend/Color/Signal/VideoSignal.h"

#include <QSize>
#include <QtGlobal>

#include <array>
#include <cstdint>

// The samples an encoder takes, as planes in one buffer: what the export
// renderer writes on the GPU (export_pack.comp) and the encoder reads in
// place. YUV is limited range in the matrix of `weights` (as the streams are
// tagged), RGB full range. Samples above 8 bit take 16 bit, little endian.
struct ExportPixelLayout {
    enum class Model : int {
        Yuv = 0,  // Y, Cb, Cr (or Y, CbCr interleaved) and alpha
        Gbr = 1,  // G, B, R and alpha planes
        Bgra = 2, // one plane, 8 bit
        // The frame as rendered: RGBA floats, rows without gaps, not clipped,
        // colours times alpha. Nothing is packed.
        Rgba = 3
    };
    Model model = Model::Yuv;
    int bits = 8;
    int sampleShift = 0; // left shift inside the 16 bit (P010: 6)
    int chromaShiftX = 0;
    int chromaShiftY = 0;
    bool interleavedChroma = false;
    bool alpha = false;
    VideoSignal::Weights weights; // BT.709, or BT.2020 non-constant luminance

    // Hardware encoders copy rows; their alignment, and whole shader blocks.
    static constexpr int RowAlignment = 256;

    struct Planes {
        std::array<int, 4> offset{}; // bytes from the start of the buffer
        std::array<int, 4> stride{}; // 0 = no such plane
        std::array<int, 4> rows{};
        std::array<int, 4> rowBytes{};
        qint64 bytes = 0;
    };

    int bytesPerSample() const noexcept { return bits > 8 ? 2 : 1; }

    Planes planes(const QSize& size) const noexcept {
        Planes out;
        const auto add = [&out](int plane, int rowBytes, int rows) {
            out.offset[plane] = static_cast<int>(out.bytes);
            out.rowBytes[plane] = rowBytes;
            out.stride[plane] = (rowBytes + RowAlignment - 1) / RowAlignment * RowAlignment;
            out.rows[plane] = rows;
            out.bytes += static_cast<qint64>(out.stride[plane]) * rows;
        };
        const int sample = bytesPerSample();
        const int width = size.width();
        const int height = size.height();
        if (model == Model::Rgba) {
            out.rowBytes[0] = out.stride[0] = width * 16;
            out.rows[0] = height;
            out.bytes = static_cast<qint64>(out.stride[0]) * height;
            return out;
        }
        if (model == Model::Bgra) {
            add(0, width * 4, height);
            return out;
        }
        const bool yuv = model == Model::Yuv;
        const int chromaWidth = yuv ? (width + (1 << chromaShiftX) - 1) >> chromaShiftX : width;
        const int chromaRows = yuv ? (height + (1 << chromaShiftY) - 1) >> chromaShiftY : height;
        add(0, width * sample, height);
        add(1, chromaWidth * sample * (interleavedChroma ? 2 : 1), chromaRows);
        if (!interleavedChroma) {
            add(2, chromaWidth * sample, chromaRows);
        }
        if (alpha) {
            add(3, width * sample, height);
        }
        return out;
    }
};

// A finished frame in that layout. `data` is host memory; or the samples lie
// in the device memory `sharedMemory` (an operating-system handle of
// `sharedBytes`, the same for every frame in it), then data is null.
struct ExportPlanes {
    const std::uint8_t* data = nullptr;
    void* sharedMemory = nullptr;
    quint64 sharedBytes = 0;
    ExportPixelLayout::Planes planes;
};
