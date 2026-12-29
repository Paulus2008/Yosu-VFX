#pragma once

#include "SpeakerStates.h"
#include "backend/Audio/Mix/AudioMix.h"
#include "backend/Audio/Playback/AudioMixer.h"

#include <QPointer>
#include <QString>
#include <QWidget>

#include <functional>
#include <utility>
#include <vector>

class AudioLevelMeter;
class OutputRoutingDialog;
class SpeakerList;
class QComboBox;
class QHBoxLayout;
class QLabel;
class QSlider;
class QToolButton;

// Audio page: one channel strip per audio track (fader, pan, mute, solo,
// meter, stereo or surround, LFE send) and the master strip (fader, meter of
// the bus, every speaker of the layout with its level and output, channel layout,
// LFE filter, limiter, loudness, monitoring, export).
// Edits the AudioMix of the timeline; the mixer and the export apply it. Where a surround track sits is the
// business of the SpatialPanel.
class AudioMixerPanel final : public QWidget {
public:
    struct Track {
        int id = -1;
        QString name;
    };
    using ChangedHandler = std::function<void(const AudioMix&)>;
    using MonitoringHandler = std::function<void(const AudioMixer::Monitoring&)>;
    using DeviceList = std::function<std::vector<DirectOutput::Device>()>;
    using OutputList = std::function<std::vector<QString>(const QString& device)>;

    explicit AudioMixerPanel(QWidget* parent = nullptr);

    void setTracks(const std::vector<Track>& tracks);
    void setMix(const AudioMix& mix);
    const AudioMix& mix() const noexcept { return mix_; }
    void setChangedHandler(ChangedHandler handler);
    // Speakers or headphones, the head for these, and the device: a matter of
    // this machine, not of the mix. The handler is called when the user picks
    // another one.
    void setMonitoring(const AudioMixer::Monitoring& monitoring);
    // Speakers or headphones, as if chosen here: goes to the handler.
    void chooseMonitorMode(AudioMixer::MonitorMode mode);
    void setMonitoringHandler(MonitoringHandler handler) { monitoringHandler_ = std::move(handler); }
    // `devices` is asked whenever the output menu opens, `outputs` (their
    // names) when they are assigned.
    void setOutputLists(DeviceList devices, OutputList outputs);
    // How a device that is picked is heard at first; without it: speakers.
    void setModeOf(std::function<AudioMixer::MonitorMode(const QString& device)> modeOf) { modeOf_ = std::move(modeOf); }
    void setLoudnessResetHandler(std::function<void()> handler) {
        loudnessResetHandler_ = std::move(handler);
    }
    // Keys of fader, LFE send and place in the room are shown and set here.
    void setPlayhead(int timelineFrame);
    void setExportHandler(std::function<void()> handler) { exportHandler_ = std::move(handler); }
    // Meters: peaks since the last call (AudioMixer::takeLevels()).
    void setLevels(const AudioMixer::Levels& levels);
    // Solo and mute of the speakers (listening only).
    void setSpeakerStates(const SpeakerStates& states);
    void setSpeakerStatesHandler(std::function<void(const SpeakerStates&)> handler) { statesHandler_ = std::move(handler); }

private:
    struct Strip;
    Strip* makeStrip(const Track& track);
    void buildMaster(QWidget* master);
    void buildMastering(QWidget* master, QHBoxLayout* row);
    void displayMaster();
    void fillOutputMenu();
    void pick(const AudioMixer::Monitoring& monitoring);
    void assignOutputs();
    // What each channel of the bus is played on, in words.
    std::vector<QString> outputs() const;
    void displayLfe(Strip& strip);
    // Changes the strip of the mix, shows it and reports the mix.
    void editStrip(Strip& strip, const std::function<void(AudioTrackMix&)>& change);
    void notifyChanged();

    QWidget* stripArea_ = nullptr;
    QHBoxLayout* strips_ = nullptr;
    std::vector<Strip*> stripWidgets_;
    AudioLevelMeter* masterMeter_ = nullptr;
    SpeakerList* speakers_ = nullptr;
    QPointer<SpeakerList> menuSpeakers_; // in the output menu, while it is open
    QPointer<OutputRoutingDialog> routingDialog_;
    AudioMixer::Levels levels_; // the last ones
    SpeakerStates speakerStates_;
    std::function<void(const SpeakerStates&)> statesHandler_;
    QSlider* masterFader_ = nullptr;
    QLabel* masterValue_ = nullptr;
    QComboBox* layoutCombo_ = nullptr;
    QComboBox* monitorCombo_ = nullptr;
    QToolButton* hrtfButton_ = nullptr;
    QToolButton* outputButton_ = nullptr;
    QComboBox* lfeFilterCombo_ = nullptr;
    QComboBox* limiterCombo_ = nullptr;
    QLabel* reduction_ = nullptr;
    QLabel* integrated_ = nullptr;
    QLabel* shortTerm_ = nullptr;
    QLabel* truePeak_ = nullptr;
    AudioMix mix_;
    int playhead_ = 0;
    AudioMixer::Monitoring monitoring_;
    ChangedHandler changedHandler_;
    MonitoringHandler monitoringHandler_;
    DeviceList deviceList_;
    OutputList outputList_;
    std::function<AudioMixer::MonitorMode(const QString&)> modeOf_;
    std::function<void()> loudnessResetHandler_;
    std::function<void()> exportHandler_;
};
