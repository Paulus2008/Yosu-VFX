#include "ExportFormat.h"

#include <QObject>

#include <algorithm>

namespace {

QVector<ExportCodecSpec> buildCodecs() {
    QVector<ExportCodecSpec> codecs;

    ExportCodecSpec h264;
    h264.codec = ExportCodec::H264;
    h264.id = QStringLiteral("h264");
    h264.label = QObject::tr("H.264");
    h264.containers = {QStringLiteral("mp4"), QStringLiteral("mov")};
    h264.bitDepths = {8};
    h264.chroma = QStringLiteral("4:2:0");
    h264.fixedReason = QObject::tr(
        "H.264 is written as High profile 8-bit 4:2:0, the format every player and browser "
        "decodes; use HEVC or AV1 for 10 bit.");
    h264.runtimeEncoder = true;
    h264.alphaReason = QObject::tr("H.264 has no alpha channel.");
    codecs.append(h264);

    // Mezzanine codecs: the profile defines everything.
    const struct {
        ExportCodec codec;
        const char* id;
        const char* label;
        const char* profile;
        int bits;
        const char* chroma;
        bool alpha; // ProRes 4444: up to 16 bit next to the 12-bit colour
    } mezzanine[] = {
        {ExportCodec::ProRes422Proxy, "prores422proxy", "Apple ProRes 422 Proxy", "proxy", 10, "4:2:2", false},
        {ExportCodec::ProRes422LT, "prores422lt", "Apple ProRes 422 LT", "lt", 10, "4:2:2", false},
        {ExportCodec::ProRes422, "prores422", "Apple ProRes 422", "standard", 10, "4:2:2", false},
        {ExportCodec::ProRes422HQ, "prores422hq", "Apple ProRes 422 HQ", "hq", 10, "4:2:2", false},
        {ExportCodec::ProRes4444, "prores4444", "Apple ProRes 4444", "4444", 12, "4:4:4", true},
        {ExportCodec::ProRes4444XQ, "prores4444xq", "Apple ProRes 4444 XQ", "4444xq", 12, "4:4:4", true},
        {ExportCodec::DNxHRLB, "dnxhr_lb", "Avid DNxHR LB", "dnxhr_lb", 8, "4:2:2", false},
        {ExportCodec::DNxHRSQ, "dnxhr_sq", "Avid DNxHR SQ", "dnxhr_sq", 8, "4:2:2", false},
        {ExportCodec::DNxHRHQ, "dnxhr_hq", "Avid DNxHR HQ", "dnxhr_hq", 8, "4:2:2", false},
        {ExportCodec::DNxHRHQX, "dnxhr_hqx", "Avid DNxHR HQX", "dnxhr_hqx", 10, "4:2:2", false},
        {ExportCodec::DNxHR444, "dnxhr_444", "Avid DNxHR 444", "dnxhr_444", 10, "4:4:4", false},
    };
    for (const auto& entry : mezzanine) {
        ExportCodecSpec spec;
        spec.codec = entry.codec;
        spec.id = QLatin1String(entry.id);
        spec.label = QLatin1String(entry.label);
        spec.profile = entry.profile;
        spec.containers = {QStringLiteral("mov"), QStringLiteral("mxf")};
        spec.bitDepths = {entry.bits};
        spec.chroma = QLatin1String(entry.chroma);
        spec.alphaSupported = entry.alpha;
        spec.fixedReason = entry.alpha
            ? QObject::tr("%1 defines 12-bit 4:4:4 in its profile (FFmpeg encodes it from 10-bit samples).").arg(spec.label)
            : QObject::tr("%1 defines %2-bit %3 Y'CbCr in its profile.").arg(spec.label).arg(entry.bits).arg(spec.chroma);
        if (!entry.alpha) {
            spec.alphaReason = QObject::tr("%1 has no alpha channel; use ProRes 4444.").arg(spec.label);
        }
        codecs.append(spec);
    }

    ExportCodecSpec ffv1;
    ffv1.codec = ExportCodec::FFV1;
    ffv1.id = QStringLiteral("ffv1");
    ffv1.label = QObject::tr("FFV1 (lossless)");
    ffv1.containers = {QStringLiteral("mkv")};
    ffv1.bitDepths = {8, 10, 12, 16};
    ffv1.chroma = QStringLiteral("RGB 4:4:4");
    ffv1.alphaSupported = true;
    codecs.append(ffv1);

    ExportCodecSpec hevc;
    hevc.codec = ExportCodec::HEVC;
    hevc.id = QStringLiteral("hevc");
    hevc.label = QObject::tr("HEVC (H.265)");
    hevc.containers = {QStringLiteral("mp4"), QStringLiteral("mov"), QStringLiteral("mkv")};
    // Main 10 first: the reason to pick HEVC over H.264.
    hevc.bitDepths = {10, 8};
    hevc.chroma = QStringLiteral("4:2:0");
    hevc.alphaReason = QObject::tr("HEVC Main / Main 10 has no alpha channel.");
    hevc.runtimeEncoder = true;
    codecs.append(hevc);

    ExportCodecSpec av1;
    av1.codec = ExportCodec::AV1;
    av1.id = QStringLiteral("av1");
    av1.label = QObject::tr("AV1");
    av1.containers = {QStringLiteral("mp4"), QStringLiteral("mkv")};
    av1.bitDepths = {10, 8};
    av1.chroma = QStringLiteral("4:2:0");
    av1.alphaReason = QObject::tr("AV1 Main profile has no alpha channel.");
    av1.runtimeEncoder = true;
    codecs.append(av1);

    av1.codec = ExportCodec::AV1Lossless;
    av1.id = QStringLiteral("av1_lossless");
    av1.label = QObject::tr("AV1 (lossless)");
    codecs.append(av1);

    ExportCodecSpec exr;
    exr.codec = ExportCodec::OpenExr;
    exr.id = QStringLiteral("openexr");
    exr.label = QObject::tr("OpenEXR sequence");
    exr.containers = {QStringLiteral("exr")};
    exr.bitDepths = {32, 16};
    exr.chroma = QStringLiteral("RGB 4:4:4");
    exr.alphaSupported = true;
    exr.imageSequence = true;
    codecs.append(exr);

    return codecs;
}

int evenClamped(int value) {
    const int clamped = std::clamp(value, ExportFormat::MinimumDimension,
                                   ExportFormat::MaximumDimension);
    return clamped - (clamped % 2);
}

} // namespace

const QVector<ExportCodecSpec>& exportCodecs() {
    static const QVector<ExportCodecSpec> codecs = buildCodecs();
    return codecs;
}

const ExportCodecSpec& exportCodecSpec(ExportCodec codec) {
    const QVector<ExportCodecSpec>& codecs = exportCodecs();
    for (const ExportCodecSpec& spec : codecs) {
        if (spec.codec == codec) {
            return spec;
        }
    }
    return codecs.front();
}

ExportCodec exportCodecFromId(const QString& id) {
    for (const ExportCodecSpec& spec : exportCodecs()) {
        if (spec.id == id) {
            return spec.codec;
        }
    }
    return ExportCodec::H264;
}

const ExportAudioCodecSpec& exportAudioCodecSpec(ExportAudioCodec codec) {
    // In the order of the enum. FFmpeg's AC-3 and E-AC-3 encoders end at 5.1.
    static const QVector<ExportAudioCodecSpec> specs{
        {ExportAudioCodec::Pcm24, QStringLiteral("pcm24"), QObject::tr("PCM 24 bit"), MaxSpeakers},
        {ExportAudioCodec::PcmFloat, QStringLiteral("pcm32f"), QObject::tr("PCM 32 bit float"), MaxSpeakers},
        {ExportAudioCodec::Aac, QStringLiteral("aac"), QObject::tr("AAC"), 8},
        {ExportAudioCodec::Ac3, QStringLiteral("ac3"), QObject::tr("AC-3"), 6},
        {ExportAudioCodec::Eac3, QStringLiteral("eac3"), QObject::tr("E-AC-3"), 6},
        {ExportAudioCodec::Opus, QStringLiteral("opus"), QObject::tr("Opus"), 8},
    };
    return specs.at(static_cast<int>(codec));
}

const QVector<ExportAudioCodec>& exportAudioCodecs(const QString& container) {
    using Codec = ExportAudioCodec;
    static const QVector<Codec> mp4{Codec::Aac, Codec::Ac3, Codec::Eac3, Codec::Opus};
    static const QVector<Codec> mov{Codec::Pcm24, Codec::PcmFloat, Codec::Aac};
    static const QVector<Codec> mkv{Codec::Pcm24, Codec::PcmFloat, Codec::Aac,
                                    Codec::Ac3, Codec::Eac3, Codec::Opus};
    static const QVector<Codec> mxf{Codec::Pcm24};
    static const QVector<Codec> none;
    return container == QStringLiteral("mp4") ? mp4
        : container == QStringLiteral("exr") ? none
        : container == QStringLiteral("mkv") ? mkv
        : container == QStringLiteral("mxf") ? mxf : mov;
}

ExportAudio exportAudioFor(const QString& container, const QString& codecId, SpeakerLayout layout) {
    ExportAudio audio;
    const QVector<ExportAudioCodec>& codecs = exportAudioCodecs(container);
    if (!codecs.isEmpty()) {
        const auto named = std::find_if(codecs.begin(), codecs.end(), [&codecId](ExportAudioCodec codec) {
            return exportAudioCodecSpec(codec).id == codecId;
        });
        audio.codec = named != codecs.end() ? *named : codecs.front();
    }
    // The headphone layout is only a way to listen.
    if (layout != SpeakerLayout::Headphones && speakerCount(layout) <= exportAudioCodecSpec(audio.codec).maximumChannels) {
        audio.layout = layout;
    }
    return audio;
}

ExportFormat ExportFormat::normalized() const {
    const ExportCodecSpec& spec = exportCodecSpec(codec);
    ExportFormat result = *this;
    result.codec = spec.codec;
    if (!spec.bitDepths.contains(result.bitDepth)) {
        result.bitDepth = spec.bitDepths.front();
    }
    const QString suffix = result.container.toLower();
    result.container = spec.containers.contains(suffix) ? suffix : spec.containers.front();
    result.resolution = QSize(evenClamped(resolution.width()),
                              evenClamped(resolution.height()));
    result.alpha = alpha && spec.alphaSupported;
    if (!spec.imageSequence) {
        result.exr = {};
    }
    const QVector<ExportAudioCodec>& audioCodecs = exportAudioCodecs(result.container);
    if (!audioCodecs.isEmpty() && !audioCodecs.contains(audio.codec)) {
        result.audio.codec = audioCodecs.front();
    }
    if (speakerCount(audio.layout) > exportAudioCodecSpec(result.audio.codec).maximumChannels) {
        result.audio.layout = SpeakerLayout::Stereo;
    }
    if (captions == ExportCaptions::Stream && !carriesCaptions(result.container)) {
        result.captions = ExportCaptions::SubRip;
    }
    return result;
}

const QVector<ExportCaptionsSpec>& exportCaptionForms() {
    static const QVector<ExportCaptionsSpec> forms{
        {ExportCaptions::None, "none", nullptr, QObject::tr("Leave out")},
        {ExportCaptions::Picture, "picture", nullptr, QObject::tr("Burn into the picture")},
        {ExportCaptions::SubRip, "srt", "srt", QObject::tr("SubRip file beside it (.srt)")},
        {ExportCaptions::WebVtt, "vtt", "vtt", QObject::tr("WebVTT file beside it (.vtt)")},
        {ExportCaptions::Stream, "stream", nullptr, QObject::tr("Subtitle stream in the file")}};
    return forms;
}

bool carriesCaptions(const QString& container) {
    return container == QLatin1String("mp4") || container == QLatin1String("mov") || container == QLatin1String("mkv");
}

bool ExportFormat::operator==(const ExportFormat& other) const {
    return codec == other.codec && container == other.container &&
           resolution == other.resolution && bitDepth == other.bitDepth &&
           alpha == other.alpha && audio == other.audio && exr == other.exr && captions == other.captions;
}

ExportOrientation orientationOf(const QSize& size) {
    if (size.width() == size.height()) {
        return ExportOrientation::Square;
    }
    return size.width() > size.height() ? ExportOrientation::Landscape
                                         : ExportOrientation::Portrait;
}

QSize withOrientation(const QSize& size, ExportOrientation orientation) {
    const int longSide = std::max(size.width(), size.height());
    const int shortSide = std::min(size.width(), size.height());
    switch (orientation) {
    case ExportOrientation::Landscape: return {longSide, shortSide};
    case ExportOrientation::Portrait: return {shortSide, longSide};
    case ExportOrientation::Square: return {shortSide, shortSide};
    }
    return size;
}

QString orientationLabel(ExportOrientation orientation) {
    switch (orientation) {
    case ExportOrientation::Landscape: return QObject::tr("Landscape");
    case ExportOrientation::Portrait: return QObject::tr("Portrait");
    case ExportOrientation::Square: return QObject::tr("Square");
    }
    return {};
}
