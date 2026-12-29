#pragma once

#include "SequentialClipReader.h"
#include "backend/Audio/Master/BandLimiter.h"
#include "backend/Audio/Master/BusDelay.h"
#include "backend/Audio/Master/LfeCrossover.h"
#include "backend/Audio/Master/LoudnessMeter.h"
#include "backend/Audio/Master/MasterLimiter.h"
#include "backend/Audio/Mix/AudioMixdown.h"

#include <QString>

#include <functional>
#include <memory>
#include <vector>

// The timeline mix for exports, block by block from the files: the plan, mix
// functions and master stage of playback without its real-time parts. Video
// and audio export both read from it. Memory is one block of the bus (two
// per track with stems) plus the decoders of the clips that sound, however
// long the timeline is. One thread uses it at a time.
class OfflineMix final {
public:
    static constexpr int BlockFrames = 1024;

    enum class Form {
        Mix,    // the channels of the output
        Objects // a bed in the plan's layout, then the objects of the surround
                // tracks, a mono channel each (for ADM files)
    };
    // One object channel: a part of a track (index into plan().tracks).
    struct Object {
        std::size_t track = 0;
        ObjectPart part = ObjectPart::Centre;
    };

    // `output`: the plan's layout, or Stereo for its downmix (Form::Mix).
    // The limiter works on what is written: on the downmix, if that is it.
    OfflineMix(AudioMixPlan plan, SpeakerLayout output, Form form = Form::Mix);

    const AudioMixPlan& plan() const noexcept { return plan_; }

    // Opens every audible source once: a missing file fails before anything
    // is written. False with `error` set. Call it before the first render().
    bool checkSources(QString* error);
    // The object channels in their order, tracks ascending: one for the mono
    // sources of a surround track, two for its stereo sources. Beds and
    // stereo tracks are part of the bed.
    const std::vector<Object>& objects() const noexcept { return objects_; }
    int outputChannels() const noexcept {
        return speakerCount(output_) + static_cast<int>(objects_.size());
    }

    // What one track (index into plan().tracks) contributes to the block,
    // interleaved like the output, with the gain of the limiter: the stems
    // add up to the block. Called for the audible tracks only.
    using StemSink = std::function<void(std::size_t track, const float* interleaved)>;
    // A gain on everything, before the limiter (loudness normalisation). Holds
    // from the next restart() on: set it before the first render().
    void setTrim(float gain) noexcept { trim_ = gain; }
    // Writes the mix at [timelineSample, + frames) (<= BlockFrames) to
    // `interleaved`; blocks in timeline order. False with error() set when a
    // source cannot be decoded.
    bool render(qint64 timelineSample, int frames, float* interleaved,
                const StemSink& stems = nullptr);
    QString error() const { return reader_.error(); }
    // Of everything rendered so far, after the limiter.
    Loudness loudness() const noexcept { return meter_.result(); }

private:
    // A signal on its way through the master stage.
    struct Line {
        Line(int channels, int latency);
        std::vector<float> samples; // planar, BlockFrames per channel
        AudioBusView view;
        std::unique_ptr<ConvolutionReverb> reverb; // where a room is heard on it
        LfeCrossover crossover;
        EqFilter eq;
        BandLimiter band;
        BusDelay delay;
    };

    // How far the mix runs ahead of what is written.
    int latency() const noexcept { return BandLimiter::Latency + limiter_.latency(); }
    // Mixes [timelineSample, + frames) into the lines, folded to the output,
    // ready for the limiter.
    void mix(qint64 timelineSample, int frames, bool stems);
    void restart(qint64 timelineSample, bool stems);

    AudioMixPlan plan_;
    SpeakerLayout output_;
    Form form_;
    SequentialClipReader reader_;
    std::vector<Object> objects_;
    MasterLimiter limiter_;
    LoudnessMeter meter_;
    Line sum_;                 // what the limiter hears: the whole mix
    std::vector<Line> stems_;  // per track, with stems only
    std::vector<Line> bed_;    // Form::Objects: bed, then the objects
    std::vector<std::unique_ptr<ChannelStrip>> strips_; // per track; null: not processed
    std::vector<ChannelStrip*> stripOfTrack_;           // the same, as MixWork wants them
    std::vector<float> track_;   // one track on the bus
    std::vector<float> trackRoom_; // what it sends to the room
    std::vector<float> room_;      // and all of them
    std::vector<float> objectRuns_; // and its objects, by part
    std::vector<float> scratch_;
    std::vector<float> stemSamples_;
    float trim_ = 1.0F;
    qint64 next_ = -1; // sample the next render() starts at
};
