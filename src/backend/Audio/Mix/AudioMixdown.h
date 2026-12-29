#pragma once

#include "AudioMix.h"

#include "backend/Audio/Dsp/ChannelStrip.h"
#include "backend/Audio/Dsp/ConvolutionReverb.h"
#include "backend/Audio/Spatial/AmbisonicDecoder.h"
#include "backend/Audio/Spatial/BedRouter.h"
#include "backend/Audio/Spatial/SpatialPanner.h"
#include "backend/Audio/Spatial/SpeakerLayout.h"
#include "backend/Time/RationalTime.h"

#include <QString>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

// The one mix of the timeline: AudioMixPlan says what is mixed, the mix
// functions below do it. Playback (AudioMixer, from its streams) and every
// export (OfflineMix, from the files) use the same plan and functions.

// One timeline clip of a mix, in samples of the mix rate.
struct AudioMixdownClip {
    QString sourcePath;
    qint64 startSample = 0;        // first timeline sample of the clip
    qint64 endSample = 0;          // one past the last
    qint64 sourceStartSample = 0;  // in-point in the source
    float gain = 1.0F;             // of the clip alone; the strip comes with the track
    // Keys of the clip volume (timeline frames; without any it is in `gain`),
    // and its fades: put on the samples as they are read, before the strip.
    LevelAutomation volume;
    qint64 fadeInSamples = 0;
    qint64 fadeOutSamples = 0;
    int trackId = -1;
    // Which sound of the file (AudioSourceRef::stream).
    int sourceStream = -1;
    // Free for the caller: which of its clips this is (build() reorders).
    std::size_t sourceIndex = 0;

    // A clip given in timeline frames (TimelineClip / AudioMixerClip), with
    // the exact frame → sample rounding playback and export share.
    void setLevel(const LevelAutomation& level, qint64 fadeInFrames, qint64 fadeOutFrames, const FrameRate& frameRate,
                  int sampleRate);
    bool isRamped() const noexcept { return volume.isAnimated() || fadeInSamples > 0 || fadeOutSamples > 0; }
    static AudioMixdownClip fromFrames(const QString& sourcePath, qint64 startFrame,
                                       qint64 durationFrames, qint64 sourceStartFrame,
                                       const FrameRate& frameRate, int sampleRate);
};

// What a surround track sends into the room: a mono source is one object with
// the radius as its size, a stereo source two points that the radius sets
// apart (SpatialPosition::stereoHalf()).
enum class ObjectPart : std::uint8_t { Centre, Left, Right };
constexpr int ObjectParts = 3;
SpatialPosition objectPosition(const SpatialPosition& track, ObjectPart part) noexcept;

// One track of a mix: a run of clips and the strip resolved for the bus.
struct AudioMixdownTrack {
    int trackId = -1;
    std::size_t firstClip = 0;
    std::size_t clipCount = 0;
    AudioTrackMode mode = AudioTrackMode::Stereo;
    // Fader, mute, solo and master; 0 = the track is silent.
    float level = 1.0F;
    // A fader with keys is not in `level`: it is applied to the clips as they
    // are read, so everything after it (panner, sends, objects) follows.
    LevelAutomation fader;
    std::array<float, 2> sides{}; // Stereo: level times pan
    // Direct: level times send, of the left and the right channel of the source.
    std::array<SpatialPanner::Gains, 2> speakers{};
    StripPlan strip; // before the fader
    // Surround without keys: the speakers of each part (the objects carry the
    // level).
    std::array<SpatialPanner::Gains, ObjectParts> gains{};
    // The same for the two bars of its meter: the louder side is 1.
    std::array<std::array<float, 2>, ObjectParts> meterSides{};
    bool animated = false; // Surround with keys: evaluated while mixing
    // Surround: the objects carry the level of their distance, too. Both parts
    // of a stereo source have that of the track.
    bool levelByDistance = false;
    float distanceGain = 1.0F; // without keys
    SpatialTrack spatial;
    // Surround, sources with more than two channels.
    MultichannelKind multichannel = MultichannelKind::Automatic;
    AmbisonicDecoder::Gains field{}; // of a sound field that keeps still
    bool turning = false;            // with keys: evaluated while mixing
    RotationTrack rotation;
    // Send to the LFE bus, linear: level times send. With keys the send is
    // evaluated while mixing. 0 without one, and on a bus without LFE.
    float lfeGain = 0.0F;
    bool lfeAnimated = false;
    LevelAutomation lfeSend;
    // Send to the room, linear: level times send; with `spatial` keys and a
    // send by distance the distance is evaluated while mixing.
    float roomGain = 0.0F;
    bool roomByDistance = false;
    // Channels of the source that are switched off or not soloed: bit n is
    // channel n. Which ones a solo leaves depends on the source, so both
    // masks are here; channelMuteMask() is what is silent.
    std::uint16_t channelMutes = 0;
    std::uint16_t channelSolos = 0;
    std::uint16_t channelMuteMask(int channels) const noexcept {
        return AudioTrackMix::channelMuteMask(channelMutes, channelSolos, channels);
    }
    // Whether both put the same sound on the bus in the same way.
    bool placesAs(const AudioMixdownTrack& other) const noexcept;
};

// Clips and strips resolved for one bus layout and rate. Immutable while it
// is mixed; the timeline mixer hands it to the audio thread as a snapshot.
struct AudioMixPlan {
    SpeakerLayout layout = SpeakerLayout::Stereo;
    FrameRate frameRate{24, 1};
    int sampleRate = 48000;
    const SpatialPanner* panner = nullptr; // of `layout`
    const BedRouter* beds = nullptr;       // of `layout`
    const AmbisonicDecoder* fields = nullptr; // of `layout`
    int lfeChannel = -1;                   // in the bus; -1: none
    // Master stage after the mix (LfeCrossover, MasterLimiter); 0: off.
    float lfeCutoffHz = 0.0F;
    float limiterCeiling = 0.0F; // linear
    EqCurve eq; // of the master, after the LFE filter
    // The room the tracks send to. build() leaves `room` empty: the response
    // takes time to calculate, whoever mixes decides on which thread
    // (RoomFilters(makeRoomResponse(..))). Without it the sends are not heard.
    RoomSettings roomSettings;
    std::shared_ptr<const RoomFilters> room;
    bool sendsToRoom() const noexcept;
    std::vector<AudioMixdownClip> clips;   // grouped by track
    std::vector<AudioMixdownTrack> tracks;

    static AudioMixPlan build(std::vector<AudioMixdownClip> clips, const AudioMix& mix,
                              const FrameRate& frameRate, int sampleRate);
};

// Source frames of the clips of a mix. read() writes `frames` interleaved
// frames of clip `clip` (index into AudioMixPlan::clips) from source frame
// `sourceFrame` on into `output`, silence where the source has none, and
// returns their channels: what the source has (at most MaxSourceChannels). A
// Stereo track folds them in the mix, so its channels can be switched too and
// a change of the mode needs no other stream.
// The playback mixer reads from its streams (lock-free, on the audio thread),
// the export from decoded sources.
class AudioClipReader {
public:
    virtual ~AudioClipReader() = default;
    virtual SourceChannels read(std::size_t clip, qint64 sourceFrame, int frames,
                                float* output) = 0;
};

// The loudest samples of a track after its level: left and right (a mono
// source: on both), and every channel of the source on its own; and how far
// its gate and compressor turned it down.
struct AudioTrackPeaks {
    std::array<float, 2> sides{};
    std::array<float, MaxSourceChannels> channels{};
    ChannelStrip::Reduction reduction;
};

// Sees what one track puts on the bus, block by block, while it is mixed.
class TrackBusTap {
public:
    virtual ~TrackBusTap() = default;
    virtual void take(std::size_t track, const AudioBusView& bus, qint64 timelineSample, int frames) noexcept = 0;
};

constexpr int MixScratchChannels = 2 * MaxSourceChannels + ObjectParts + 2 + MaxSpeakers;

// The way from one plan to the next while it is heard: a track that is
// dragged, a fader that is turned. Over Frames samples what a track plays goes
// from the places and levels it had to the new ones; at once would click.
struct PlanChange {
    static constexpr int Frames = 512;

    const AudioMixPlan* from = nullptr; // of the same layout, frame and sample rate; null: no change
    int done = 0;                       // samples since the change
    float* scratch = nullptr;           // frames * MixScratchChannels values
};

// What the mix functions work with besides the plan: memory of the caller.
struct MixWork {
    float* scratch = nullptr; // frames * MixScratchChannels values
    // The memory of each track's processing, by index into plan.tracks. Null:
    // no track is processed.
    ChannelStrip* const* strips = nullptr;
    float* room = nullptr; // `frames` values, raised by what the tracks send to the room
    TrackBusTap* tap = nullptr;
    // The mono sum of one track after its processing, before its fader: raised.
    int heardTrack = -1;
    float* heard = nullptr;
    PlanChange change;
};

// Adds `frames` samples of track `track` (index into plan.tracks) from
// `timelineSample` on to `bus` (plan.layout); false if it had nothing to add.
// Sample-accurate: output sample s of a clip is source sample
// s - startSample + sourceStartSample. Not clamped. `peaks`, when given, is
// raised. With `objects` the objects of a Surround track go there (one run of
// `frames` per ObjectPart, overwritten, level applied) instead of to the
// speakers; panObject() puts one of them on the speakers.
//
// Keys are evaluated on a fixed grid of the timeline (every
// SpatialGridSamples), the gains run linearly in between: the result does
// not depend on how a caller cuts its blocks. No allocation, no lock.
constexpr int SpatialGridSamples = 64;
bool mixAudioTrack(const AudioMixPlan& plan, std::size_t track, AudioClipReader& reader,
                   qint64 timelineSample, int frames, const AudioBusView& bus, const MixWork& work,
                   float* objects = nullptr, AudioTrackPeaks* peaks = nullptr);
void panObject(const AudioMixPlan& plan, std::size_t track, ObjectPart part, const float* object,
               qint64 timelineSample, int frames, const AudioBusView& bus) noexcept;

// All tracks into `bus` (overwritten), one after the other on a bus of its own
// first. `trackPeaks`, when given, has one entry per track and is raised by
// its peaks.
void mixAudioTracks(const AudioMixPlan& plan, AudioClipReader& reader, qint64 timelineSample,
                    int frames, const AudioBusView& bus, const MixWork& work,
                    AudioTrackPeaks* trackPeaks = nullptr);
void addBus(const AudioBusView& from, int frames, const AudioBusView& to) noexcept;
