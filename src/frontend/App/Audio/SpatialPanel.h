#pragma once

#include "SpatialViewport.h"
#include "backend/Audio/Mix/AudioMix.h"

#include <QString>
#include <QWidget>

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <utility>
#include <vector>

class DragSpinBox;
class QComboBox;
class QLabel;
class QToolButton;
struct SourceChannels;

// Audio page: where the tracks of the mix sit in the room, over time. The
// SpatialViewport, the exact values of the chosen track and its keys at the
// playhead. A track that plays a sound field (Ambisonics) has no place in the
// room; its values are the rotation of the field. Edits the AudioMix like the
// mixer panel beside it.
//
// Every audio track can be chosen and moved at any time: one that is still
// Stereo becomes a Surround track. Keys come from Auto-Key and the key button
// only (KeyedValues::edit). A click on a speaker makes
// the chosen track Direct and sends it there; its place in the room is kept for
// later. Solo and mute of a speaker are for the ear only, not in the mix.
class SpatialPanel final : public QWidget {
public:
    using ChangedHandler = std::function<void(const AudioMix&)>;
    using SeekHandler = std::function<void(int timelineFrame)>;

    explicit SpatialPanel(QWidget* parent = nullptr);

    void setTracks(std::vector<std::pair<int, QString>> tracks); // id, name
    void setMix(const AudioMix& mix);
    // The track to be edited (an audio track or clip of the timeline was clicked).
    void selectTrack(int trackId);
    void setPlayhead(int timelineFrame);
    // What the tracks play at the playhead (AudioMixer::Levels). A track that
    // plays nothing there stays what it was.
    void setSources(const std::map<int, SourceChannels>& sources);
    void setChangedHandler(ChangedHandler handler) { changedHandler_ = std::move(handler); }
    // Jumps to the previous or next key.
    void setSeekHandler(SeekHandler handler) { seekHandler_ = std::move(handler); }
    // Peaks of the bus (AudioMixer::Levels::master).
    void setSpeakerLevels(const std::array<float, MaxSpeakers>& peaks);
    // Whether the mix is heard for headphones, where both ears hear every speaker:
    // the same switch as in the mixer, in sight where one listens for a place.
    void setHeadphones(bool on);
    void setHeadphonesHandler(std::function<void(bool on)> handler) { headphonesHandler_ = std::move(handler); }
    // Solo and mute of the speakers, here or from the list in the mixer.
    void setSpeakerStates(const SpeakerStates& states);
    void setSpeakerStatesHandler(std::function<void(const SpeakerStates&)> handler) { statesHandler_ = std::move(handler); }

private:
    // The tracks into selector and viewport (there the Surround tracks and the
    // chosen one), then showPosition().
    void refresh();
    // Fields and key buttons at the playhead.
    void showPosition();
    void moveTo(int trackId, const SpatialPosition& position);
    // One field of the chosen track was turned to `value`.
    void setValue(std::size_t index, float value);
    bool isField(int trackId) const;
    // Calls `visit` with the keyed values the fields show: the rotation of a
    // sound field, else the position.
    template<typename Strip, typename Visit>
    void visitValues(Strip& strip, const Visit& visit) const {
        if (isField(trackId_)) {
            visit(strip.rotation);
        } else {
            visit(strip.spatial);
        }
    }
    // Changes these values of the chosen strip, which is then in the room, and
    // reports the mix.
    template<typename Change>
    void editKeys(const Change& change) {
        AudioTrackMix strip = mix_.track(trackId_);
        visitValues(strip, change);
        strip.mode = AudioTrackMode::Surround;
        take(strip);
    }
    void take(const AudioTrackMix& strip);
    // What a click on a speaker does to the chosen track.
    void sendTo(int maskBit, bool toggle);
    void showSpeakerMenu(int channel, const QPoint& globalPosition);
    void showSpeakerStates();

    AudioMix mix_;
    std::vector<std::pair<int, QString>> tracks_;
    std::map<int, SpatialViewport::Source> sources_; // what the tracks played last
    int trackId_ = -1; // chosen track, -1: there are none
    int playhead_ = 0;
    QComboBox* trackCombo_ = nullptr;
    QToolButton* perspectiveButton_ = nullptr;
    QToolButton* headphonesButton_ = nullptr;
    QToolButton* distanceButton_ = nullptr;
    QToolButton* autoKeyButton_ = nullptr;
    QToolButton* keyButton_ = nullptr;
    QToolButton* previousButton_ = nullptr;
    QToolButton* nextButton_ = nullptr;
    QToolButton* clearButton_ = nullptr;
    SpatialViewport* viewport_ = nullptr;
    std::array<QLabel*, SpatialPosition::Values> labels_{};
    std::array<DragSpinBox*, SpatialPosition::Values> fields_{};
    ChangedHandler changedHandler_;
    SeekHandler seekHandler_;
    std::function<void(const SpeakerStates&)> statesHandler_;
    std::function<void(bool)> headphonesHandler_;
    // Of the speakers, by Speaker::maskBit: another layout keeps them.
    std::uint64_t mutedSpeakers_ = 0;
    std::uint64_t soloedSpeakers_ = 0;
};
