#pragma once

#include "backend/Audio/Mix/AudioMix.h"
#include "backend/Audio/Decode/AudioSourceRef.h"
#include "AudioTap.h"
#include "DeviceLatencyEstimator.h"
#include "DirectOutput.h"
#include "ShuttleAudio.h"
#include "backend/Audio/Master/BandLimiter.h"
#include "backend/Audio/Master/BusDelay.h"
#include "backend/Audio/Master/LfeCrossover.h"
#include "backend/Audio/Master/LoudnessMeter.h"
#include "backend/Audio/Master/MasterLimiter.h"
#include "backend/Audio/Meter/LaneEnvelopes.h"
#include "backend/Audio/Mix/AudioMixdown.h"
#include "backend/Audio/Spatial/BinauralRenderer.h"

#include "backend/Time/RationalTime.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>

#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

class AudioStream;
class AudioStreamWorker;
class QAudioSink;
class QMediaDevices;
class MixerIoDevice;
class QThread;
class QTimer;

// One clip of the mix schedule. Positions are in timeline frames; the mixer
// converts them to samples with the configured frame rate.
struct AudioMixerClip {
    int id = -1;
    QString sourcePath;
    qint64 startFrame = 0;
    qint64 durationFrames = 0;
    qint64 sourceStartFrame = 0;
    LevelAutomation volume{0.0F, AudioMix::MaximumGainDb}; // keys: timeline frames
    qint64 fadeInFrames = 0;
    qint64 fadeOutFrames = 0;
    // Timeline track (channel strip of the AudioMix).
    int trackId = -1;
    // Which sound of the file (AudioSourceRef::stream).
    int sourceStream = -1;

    bool operator==(const AudioMixerClip& other) const {
        return id == other.id && sourcePath == other.sourcePath && startFrame == other.startFrame &&
               durationFrames == other.durationFrames && sourceStartFrame == other.sourceStartFrame &&
               volume == other.volume && fadeInFrames == other.fadeInFrames &&
               fadeOutFrames == other.fadeOutFrames && trackId == other.trackId && sourceStream == other.sourceStream;
    }
    bool operator!=(const AudioMixerClip& other) const { return !(*this == other); }
};

// Timeline audio mixer and master clock.
//
// All scheduled clips are mixed into one stream, pulled by the QAudioSink of the
// system output or by a DirectOutput (setDirectDevice()). The number of samples the device has actually played since start() is the
// playback position: positionUs() = start + played samples / sample rate.
// The timeline playhead is derived from this clock, and video presentation
// compares frame ptsUs against it.
//
// The sink lives on its own audio output thread (time-critical priority):
// Qt's pull mode calls readData() on the thread of the sink, so on the GUI
// thread a busy event loop starved the device. The output thread publishes
// the sink's played position every 2 ms; the clock (GUI thread) reads only
// those atomics, never the sink.
//
// Sources are streamed, not decoded into memory: every clip near the
// playhead ([playhead - 0.5 s, playhead + 3 s]) has its own AudioStream (2 s
// ring at the mixer rate), filled by one decode worker. A clip whose stream
// has not got the frames yet (underrun) is silent for them; the sample
// counter, and so the clock, runs on unchanged and the clip stays in sync.
// start() cues the streams at the playhead and waits for them at most
// StartWaitMs. Mixing is mixAudioTracks(), the same function the export uses.
//
// The mix bus has the layout of the project (AudioMix::layout, up to ten
// channels). Its master stage is that of the export: LFE filter, band limit, true-peak
// limiter, loudness meter. The limiter looks ahead, so the mix runs its
// latency ahead of the output and the clips stay where they are in time.
// A 5.1 or 7.1 bus goes to a system output with these channels as it is. A
// device the user picked for direct output (DirectOutput) gets every bus it has
// the channels for, 7.1.2 and 9.x too, each on the output the user gave it; it is
// taken while playing only, and on failure the system output takes over.
// Everywhere else a surround bus is monitored in stereo, as the ITU downmix
// (speakers) or binaurally (headphones), see MonitorMode. A stereo bus is
// never touched.
//
// The audio thread (render) takes no lock, does no I/O and allocates nothing:
// the schedule (AudioMixPlan with strips, keys and layout, streams, binaural
// filters) is an immutable snapshot the GUI thread publishes through an atomic
// pointer and frees once the audio thread has moved on (hazard pointer);
// levels are atomics.
//
// The device latency (processed vs. audible samples) is measured again on
// every output change: a new default device (headphones, Bluetooth), a backend
// reset of the sink (handled by reopening it once) and a resume after an
// underrun. The clock stays monotonic across all of them. A new device with
// another sample rate gets new streams at that rate, cued at the position.
//
// Without a usable audio output (no device, sink error that a reopen does not
// fix) the mixer falls back to a monotonic wall clock, so playback still works.
class AudioMixer final : public QObject {
public:
    // Longest wait in start() for the streams at the playhead.
    static constexpr int StartWaitMs = 150;

    using StatusHandler = std::function<void(const QString&)>;

    // How a surround bus is heard on a stereo output.
    enum class MonitorMode {
        Downmix, // ITU-R BS.775, for speakers; what a stereo export contains
        Binaural // speakers around the measured head of a SOFA file, for headphones
    };

    // How this listener hears every player of the program: a matter of the
    // machine, neither of the project nor of an export.
    struct Monitoring {
        MonitorMode mode = MonitorMode::Downmix;
        QString hrtfFile;            // empty: the built-in head
        DirectOutput::Target output; // empty: the output of the system
    };

    explicit AudioMixer(QObject* parent = nullptr);
    ~AudioMixer() override;

    // Timeline timebase of the clip frame positions (exact, e.g. 24000/1001).
    void setFrameRate(const FrameRate& rate);
    FrameRate frameRate() const noexcept;
    int sampleRate() const noexcept;
    // Monitoring volume of the editor (not part of the mix, not exported).
    void setMasterVolume(float volume);
    // Channel strips, master and layout of the timeline mix (applied while
    // mixing). A new layout reopens the device when it can play it directly.
    void setMix(const AudioMix& mix);
    AudioMix mix() const;
    // Like the volume a matter of the listener, not of the mix.
    void setMonitoring(const Monitoring& monitoring);
    void setMonitorMode(MonitorMode mode);
    MonitorMode monitorMode() const noexcept { return monitorMode_; }
    // SOFA file for Binaural; empty: the built-in set. A file that cannot be
    // used is reported (status) and replaced by the built-in set.
    void setHrtfFile(const QString& path);
    // Head responses are read on a worker thread; until they are there a
    // surround mix is heard as its downmix.
    bool isBinauralReady() const noexcept { return binauralFilters_ != nullptr; }
    // Devices for direct output with their outputs, and the one to use: empty for the default
    // output of the system. A device that cannot be used is reported (status).
    std::vector<DirectOutput::Device> directDevices() const { return direct_->devices(); }
    std::vector<QString> directOutputs(const QString& id) const { return direct_->outputs(id); }
    void setDirectDevice(const QString& id, std::vector<int> routing = {}); // DirectOutput::Target
    // The mix goes, or will go when it plays, to the picked device.
    bool isDirect() const noexcept { return directFormat_.has_value(); }
    // What render() writes: the bus layout on a matching device, else Stereo.
    SpeakerLayout outputLayout() const noexcept { return outputLayout_; }

    // Peak levels (linear) of what was heard since the previous call: per track
    // after its strip (left and right, or an object on both) and of every channel
    // of the bus after the master stage, before monitoring. What is mixed but
    // still on its way through the device comes with a later call. Shuttle and
    // scrubbing show the bus only.
    struct Levels {
        std::map<int, std::array<float, 2>> tracks;
        // The channels of their sources on their own (same place and level).
        std::map<int, std::array<float, MaxSourceChannels>> channels;
        // How far gate and compressor turned the tracks down, linear.
        std::map<int, ChannelStrip::Reduction> reductions;
        // What the files under the playhead have, by track.
        std::map<int, SourceChannels> sources;
        SpeakerLayout layout = SpeakerLayout::Stereo;
        SpeakerLayout output = SpeakerLayout::Stereo; // outputLayout()
        std::array<float, MaxSpeakers> master{};
        float limiterGain = 1.0F; // smallest since the previous call
        Loudness loudness;
    };
    Levels takeLevels();

    // --- What the editor looks at and tries out; none of it is in the project ---

    // One signal for a spectrum: mono, after the processing of the track
    // (before its fader), or the finished master. readAnalysed() takes what has
    // come since; what nobody reads is dropped.
    static constexpr int Master = -2; // instead of a track id
    static constexpr int Nothing = -1;
    void setAnalysed(int trackId);
    std::size_t readAnalysed(float* samples, std::size_t count) noexcept { return analysed_.read(samples, count); }
    // Only what one band of an equalizer works on; band -1: all is as it was.
    void auditionBand(int trackId, int band);
    // Tracks whose speaker channels are measured for the lanes of the timeline.
    void setWatchedTracks(std::vector<int> trackIds);
    bool popLaneBin(LaneBin* bin) noexcept { return lanes_.pop(bin); }
    // Speakers of the bus that are not heard, by channel. Meters go on.
    void setSilentSpeakers(std::uint32_t channels);

    // The finished mix, before monitoring and its volume, for a video output.
    const std::shared_ptr<AudioTap>& tap() const noexcept { return tap_; }

    // Starts the loudness measurement again (it runs on over pauses).
    void resetLoudness() noexcept { resetLoudness_.store(true, std::memory_order_relaxed); }
    void setStatusHandler(StatusHandler handler);
    // Disables the audio device (tests, headless runs): the clock is then a
    // wall clock and render() is only called explicitly.
    void setOutputEnabled(bool enabled);

    void setClips(std::vector<AudioMixerClip> clips);
    // Positions the streams for playback from `timelineSample` and waits up
    // to `timeoutMs` until every clip at that point has 100 ms buffered (or
    // its end). True if all are ready. start() calls it with StartWaitMs.
    bool cue(qint64 timelineSample, int timeoutMs);

    // Starts mixing and the clock at the given timeline position. `speed`:
    // timeline time per real time, negative = backward. Any speed but 1 plays
    // through ShuttleAudio (stereo, pitch kept, silent beyond 4x); the clock
    // counts played samples as ever.
    void start(qint64 timelinePositionUs, double speed = 1.0);
    // While stopped: a short loop of the sound at this position (playhead
    // dragged). The output closes again shortly after the last call.
    void scrub(qint64 timelinePositionUs);
    // Ends playback or scrubbing and frees the output at once.
    void stop();
    bool isRunning() const noexcept;
    // Current master position in timeline microseconds. Monotonic in the
    // direction of play while running; the last position after stop().
    qint64 positionUs();
    // True once the audio device delivers samples and its played-sample
    // count drives positionUs().
    bool isAudioMaster() const noexcept;
    // Current device latency estimate, and how often it was (re)measured.
    qint64 deviceLatencyUs() const noexcept;
    int latencyMeasurements() const noexcept;
    // The audio output went away or changed (QMediaDevices, sink reset):
    // reopens the sink on the current default device, keeps the clock
    // position and measures the latency again. Public for tests.
    void handleOutputChange(const QString& reason);

    // Mixes `frames` frames starting at the timeline sample position into
    // `output` (interleaved in outputLayout(), overwritten). Called by the audio device;
    // public for tests. One caller at a time (the stream consumer).
    void render(qint64 timelineSample, float* output, int frames);
    // Serves `path` from memory (interleaved stereo at sampleRate()) instead
    // of the file. Tests.
    void setSourceSamplesForTesting(const QString& path, std::vector<float> samples);
    // Another device than the ones of the system. Tests.
    void setDirectOutputForTesting(std::unique_ptr<DirectOutput> output);
    // Switches the mixer rate as a device with another rate would (no
    // device needed): the streams are rebuilt at the new rate. Tests.
    void setSampleRateForTesting(int sampleRate);

    // Diagnostics: device callbacks on the thread that owns the mixer (the
    // GUI thread) and on any other thread since construction; streams
    // alive; frames the clips were silent for because their stream had not
    // got them yet (summed over the streams alive); how long the last
    // start() waited for its streams.
    struct DeliveryThreads {
        qint64 ownerThread = 0;
        qint64 otherThread = 0;
    };
    DeliveryThreads deliveryThreads() const noexcept;
    int activeStreamCount() const noexcept;
    qint64 sourceUnderrunFrames() const;
    qint64 lastStartWaitUs() const noexcept;

private:
    struct Snapshot;
    class SnapshotClipReader;
    // The levels of one rendered block, of one track or of the bus (target
    // Master: `peaks.channels` are its channels). `sample` counts delivered
    // samples, as the clock does.
    struct Measured {
        qint64 sample = 0;
        int target = Nothing;
        SpeakerLayout layout = SpeakerLayout::Stereo;
        float limiterGain = 1.0F;
        AudioTrackPeaks peaks;
    };

    static constexpr int RenderBlockFrames = MasterLimiter::MaximumFrames;

    qint64 cueFrames() const noexcept { return sampleRate_ / 10; }
    qint64 usToSample(qint64 us) const noexcept;
    // GUI thread: streams for the clips around `timelineSample` (created,
    // cued at that point, released when out of the window); republishes the
    // snapshot when anything changed or `forceSnapshot`.
    void updateStreams(qint64 timelineSample, bool forceSnapshot);
    void dropAllStreams();
    // After a rate change: rescale the positions, stream again at the rate.
    void realignToRate(int previousRate, qint64 positionUs);
    // `mixChanged`: clips, strips, rate or layout, not only the window of the streams.
    void publishSnapshot(bool mixChanged = true);
    // The clips of `clips_` as the mix functions want them.
    AudioMixdownClip mixdownClip(std::size_t index) const;
    // Everything ShuttleAudio plays, brought up to date.
    void updateShuttlePlan();
    bool deviceAvailable() const;
    void endScrub();
    qint64 travelledUs(qint64 realUs) const noexcept;
    void collectSnapshots();
    Snapshot* acquireSnapshot() noexcept;
    // Audio thread: what render() mixes now. A new snapshot comes in over
    // PlanChange::Frames, and no other one meanwhile; `jumped`: at once.
    Snapshot* nextSnapshot(bool jumped) noexcept;
    void reportFailedStreams();
    // Format and layout for the picked device, or else for the default output;
    // returns whether the sample rate changed.
    bool chooseOutput();
    bool chooseDirectFormat();
    std::vector<int> routingFor(SpeakerLayout layout) const;
    void chooseFormatFor(const QAudioDevice& device);
    // The layout `device` gets for the current mix.
    SpeakerLayout outputLayoutFor(const QAudioDevice& device) const;
    // The layout the mix is rendered in: that of the project, but for
    // headphones a stereo project with a track in the room gets a virtual room
    // (SpeakerLayout::Headphones).
    // Two channels cannot say what is behind or above. Only listening:
    // meters show the project, and an export never sees it.
    SpeakerLayout heardLayout() const;
    AudioMix heardMix() const; // mix() in heardLayout()
    // The loaded head, if it is wanted and fits the mix as it is heard now.
    std::shared_ptr<const BinauralFilters> ears() const;
    // GUI thread: head responses for the current layout, rate and file; loads
    // them if they are wanted and not there.
    void updateBinauralFilters();
    // The same for the room the tracks send to.
    void updateRoom();
    // Audio thread: `frames` of the finished bus. Reads the sources latency()
    // ahead of what comes out.
    void renderBus(Snapshot& snapshot, qint64 mixSample, int frames, const AudioBusView& bus) noexcept;
    void monitor(const Snapshot& snapshot, const AudioBusView& bus, int frames,
                 float* output) noexcept;
    void analyseMaster(const AudioBusView& bus, SpeakerLayout layout, int frames) noexcept;
    void writeTap(const AudioBusView& bus, SpeakerLayout layout, int frames) noexcept;
    // The open output, of either kind.
    bool hasOutput() const noexcept { return sink_ != nullptr || directRunning_; }
    void startOutput();
    void startSink();
    void startDirect();
    // The picked device does not work: on to the default output.
    void refuseDirect(const QString& reason);
    void stopOutput();
    void releaseOutput();
    void beginClockSegment(qint64 timelinePositionUs);
    // GUI thread: a state change reported by the output thread for the sink
    // of `generation` (with its error and played position at that moment).
    void handleSinkState(quint64 generation, int state, int error, qint64 processedUs);
    // Runs `work` on the audio output thread and waits for it.
    void runOnOutputThread(const std::function<void()>& work);
    // Output thread: publishes the sink position for the clock.
    void publishSinkState();
    void fallBackToWallClock(const QString& reason);
    qint64 samplesToUs(qint64 samples) const noexcept;
    // Audio thread: Qt asks for bytes of outputFormat_, both for the next
    // frames of the mix in outputLayout_.
    qint64 deliverAudio(char* data, qint64 maxBytes);
    void deliverMix(float* output, int frames);
    // Audio thread: the levels of shuttle or scrubbing.
    void measureShuttle() noexcept;
    // GUI thread: forgets what is measured and not taken.
    void dropLevels() noexcept;
    void notifyStatus(const QString& message);

    friend class MixerIoDevice;

    // Direct output: the picked device (empty: none), its format while it is
    // the one to use, and whether it failed since it was picked.
    std::unique_ptr<DirectOutput> direct_ = DirectOutput::create();
    QString directDevice_;
    std::vector<int> directRouting_;
    std::optional<DirectOutput::Format> directFormat_;
    bool directRefused_ = false;
    bool directRunning_ = false;
    // Format of the sink and layout of the output; written only while none runs.
    QAudioFormat outputFormat_;
    SpeakerLayout outputLayout_ = SpeakerLayout::Stereo;
    int sampleRate_ = 48000;
    FrameRate frameRate_{24, 1};
    bool outputEnabled_ = true;
    // Audio output thread and an object living on it; the sink, the source
    // device and the poll timer are created, used and deleted there only.
    // sink_ is written there inside runOnOutputThread() (the GUI thread
    // waits), so the GUI thread may test it for null.
    QThread* outputThread_ = nullptr;
    QObject* outputContext_ = nullptr;
    QTimer* sinkPollTimer_ = nullptr;
    QAudioSink* sink_ = nullptr;
    // Sink reports for the clock, published by the output thread.
    std::atomic<qint64> sinkProcessedUs_{0};
    std::atomic<qint64> sinkQueuedFrames_{0};
    // Increases with every new or released output; stale reports are ignored.
    quint64 sinkGeneration_ = 0;
    QMediaDevices* devices_ = nullptr;
    // Device the sink was opened on (empty without sink).
    QByteArray sinkDeviceId_;
    int lastSinkState_ = -1;
    // Reopen attempts after sink errors since the last successful delivery.
    int sinkRecoveries_ = 0;
    MixerIoDevice* ioDevice_ = nullptr;
    StatusHandler statusHandler_;

    // Schedule and streams (GUI thread).
    std::vector<AudioMixerClip> clips_;
    AudioMix mix_;
    MonitorMode monitorMode_ = MonitorMode::Downmix;
    // For the current layout, rate and file; null for Downmix and while loading.
    std::shared_ptr<const BinauralFilters> binauralFilters_;
    QString hrtfPath_;
    quint64 binauralRequest_ = 0; // the newest one counts
    bool binauralLoading_ = false;
    SpeakerLayout binauralLayout_ = SpeakerLayout::Stereo; // of that request
    int binauralRate_ = 0;
    // The room for the current settings, or the last one while the next is
    // calculated: one at a time, however fast a control is turned.
    std::shared_ptr<const RoomFilters> room_;
    RoomSettings roomSettings_;
    bool roomLoading_ = false;
    // What the audio thread remembers, handed from snapshot to snapshot.
    std::shared_ptr<ConvolutionReverb> reverb_;
    int reverbRate_ = 0;
    std::map<int, std::shared_ptr<ChannelStrip>> strips_; // by track, once processed
    int analysedTrack_ = Nothing;
    int auditionTrack_ = Nothing;
    int auditionedBand_ = -1;
    std::vector<int> watched_;
    std::unique_ptr<AudioStreamWorker> worker_;
    // Stream per clip key (clip id), with the path and rate it was made for.
    struct ClipStream {
        AudioSourceRef source;
        int sampleRate = 0;
        std::shared_ptr<AudioStream> stream;
    };
    std::map<qint64, ClipStream> streams_;
    QHash<QString, std::shared_ptr<const std::vector<float>>> testSources_;
    QSet<QString> reportedFailures_;
    // Last position cued or played from (window of the streams when stopped).
    qint64 windowSample_ = 0;
    QTimer* streamTimer_ = nullptr;
    qint64 lastStartWaitUs_ = 0;

    // Snapshots: current_ is what the audio thread reads; inUse_ is its
    // hazard pointer, leaving_ the one for the snapshot it comes from while a
    // change is heard; snapshots_ owns all that may still be in use.
    std::atomic<Snapshot*> current_{nullptr};
    std::atomic<Snapshot*> inUse_{nullptr};
    std::atomic<Snapshot*> leaving_{nullptr};
    std::vector<std::unique_ptr<Snapshot>> snapshots_;

    // Audio thread.
    std::unique_ptr<float[]> renderScratch_;
    std::unique_ptr<float[]> changeScratch_; // the same for what is leaving
    int changeDone_ = 0;                     // samples since leaving_ was left
    std::unique_ptr<float[]> busBuffer_;
    std::unique_ptr<float[]> projectBus_; // the bus as the project has it, for the meters
    std::unique_ptr<float[]> roomRun_;  // what the tracks send to the room
    std::unique_ptr<float[]> heardRun_; // the analysed signal of a block
    SpscRing<float> analysed_{1 << 14};
    const std::shared_ptr<AudioTap> tap_ = std::make_shared<AudioTap>();
    std::unique_ptr<float[]> tapStereo_; // the downmix of a block for it
    LaneEnvelopes lanes_;
    std::atomic<std::uint32_t> silentSpeakers_{0};
    LfeCrossover crossover_;
    EqFilter eq_;
    BandLimiter band_;
    MasterLimiter limiter_;
    BusDelay busDelay_{MaxSpeakers, MasterLimiter::MaximumLatency, RenderBlockFrames};
    LoudnessMeter meter_;
    SpeakerLayout masterLayout_ = SpeakerLayout::Stereo; // the stage is set up for
    int masterRate_ = 0;
    BinauralRenderer binaural_;
    const BinauralFilters* heardFilters_ = nullptr; // compared only
    qint64 nextRenderSample_ = -1; // continues here, else the stage starts again
    std::unique_ptr<float[]> deliverBuffer_;
    std::atomic<qint64> renderSample_{0};
    // Written while no output runs: render() or shuttle_ fills the output.
    bool shuttling_ = false;
    std::atomic<qint64> deliveredSamples_{0};
    std::atomic<qint64> firstDeliveryNs_{-1};
    std::atomic<qint64> deliveriesOnOwner_{0};
    std::atomic<qint64> deliveriesElsewhere_{0};
    std::atomic<float> masterVolume_{0.8F};
    // Levels on their way to takeLevels(); if nobody takes them the ring is full
    // and new ones are dropped. waiting_ is read, but not heard yet.
    SpscRing<Measured> measured_{2048};
    std::optional<Measured> waiting_;
    std::atomic<bool> resetLoudness_{false};
    std::atomic<float> integratedLufs_{Loudness().integrated};
    std::atomic<float> shortTermLufs_{Loudness().shortTerm};
    std::atomic<float> truePeakDb_{Loudness().truePeak};

    // Clock state (GUI thread).
    bool running_ = false;
    bool audioFailed_ = false;
    bool audioMaster_ = false;
    qint64 startUs_ = 0;
    qint64 lastReportedUs_ = 0;
    qint64 lastPlayedUs_ = -1;
    qint64 heardSamples_ = 0; // of the delivered ones, at the last positionUs()
    double speed_ = 1.0;
    DeviceLatencyEstimator latency_;
    // First-delivery time the current measurement is anchored to.
    qint64 latencyAnchorNs_ = -1;
    QElapsedTimer audioAnchorTimer_;
    QElapsedTimer wallClock_;
    qint64 wallBaseUs_ = 0;

    // Other speeds and scrubbing; made on first use.
    std::unique_ptr<ShuttleAudio> shuttle_;
    bool shuttlePlanOutdated_ = true;
    bool scrubbing_ = false; // the output runs for scrub() only
    QTimer* scrubTimer_ = nullptr;

    static_assert(std::atomic<float>::is_always_lock_free);
    static_assert(std::atomic<qint64>::is_always_lock_free);
};
