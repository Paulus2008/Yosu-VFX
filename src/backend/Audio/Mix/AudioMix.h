#pragma once

#include "SpeakerSends.h"

#include "backend/Animation/LevelAutomation.h"
#include "backend/Audio/Dsp/ChannelStrip.h"
#include "backend/Audio/Dsp/RoomResponse.h"
#include "backend/Audio/Spatial/SoundfieldRotation.h"
#include "backend/Audio/Spatial/SpatialTrack.h"
#include "backend/Audio/Spatial/SpeakerLayout.h"

#include <QJsonObject>

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

enum class AudioTrackMode {
    Stereo,  // left and right to the front pair, with pan
    // Mono and stereo sources: one object in the room (both channels mixed),
    // with position. Sources with more channels: a bed, every channel on its
    // own speaker (BedRouter), or a sound field (AmbisonicDecoder), which can
    // be turned.
    Surround,
    // Past the panner, straight to the chosen speakers (SpeakerSends): dialogue
    // on the centre, a drop on the LFE. Part of the bed in ADM files.
    Direct
};

// Low-pass of the LFE bus, so no mids or highs reach the subwoofer.
enum class LfeFilter { Off, Hz80, Hz120 };

// Mixer settings of one audio track (channel strip).
struct AudioTrackMix {
    static constexpr float MaximumGainDb = 24.0F;
    static constexpr float RoomSendOff = -60.0F;

    // Gate, equalizer, compressor and sub-harmonics, before the fader.
    StripSettings strip;
    // Fader, with keys; at LevelAutomation::MinimumDb silent (-inf dB).
    LevelAutomation gain{0.0F, MaximumGainDb};
    AudioTrackMode mode = AudioTrackMode::Stereo;
    // Stereo: -1 = left, 0 = centre, +1 = right (constant-power, unity at
    // centre).
    float pan = 0.0F;
    // Surround: position and radius, with keys. Kept while the mode is Stereo.
    SpatialTrack spatial;
    // Surround, mono and stereo sources: louder near the listener, quieter far
    // away (SpatialPosition::distanceGain()). Also on in projects from before
    // it existed.
    bool levelByDistance = true;
    // Surround, for sources with more than two channels: what they are, and
    // how a sound field is turned, with keys.
    MultichannelKind multichannel = MultichannelKind::Automatic;
    RotationTrack rotation;
    // What the track sends to the LFE, after its fader; for buses with one.
    LevelAutomation lfeSend;
    // Direct: where the track goes. Kept in the other modes.
    SpeakerSends speakers;
    // What the track sends to the room (AudioMix::room()), after its fader:
    // RoomSendOff .. +12 dB. By distance: a Surround track sends less the
    // closer it is to the listener.
    float roomSendDb = RoomSendOff;
    bool roomByDistance = false;
    // Channels of the source on their own, by bit in the order of its
    // ChannelLayoutDescriptor: switched off, and heard alone.
    std::uint16_t channelMutes = 0;
    std::uint16_t channelSolos = 0;
    // What is silent of a source with `count` channels, by bit. A solo of a
    // channel the source does not have silences nothing.
    static std::uint16_t channelMuteMask(std::uint16_t mutes, std::uint16_t solos, int count) noexcept {
        const std::uint32_t all = (std::uint32_t{1} << count) - 1U;
        const std::uint32_t others = (solos & all) != 0 ? ~std::uint32_t{solos} : 0U;
        return static_cast<std::uint16_t>((mutes | others) & all);
    }
    bool mute = false;
    bool solo = false;

    // The three kinds of keys a track has. Room: position and rotation, the
    // two things that say where a sound comes from.
    enum class Keys { Room, Gain, LfeSend };
    static constexpr std::array<Keys, 3> AllKeys{Keys::Room, Keys::Gain, Keys::LfeSend};
    std::vector<std::int64_t> keyFrames(Keys keys) const; // sorted, unique
    bool moveKey(Keys keys, std::int64_t from, std::int64_t to);
    // KeyframeTrack::shift() of all keys.
    void shiftKeys(std::int64_t from, std::int64_t distance);

    // Puts the track in the room, which makes a Stereo track a Surround track:
    // KeyedValues::edit().
    void moveInRoom(std::int64_t frame, const SpatialPosition& position, bool autoKey);
    void turnField(std::int64_t frame, const SoundfieldRotation& rotation, bool autoKey);
    // Another mode. A track that is Direct for the first time goes to the centre
    // of `layout`, without one to left and right, so it is not suddenly silent.
    void setMode(AudioTrackMode wanted, SpeakerLayout layout);

    bool operator==(const AudioTrackMix& other) const {
        return strip == other.strip && speakers == other.speakers && roomSendDb == other.roomSendDb &&
               roomByDistance == other.roomByDistance && levelByDistance == other.levelByDistance && gain == other.gain && mode == other.mode && pan == other.pan &&
               spatial == other.spatial && multichannel == other.multichannel &&
               rotation == other.rotation && lfeSend == other.lfeSend &&
               channelMutes == other.channelMutes && channelSolos == other.channelSolos &&
               mute == other.mute && solo == other.solo;
    }
};

// The audio mix of the timeline: one strip per audio track, the room they send
// to, the master (gain, equalizer, LFE filter, limiter) and the channel layout
// of the mix bus. Plain data, saved with the project;
// AudioMixPlan turns it into what playback and export mix with, so what is
// heard is what is exported.
// The monitoring volume of the editor is separate and never exported.
class AudioMix final {
public:
    // At or below this a fader is silent (-inf dB).
    static constexpr float MinimumGainDb = LevelAutomation::MinimumDb;
    static constexpr float MaximumGainDb = AudioTrackMix::MaximumGainDb;

    void setTrack(int trackId, const AudioTrackMix& mix);
    // A new strip for a track that has none yet. Valid until the next change.
    const AudioTrackMix& track(int trackId) const;
    // The strips that differ from a new one.
    const std::map<int, AudioTrackMix>& tracks() const noexcept { return tracks_; }
    void setMasterGainDb(float gainDb);
    float masterGainDb() const noexcept { return masterGainDb_; }

    void setLayout(SpeakerLayout layout) noexcept { layout_ = layout; }
    SpeakerLayout layout() const noexcept { return layout_; }
    void setLfeFilter(LfeFilter filter) noexcept { lfeFilter_ = filter; }
    LfeFilter lfeFilter() const noexcept { return lfeFilter_; }
    // True-peak ceiling of the master limiter in dBTP; none: no limiter.
    // New projects have it, projects from before it existed do not.
    void setLimiterCeiling(std::optional<float> dbtp) noexcept;
    std::optional<float> limiterCeiling() const noexcept { return limiterCeiling_; }
    void setEq(const EqSettings& eq) noexcept { eq_ = eq.clamped(); }
    const EqSettings& eq() const noexcept { return eq_; }
    void setRoom(const RoomSettings& room) noexcept { room_ = room.clamped(); }
    const RoomSettings& room() const noexcept { return room_; }
    // The project's frame rate changed: all keys keep their time.
    void rescaleKeys(const FrameRate& from, const FrameRate& to);

    // Linear gain of a track: fader, mute, solo (any soloed track silences
    // the unsoloed ones) and master. A fader with keys is not part of it: the
    // mix follows it over time.
    float trackLevel(int trackId) const;
    // trackLevel() with the pan of a Stereo track: left and right.
    std::array<float, 2> trackGains(int trackId) const;

    static float decibelsToGain(float gainDb);
    static float gainToDecibels(float gain);

    QJsonObject toJson() const;
    static AudioMix fromJson(const QJsonObject& object);

    bool operator==(const AudioMix& other) const {
        return tracks_ == other.tracks_ && masterGainDb_ == other.masterGainDb_ &&
               layout_ == other.layout_ && lfeFilter_ == other.lfeFilter_ &&
               limiterCeiling_ == other.limiterCeiling_ && eq_ == other.eq_ && room_ == other.room_;
    }
    bool operator!=(const AudioMix& other) const { return !(*this == other); }

private:
    std::map<int, AudioTrackMix> tracks_;
    float masterGainDb_ = 0.0F;
    SpeakerLayout layout_ = SpeakerLayout::Stereo;
    LfeFilter lfeFilter_ = LfeFilter::Hz120;
    std::optional<float> limiterCeiling_ = -1.0F;
    EqSettings eq_;
    RoomSettings room_;
};
