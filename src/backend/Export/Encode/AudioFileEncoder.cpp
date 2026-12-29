#include "AudioFileEncoder.h"

#include "FFmpegAudioEncoder.h"
#include "PcmFileWriter.h"

namespace {

bool isPcm(AudioExportCodec codec) {
    return codec == AudioExportCodec::Wav || codec == AudioExportCodec::Adm ||
           codec == AudioExportCodec::Aiff;
}

} // namespace

bool AudioFileEncoder::isAvailable(AudioExportCodec codec) {
    return isPcm(codec) || FFmpegAudioEncoder::isAvailable(codec);
}

std::unique_ptr<AudioFileEncoder> AudioFileEncoder::create(AudioExportCodec codec) {
    if (isPcm(codec)) {
        return std::make_unique<PcmFileWriter>();
    }
    return std::make_unique<FFmpegAudioEncoder>();
}
