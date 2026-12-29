#include "AudioMixer.h"

#include "backend/Audio/Spatial/SofaFile.h"
#include "backend/Audio/Stream/AudioStream.h"
#include "backend/Audio/Stream/AudioStreamWorker.h"

#include <QAudioDevice>
#include <QAudioSink>
#include <QCoreApplication>
#include <QIODevice>
#include <QLoggingCategory>
#include <QMediaDevices>
#include <QPointer>
#include <QThread>
#include <QThreadPool>
#include <QTimer>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <set>
#include <thread>

namespace {

Q_LOGGING_CATEGORY(lcAudio, "fx.audio.mixer")

// Device buffer: small enough that seeking feels immediate, large enough to
// survive a short stall of the output thread.
constexpr int SinkBufferMs = 80;
// The output thread publishes the played position of the sink this often
// (the clock reads it without touching the sink from the GUI thread).
constexpr int SinkPollMs = 2;
// Between two played-sample reports the clock is extrapolated with wall time,
// but never further than this (one report period is ~10-20 ms).
constexpr qint64 MaxExtrapolationUs = 40000;
// No samples requested after this long: treat the device as unusable.
constexpr qint64 FirstDeliveryTimeoutMs = 1500;
// Device latency estimate window and plausibility bound.
constexpr qint64 LatencyCalibrationUs = 300000;
// Bluetooth A2DP sinks report up to ~300 ms.
constexpr qint64 MaximumDeviceLatencyUs = 400000;
// Sink errors that a reopen of the device may fix before the wall clock
// takes over (a Bluetooth profile switch resets the stream once).
constexpr int MaximumSinkRecoveries = 2;
// Streams: ring per clip, the window of clips that have one, and how often
// the window follows the playhead while playing.
constexpr int StreamRingMs = 2000;
constexpr int StreamLookaheadMs = 3000;
constexpr int StreamBehindMs = 500;
constexpr int StreamUpdateMs = 100;
// The output stays open this long after the last scrub().
constexpr int ScrubReleaseMs = 1000;

qint64 steadyNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Key of a clip's stream: its timeline id, or its index for clips without.
qint64 clipKey(const AudioMixerClip& clip, std::size_t index) {
    return clip.id >= 0 ? clip.id : (qint64{1} << 40) + static_cast<qint64>(index);
}

template<std::size_t Count>
void raise(std::array<float, Count>& peaks, const std::array<float, Count>& others) noexcept {
    for (std::size_t each = 0; each < Count; ++each) {
        peaks[each] = std::max(peaks[each], others[each]);
    }
}

bool isSilent(const AudioTrackPeaks& peaks) noexcept {
    const auto zero = [](float peak) { return peak == 0.0F; };
    return std::all_of(peaks.sides.begin(), peaks.sides.end(), zero) &&
           std::all_of(peaks.channels.begin(), peaks.channels.end(), zero) &&
           peaks.reduction.gate >= 1.0F && peaks.reduction.compressor >= 1.0F;
}

} // namespace

// What the audio thread mixes, for any number of tracks: immutable once
// published, except trackPeaks (scratch of the audio thread).
struct AudioMixer::Snapshot {
    AudioMixPlan plan;
    SpeakerLayout layout = SpeakerLayout::Stereo; // of the project; plan.layout is heardLayout()
    bool virtualRoom() const noexcept { return layout != plan.layout; }
    std::vector<std::shared_ptr<AudioStream>> streams; // per plan.clips
    std::shared_ptr<const BinauralFilters> binaural;   // null: downmix
    std::vector<AudioTrackPeaks> trackPeaks;           // per plan.tracks
    std::vector<std::shared_ptr<ChannelStrip>> strips; // per plan.tracks; null: not processed
    std::vector<ChannelStrip*> stripOfTrack;           // the same, as MixWork wants them
    std::shared_ptr<ConvolutionReverb> reverb;         // with plan.room
    std::vector<std::int8_t> lanes;                    // per plan.tracks (LaneEnvelopes)
    int analysed = AudioMixer::Nothing;
};

class AudioMixer::SnapshotClipReader final : public AudioClipReader {
public:
    explicit SnapshotClipReader(const Snapshot& snapshot) : snapshot_(snapshot) {}
    SourceChannels read(std::size_t clip, qint64 sourceFrame, int frames, float* output) override {
        SourceChannels channels;
        snapshot_.streams[clip]->read(sourceFrame, frames, output, channels);
        return channels;
    }

private:
    const Snapshot& snapshot_;
};

class MixerIoDevice final : public QIODevice {
public:
    // Lives on the output thread (`parent`), reads from `mixer`.
    MixerIoDevice(AudioMixer* mixer, QObject* parent) : QIODevice(parent), mixer_(mixer) {}

    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override {
        // A mixer never runs dry: it produces silence after the last clip.
        return std::numeric_limits<int>::max() / 2 + QIODevice::bytesAvailable();
    }

protected:
    qint64 readData(char* data, qint64 maxBytes) override {
        return mixer_->deliverAudio(data, maxBytes);
    }
    qint64 writeData(const char*, qint64) override { return -1; }

private:
    AudioMixer* mixer_ = nullptr;
};

AudioMixer::AudioMixer(QObject* parent)
    : QObject(parent),
      devices_(new QMediaDevices(this)),
      worker_(std::make_unique<AudioStreamWorker>()),
      renderScratch_(std::make_unique<float[]>(RenderBlockFrames * MixScratchChannels)),
      changeScratch_(std::make_unique<float[]>(RenderBlockFrames * MixScratchChannels)),
      roomRun_(std::make_unique<float[]>(RenderBlockFrames)),
      heardRun_(std::make_unique<float[]>(RenderBlockFrames)),
      tapStereo_(std::make_unique<float[]>(static_cast<std::size_t>(RenderBlockFrames) * 2)),
      busBuffer_(std::make_unique<float[]>(RenderBlockFrames * MaxSpeakers)),
      projectBus_(std::make_unique<float[]>(RenderBlockFrames * MaxSpeakers)),
      deliverBuffer_(std::make_unique<float[]>(RenderBlockFrames * MaxSpeakers)),
      latency_(LatencyCalibrationUs, MaximumDeviceLatencyUs) {
    // The audio output thread: the sink, its source device and the poll of
    // the played position live here, so the device keeps being fed while
    // the GUI thread is busy (Qt's pull mode reads on the sink's thread).
    outputThread_ = new QThread(this);
    outputThread_->setObjectName(QStringLiteral("FX audio output"));
    outputContext_ = new QObject;
    outputContext_->moveToThread(outputThread_);
    outputThread_->start(QThread::TimeCriticalPriority);
    runOnOutputThread([this] {
        ioDevice_ = new MixerIoDevice(this, outputContext_);
        sinkPollTimer_ = new QTimer(outputContext_);
        sinkPollTimer_->setTimerType(Qt::PreciseTimer);
        sinkPollTimer_->setInterval(SinkPollMs);
        connect(sinkPollTimer_, &QTimer::timeout, outputContext_, [this] { publishSinkState(); });
    });
    chooseOutput();
    // While playing, the stream window follows the playhead.
    streamTimer_ = new QTimer(this);
    streamTimer_->setInterval(StreamUpdateMs);
    connect(streamTimer_, &QTimer::timeout, this, [this] {
        if (running_ && !shuttling_) {
            updateStreams(renderSample_.load(), false);
        }
        collectSnapshots();
        reportFailedStreams();
    });
    scrubTimer_ = new QTimer(this);
    scrubTimer_->setSingleShot(true);
    scrubTimer_->setInterval(ScrubReleaseMs);
    connect(scrubTimer_, &QTimer::timeout, this, [this] { endScrub(); });
    publishSnapshot();
    // Headphones plugged in, a Bluetooth device connecting, the default
    // device changed in the system settings: follow the default output.
    connect(devices_, &QMediaDevices::audioOutputsChanged, this, [this] {
        if (isDirect()) {
            return; // the device itself says when it is gone
        }
        if (directRefused_) {
            const std::vector<DirectOutput::Device> present = direct_->devices();
            if (std::any_of(present.begin(), present.end(), [this](const DirectOutput::Device& each) {
                    return each.id == directDevice_;
                })) {
                setDirectDevice(directDevice_, directRouting_); // perhaps it is back
                return;
            }
        }
        const QAudioDevice device = QMediaDevices::defaultAudioOutput();
        if (device.id() != sinkDeviceId_ || (sink_ == nullptr && running_)) {
            handleOutputChange(tr("Audio output changed to %1").arg(
                device.isNull() ? tr("none") : device.description()));
        }
    });
}

AudioMixer::~AudioMixer() {
    releaseOutput();
    outputThread_->quit();
    outputThread_->wait();
    // The thread has finished: its objects can go from here.
    delete outputContext_;
}

// A 5.1 or 7.1 bus on a device that is set up for as many channels (Windows
// accepts more channels than there are speakers, so its own format decides).
SpeakerLayout AudioMixer::outputLayoutFor(const QAudioDevice& device) const {
    const SpeakerLayout layout = mix_.layout();
    const bool direct = layout == SpeakerLayout::Surround51 || layout == SpeakerLayout::Surround71;
    return direct && !device.isNull() &&
                   device.preferredFormat().channelCount() >= speakerCount(layout)
        ? layout : SpeakerLayout::Stereo;
}

bool AudioMixer::chooseOutput() {
    const int previousRate = sampleRate_;
    if (!chooseDirectFormat()) {
        chooseFormatFor(QMediaDevices::defaultAudioOutput());
    }
    return sampleRate_ != previousRate;
}

// The output of every channel of `layout`.
std::vector<int> AudioMixer::routingFor(SpeakerLayout layout) const {
    std::vector<int> routing = directRouting_;
    for (int channel = static_cast<int>(routing.size()); channel < speakerCount(layout); ++channel) {
        routing.push_back(channel);
    }
    routing.resize(static_cast<std::size_t>(speakerCount(layout)));
    return routing;
}

// The bus one to one, or its stereo monitor on a device with fewer channels.
bool AudioMixer::chooseDirectFormat() {
    directFormat_.reset();
    if (directDevice_.isEmpty() || directRefused_) {
        return false;
    }
    for (const SpeakerLayout layout : {mix_.layout(), SpeakerLayout::Stereo}) {
        // Wide speakers have no bit there: 9.x goes out unnamed.
        const std::uint64_t mask = speakerLayoutInfo(layout).channelMask();
        const std::vector<int> routing = routingFor(layout);
        const int highest = *std::max_element(routing.begin(), routing.end());
        directFormat_ = direct_->findFormat(directDevice_, std::max(1, highest + 1),
                                            mask >> 18 == 0 && directRouting_.empty() ? static_cast<std::uint32_t>(mask) : 0);
        if (directFormat_) {
            outputLayout_ = layout;
            sampleRate_ = directFormat_->sampleRate;
            return true;
        }
    }
    directRefused_ = true;
    notifyStatus(tr("The chosen audio device cannot be used directly - playing on the system output."));
    return false;
}

void AudioMixer::chooseFormatFor(const QAudioDevice& device) {
    const SpeakerLayout layout = outputLayoutFor(device);
    // Keep the current format when the new device takes it: the streams
    // stay valid.
    if (layout == outputLayout_ && !device.isNull() && outputFormat_.isValid() &&
        outputFormat_.channelCount() >= speakerCount(layout) &&
        device.isFormatSupported(outputFormat_)) {
        sampleRate_ = std::max(8000, outputFormat_.sampleRate()); // not that of a direct output before
        return;
    }
    QAudioFormat format;
    format.setSampleRate(48000);
    format.setChannelConfig(layout == SpeakerLayout::Surround71 ? QAudioFormat::ChannelConfigSurround7Dot1
                            : layout == SpeakerLayout::Surround51
                                ? QAudioFormat::ChannelConfigSurround5Dot1
                                : QAudioFormat::ChannelConfigStereo);
    outputLayout_ = layout;
    format.setSampleFormat(QAudioFormat::Float);
    if (device.isNull()) {
        outputFormat_ = format;
        sampleRate_ = format.sampleRate();
        return;
    }
    if (!device.isFormatSupported(format)) {
        format.setSampleFormat(QAudioFormat::Int16);
    }
    if (!device.isFormatSupported(format)) {
        format = device.preferredFormat();
        outputLayout_ = SpeakerLayout::Stereo;
    }
    outputFormat_ = format;
    sampleRate_ = std::max(8000, format.sampleRate());
    qCInfo(lcAudio).nospace() << "Output " << device.description() << ": "
                              << format.sampleRate() << " Hz, " << format.channelCount()
                              << " ch, format " << format.sampleFormat();
}

void AudioMixer::setFrameRate(const FrameRate& rate) {
    // The editor says it before every start and every step of scrubbing.
    if (!rate.isValid() || rate == frameRate_) {
        return;
    }
    frameRate_ = rate;
    updateStreams(running_ ? renderSample_.load() : windowSample_, true);
}

FrameRate AudioMixer::frameRate() const noexcept {
    return frameRate_;
}

int AudioMixer::sampleRate() const noexcept {
    return sampleRate_;
}

void AudioMixer::setMasterVolume(float volume) {
    masterVolume_.store(std::clamp(volume, 0.0F, 2.0F));
}

void AudioMixer::setStatusHandler(StatusHandler handler) {
    statusHandler_ = std::move(handler);
}

void AudioMixer::setOutputEnabled(bool enabled) {
    if (outputEnabled_ == enabled) {
        return;
    }
    const bool wasRunning = running_;
    const qint64 position = positionUs();
    if (wasRunning) {
        stop();
    }
    outputEnabled_ = enabled;
    if (wasRunning) {
        start(position, speed_);
    }
}

void AudioMixer::setClips(std::vector<AudioMixerClip> clips) {
    // Unchanged (each start and scrub sends them): streams and shuttle keep
    // what they have.
    const bool changed = clips != clips_;
    clips_ = std::move(clips);
    updateStreams(running_ ? renderSample_.load() : windowSample_, changed);
}

void AudioMixer::setMix(const AudioMix& mix) {
    const bool layoutChanged = mix.layout() != mix_.layout();
    mix_ = mix;
    updateBinauralFilters();
    updateRoom();
    if (layoutChanged && outputEnabled_ &&
        (isDirect() ? mix_.layout() : outputLayoutFor(QMediaDevices::defaultAudioOutput())) !=
            outputLayout_) {
        handleOutputChange(tr("Mix layout changed"));
    }
    // The streams stay: they hold every channel of their source, whatever the
    // strip makes of it.
    publishSnapshot();
}

void AudioMixer::setDirectDevice(const QString& id, std::vector<int> routing) {
    if (id == directDevice_ && routing == directRouting_ && !directRefused_) {
        return;
    }
    directDevice_ = id;
    directRouting_ = std::move(routing);
    directRefused_ = false;
    handleOutputChange(id.isEmpty() ? tr("Playing on the system output") : tr("Audio device chosen"));
}

void AudioMixer::setDirectOutputForTesting(std::unique_ptr<DirectOutput> output) {
    releaseOutput();
    direct_ = std::move(output);
}

void AudioMixer::setMonitoring(const Monitoring& monitoring) {
    setMonitorMode(monitoring.mode);
    setHrtfFile(monitoring.hrtfFile);
    setDirectDevice(monitoring.output.device.id, monitoring.output.routing);
}

void AudioMixer::setMonitorMode(MonitorMode mode) {
    if (monitorMode_ != mode) {
        monitorMode_ = mode;
        updateBinauralFilters();
        updateRoom(); // heardLayout()
        publishSnapshot();
    }
}

void AudioMixer::setHrtfFile(const QString& path) {
    if (hrtfPath_ != path) {
        hrtfPath_ = path;
        binauralRate_ = 0; // whatever is loaded is of another file
        updateBinauralFilters();
        publishSnapshot();
    }
}

SpeakerLayout AudioMixer::heardLayout() const {
    const auto inRoom = [](const auto& entry) { return entry.second.mode == AudioTrackMode::Surround; };
    return monitorMode_ == MonitorMode::Binaural && mix_.layout() == SpeakerLayout::Stereo &&
                   std::any_of(mix_.tracks().begin(), mix_.tracks().end(), inRoom)
        ? SpeakerLayout::Headphones : mix_.layout();
}

AudioMix AudioMixer::heardMix() const {
    AudioMix heard = mix_;
    heard.setLayout(heardLayout());
    return heard;
}

std::shared_ptr<const BinauralFilters> AudioMixer::ears() const {
    return binauralFilters_ && binauralFilters_->layout() == heardLayout() && binauralFilters_->sampleRate() == sampleRate_
        ? binauralFilters_ : nullptr;
}

void AudioMixer::updateBinauralFilters() {
    const SpeakerLayout layout = heardLayout();
    if (monitorMode_ == MonitorMode::Downmix || layout == SpeakerLayout::Stereo) {
        ++binauralRequest_; // a running one comes too late
        binauralLoading_ = false;
        binauralFilters_.reset();
        binauralRate_ = 0;
        return;
    }
    if (binauralLayout_ == layout && binauralRate_ == sampleRate_ &&
        (binauralFilters_ || binauralLoading_)) {
        return;
    }
    binauralFilters_.reset();
    binauralLayout_ = layout;
    binauralRate_ = sampleRate_;
    binauralLoading_ = true;
    // Reading and resampling a set takes some 100 ms: not here.
    QThreadPool::globalInstance()->start(
        [mixer = QPointer<AudioMixer>(this), request = ++binauralRequest_, path = hrtfPath_, layout,
         rate = sampleRate_] {
            SpeakerResponses responses;
            QString error;
            bool loaded = loadSpeakerResponses(path, layout, rate, &responses, &error);
            if (!loaded && !path.isEmpty()) {
                QString ignored;
                loaded = loadSpeakerResponses(QString(), layout, rate, &responses, &ignored);
            }
            std::shared_ptr<const BinauralFilters> filters;
            if (loaded) {
                filters = std::make_shared<const BinauralFilters>(responses);
            }
            QCoreApplication* const application = QCoreApplication::instance();
            if (!application) {
                return;
            }
            // The mixer is only looked at on the GUI thread, where it lives.
            QMetaObject::invokeMethod(application, [mixer, request, filters, error] {
                if (!mixer || mixer->binauralRequest_ != request) {
                    return;
                }
                mixer->binauralLoading_ = false;
                mixer->binauralFilters_ = filters;
                mixer->publishSnapshot();
                if (!error.isEmpty()) {
                    qCWarning(lcAudio) << error;
                    mixer->notifyStatus(error);
                }
            }, Qt::QueuedConnection);
        });
}

void AudioMixer::updateRoom() {
    const SpeakerLayout layout = heardLayout();
    if (mix_.room().kind == RoomKind::Off) {
        room_.reset();
        return;
    }
    if (room_ && (room_->layout() != layout || room_->sampleRate() != sampleRate_)) {
        room_.reset();
    }
    if (roomLoading_ || (room_ && roomSettings_ == mix_.room())) {
        return;
    }
    roomLoading_ = true;
    roomSettings_ = mix_.room();
    if (!reverb_ || reverbRate_ != sampleRate_) {
        reverb_ = std::make_shared<ConvolutionReverb>(sampleRate_);
        reverbRate_ = sampleRate_;
    }
    QThreadPool::globalInstance()->start(
        [mixer = QPointer<AudioMixer>(this), settings = roomSettings_, layout, rate = sampleRate_] {
            auto filters = std::make_shared<const RoomFilters>(makeRoomResponse(settings, layout, rate));
            QCoreApplication* const application = QCoreApplication::instance();
            if (!application) {
                return;
            }
            QMetaObject::invokeMethod(application, [mixer, filters] {
                if (!mixer) {
                    return;
                }
                mixer->roomLoading_ = false;
                mixer->room_ = filters;
                mixer->updateRoom(); // the settings may have moved on
                mixer->publishSnapshot();
            }, Qt::QueuedConnection);
        });
}

void AudioMixer::setAnalysed(int trackId) {
    if (analysedTrack_ != trackId) {
        analysedTrack_ = trackId;
        analysed_.skip(analysed_.capacity());
        publishSnapshot();
    }
}

void AudioMixer::auditionBand(int trackId, int band) {
    if (auditionTrack_ != trackId || auditionedBand_ != band) {
        auditionTrack_ = trackId;
        auditionedBand_ = band;
        publishSnapshot();
    }
}

void AudioMixer::setWatchedTracks(std::vector<int> trackIds) {
    if (watched_ != trackIds) {
        watched_ = std::move(trackIds);
        publishSnapshot();
    }
}

AudioMix AudioMixer::mix() const {
    return mix_;
}

void AudioMixer::setSourceSamplesForTesting(const QString& path, std::vector<float> samples) {
    testSources_.insert(path, std::make_shared<const std::vector<float>>(std::move(samples)));
    // Streams of that path start again from the new samples.
    for (auto entry = streams_.begin(); entry != streams_.end();) {
        if (entry->second.source.path == path) {
            worker_->remove(entry->second.stream.get());
            entry = streams_.erase(entry);
        } else {
            ++entry;
        }
    }
    updateStreams(windowSample_, true);
}

void AudioMixer::realignToRate(int previousRate, qint64 positionUs) {
    // The streams deliver at the mixer rate (swresample in their reader):
    // new ones at the new rate, aligned to the same timeline position, so
    // the clips stay where they are in time.
    qCInfo(lcAudio) << "Output rate" << previousRate << "->" << sampleRate_
                    << "- streaming the sources again";
    windowSample_ = windowSample_ * sampleRate_ / std::max(1, previousRate);
    updateBinauralFilters();
    updateRoom();
    dropAllStreams();
    if (running_) {
        cue(usToSample(positionUs), StartWaitMs);
    } else {
        updateStreams(windowSample_, true);
    }
}

void AudioMixer::setSampleRateForTesting(int sampleRate) {
    if (sampleRate == sampleRate_ || sampleRate < 8000) {
        return;
    }
    const qint64 position = positionUs();
    const int previousRate = sampleRate_;
    sampleRate_ = sampleRate;
    outputFormat_.setSampleRate(sampleRate);
    realignToRate(previousRate, position);
    if (running_) {
        beginClockSegment(position);
    }
}

qint64 AudioMixer::usToSample(qint64 us) const noexcept {
    return us * sampleRate_ / 1000000;
}

qint64 AudioMixer::samplesToUs(qint64 samples) const noexcept {
    return samples * 1000000 / sampleRate_;
}

void AudioMixer::updateStreams(qint64 timelineSample, bool forceSnapshot) {
    windowSample_ = std::max<qint64>(0, timelineSample);
    const qint64 ahead = static_cast<qint64>(sampleRate_) * StreamLookaheadMs / 1000;
    const qint64 behind = static_cast<qint64>(sampleRate_) * StreamBehindMs / 1000;
    const int capacity = static_cast<int>(static_cast<qint64>(sampleRate_) * StreamRingMs / 1000);
    bool changed = forceSnapshot;
    std::set<qint64> wanted;
    for (std::size_t index = 0; index < clips_.size(); ++index) {
        const AudioMixerClip& clip = clips_[index];
        if (clip.sourcePath.isEmpty() || clip.durationFrames <= 0) {
            continue;
        }
        const AudioMixdownClip timing = AudioMixdownClip::fromFrames(
            clip.sourcePath, clip.startFrame, clip.durationFrames, clip.sourceStartFrame,
            frameRate_, sampleRate_);
        if (timing.startSample >= windowSample_ + ahead ||
            timing.endSample <= windowSample_ - behind) {
            continue;
        }
        const qint64 key = clipKey(clip, index);
        const AudioSourceRef source{clip.sourcePath, clip.sourceStream};
        wanted.insert(key);
        const auto found = streams_.find(key);
        if (found != streams_.end() && found->second.source == source &&
            found->second.sampleRate == sampleRate_) {
            continue;
        }
        if (found != streams_.end()) {
            worker_->remove(found->second.stream.get());
            streams_.erase(found);
        }
        const auto testSource = testSources_.constFind(clip.sourcePath);
        auto stream = testSource != testSources_.cend()
            ? std::make_shared<AudioStream>(clip.sourcePath, testSource.value(), sampleRate_,
                                            capacity)
            : std::make_shared<AudioStream>(source, sampleRate_, capacity,
                                            AudioSourceReader::ChannelMode::Native);
        // Ready for the clip from where the window is: its in-point, or the
        // frame at the playhead inside it.
        stream->seek(timing.sourceStartSample +
                     std::max<qint64>(0, windowSample_ - timing.startSample));
        worker_->add(stream);
        streams_[key] = ClipStream{source, sampleRate_, std::move(stream)};
        changed = true;
    }
    for (auto entry = streams_.begin(); entry != streams_.end();) {
        if (wanted.count(entry->first) == 0) {
            worker_->remove(entry->second.stream.get());
            entry = streams_.erase(entry);
            changed = true;
        } else {
            ++entry;
        }
    }
    if (changed) {
        publishSnapshot(forceSnapshot);
    }
}

void AudioMixer::dropAllStreams() {
    worker_->clear();
    streams_.clear();
    publishSnapshot();
}

AudioMixdownClip AudioMixer::mixdownClip(std::size_t index) const {
    const AudioMixerClip& clip = clips_[index];
    AudioMixdownClip timing = AudioMixdownClip::fromFrames(clip.sourcePath, clip.startFrame, clip.durationFrames,
                                                           clip.sourceStartFrame, frameRate_, sampleRate_);
    timing.setLevel(clip.volume, clip.fadeInFrames, clip.fadeOutFrames, frameRate_, sampleRate_);
    timing.trackId = clip.trackId;
    timing.sourceStream = clip.sourceStream;
    timing.sourceIndex = index;
    return timing;
}

void AudioMixer::updateShuttlePlan() {
    if (!shuttle_) {
        shuttle_ = std::make_unique<ShuttleAudio>();
        shuttlePlanOutdated_ = true;
    }
    if (!shuttlePlanOutdated_) {
        return;
    }
    shuttlePlanOutdated_ = false;
    std::vector<AudioMixdownClip> clips;
    clips.reserve(clips_.size());
    for (std::size_t index = 0; index < clips_.size(); ++index) {
        if (clips_[index].durationFrames > 0) {
            clips.push_back(mixdownClip(index));
        }
    }
    const std::shared_ptr<const BinauralFilters> head = outputLayout_ == SpeakerLayout::Stereo ? ears() : nullptr;
    shuttle_->setPlan(AudioMixPlan::build(std::move(clips), head ? heardMix() : mix_, frameRate_, sampleRate_),
                       {head, silentSpeakers_.load(std::memory_order_relaxed)});
}

void AudioMixer::setSilentSpeakers(std::uint32_t channels) {
    if (silentSpeakers_.exchange(channels, std::memory_order_relaxed) == channels) {
        return;
    }
    shuttlePlanOutdated_ = true; // it renders in advance what is heard
    if (shuttling_) {
        updateShuttlePlan();
    }
}

void AudioMixer::publishSnapshot(bool mixChanged) {
    // Streams that come and go with the window are none of the shuttle's: a new
    // plan throws away what it has rendered.
    shuttlePlanOutdated_ = shuttlePlanOutdated_ || mixChanged;
    auto snapshot = std::make_unique<Snapshot>();
    std::vector<AudioMixdownClip> clips;
    for (std::size_t index = 0; index < clips_.size(); ++index) {
        const AudioMixerClip& clip = clips_[index];
        const auto stream = streams_.find(clipKey(clip, index));
        if (stream == streams_.end() || clip.durationFrames <= 0) {
            continue;
        }
        clips.push_back(mixdownClip(index));
    }
    snapshot->layout = mix_.layout();
    snapshot->plan = AudioMixPlan::build(std::move(clips), heardMix(), frameRate_, sampleRate_);
    for (const AudioMixdownClip& clip : snapshot->plan.clips) {
        snapshot->streams.push_back(
            streams_.at(clipKey(clips_[clip.sourceIndex], clip.sourceIndex)).stream);
    }
    if (auditionedBand_ >= 0 && auditionTrack_ == Master) {
        snapshot->plan.eq = EqCurve::audition(mix_.eq(), auditionedBand_, sampleRate_);
    }
    std::map<int, std::shared_ptr<ChannelStrip>> strips; // of tracks that are gone nothing stays
    for (AudioMixdownTrack& track : snapshot->plan.tracks) {
        if (auditionedBand_ >= 0 && auditionTrack_ == track.trackId) {
            track.strip.eq = EqCurve::audition(mix_.track(track.trackId).strip.eq, auditionedBand_, sampleRate_);
        }
        // Once made it stays: what is switched off fades out in it.
        const auto known = strips_.find(track.trackId);
        std::shared_ptr<ChannelStrip> strip = known != strips_.end()   ? known->second
                                              : track.strip.isOff() ? nullptr
                                                                    : std::make_shared<ChannelStrip>();
        if (strip) {
            strips.emplace(track.trackId, strip);
        }
        snapshot->stripOfTrack.push_back(strip.get());
        snapshot->strips.push_back(std::move(strip));
        const auto watched = std::find(watched_.begin(), watched_.end(), track.trackId);
        const auto place = watched - watched_.begin();
        snapshot->lanes.push_back(static_cast<std::int8_t>(
            watched == watched_.end() || place >= LaneEnvelopes::MaximumTracks ? -1 : place));
    }
    strips_ = std::move(strips);
    snapshot->analysed = analysedTrack_;
    if (room_ && room_->layout() == snapshot->plan.layout && room_->sampleRate() == sampleRate_) {
        snapshot->plan.room = room_;
        snapshot->reverb = reverb_;
    }
    snapshot->trackPeaks.assign(snapshot->plan.tracks.size(), {});
    snapshot->binaural = ears();
    Snapshot* published = snapshot.get();
    snapshots_.push_back(std::move(snapshot));
    current_.store(published, std::memory_order_seq_cst);
    collectSnapshots();
    if (shuttling_) {
        updateShuttlePlan();
    }
}

// Frees the snapshots the audio thread can no longer be reading: all but
// the current one and those its hazard pointers name.
void AudioMixer::collectSnapshots() {
    const Snapshot* current = current_.load(std::memory_order_seq_cst);
    // In this order: the audio thread names what it leaves before it lets go of it.
    const Snapshot* inUse = inUse_.load(std::memory_order_seq_cst);
    const Snapshot* leaving = leaving_.load(std::memory_order_seq_cst);
    snapshots_.erase(std::remove_if(snapshots_.begin(), snapshots_.end(),
                                    [&](const std::unique_ptr<Snapshot>& snapshot) {
                                        return snapshot.get() != current && snapshot.get() != inUse &&
                                               snapshot.get() != leaving;
                                    }),
                     snapshots_.end());
}

// Audio thread: the current snapshot, protected by the hazard pointer until
// the next acquire.
AudioMixer::Snapshot* AudioMixer::acquireSnapshot() noexcept {
    Snapshot* snapshot = current_.load(std::memory_order_seq_cst);
    while (true) {
        inUse_.store(snapshot, std::memory_order_seq_cst);
        Snapshot* again = current_.load(std::memory_order_seq_cst);
        if (again == snapshot) {
            return snapshot;
        }
        snapshot = again;
    }
}

AudioMixer::Snapshot* AudioMixer::nextSnapshot(bool jumped) noexcept {
    Snapshot* const before = inUse_.load(std::memory_order_relaxed); // written on this thread only
    if (!jumped && leaving_.load(std::memory_order_relaxed)) {
        return before; // the last change first
    }
    leaving_.store(jumped ? nullptr : before, std::memory_order_seq_cst);
    Snapshot* const next = acquireSnapshot();
    if (!jumped && before && before != next && before->plan.layout == next->plan.layout &&
        before->plan.sampleRate == next->plan.sampleRate && before->plan.frameRate == next->plan.frameRate) {
        changeDone_ = 0;
    } else {
        leaving_.store(nullptr, std::memory_order_seq_cst);
    }
    return next;
}

bool AudioMixer::cue(qint64 timelineSample, int timeoutMs) {
    timelineSample = std::max<qint64>(0, timelineSample);
    updateStreams(timelineSample, false);
    struct Wait {
        AudioStream* stream;
        qint64 frame;
        qint64 frames;
    };
    std::vector<Wait> waits;
    for (std::size_t index = 0; index < clips_.size(); ++index) {
        const AudioMixerClip& clip = clips_[index];
        const auto entry = streams_.find(clipKey(clip, index));
        if (entry == streams_.end()) {
            continue;
        }
        const AudioMixdownClip timing = AudioMixdownClip::fromFrames(
            clip.sourcePath, clip.startFrame, clip.durationFrames, clip.sourceStartFrame,
            frameRate_, sampleRate_);
        AudioStream* stream = entry->second.stream.get();
        const qint64 first = std::max(timelineSample, timing.startSample);
        const qint64 frame = timing.sourceStartSample + (first - timing.startSample);
        if (!stream->covers(frame)) {
            stream->seek(frame);
        }
        // Sounds within the first cueFrames(): wait for it.
        if (timing.startSample < timelineSample + cueFrames() && timing.endSample > timelineSample) {
            waits.push_back({stream, frame, std::min(cueFrames(), timing.endSample - first)});
        }
    }
    worker_->wake();
    QElapsedTimer timer;
    timer.start();
    bool ready = false;
    while (true) {
        ready = std::all_of(waits.begin(), waits.end(), [](const Wait& wait) {
            return wait.stream->isReady(wait.frame, wait.frames);
        });
        if (ready || timer.elapsed() >= timeoutMs) {
            break;
        }
        // Not a sleep: on Windows that would last a whole timer tick.
        std::this_thread::yield();
    }
    reportFailedStreams();
    return ready;
}

void AudioMixer::reportFailedStreams() {
    for (const auto& [key, entry] : streams_) {
        if (entry.stream->hasFailed() && !reportedFailures_.contains(entry.source.path)) {
            reportedFailures_.insert(entry.source.path);
            qCWarning(lcAudio) << "Could not decode" << entry.source.path << entry.stream->error();
            notifyStatus(tr("Timeline audio could not be decoded (%1): %2")
                             .arg(entry.source.path, entry.stream->error()));
        }
    }
}

// Audio thread: the bus as it leaves for the device.
void AudioMixer::monitor(const Snapshot& snapshot, const AudioBusView& bus, int frames,
                         float* output) noexcept {
    if (snapshot.binaural && outputLayout_ == SpeakerLayout::Stereo) {
        if (heardFilters_ != snapshot.binaural.get()) {
            heardFilters_ = snapshot.binaural.get();
            binaural_.reset();
        }
        binaural_.process(*snapshot.binaural, bus, frames, output);
    } else {
        writeInterleaved(bus, snapshot.plan.layout, frames, outputLayout_, output);
    }
}

void AudioMixer::renderBus(Snapshot& snapshot, qint64 mixSample, int frames,
                           const AudioBusView& bus) noexcept {
    SnapshotClipReader reader(snapshot);
    MixWork work;
    work.scratch = renderScratch_.get();
    work.strips = snapshot.stripOfTrack.data();
    if (snapshot.reverb) {
        std::fill_n(roomRun_.get(), frames, 0.0F);
        work.room = roomRun_.get();
    }
    if (snapshot.analysed >= 0) {
        std::fill_n(heardRun_.get(), frames, 0.0F);
        work.heardTrack = snapshot.analysed;
        work.heard = heardRun_.get();
    }
    const Snapshot* const leaving = leaving_.load(std::memory_order_relaxed);
    if (leaving) {
        work.change = {&leaving->plan, changeDone_, changeScratch_.get()};
    }
    lanes_.begin(snapshot.plan, snapshot.lanes, snapshot.layout);
    work.tap = &lanes_;
    mixAudioTracks(snapshot.plan, reader, mixSample, frames, bus, work, snapshot.trackPeaks.data());
    if (leaving) {
        changeDone_ += frames;
        if (changeDone_ >= PlanChange::Frames) {
            leaving_.store(nullptr, std::memory_order_seq_cst);
        }
    }
    if (snapshot.analysed >= 0) {
        analysed_.write(heardRun_.get(), static_cast<std::size_t>(frames));
    }
    if (snapshot.reverb) {
        snapshot.reverb->process(*snapshot.plan.room, roomRun_.get(), frames, bus);
    }
    if (snapshot.plan.lfeChannel >= 0) {
        crossover_.configure(snapshot.plan.lfeCutoffHz, snapshot.plan.sampleRate);
        crossover_.process(bus, snapshot.plan.lfeChannel, frames);
    }
    eq_.process(snapshot.plan.eq, bus, frames);
    band_.configure(snapshot.plan.limiterCeiling > 0.0F, snapshot.plan.sampleRate);
    band_.process(bus, frames);
    const float* gain = limiter_.detect(bus, frames, snapshot.plan.limiterCeiling);
    busDelay_.process(bus, frames, gain);
}

// Audio thread: the finished bus as one signal, the LFE in full.
void AudioMixer::analyseMaster(const AudioBusView& bus, SpeakerLayout layout, int frames) noexcept {
    std::fill_n(heardRun_.get(), frames, 0.0F);
    const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
    for (int channel = 0; channel < bus.channels; ++channel) {
        const Speaker& speaker = info.speakers[static_cast<std::size_t>(channel)];
        const float share = speaker.lowFrequency ? 1.0F : 0.5F * (speaker.downmix[0] + speaker.downmix[1]);
        const float* const samples = bus.channel(channel);
        for (int frame = 0; frame < frames; ++frame) {
            heardRun_[static_cast<std::size_t>(frame)] += samples[frame] * share;
        }
    }
    analysed_.write(heardRun_.get(), static_cast<std::size_t>(frames));
}

// Audio thread: the finished bus for a video output.
void AudioMixer::writeTap(const AudioBusView& bus, SpeakerLayout layout, int frames) noexcept {
    const int wanted = tap_->channels();
    if (wanted == 2 && bus.channels > 2) {
        writeInterleaved(bus, layout, frames, SpeakerLayout::Stereo, tapStereo_.get());
        tap_->write(tapStereo_.get(), 2, 1, 2, frames, masterRate_);
    } else if (wanted > 0) {
        tap_->write(bus.data, bus.channels, bus.stride, 1, frames, masterRate_);
    }
}

void AudioMixer::render(qint64 timelineSample, float* output, int frames) {
    if (frames <= 0) {
        return;
    }
    const bool jumped = timelineSample != nextRenderSample_;
    Snapshot* snapshot = nextSnapshot(jumped);
    const float volume = masterVolume_.load(std::memory_order_relaxed);
    const int outputChannels = speakerCount(outputLayout_);
    const AudioBusView bus{busBuffer_.get(), speakerCount(snapshot->plan.layout), RenderBlockFrames};
    Measured master;
    master.sample = deliveredSamples_.load(std::memory_order_relaxed);
    master.target = Master;
    master.layout = snapshot->layout;
    const bool changed =
        masterLayout_ != snapshot->layout || masterRate_ != snapshot->plan.sampleRate;
    if (changed) {
        masterLayout_ = snapshot->layout;
        masterRate_ = snapshot->plan.sampleRate;
        limiter_.configure(masterRate_);
        busDelay_.setDelay(limiter_.latency());
        meter_.configure(masterLayout_, masterRate_);
    }
    const int ahead = BandLimiter::Latency + limiter_.latency();
    if (jumped) {
        crossover_.reset();
        eq_.reset(snapshot->plan.eq);
        if (snapshot->reverb) {
            snapshot->reverb->reset();
        }
        band_.reset();
        limiter_.reset();
        busDelay_.reset();
        meter_.interrupt();
        binaural_.reset();
        // The look-ahead first; what comes out lies before the jump.
        renderBus(*snapshot, timelineSample, ahead, bus);
    }
    nextRenderSample_ = timelineSample + frames;
    if (resetLoudness_.exchange(false, std::memory_order_relaxed)) {
        meter_.reset();
    }
    for (int done = 0; done < frames;) {
        const int count = std::min(frames - done, RenderBlockFrames);
        float* block = output + static_cast<std::size_t>(done) * outputChannels;
        renderBus(*snapshot, timelineSample + done + ahead, count, bus);
        master.limiterGain = std::min(master.limiterGain, limiter_.reduction());
        AudioBusView metered = bus;
        if (snapshot->virtualRoom()) {
            metered.data = projectBus_.get();
            for (int channel = 0; channel < bus.channels; ++channel) {
                std::copy_n(bus.channel(channel), count, metered.channel(channel));
            }
            foldToStereo(metered, snapshot->plan.layout, count);
        }
        meter_.process(metered, count);
        for (int channel = 0; channel < metered.channels; ++channel) {
            const float* samples = metered.channel(channel);
            float& peak = master.peaks.channels[static_cast<std::size_t>(channel)];
            for (int frame = 0; frame < count; ++frame) {
                peak = std::max(peak, std::abs(samples[frame]));
            }
        }
        if (snapshot->analysed == Master) {
            analyseMaster(metered, snapshot->layout, count);
        }
        writeTap(metered, snapshot->layout, count);
        // Meters see the finished bus; monitoring and its volume come after them.
        const std::uint32_t silent = silentSpeakers_.load(std::memory_order_relaxed);
        for (int channel = 0; channel < bus.channels && !snapshot->virtualRoom(); ++channel) {
            if ((silent >> channel & 1U) != 0) {
                std::fill_n(bus.channel(channel), count, 0.0F);
            }
        }
        monitor(*snapshot, bus, count, block);
        // L and R of the project are the two ears there.
        for (int side = 0; side < 2 && snapshot->virtualRoom(); ++side) {
            for (int frame = 0; frame < count && (silent >> side & 1U) != 0; ++frame) {
                block[frame * outputChannels + side] = 0.0F;
            }
        }
        for (int index = 0; index < count * outputChannels; ++index) {
            block[index] = std::clamp(block[index] * volume, -1.0F, 1.0F);
        }
        done += count;
    }
    measured_.push(master);
    for (std::size_t track = 0; track < snapshot->trackPeaks.size(); ++track) {
        AudioTrackPeaks& peaks = snapshot->trackPeaks[track];
        if (!isSilent(peaks)) {
            measured_.push({master.sample, snapshot->plan.tracks[track].trackId, master.layout, 1.0F, peaks});
        }
        peaks = {};
    }
    const Loudness loudness = meter_.result();
    integratedLufs_.store(loudness.integrated, std::memory_order_relaxed);
    shortTermLufs_.store(loudness.shortTerm, std::memory_order_relaxed);
    truePeakDb_.store(loudness.truePeak, std::memory_order_relaxed);
}

AudioMixer::Levels AudioMixer::takeLevels() {
    positionUs(); // how much is heard by now
    Levels result;
    const Snapshot* snapshot = current_.load(std::memory_order_acquire);
    result.layout = snapshot->layout;
    result.output = outputLayout_;
    for (const AudioMixdownTrack& track : snapshot->plan.tracks) {
        result.tracks[track.trackId] = {};
        result.channels[track.trackId] = {};
        result.reductions[track.trackId] = {};
    }
    const bool timed = running_ && !audioFailed_ && hasOutput();
    for (Measured next; waiting_ || measured_.pop(&next); waiting_.reset()) {
        if (waiting_) {
            next = *waiting_;
        }
        if (timed && next.sample > heardSamples_) {
            waiting_ = next;
            break;
        }
        if (next.target == Master) {
            result.limiterGain = std::min(result.limiterGain, next.limiterGain);
            for (std::size_t channel = 0; channel < MaxSpeakers && next.layout == result.layout; ++channel) {
                result.master[channel] = std::max(result.master[channel], next.peaks.channels[channel]);
            }
        } else if (const auto track = result.tracks.find(next.target); track != result.tracks.end()) {
            raise(track->second, next.peaks.sides);
            raise(result.channels[next.target], next.peaks.channels);
            ChannelStrip::Reduction& reduction = result.reductions[next.target];
            reduction.gate = std::min(reduction.gate, next.peaks.reduction.gate);
            reduction.compressor = std::min(reduction.compressor, next.peaks.reduction.compressor);
        }
    }
    for (std::size_t index = 0; index < snapshot->streams.size(); ++index) {
        const AudioMixdownClip& clip = snapshot->plan.clips[index];
        const SourceChannels source = snapshot->streams[index]->channels();
        const qint64 now = running_ ? renderSample_.load(std::memory_order_relaxed) : windowSample_;
        if (now >= clip.startSample && now < clip.endSample) {
            result.sources[clip.trackId] = source;
        }
    }
    result.loudness = {integratedLufs_.load(std::memory_order_relaxed),
                       shortTermLufs_.load(std::memory_order_relaxed),
                       truePeakDb_.load(std::memory_order_relaxed)};
    return result;
}

void AudioMixer::dropLevels() noexcept {
    measured_.skip(measured_.size());
    waiting_.reset();
}

void AudioMixer::measureShuttle() noexcept {
    Measured bus;
    bus.sample = deliveredSamples_.load(std::memory_order_relaxed);
    bus.target = Master;
    bus.layout = acquireSnapshot()->layout;
    const std::array<float, MaxSpeakers> peaks = shuttle_->takePeaks();
    std::copy(peaks.begin(), peaks.end(), bus.peaks.channels.begin());
    measured_.push(bus);
}

qint64 AudioMixer::deliverAudio(char* data, qint64 maxBytes) {
    const int bytesPerFrame = outputFormat_.bytesPerFrame();
    const int outputChannels = outputFormat_.channelCount();
    const int mixChannels = speakerCount(outputLayout_);
    if (bytesPerFrame <= 0 || outputChannels <= 0) {
        return 0;
    }
    const int frames = static_cast<int>(std::min<qint64>(maxBytes / bytesPerFrame, 1 << 16));
    if (frames <= 0) {
        return 0;
    }
    const int bytesPerSample = outputFormat_.bytesPerSample();
    const QAudioFormat::SampleFormat sampleFormat = outputFormat_.sampleFormat();
    for (int done = 0; done < frames;) {
        const int count = std::min(frames - done, RenderBlockFrames);
        const float* mix = deliverBuffer_.get();
        deliverMix(deliverBuffer_.get(), count);
        for (int frame = 0; frame < count; ++frame) {
            char* destination = data + static_cast<qint64>(done + frame) * bytesPerFrame;
            for (int channel = 0; channel < outputChannels; ++channel) {
                const float value = channel < mixChannels ? mix[frame * mixChannels + channel] : 0.0F;
                char* sample = destination + channel * bytesPerSample;
                switch (sampleFormat) {
                case QAudioFormat::Float:
                    std::memcpy(sample, &value, sizeof(float));
                    break;
                case QAudioFormat::Int16: {
                    const auto converted = static_cast<qint16>(std::lround(value * 32767.0F));
                    std::memcpy(sample, &converted, sizeof(converted));
                    break;
                }
                case QAudioFormat::Int32: {
                    const auto converted = static_cast<qint32>(
                        std::llround(static_cast<double>(value) * 2147483647.0));
                    std::memcpy(sample, &converted, sizeof(converted));
                    break;
                }
                case QAudioFormat::UInt8:
                    *reinterpret_cast<quint8*>(sample) =
                        static_cast<quint8>(std::lround((value + 1.0F) * 127.5F));
                    break;
                default:
                    std::memset(sample, 0, static_cast<std::size_t>(bytesPerSample));
                    break;
                }
            }
        }
        done += count;
    }
    return static_cast<qint64>(frames) * bytesPerFrame;
}

void AudioMixer::deliverMix(float* output, int frames) {
    if (shuttling_) {
        // Stereo first, spread to the front speakers of the output from the
        // back, so it fits in place.
        shuttle_->render(output, frames);
        measureShuttle();
        tap_->write(output, 2, 1, 2, frames, sampleRate_);
        const float volume = masterVolume_.load(std::memory_order_relaxed);
        const int channels = speakerCount(outputLayout_);
        for (int frame = frames - 1; frame >= 0; --frame) {
            const float left = std::clamp(output[frame * 2] * volume, -1.0F, 1.0F);
            const float right = std::clamp(output[frame * 2 + 1] * volume, -1.0F, 1.0F);
            float* target = output + static_cast<std::ptrdiff_t>(frame) * channels;
            std::fill_n(target, channels, 0.0F);
            target[0] = left;
            target[1] = right;
        }
    } else {
        render(renderSample_.fetch_add(frames), output, frames);
    }
    (QThread::currentThread() == thread() ? deliveriesOnOwner_ : deliveriesElsewhere_)
        .fetch_add(1, std::memory_order_relaxed);
    if (deliveredSamples_.fetch_add(frames) == 0) {
        firstDeliveryNs_.store(steadyNowNs());
    }
}

void AudioMixer::start(qint64 timelinePositionUs, double speed) {
    if (running_) {
        stop();
    }
    endScrub();
    speed_ = speed;
    shuttling_ = speed != 1.0;
    sinkRecoveries_ = 0;
    lastReportedUs_ = std::max<qint64>(0, timelinePositionUs);
    // The clips at the playhead first (at most StartWaitMs): starting into
    // cold streams would begin with a gap.
    QElapsedTimer waited;
    waited.start();
    if (shuttling_) {
        updateShuttlePlan();
    } else {
        cue(usToSample(lastReportedUs_), StartWaitMs);
    }
    lastStartWaitUs_ = waited.nsecsElapsed() / 1000;
    running_ = true;
    beginClockSegment(lastReportedUs_);
    streamTimer_->start();
}

void AudioMixer::scrub(qint64 timelinePositionUs) {
    if (running_) {
        return;
    }
    if (!scrubbing_) {
        if (!outputEnabled_ || !deviceAvailable()) {
            return;
        }
        shuttling_ = true;
        updateShuttlePlan();
        shuttle_->scrub(usToSample(std::max<qint64>(0, timelinePositionUs)));
        scrubbing_ = true;
        startOutput();
    } else {
        updateShuttlePlan();
        shuttle_->scrub(usToSample(std::max<qint64>(0, timelinePositionUs)));
    }
    scrubTimer_->start();
}

void AudioMixer::endScrub() {
    scrubTimer_->stop();
    if (scrubbing_) {
        scrubbing_ = false;
        stopOutput();
        shuttle_->stop();
        shuttling_ = false;
    }
}

bool AudioMixer::deviceAvailable() const {
    return isDirect() || (!QMediaDevices::defaultAudioOutput().isNull() && outputFormat_.isValid());
}

// Starts the clock at `timelinePositionUs` on the current output: a fresh
// sample count, and a new latency measurement once the device pulls.
void AudioMixer::beginClockSegment(qint64 timelinePositionUs) {
    audioMaster_ = false;
    startUs_ = std::max<qint64>(0, timelinePositionUs);
    lastPlayedUs_ = -1;
    heardSamples_ = 0;
    dropLevels(); // counted from the start of the output before
    if (shuttling_) {
        shuttle_->start(usToSample(startUs_), speed_);
    }
    renderSample_.store(usToSample(startUs_));
    deliveredSamples_.store(0);
    firstDeliveryNs_.store(-1);
    wallBaseUs_ = startUs_;
    wallClock_.start();
    audioFailed_ = !outputEnabled_ || !deviceAvailable();
    if (!audioFailed_) {
        startOutput();
    }
}

void AudioMixer::handleOutputChange(const QString& reason) {
    endScrub();
    // Position on the old output first (it still knows what was played).
    const qint64 position = positionUs();
    releaseOutput();
    const int previousRate = sampleRate_;
    if (chooseOutput()) {
        realignToRate(previousRate, position);
    }
    publishSnapshot(); // rate and layout of the new output
    qCInfo(lcAudio).noquote() << reason << "- measuring the device latency again";
    if (running_) {
        beginClockSegment(position);
    }
}

void AudioMixer::handleSinkState(quint64 generation, int stateValue, int errorValue,
                                 qint64 processedUs) {
    if (!sink_ || generation != sinkGeneration_) {
        return; // a report of a sink that has been replaced
    }
    const auto state = static_cast<QAudio::State>(stateValue);
    const auto error = static_cast<QAudio::Error>(errorValue);
    const int previous = lastSinkState_;
    lastSinkState_ = stateValue;
    if (!running_) {
        return;
    }
    // An underrun (IdleState + UnderrunError) is not fatal: the device drained
    // its buffer and starts again with a new fill level.
    if (error == QAudio::OpenError || error == QAudio::IOError || error == QAudio::FatalError) {
        if (sinkRecoveries_ < MaximumSinkRecoveries) {
            ++sinkRecoveries_;
            // Deferred: not from within the report of the sink being replaced.
            QMetaObject::invokeMethod(this, [this, error] {
                handleOutputChange(tr("Audio output reset (error %1)").arg(static_cast<int>(error)));
            }, Qt::QueuedConnection);
        } else {
            fallBackToWallClock(tr("Audio output error %1").arg(static_cast<int>(error)));
        }
        return;
    }
    if (state == QAudio::ActiveState && previous == QAudio::IdleState &&
        deliveredSamples_.load() > 0) {
        // Resumed after an underrun: everything processed so far has been
        // played, measure the new fill level from here.
        latency_.begin(steadyNowNs(), processedUs);
        qCInfo(lcAudio) << "Audio output resumed - measuring the device latency again";
    }
}

void AudioMixer::runOnOutputThread(const std::function<void()>& work) {
    if (QThread::currentThread() == outputThread_) {
        work();
        return;
    }
    QMetaObject::invokeMethod(outputContext_, work, Qt::BlockingQueuedConnection);
}

// Output thread: what the clock needs from the sink, for the GUI thread.
void AudioMixer::publishSinkState() {
    if (!sink_) {
        return;
    }
    const qint64 queuedBytes = std::max<qint64>(0, sink_->bufferSize() - sink_->bytesFree());
    sinkQueuedFrames_.store(queuedBytes / std::max(1, outputFormat_.bytesPerFrame()),
                            std::memory_order_relaxed);
    sinkProcessedUs_.store(sink_->processedUSecs(), std::memory_order_release);
}

void AudioMixer::startOutput() {
    sinkProcessedUs_.store(0);
    sinkQueuedFrames_.store(0);
    isDirect() ? startDirect() : startSink();
}

void AudioMixer::startDirect() {
    const quint64 generation = ++sinkGeneration_;
    DirectOutput::Callbacks callbacks;
    callbacks.render = [this](float* output, int frames) { deliverMix(output, frames); };
    callbacks.position = [this](qint64 playedUs, qint64 queuedFrames) {
        sinkQueuedFrames_.store(queuedFrames, std::memory_order_relaxed);
        sinkProcessedUs_.store(playedUs, std::memory_order_release);
    };
    callbacks.failed = [this, generation](const QString& reason) {
        QMetaObject::invokeMethod(this, [this, generation, reason] {
            if (generation == sinkGeneration_) {
                refuseDirect(reason);
            }
        }, Qt::QueuedConnection);
    };
    QString error;
    directRunning_ = direct_->start(directDevice_, *directFormat_, routingFor(outputLayout_),
                                    std::move(callbacks), &error);
    if (!directRunning_) {
        refuseDirect(error);
    }
}

void AudioMixer::refuseDirect(const QString& reason) {
    directRefused_ = true;
    notifyStatus(tr("Direct audio output ended (%1) - playing on the system output.").arg(reason));
    handleOutputChange(tr("Direct output: %1").arg(reason));
}

void AudioMixer::startSink() {
    const bool create = sink_ == nullptr;
    const QAudioDevice device = QMediaDevices::defaultAudioOutput();
    if (create) {
        ++sinkGeneration_;
        sinkDeviceId_ = device.id();
        lastSinkState_ = -1;
    }
    const quint64 generation = sinkGeneration_;
    bool failed = false;
    // The sink and its source live on the output thread: the device pulls
    // samples there (readData), independent of the GUI event loop.
    runOnOutputThread([&] {
        if (create) {
            sink_ = new QAudioSink(device, outputFormat_, outputContext_);
            sink_->setBufferSize(static_cast<qsizetype>(outputFormat_.bytesForDuration(
                static_cast<qint64>(SinkBufferMs) * 1000)));
            QAudioSink* sink = sink_;
            connect(sink, &QAudioSink::stateChanged, outputContext_,
                    [this, sink, generation](QAudio::State state) {
                        const int error = static_cast<int>(sink->error());
                        const qint64 processed = sink->processedUSecs();
                        QMetaObject::invokeMethod(this, [=] {
                            handleSinkState(generation, static_cast<int>(state), error, processed);
                        }, Qt::QueuedConnection);
                    });
        }
        if (!ioDevice_->isOpen()) {
            ioDevice_->open(QIODevice::ReadOnly);
        }
        sink_->start(ioDevice_);
        failed = sink_->error() != QAudio::NoError;
        sinkPollTimer_->start();
    });
    if (failed) {
        fallBackToWallClock(tr("Audio output could not be started"));
    }
}

void AudioMixer::stopOutput() {
    if (directRunning_) {
        direct_->stop();
        directRunning_ = false;
        ++sinkGeneration_;
    }
    if (!sink_) {
        return;
    }
    runOnOutputThread([this] {
        sinkPollTimer_->stop();
        sink_->stop();
        // A pull the sink has already queued on this thread finds the source
        // closed: deliverMix() must not run while start() changes its state.
        ioDevice_->close();
    });
}

void AudioMixer::releaseOutput() {
    if (directRunning_) {
        stopOutput();
    }
    if (sink_) {
        runOnOutputThread([this] {
            sinkPollTimer_->stop();
            sink_->disconnect(outputContext_);
            sink_->stop();
            ioDevice_->close(); // as in stopOutput()
            delete sink_;
            sink_ = nullptr;
        });
        ++sinkGeneration_;
    }
    sinkDeviceId_.clear();
    lastSinkState_ = -1;
}

void AudioMixer::stop() {
    if (!running_) {
        endScrub();
        return;
    }
    lastReportedUs_ = positionUs();
    running_ = false;
    audioMaster_ = false;
    stopOutput();
    dropLevels(); // never heard
    streamTimer_->stop();
    if (shuttling_) {
        shuttle_->stop();
        shuttling_ = false;
    }
    windowSample_ = usToSample(lastReportedUs_);
}

bool AudioMixer::isRunning() const noexcept {
    return running_;
}

bool AudioMixer::isAudioMaster() const noexcept {
    return running_ && audioMaster_;
}

qint64 AudioMixer::deviceLatencyUs() const noexcept {
    return latency_.latencyUs();
}

int AudioMixer::latencyMeasurements() const noexcept {
    return latency_.measurements();
}

void AudioMixer::fallBackToWallClock(const QString& reason) {
    if (audioFailed_) {
        return;
    }
    audioFailed_ = true;
    audioMaster_ = false;
    wallBaseUs_ = lastReportedUs_;
    wallClock_.start();
    stopOutput();
    qCWarning(lcAudio).noquote() << "Falling back to the wall clock:" << reason;
    notifyStatus(tr("%1 - playback continues without audio clock.").arg(reason));
}

// Timeline time passed in `realUs` at the current speed.
qint64 AudioMixer::travelledUs(qint64 realUs) const noexcept {
    return speed_ == 1.0 ? realUs : std::llround(static_cast<double>(realUs) * speed_);
}

qint64 AudioMixer::positionUs() {
    if (!running_) {
        return lastReportedUs_;
    }
    qint64 candidate = lastReportedUs_;
    const qint64 delivered = deliveredSamples_.load();
    if (!audioFailed_ && hasOutput() && delivered > 0) {
        const qint64 deliveredUs = samplesToUs(delivered);
        // Played position as reported by the backend; if the backend does not
        // report it, estimate it from what is still queued in the sink.
        qint64 playedUs = sinkProcessedUs_.load(std::memory_order_acquire);
        if (playedUs > 0) {
            // processedUSecs() counts samples handed to the device, which runs
            // ahead of the speaker by the device latency (see
            // DeviceLatencyEstimator); measured from the first delivery of each
            // output and subtracted.
            const qint64 firstNs = firstDeliveryNs_.load();
            if (firstNs >= 0 && latencyAnchorNs_ != firstNs) {
                latencyAnchorNs_ = firstNs;
                latency_.begin(firstNs, 0);
                sinkRecoveries_ = 0;
            }
            playedUs -= latency_.observe(playedUs, steadyNowNs());
        } else {
            playedUs = deliveredUs - samplesToUs(sinkQueuedFrames_.load(std::memory_order_relaxed));
        }
        playedUs = std::clamp<qint64>(playedUs, 0, deliveredUs);
        if (playedUs != lastPlayedUs_) {
            lastPlayedUs_ = playedUs;
            audioAnchorTimer_.start();
        } else {
            const qint64 extrapolated = std::min(
                audioAnchorTimer_.nsecsElapsed() / 1000, MaxExtrapolationUs);
            playedUs = std::min(playedUs + extrapolated, deliveredUs);
        }
        heardSamples_ = usToSample(playedUs);
        tap_->setAhead(delivered - heardSamples_);
        candidate = startUs_ + travelledUs(playedUs);
        audioMaster_ = true;
    } else {
        if (!audioFailed_ && wallClock_.elapsed() > FirstDeliveryTimeoutMs) {
            fallBackToWallClock(tr("The audio device did not request samples"));
        }
        // Until the device starts pulling (or without a device), the wall
        // clock keeps the playhead moving.
        candidate = wallBaseUs_ + travelledUs(wallClock_.nsecsElapsed() / 1000);
    }
    lastReportedUs_ = speed_ < 0.0 ? std::clamp<qint64>(candidate, 0, lastReportedUs_)
                                   : std::max(lastReportedUs_, candidate);
    return lastReportedUs_;
}

void AudioMixer::notifyStatus(const QString& message) {
    if (statusHandler_) {
        statusHandler_(message);
    }
}

AudioMixer::DeliveryThreads AudioMixer::deliveryThreads() const noexcept {
    return {deliveriesOnOwner_.load(std::memory_order_relaxed),
            deliveriesElsewhere_.load(std::memory_order_relaxed)};
}

int AudioMixer::activeStreamCount() const noexcept {
    return static_cast<int>(streams_.size());
}

qint64 AudioMixer::sourceUnderrunFrames() const {
    qint64 frames = 0;
    for (const auto& [key, entry] : streams_) {
        frames += entry.stream->underrunFrames();
    }
    return frames;
}

qint64 AudioMixer::lastStartWaitUs() const noexcept {
    return lastStartWaitUs_;
}
