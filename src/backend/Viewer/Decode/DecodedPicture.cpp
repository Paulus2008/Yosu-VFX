#include "DecodedPicture.h"

extern "C" {
#include <libavcodec/codec_id.h>
#include <libavcodec/packet.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
}

#include <cmath>
#include <limits>

namespace DecodedPicture {

bool isReadable(AVPixelFormat format) {
    const AVPixFmtDescriptor* description = av_pix_fmt_desc_get(format);
    constexpr std::uint64_t Unsupported = AV_PIX_FMT_FLAG_BE | AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL |
                                          AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_BITSTREAM |
                                          AV_PIX_FMT_FLAG_FLOAT;
    if (!description || (description->flags & Unsupported) ||
        !(description->flags & AV_PIX_FMT_FLAG_PLANAR) || description->nb_components < 3 ||
        description->log2_chroma_w > 1 || description->log2_chroma_h > 1) {
        return false;
    }
    const AVComponentDescriptor& luma = description->comp[0];
    const int bytes = luma.depth > 8 ? 2 : 1;
    if (luma.depth < 8 || luma.depth > 16 || luma.plane != 0 || luma.step != bytes || luma.offset != 0) {
        return false;
    }
    const AVComponentDescriptor& u = description->comp[1];
    const AVComponentDescriptor& v = description->comp[2];
    const bool planar = u.plane == 1 && v.plane == 2 && u.step == bytes && v.step == bytes &&
                        u.offset == 0 && v.offset == 0;
    const bool interleaved = u.plane == 1 && v.plane == 1 && u.step == 2 * bytes && v.step == 2 * bytes;
    if ((!planar && !interleaved) || u.depth != luma.depth || v.depth != luma.depth ||
        u.shift != luma.shift || v.shift != luma.shift) {
        return false;
    }
    return description->nb_components == 3 ||
           (bytes == 2 && planar && description->comp[3].plane == 3 && description->comp[3].step == 2 &&
            description->comp[3].depth == luma.depth);
}

AVPixelFormat conversionTarget(AVPixelFormat format) {
    const AVPixFmtDescriptor* description = av_pix_fmt_desc_get(format);
    const bool alpha = description && (description->flags & AV_PIX_FMT_FLAG_ALPHA);
    const bool fullChroma =
        description && ((description->flags & AV_PIX_FMT_FLAG_RGB) || description->log2_chroma_w == 0);
    const bool twelveBit = description && description->comp[0].depth > 10;
    if (fullChroma) {
        return alpha ? (twelveBit ? AV_PIX_FMT_YUVA444P12LE : AV_PIX_FMT_YUVA444P10LE)
                     : (twelveBit ? AV_PIX_FMT_YUV444P12LE : AV_PIX_FMT_YUV444P10LE);
    }
    return alpha ? (twelveBit ? AV_PIX_FMT_YUVA422P12LE : AV_PIX_FMT_YUVA422P10LE)
                 : (twelveBit ? AV_PIX_FMT_YUV422P12LE : AV_PIX_FMT_YUV422P10LE);
}

bool describe(std::shared_ptr<const AVFrame> frame, std::shared_ptr<const FrameBufferBlock> block,
              VideoFrameDescriptor* output) {
    const AVPixFmtDescriptor* format = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame->format));
    const AVComponentDescriptor& luma = format->comp[0];
    const bool wide = luma.depth > 8;
    const bool interleaved = format->comp[1].plane == format->comp[2].plane;
    const int planes = interleaved ? 2 : 3;
    for (int plane = 0; plane < planes; ++plane) {
        if (!frame->data[plane] || frame->linesize[plane] <= 0) {
            return false;
        }
    }
    output->size = QSize(frame->width, frame->height);
    output->pixelLayout =
        wide ? VideoFrameDescriptor::PixelLayout::Yuv16 : VideoFrameDescriptor::PixelLayout::Yuv8;
    output->sampleBits = luma.depth;
    output->sampleShift = luma.shift;
    output->chromaStep = format->comp[1].step;
    output->chromaShiftX = format->log2_chroma_w;
    output->chromaShiftY = format->log2_chroma_h;
    output->yStride = frame->linesize[0];
    output->uStride = frame->linesize[format->comp[1].plane];
    output->vStride = frame->linesize[format->comp[2].plane];
    output->externalPlanes = {frame->data[0], frame->data[format->comp[1].plane] + format->comp[1].offset,
                              frame->data[format->comp[2].plane] + format->comp[2].offset};
    const bool alpha = format->nb_components == 4 && frame->data[3] && frame->linesize[3] > 0;
    output->alphaPlane = alpha ? frame->data[3] : nullptr;
    output->aStride = alpha ? frame->linesize[3] : 0;

    // Offsets of a packed copy, planes on 4-byte boundaries.
    const auto aligned = [](qint64 bytes) { return (bytes + 3) & ~qint64(3); };
    const qint64 chroma = aligned(static_cast<qint64>(output->yStride) * output->size.height());
    const qint64 chromaBytes = static_cast<qint64>(output->uStride) * output->chromaHeight();
    const qint64 uOffset = chroma + (interleaved ? format->comp[1].offset : 0);
    const qint64 vOffset = interleaved ? chroma + format->comp[2].offset : aligned(chroma + chromaBytes);
    const qint64 aOffset = aligned(vOffset + static_cast<qint64>(output->vStride) * output->chromaHeight());
    const qint64 end = aOffset + static_cast<qint64>(output->aStride) * output->size.height();
    if (end > std::numeric_limits<int>::max()) {
        return false;
    }
    output->uOffset = static_cast<int>(uOffset);
    output->vOffset = static_cast<int>(vOffset);
    output->aOffset = alpha ? static_cast<int>(aOffset) : 0;
    output->fullRange = frame->color_range == AVCOL_RANGE_JPEG;
    output->planeBlock = std::move(block);
    output->avFrame = std::move(frame);
    return true;
}

int matrixOf(const AVFrame& frame, bool untaggedIs709) {
    switch (frame.colorspace) {
    case AVCOL_SPC_BT2020_NCL:
    case AVCOL_SPC_BT2020_CL: return 2;
    case AVCOL_SPC_BT470BG:
    case AVCOL_SPC_SMPTE170M: return 0;
    case AVCOL_SPC_BT709: return 1;
    default: return untaggedIs709 || frame.height > 576 ? 1 : 0;
    }
}

bool untaggedIs709(int codecId) {
    return codecId == AV_CODEC_ID_PRORES || codecId == AV_CODEC_ID_DNXHD;
}

int displayRotation(const AVStream& stream) {
    const AVCodecParameters* parameters = stream.codecpar;
    const AVPacketSideData* side = av_packet_side_data_get(
        parameters->coded_side_data, parameters->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
    if (!side || side->size < 9 * sizeof(std::int32_t)) {
        return 0;
    }
    const double counterClockwise =
        av_display_rotation_get(reinterpret_cast<const std::int32_t*>(side->data));
    if (std::isnan(counterClockwise)) {
        return 0;
    }
    const int clockwise = static_cast<int>(std::lround(-counterClockwise / 90.0)) * 90;
    return ((clockwise % 360) + 360) % 360;
}

double pixelAspect(AVFormatContext* format, AVStream* stream) {
    const AVRational stated = av_guess_sample_aspect_ratio(format, stream, nullptr);
    const double aspect = stated.num > 0 && stated.den > 0 ? av_q2d(stated) : 1.0;
    return aspect >= 0.1 && aspect <= 10.0 ? aspect : 1.0;
}

} // namespace DecodedPicture
