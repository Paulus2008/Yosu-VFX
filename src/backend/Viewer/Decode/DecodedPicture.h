#pragma once

#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

extern "C" {
#include <libavutil/pixfmt.h>
}

#include <memory>

struct AVFormatContext;
struct AVFrame;
struct AVStream;

// FFmpeg picture -> VideoFrameDescriptor: which pixel formats the renderers
// read in place, and matrix, range, rotation and pixel aspect of a stream. Pure functions;
// the viewer, the export and the analyses (FootageReader) share them, so all
// of them see the same picture.
namespace DecodedPicture {

// YUV layouts video_convert.comp reads directly: 8..16 bit little-endian
// samples, Y in its own plane, chroma planar or interleaved, subsampled by at
// most 2; alpha (16-bit samples only) in a fourth plane.
bool isReadable(AVPixelFormat format);

// Conversion target of every other format: keeps chroma resolution (4:4:4 and
// RGB stay 4:4:4), alpha and up to 12 bit.
AVPixelFormat conversionTarget(AVPixelFormat format);

// Describes a readable frame. `block`: the allocator memory its planes lie in
// (zero-copy upload), or null. False: a plane is missing or too large.
bool describe(std::shared_ptr<const AVFrame> frame, std::shared_ptr<const FrameBufferBlock> block,
              VideoFrameDescriptor* output);

// VideoFrameDescriptor::colorSpace of a frame. Untagged material: BT.709 above
// 576 lines and for the mastering codecs (`untaggedIs709`), else BT.601.
int matrixOf(const AVFrame& frame, bool untaggedIs709);

// Codecs whose untagged files are BT.709 at any size (ProRes, DNxHD / DNxHR).
bool untaggedIs709(int codecId);

// Clockwise rotation (0, 90, 180, 270) of the container's display matrix:
// phone and camera footage shot upright.
int displayRotation(const AVStream& stream);

// Width of the stored pixels in heights, as the container or the codec states
// it (the container wins); 1.0 if neither does or it makes no sense.
double pixelAspect(AVFormatContext* format, AVStream* stream);

} // namespace DecodedPicture
