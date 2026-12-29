#pragma once

#include "App/Media/MediaFacts.h"
#include "App/Timeline/TimelineModel.h"
#include "backend/Audio/Mix/AudioMix.h"
#include "backend/Audio/Spatial/ChannelLayoutDescriptor.h"
#include "backend/Effects/Stack/EffectStack.h"

#include <QSize>
#include <QString>
#include <QWidget>

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class EffectParameterEditor;
class KeyframeCurvePanel;
class QCheckBox;
class QComboBox;
class QLabel;

// Inspector of the clips selected on the timeline. It shows the primary one;
// where the others of its kind differ it shows a dash, and a value set here is
// set for all of them (a title: only the primary's).
//   title    the Text nodes of its graph
//   picture  Transform, Cropping, Composite (ClipLook), Retime, Source
//   sound    Volume, Fades, the strip of its track, its channels, Source
// Every group is a list of parameters shown by the EffectParameterEditor, so
// reset (double-click), keyframes and ranges work alike everywhere; the curve
// editor below shows the keys of the clip. Holds no state of its own: it shows
// what setClip() says and reports edits as whole new values, one per clip.
class ClipInspector final : public QWidget {
public:
    // What every selected clip can be given.
    struct Values {
        int id = -1;
        std::shared_ptr<const EffectInstance> look; // null: as it is
        ClipRetime retime;
        bool canRetime = false; // has a time axis
        int fadeInFrames = 0;
        int fadeOutFrames = 0;
        int colour = 0;        // TimelineClip::colour
        int startFrame = 0;
        std::int64_t firstFrame = 0; // sourceStartFrame
        int durationFrames = 1;
        // The frame of its source under the playhead, the nearest it has.
        std::int64_t timeAt(int playhead) const noexcept {
            return firstFrame + std::clamp(playhead - startFrame, 0, std::max(0, durationFrames - 1));
        }
    };
    struct Clip : Values {
        bool picture = true;
        QString name;
        std::shared_ptr<const EffectStack> effects;
        FrameRate rate{24, 1};
        QSize timelineSize;
        MediaFacts facts;
    };
    // The strip a clip with sound plays through, and those of the others.
    struct Track {
        int id = -1;
        QString name;
        AudioTrackMix strip;
        std::vector<std::pair<int, AudioTrackMix>> others; // tracks, each once
        SpeakerLayout bus = SpeakerLayout::Stereo;
        ChannelLayoutDescriptor channels;
    };
    template<typename Value>
    using PerClip = std::vector<std::pair<int, Value>>;
    struct Handlers {
        std::function<void(const PerClip<std::shared_ptr<const EffectInstance>>&)> looks;
        std::function<void(int clipId, const EffectStack&)> effects;
        std::function<void(const PerClip<ClipRetime>&)> retimes;
        std::function<void(const PerClip<std::pair<int, int>>&)> fades; // in, out
        std::function<void(const std::vector<std::pair<int, AudioTrackMix>>&)> strips; // by track
        std::function<void(int colour)> colour; // of all
    };

    explicit ClipInspector(QWidget* parent = nullptr);

    void setHandlers(Handlers handlers) { handlers_ = std::move(handlers); }
    // `track`: only for sound. No clip hides everything. `others`: the other
    // selected clips of the same kind; none: as last said, only the time went
    // on (they are not compared again on every frame of the playback).
    void setClip(const std::optional<Clip>& clip, const std::optional<Track>& track, int playhead, std::optional<std::vector<Values>> others);

private:
    struct ChannelRow {
        QLabel* label = nullptr;
        QCheckBox* mute = nullptr;
        QCheckBox* solo = nullptr;
    };
    EffectInstance lookOf(const Values& clip) const;
    // The primary clip and the others.
    template<typename Function>
    void forEachClip(const Function& function) const;
    template<typename Function>
    void forEachStrip(const Function& function); // changes them, then reports
    void showTitle();
    void showLook();
    void compareLooks(const std::vector<float>& shown);
    void showTime();
    void showTrack();
    void showFacts();
    void editLook(const std::vector<float>& shown);
    void editRetime(const std::vector<float>& shown);
    void editFades(const std::vector<float>& shown);
    void editTrack(const std::vector<float>& shown);
    void editLooks(const std::function<void(EffectInstance& look, const Values& clip)>& edit);
    // Changes the shown Text node (index into the stack).
    void editTitle(const std::function<void(EffectStack& stack, int index)>& edit);

    Clip clip_;
    int playhead_ = 0;
    std::int64_t time() const noexcept { return clip_.timeAt(playhead_); }
    std::vector<Values> others_;
    bool compares_ = true; // else what differs is still known
    // Where the clips shown differ, per value of each editor.
    std::vector<char> lookMixed_;
    std::vector<char> retimeMixed_;
    std::vector<char> fadeMixed_;
    std::vector<char> trackMixed_;
    std::optional<Track> track_;
    Handlers handlers_;
    QLabel* title_ = nullptr;
    QComboBox* colour_ = nullptr;
    QComboBox* titleNodes_ = nullptr; // more than one text: which
    int titleNode_ = -1;
    EffectParameterEditor* titleEditor_ = nullptr;
    EffectParameterEditor* lookEditor_ = nullptr;
    KeyframeCurvePanel* curves_ = nullptr;
    EffectParameterEditor* retimeEditor_ = nullptr;
    EffectParameterEditor* fadeEditor_ = nullptr;
    EffectParameterEditor* trackEditor_ = nullptr;
    QWidget* matrix_ = nullptr;
    QLabel* matrixTitle_ = nullptr;
    std::array<ChannelRow, MaxSourceChannels> channels_{};
    QWidget* facts_ = nullptr;
    std::array<std::pair<QLabel*, QLabel*>, 8> factRows_{};
};
