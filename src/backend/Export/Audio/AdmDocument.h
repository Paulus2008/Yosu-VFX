#pragma once

#include "backend/Audio/Stream/OfflineMix.h"

#include <QByteArray>
#include <QString>

#include <map>
#include <vector>

// The chunks that say what the channels of a BWF file are (ITU-R BS.2088).
struct AdmChunks {
    QByteArray chna;
    QByteArray axml;
};

// For a file with nothing but the speakers of `layout`: names them by the
// common definitions of BS.2094.
AdmChunks speakerChunks(SpeakerLayout layout);

// The Audio Definition Model (ITU-R BS.2076) of an export with objects, in
// the form of the Dolby Atmos Master ADM Profile:
//
//   channels 1 ..   the bed in the order of the profile (L R C LFE Lss Rss Lrs
//                   Rrs Lts Rts), one DirectSpeakers channel per speaker
//   then            one Objects channel per object of OfflineMix. The profile
//                   has no wide speakers: Lw and Rw of 9.x become objects
//                   that stand where the speakers do
//
// One programme; every object, the bed first, has a content of its own.
// Positions are x, y, z of the panner, the radius of a mono source its size.
// The profile lets an object jump to the position of a block (ramped over
// 5 ms), so a moving one gets a block wherever it has moved a little, on a
// grid of 512 samples at 48 kHz.
class AdmDocument final {
public:
    // Limits of the profile.
    static constexpr int MaximumChannels = 128;
    static constexpr int MaximumObjects = 118;

    AdmDocument(const AudioMixPlan& plan, const std::vector<OfflineMix::Object>& objects,
                const std::map<int, QString>& trackNames, int bitDepth);

    int channels() const noexcept { return static_cast<int>(sources_.size()); }
    int objects() const noexcept { return static_cast<int>(objects_.size()); }
    const FrameRate& frameRate() const noexcept { return frameRate_; }
    // Per channel of the file the channel of OfflineMix it takes.
    const std::vector<int>& sources() const noexcept { return sources_; }

    QByteArray chna() const;
    // The loudness is left out (bext has it): it holds for one rendering of
    // the objects only.
    QByteArray axml(qint64 frames) const;

private:
    struct Object {
        QString name;
        SpatialTrack track;
        ObjectPart part = ObjectPart::Centre;
    };

    SpeakerLayout layout_;
    FrameRate frameRate_;
    int sampleRate_;
    int bitDepth_;
    std::vector<int> sources_;
    std::vector<int> bed_; // per bed channel its atmosBedSpeaker()
    std::vector<Object> objects_;
};
