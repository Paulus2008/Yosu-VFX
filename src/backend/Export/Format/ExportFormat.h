#pragma once

#include "backend/Audio/Spatial/SpeakerLayout.h"
#include "backend/ImageIO/ExrFile.h"

#include <QSize>
#include <QString>
#include <QStringList>
#include <QVector>

// Export codecs offered by Yosu VFX. Every codec either fixes its bit depth
// and chroma subsampling (ProRes, DNxHR, H.264) or lets the user choose
// (FFV1). The rules live here, not in the UI, so no caller can produce a
// stream whose tagged format contradicts the codec profile.
enum class ExportCodec {
    // Delivery codec, High profile 8-bit 4:2:0; hardware encoder when one
    // works, else OpenH264 (see FFmpegVideoEncoder::selectEncoder).
    H264,
    ProRes422Proxy,
    ProRes422LT,
    ProRes422,
    ProRes422HQ,
    ProRes4444,
    ProRes4444XQ,
    DNxHRLB,
    DNxHRSQ,
    DNxHRHQ,
    DNxHRHQX,
    DNxHR444,
    FFV1,
    // Delivery codecs with a choice of 8 or 10 bit 4:2:0; also written by the first
    // encoder that works on this machine (hardware first, see
    // FFmpegVideoEncoder::selectEncoder).
    HEVC,
    AV1,
    // AV1 that decodes to the very samples it was given (8 or 10 bit 4:2:0): a master to
    // look at. By SVT-AV1 alone, hardware cannot.
    AV1Lossless,
    // One file per frame, scene-linear RGB in float or half.
    OpenExr
};

struct ExportCodecSpec {
    ExportCodec codec = ExportCodec::H264;
    QString id;
    QString label;
    // File suffixes without dot; the first one is the default container.
    QStringList containers;
    // Allowed bits per channel. A single entry means the codec profile
    // defines it and the value cannot be changed.
    QVector<int> bitDepths;
    QString chroma;
    // Why the bit depth is fixed; empty when it can be chosen.
    QString fixedReason;
    // Whether the codec can carry an alpha channel, and why not otherwise.
    bool alphaSupported = false;
    QString alphaReason;
    // The encoder depends on the machine (hardware encoders, drivers); the
    // export dialog asks FFmpegVideoEncoder::selectEncoder() before offering it.
    bool runtimeEncoder = false;
    // Profile of a mezzanine codec, by the name its FFmpeg encoder knows (ProRes,
    // DNxHR); null for the others.
    const char* profile = nullptr;
    // Numbered pictures: no sound, float samples of any value, and without a
    // chosen colour space the working space instead of the viewer's display.
    bool imageSequence = false;

    bool bitDepthFixed() const { return bitDepths.size() == 1; }
};

// The audio stream beside the picture, always at 48 kHz.
enum class ExportAudioCodec { Pcm24, PcmFloat, Aac, Ac3, Eac3, Opus };

struct ExportAudioCodecSpec {
    ExportAudioCodec codec = ExportAudioCodec::Pcm24;
    QString id;
    QString label;
    int maximumChannels = MaxSpeakers;
};

struct ExportAudio {
    ExportAudioCodec codec = ExportAudioCodec::Pcm24;
    // The layout of the project, or Stereo for its downmix.
    SpeakerLayout layout = SpeakerLayout::Stereo;
    // Integrated loudness the mix is brought to (LoudnessNormalizer); none: as it is.
    std::optional<float> targetLufs;

    bool operator==(const ExportAudio& other) const {
        return codec == other.codec && layout == other.layout && targetLufs == other.targetLufs;
    }
};

// Where the captions of the timeline go.
enum class ExportCaptions {
    None,
    Picture, // burnt in
    SubRip,  // a .srt beside the file
    WebVtt,  // a .vtt beside it
    Stream   // a subtitle stream in it (MP4, MOV, MKV)
};
struct ExportCaptionsSpec {
    ExportCaptions captions = ExportCaptions::None;
    const char* id = "";
    const char* suffix = nullptr; // of a file beside the export
    QString label;
};
const QVector<ExportCaptionsSpec>& exportCaptionForms();
bool carriesCaptions(const QString& container); // as a stream

// What a file of an EXR sequence holds.
struct ExportExr {
    enum class Layers {
        Picture, // the picture only
        Parts,   // and every layer of the graphs, each in a part of its own
        OnePart, // all in one part, for programs that read only the first
        Deep     // instead of a picture the samples at Media Out (deep scanline)
    };
    Layers layers = Layers::Picture;
    // Layers of data are never compressed with a loss, whatever this says.
    ExrCompression compression = ExrCompression::Zip;

    bool operator==(const ExportExr& o) const { return layers == o.layers && compression == o.compression; }
};

enum class ExportOrientation {
    Landscape,
    Portrait,
    Square
};

struct ExportFormat {
    static constexpr int MinimumDimension = 16;
    static constexpr int MaximumDimension = 16384;

    ExportCodec codec = ExportCodec::H264;
    QString container = QStringLiteral("mp4");
    QSize resolution{1920, 1080};
    int bitDepth = 8;
    // Straight (unassociated) alpha; only kept for codecs that carry it.
    // Empty canvas areas are then transparent instead of black.
    bool alpha = false;
    ExportAudio audio;
    ExportExr exr; // OpenExr only
    ExportCaptions captions = ExportCaptions::Picture;

    // Applies the codec rules: a fixed bit depth replaces any other value, an
    // unsupported bit depth falls back to the codec default, an unknown
    // container to the codec's first one, alpha is dropped for codecs without
    // an alpha channel, and the resolution is clamped to
    // even values in [MinimumDimension, MaximumDimension] (4:2:x needs even
    // sizes). An audio codec the container does not carry becomes its first
    // one, a layout with too many channels for the codec Stereo. Captions a
    // container has no stream for go into a file beside it.
    ExportFormat normalized() const;
    bool operator==(const ExportFormat& other) const;
};

const QVector<ExportCodecSpec>& exportCodecs();
const ExportCodecSpec& exportCodecSpec(ExportCodec codec);
const ExportAudioCodecSpec& exportAudioCodecSpec(ExportAudioCodec codec);
// What a container (file suffix) carries; the first one is its default, none
// for pictures.
const QVector<ExportAudioCodec>& exportAudioCodecs(const QString& container);
// The codec with this id where `container` carries it, else its first one; `layout` where
// the codec has room for it, else the stereo downmix.
ExportAudio exportAudioFor(const QString& container, const QString& codecId, SpeakerLayout layout);
// Unknown ids return H.264.
ExportCodec exportCodecFromId(const QString& id);

ExportOrientation orientationOf(const QSize& size);
// Landscape and portrait swap the sides so the long side is horizontal or
// vertical; square uses the short side for both.
QSize withOrientation(const QSize& size, ExportOrientation orientation);
QString orientationLabel(ExportOrientation orientation);
