#include "AudioExportFormat.h"

const QVector<AudioExportCodecSpec>& audioExportCodecs() {
    static const QVector<int> AllRates{44100, 48000, 96000};
    // In the order of the enum.
    static const QVector<AudioExportCodecSpec> specs{
        {AudioExportCodec::Wav, QStringLiteral("wav"), QStringLiteral("WAV (uncompressed)"),
         QStringLiteral("wav"), {16, 24, 32}, AllRates, MaxSpeakers},
        {AudioExportCodec::Adm, QStringLiteral("adm"), QStringLiteral("ADM BWF (bed and objects)"),
         QStringLiteral("wav"), {24}, {48000, 96000}, MaxSpeakers}, // as the profile wants it
        {AudioExportCodec::Aiff, QStringLiteral("aiff"), QStringLiteral("AIFF (uncompressed)"),
         QStringLiteral("aiff"), {16, 24, 32}, AllRates, MaxSpeakers},
        {AudioExportCodec::Flac, QStringLiteral("flac"), QStringLiteral("FLAC (lossless)"),
         QStringLiteral("flac"), {16, 24}, AllRates, 8},
        {AudioExportCodec::Aac, QStringLiteral("aac"), QStringLiteral("AAC"),
         QStringLiteral("m4a"), {}, AllRates, 8},
        // Opus knows no other rate for music.
        {AudioExportCodec::Opus, QStringLiteral("opus"), QStringLiteral("Opus"),
         QStringLiteral("opus"), {}, {48000}, 8},
    };
    return specs;
}

const AudioExportCodecSpec& audioExportCodecSpec(AudioExportCodec codec) {
    return audioExportCodecs().at(static_cast<int>(codec));
}

AudioExportFormat AudioExportFormat::normalized() const {
    const AudioExportCodecSpec& spec = audioExportCodecSpec(codec);
    AudioExportFormat format = *this;
    if (!spec.bitDepths.contains(format.bitDepth)) {
        format.bitDepth = spec.bitDepths.isEmpty() ? 0 : 24;
    }
    if (!spec.sampleRates.contains(format.sampleRate)) {
        format.sampleRate = 48000;
    }
    if (speakerCount(format.layout) > spec.maximumChannels) {
        format.layout = SpeakerLayout::Stereo;
    }
    return format;
}
