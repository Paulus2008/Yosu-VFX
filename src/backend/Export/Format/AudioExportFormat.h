#pragma once

#include "backend/Audio/Spatial/SpeakerLayout.h"

#include <QString>
#include <QVector>

// Audio-only export formats. As with ExportFormat, the rules live here and
// not in the UI: normalized() never leaves a combination a codec cannot
// write.
enum class AudioExportCodec {
    Wav,
    Adm, // a WAV with the objects apart and their positions (ITU-R BS.2076)
    Aiff,
    Flac,
    Aac,
    Opus
};

struct AudioExportCodecSpec {
    AudioExportCodec codec = AudioExportCodec::Wav;
    QString id;
    QString label;
    QString suffix; // file suffix without dot
    // Integer PCM, 32 = float; empty for lossy codecs (no bit depth).
    QVector<int> bitDepths;
    QVector<int> sampleRates;
    int maximumChannels = MaxSpeakers; // of the layout
};

struct AudioExportFormat {
    AudioExportCodec codec = AudioExportCodec::Wav;
    int bitDepth = 24;
    int sampleRate = 48000;
    SpeakerLayout layout = SpeakerLayout::Stereo;

    // An unsupported bit depth or rate falls back to 24 bit / 48 kHz, a
    // layout with too many channels to Stereo; 0 bits for lossy codecs.
    AudioExportFormat normalized() const;
    bool isFloat() const noexcept { return bitDepth == 32; }
};

const QVector<AudioExportCodecSpec>& audioExportCodecs();
const AudioExportCodecSpec& audioExportCodecSpec(AudioExportCodec codec);
