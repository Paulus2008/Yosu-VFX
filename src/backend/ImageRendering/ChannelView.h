#pragma once

#include <QImage>

// How the viewer shows a picture: all channels, alpha only or a single
// colour channel as greyscale, optionally with transparency over a
// checkerboard. Display only: never changes media, effects or export.
enum class ViewerChannel {
    Rgb = 0,
    Alpha = 1,
    Red = 2,
    Green = 3,
    Blue = 4
};

struct ChannelView {
    static constexpr int CheckerCellPixels = 8;

    ViewerChannel channel = ViewerChannel::Rgb;
    // RGB only: composite straight alpha over a grey checkerboard.
    bool checkerboard = false;

    bool isDefault() const { return channel == ViewerChannel::Rgb && !checkerboard; }
    bool operator==(const ChannelView& other) const {
        return channel == other.channel && checkerboard == other.checkerboard;
    }
    bool operator!=(const ChannelView& other) const { return !(*this == other); }
};

// CPU form of the viewer's channel view (same rules as video_viewer.frag):
// returns an opaque RGB32 image. The checkerboard cells are counted in
// image pixels.
QImage renderChannelView(const QImage& image, const ChannelView& view);
