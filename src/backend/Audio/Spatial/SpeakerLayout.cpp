#include "SpeakerLayout.h"

#include <algorithm>

namespace {

constexpr float Minus3dB = 0.70710678F;

constexpr Speaker L{"L", 0, -30.0F, 0.0F, false, {1.0F, 0.0F}, "Left"};
constexpr Speaker R{"R", 1, 30.0F, 0.0F, false, {0.0F, 1.0F}, "Right"};
constexpr Speaker C{"C", 2, 0.0F, 0.0F, false, {Minus3dB, Minus3dB}, "Center"};
constexpr Speaker Lfe{"LFE", 3, 0.0F, 0.0F, true, {0.0F, 0.0F}, "Subwoofer"};
constexpr Speaker Ls{"Ls", 4, -110.0F, 0.0F, false, {Minus3dB, 0.0F}, "Left surround"};
constexpr Speaker Rs{"Rs", 5, 110.0F, 0.0F, false, {0.0F, Minus3dB}, "Right surround"};
constexpr Speaker Lb{"Lb", 4, -140.0F, 0.0F, false, {Minus3dB, 0.0F}, "Left rear (Lrs)"};
constexpr Speaker Rb{"Rb", 5, 140.0F, 0.0F, false, {0.0F, Minus3dB}, "Right rear (Rrs)"};
constexpr Speaker Lss{"Lss", 9, -90.0F, 0.0F, false, {Minus3dB, 0.0F}, "Left side (Ls)"};
constexpr Speaker Rss{"Rss", 10, 90.0F, 0.0F, false, {0.0F, Minus3dB}, "Right side (Rs)"};
// The one height pair of 7.1.2 hangs above the listener.
constexpr Speaker Ltf{"Ltf", 12, -90.0F, 45.0F, false, {Minus3dB, 0.0F}, "Left height"};
constexpr Speaker Rtf{"Rtf", 14, 90.0F, 45.0F, false, {0.0F, Minus3dB}, "Right height"};
// Four of them stand around the listener: behind and above is a place of its own.
constexpr Speaker HeadLtf{"Ltf", 12, -45.0F, 45.0F, false, {Minus3dB, 0.0F}, "Left top front"};
constexpr Speaker HeadRtf{"Rtf", 14, 45.0F, 45.0F, false, {0.0F, Minus3dB}, "Right top front"};
constexpr Speaker HeadLtb{"Ltb", 15, -135.0F, 45.0F, false, {Minus3dB, 0.0F}, "Left top back"};
constexpr Speaker HeadRtb{"Rtb", 17, 135.0F, 45.0F, false, {0.0F, Minus3dB}, "Right top back"};
constexpr Speaker Lw{"Lw", 31, -60.0F, 0.0F, false, {Minus3dB, 0.0F}, "Left wide"};
constexpr Speaker Rw{"Rw", 32, 60.0F, 0.0F, false, {0.0F, Minus3dB}, "Right wide"};

// In the order of the enum.
constexpr SpeakerLayoutInfo Layouts[] = {
    {SpeakerLayout::Stereo, "stereo", "Stereo (2.0)", 2, {L, R}},
    {SpeakerLayout::Surround51, "5.1", "5.1", 6, {L, R, C, Lfe, Ls, Rs}},
    {SpeakerLayout::Surround71, "7.1", "7.1", 8, {L, R, C, Lfe, Lb, Rb, Lss, Rss}},
    {SpeakerLayout::Surround712, "7.1.2", "7.1.2", 10, {L, R, C, Lfe, Lb, Rb, Lss, Rss, Ltf, Rtf}},
    {SpeakerLayout::Surround90, "9.0", "9.0", 9, {L, R, C, Lb, Rb, Lss, Rss, Lw, Rw}},
    {SpeakerLayout::Surround91, "9.1", "9.1", 10, {L, R, C, Lfe, Lb, Rb, Lss, Rss, Lw, Rw}},
    {SpeakerLayout::Headphones, "headphones", "Headphones", 10, {L, R, Lb, Rb, Lss, Rss, HeadLtf, HeadRtf, HeadLtb, HeadRtb}},
};

} // namespace

std::uint64_t SpeakerLayoutInfo::channelMask() const noexcept {
    std::uint64_t mask = 0;
    for (int index = 0; index < channels; ++index) {
        mask |= std::uint64_t{1} << speakers[static_cast<std::size_t>(index)].maskBit;
    }
    return mask;
}

const SpeakerLayoutInfo& speakerLayoutInfo(SpeakerLayout layout) noexcept {
    return Layouts[static_cast<std::size_t>(layout)];
}

const std::vector<SpeakerLayout>& speakerLayouts() {
    static const std::vector<SpeakerLayout> layouts = [] {
        std::vector<SpeakerLayout> all;
        for (const SpeakerLayoutInfo& info : Layouts) {
            if (info.layout != SpeakerLayout::Headphones) {
                all.push_back(info.layout);
            }
        }
        return all;
    }();
    return layouts;
}

SpeakerLayout speakerLayoutFromId(const QString& id) {
    for (const SpeakerLayout layout : speakerLayouts()) {
        if (id == QLatin1String(speakerLayoutInfo(layout).id)) {
            return layout;
        }
    }
    return SpeakerLayout::Stereo;
}

void AudioBusView::clear(int frames) const noexcept {
    for (int index = 0; index < channels; ++index) {
        std::fill_n(channel(index), frames, 0.0F);
    }
}

void interleave(const AudioBusView& bus, int frames, float* interleaved, int stride) noexcept {
    for (int index = 0; index < bus.channels; ++index) {
        const float* source = bus.channel(index);
        float* target = interleaved + index;
        for (int frame = 0; frame < frames; ++frame) {
            target[static_cast<std::ptrdiff_t>(frame) * stride] = source[frame];
        }
    }
}

void foldToStereo(AudioBusView& bus, SpeakerLayout layout, int frames) noexcept {
    // Every layout begins with L and R, which stay as they are.
    const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
    for (int index = 2; index < bus.channels; ++index) {
        const float* source = bus.channel(index);
        const std::array<float, 2> share = info.speakers[static_cast<std::size_t>(index)].downmix;
        for (int side = 0; side < 2; ++side) {
            const float gain = share[static_cast<std::size_t>(side)];
            float* target = bus.channel(side);
            for (int frame = 0; gain != 0.0F && frame < frames; ++frame) {
                target[frame] += source[frame] * gain;
            }
        }
    }
    bus.channels = 2;
}

void writeInterleaved(const AudioBusView& bus, SpeakerLayout layout, int frames,
                      SpeakerLayout output, float* interleaved) noexcept {
    if (output == layout) {
        interleave(bus, frames, interleaved, bus.channels);
        return;
    }
    std::fill_n(interleaved, static_cast<std::size_t>(frames) * 2, 0.0F);
    const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
    for (int index = 0; index < bus.channels; ++index) {
        const float* source = bus.channel(index);
        const std::array<float, 2> share = info.speakers[static_cast<std::size_t>(index)].downmix;
        for (int side = 0; side < 2; ++side) {
            const float gain = share[static_cast<std::size_t>(side)];
            if (gain == 0.0F) {
                continue;
            }
            for (int frame = 0; frame < frames; ++frame) {
                interleaved[frame * 2 + side] += source[frame] * gain;
            }
        }
    }
}
