#pragma once

#include "backend/Audio/Mix/AudioMix.h"
#include "backend/Audio/Playback/AudioMixer.h"

#include <QString>
#include <QWidget>

#include <functional>
#include <utility>
#include <vector>

class DragSpinBox;
class EqCurveView;
class QComboBox;
class QGridLayout;
class QLabel;
class QToolButton;

// Audio page: what happens to one track before its fader (gate, equalizer,
// compressor, sub-harmonics) and how much of it goes into the room; for the
// master its equalizer and the room itself. Edits the AudioMix like the mixer
// panel beside it.
class ProcessingPanel final : public QWidget {
public:
    using ChangedHandler = std::function<void(const AudioMix&)>;

    explicit ProcessingPanel(QWidget* parent = nullptr);

    void setTracks(const std::vector<std::pair<int, QString>>& tracks); // id, name
    void setMix(const AudioMix& mix);
    void selectTrack(int trackId);
    void setChangedHandler(ChangedHandler handler) { changedHandler_ = std::move(handler); }
    // Only this band of the target is to be heard (AudioMixer::auditionBand).
    void setAuditionHandler(std::function<void(int target, int band)> handler) { auditionHandler_ = std::move(handler); }

    // The track that is shown, or AudioMixer::Master.
    int target() const noexcept { return target_; }
    void setLevels(const AudioMixer::Levels& levels);
    // What was heard of the target since the last call.
    void addSamples(const float* samples, int frames, int sampleRate);

private:
    // What the controls show and change: the strip of a track, or for the
    // master its equalizer in `strip.eq`.
    struct Values {
        AudioTrackMix strip;
        RoomSettings room;
    };
    struct Field {
        DragSpinBox* box = nullptr;
        double (*get)(const Values&) = nullptr;
        void (*set)(Values&, double) = nullptr;
    };
    struct Switch {
        QToolButton* button = nullptr;
        bool (*get)(const Values&) = nullptr;
        void (*set)(Values&, bool) = nullptr;
    };
    class ReductionMeter;
    struct Section {
        QWidget* widget = nullptr;
        QGridLayout* grid = nullptr;
        int cells = 0;
    };

    Section makeSection(const char* name);
    Switch& addSwitch(Section& section, const char* name, const QString& text, const QString& tip,
                      bool (*get)(const Values&), void (*set)(Values&, bool));
    void addField(Section& section, const char* name, const QString& text, const QString& tip, double low, double high,
                  double step, int decimals, const QString& unit, double (*get)(const Values&), void (*set)(Values&, double));
    void buildEqualizer(class QVBoxLayout* layout);
    void buildTrack(QVBoxLayout* layout);
    void buildRoom(QVBoxLayout* layout);

    Values values() const;
    void take(const Values& values); // into the mix, shown and reported
    void changeBand(const std::function<void(EqBand&)>& change);
    void showValues(const Values& values);
    void showBand(const EqSettings& eq);
    void showTarget();

    AudioMix mix_;
    int target_ = AudioMixer::Master;
    int band_ = 1;
    std::vector<Field> fields_;
    std::vector<Switch> switches_;
    QComboBox* targetCombo_ = nullptr;
    EqCurveView* curve_ = nullptr;
    QComboBox* bandCombo_ = nullptr;
    QToolButton* bandOn_ = nullptr;
    QToolButton* bandListen_ = nullptr;
    QComboBox* shapeCombo_ = nullptr;
    DragSpinBox* bandHz_ = nullptr;
    DragSpinBox* bandGain_ = nullptr;
    DragSpinBox* bandQ_ = nullptr;
    QComboBox* slopeCombo_ = nullptr;
    QWidget* trackArea_ = nullptr;
    QWidget* roomArea_ = nullptr;
    QComboBox* roomCombo_ = nullptr;
    ReductionMeter* gateMeter_ = nullptr;
    ReductionMeter* compressorMeter_ = nullptr;
    ChangedHandler changedHandler_;
    std::function<void(int, int)> auditionHandler_;
};
