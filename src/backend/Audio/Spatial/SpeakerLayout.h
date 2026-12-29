#pragma once

#include <QString>

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

// Channel layouts of the mix bus, the monitor and the export. One table says
// everything about a layout: channel order, channel mask, speaker directions
// and stereo downmix; no other place lists channels.
//
// The channel order is that of WAVEFORMATEXTENSIBLE and FFmpeg (SMPTE order
// for the 5.1 core: L R C LFE, then the surrounds), so a bus frame can be
// written to a file or device without reordering.
enum class SpeakerLayout : std::uint8_t {
    Stereo,      // L R
    Surround51,  // L R C LFE Ls Rs
    Surround71,  // L R C LFE Lb Rb Lss Rss
    Surround712, // 7.1 + Ltf Rtf (height)
    Surround90,  // L R C Lb Rb Lss Rss Lw Rw
    Surround91,  // 9.0 with LFE
    Headphones   // L R Lb Rb Lss Rss Ltf Rtf Ltb Rtb: speakers that are only heard
                 // through a head (AudioMixer), of no project and no file
};

constexpr int MaxSpeakers = 10;
constexpr int MaxAmbisonicOrder = 3;
constexpr int MaxAmbisonicChannels = (MaxAmbisonicOrder + 1) * (MaxAmbisonicOrder + 1);
// Of a source file: a recording of 3rd order, or up to 9.1.6 for speakers.
constexpr int MaxSourceChannels = 16;

struct Speaker {
    const char* label = "";
    // Bit of the channel mask (WAVE speaker position / AV_CHAN_*).
    std::uint8_t maskBit = 0;
    // Degrees: azimuth clockwise from the front, elevation from ear height.
    float azimuth = 0.0F;
    float elevation = 0.0F;
    bool lowFrequency = false;
    // Share of the channel in the stereo downmix {left, right} (ITU-R
    // BS.775: centre and surrounds at -3 dB, LFE left out).
    std::array<float, 2> downmix{0.0F, 0.0F};
    const char* name = ""; // in words, with the other usual label
};

struct SpeakerLayoutInfo {
    SpeakerLayout layout = SpeakerLayout::Stereo;
    const char* id = "";    // project files
    const char* label = ""; // user interface
    int channels = 0;
    std::array<Speaker, MaxSpeakers> speakers{};

    std::uint64_t channelMask() const noexcept;
    bool hasLowFrequency() const noexcept {
        return std::any_of(speakers.begin(), speakers.end(), [](const Speaker& speaker) { return speaker.lowFrequency; });
    }
};

const SpeakerLayoutInfo& speakerLayoutInfo(SpeakerLayout layout) noexcept;
inline int speakerCount(SpeakerLayout layout) noexcept {
    return speakerLayoutInfo(layout).channels;
}
inline bool hasLowFrequency(SpeakerLayout layout) noexcept { return speakerLayoutInfo(layout).hasLowFrequency(); }
// Those a project can have.
const std::vector<SpeakerLayout>& speakerLayouts();
// One `Table` for each layout, Headphones too, made on first use.
template <typename Table>
const Table& tableForLayout(SpeakerLayout layout) {
    static const std::vector<Table> tables = [] {
        std::vector<Table> all;
        for (int each = 0; each <= static_cast<int>(SpeakerLayout::Headphones); ++each) {
            all.emplace_back(static_cast<SpeakerLayout>(each));
        }
        return all;
    }();
    return tables[static_cast<std::size_t>(layout)];
}
// Unknown ids load as Stereo.
SpeakerLayout speakerLayoutFromId(const QString& id);
// Name of the stream tag in which our exports say the id of their layout, for
// containers that cannot name all speakers (Matroska).
constexpr const char* SpeakerLayoutTag = "SPEAKER_LAYOUT";

// What a file with more than two channels is taken for. Four, nine and
// sixteen channels can be both, and not every file says which.
enum class MultichannelKind : std::uint8_t {
    Automatic, // what the file says; if it says nothing, 4, 9 and 16 channels
               // are ambisonic
    Speakers,
    Ambisonics,
    Object // folded to stereo, then placed in the room like a stereo source
};

// The channels of a source file as they are decoded: mono and stereo sources
// have two (mono on both); more only where they are kept apart.
struct SourceChannels {
    int count = 2;
    bool mono = false; // both channels are the one of a mono file
    // 1 to 3: an ambisonic recording (AmbiX) as far as the file can tell.
    int ambisonicOrder = 0;
    // Speaker position of each channel, as Speaker::maskBit: what the file
    // names, else the usual ones for so many channels.
    std::array<std::uint8_t, MaxSourceChannels> maskBits{0, 1};

    bool isMultichannel() const noexcept { return count > 2; }
    bool operator==(const SourceChannels& other) const noexcept {
        return count == other.count && mono == other.mono && ambisonicOrder == other.ambisonicOrder &&
               maskBits == other.maskBits;
    }
    // The order when the user takes the file for `kind`; 0: a bed, every
    // channel has its speaker.
    int orderAs(MultichannelKind kind) const noexcept {
        const int possible = count == 4 ? 1 : count == 9 ? 2 : count == 16 ? 3 : 0;
        return kind == MultichannelKind::Ambisonics ? possible
               : kind == MultichannelKind::Speakers ? 0
                                                    : ambisonicOrder;
    }
};

// A block of audio with one contiguous run of floats per channel, `stride`
// floats apart. A view: the owner keeps the memory.
struct AudioBusView {
    float* data = nullptr;
    int channels = 0;
    int stride = 0;

    float* channel(int index) const noexcept {
        return data + static_cast<std::ptrdiff_t>(index) * stride;
    }
    void clear(int frames) const noexcept;
};

// Writes the channels of `bus` interleaved, `stride` values per frame.
void interleave(const AudioBusView& bus, int frames, float* interleaved, int stride) noexcept;
// The stereo downmix of `bus` (in `layout`) in place, in its first two
// channels; `bus` then has only these.
void foldToStereo(AudioBusView& bus, SpeakerLayout layout, int frames) noexcept;
// Writes `frames` of `bus` (in `layout`) interleaved: every channel when
// `output` is the same layout, otherwise the stereo downmix (`output` must be
// Stereo then). No allocation.
void writeInterleaved(const AudioBusView& bus, SpeakerLayout layout, int frames,
                      SpeakerLayout output, float* interleaved) noexcept;
