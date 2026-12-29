#include "MainWindow.h"

#include "Audio/AudioMixerPanel.h"
#include "Audio/RecordController.h"
#include "Color/ColorPanel.h"
#include "ControlSurfaces/ControlSurfaceDialog.h"
#include "ControlSurfaces/ControlSurfaces.h"
#include "ControlSurfaces/SurfaceActions.h"
#include "Timeline/TimelineWidget.h"

#include <QMenu>

#include <algorithm>
#include <cmath>

// Control surfaces at the program: the chosen stage of the Color page while that is
// in sight, eight audio tracks and the master, the transport.

namespace {

using Control = SurfaceControl;

std::vector<const TimelineTrack*> audioTracks(const TimelineModel& timeline) {
    std::vector<const TimelineTrack*> result;
    for (const TimelineTrack& track : timeline.tracks()) {
        if (track.type == TimelineTrackType::Audio) {
            result.push_back(&track);
        }
    }
    return result;
}

} // namespace

void MainWindow::createControlSurfaces(QMenu* menu) {
    surfaces_ = new ControlSurfaces({[this](const std::vector<SurfaceEvent>& events) { applySurface(events); }, [this] { return surfaceState(); }}, this);
    QAction* action = menu->addAction(tr("Control Surfaces…"));
    action->setObjectName(QStringLiteral("controlSurfacesAction"));
    connect(action, &QAction::triggered, this, [this] { ControlSurfaceDialog(*surfaces_, this).exec(); });
    surfaces_->connectTo(ControlSurfaces::Setup::load());
}

void MainWindow::applySurface(const std::vector<SurfaceEvent>& events) {
    // All moves of one kind become one change of the project; a button first
    // finishes what was moved before it.
    std::optional<GradeStage> stage;
    std::optional<AudioMix> mix;
    const auto finish = [&] {
        if (stage) {
            colorPanel_->changeStage(*stage);
            stage.reset();
        }
        if (mix) {
            TimelineProcessing processing = processing_;
            processing.audioMix = *mix;
            setTimelineProcessing(processing, false);
            mix.reset();
        }
    };
    const int frame = timelineWidget_->playheadFrame();
    for (const SurfaceEvent& event : events) {
        if (isGrade(event.control)) {
            if (colorPanel_->isVisible() && colorPanel_->hasClip()) {
                GradeStage next = stage ? *stage : colorPanel_->shownStage();
                if (SurfaceActions::apply(event, &next.correction)) {
                    stage = std::move(next);
                }
            }
            continue;
        }
        if (const int strip = SurfaceActions::stripOf(event.control); strip >= 0 || event.control == Control::MasterFader) {
            AudioMix next = mix ? *mix : processing_.audioMix;
            bool changed = false;
            if (strip < 0) {
                const float gain = SurfaceActions::moved(event, next.masterGainDb());
                changed = gain != next.masterGainDb();
                next.setMasterGainDb(gain);
            } else if (const auto tracks = audioTracks(timelineWidget_->timeline()); static_cast<std::size_t>(surfaceBank_ + strip) < tracks.size()) {
                const int id = tracks[static_cast<std::size_t>(surfaceBank_ + strip)]->id;
                AudioTrackMix track = next.track(id);
                changed = SurfaceActions::apply(event, &track, frame);
                next.setTrack(id, track);
            }
            if (changed) {
                mix = std::move(next);
            }
            continue;
        }
        finish();
        if (event.control == Control::Jog) {
            if (const int frames = static_cast<int>(std::lround(event.value)); event.kind == SurfaceEvent::Kind::Turn && frames != 0) {
                transport_->target().step(frames);
            }
        } else if (event.kind == SurfaceEvent::Kind::Press) {
            pressSurface(event.control);
        }
    }
    finish();
}

void MainWindow::pressSurface(SurfaceControl control) {
    const TransportControl::Target& transport = transport_->target();
    switch (control) {
    case Control::BankLeft: surfaceBank_ = std::max(0, surfaceBank_ - SurfaceStrips); break;
    case Control::BankRight:
        if (surfaceBank_ + SurfaceStrips < static_cast<int>(audioTracks(timelineWidget_->timeline()).size())) {
            surfaceBank_ += SurfaceStrips;
        }
        break;
    case Control::PlayPause: transport.toggle(); break;
    case Control::PlayForward: transport.shuttle(1); break;
    case Control::PlayReverse: transport.shuttle(-1); break;
    case Control::Stop: transport.pause(); break;
    case Control::StepForward: transport.step(1); break;
    case Control::StepBack: transport.step(-1); break;
    case Control::MarkIn: transport.markIn(); break;
    case Control::MarkOut: transport.markOut(); break;
    case Control::Record: toggleRecording(); break;
    case Control::AddMarker: timelineWidget_->addMarker(false); break;
    case Control::NextEdit:
    case Control::PreviousEdit: {
        const bool forward = control == Control::NextEdit;
        const int here = timelineWidget_->playheadFrame();
        std::optional<int> best;
        for (const TimelineClip& clip : timelineWidget_->timeline().clips()) {
            for (const int edge : {clip.startFrame, clip.endFrame()}) {
                if (forward ? edge > here && (!best || edge < *best) : edge < here && (!best || edge > *best)) {
                    best = edge;
                }
            }
        }
        if (best) {
            timelineWidget_->seekToFrame(*best);
        }
        break;
    }
    case Control::Undo: stepHistory(false); break;
    case Control::Redo: stepHistory(true); break;
    default:
        if (!colorPanel_->isVisible() || !colorPanel_->hasClip()) {
            break;
        }
        if (control == Control::NextStage || control == Control::PreviousStage) {
            colorPanel_->selectStage(colorPanel_->stage() + (control == Control::NextStage ? 1 : -1));
        } else if (control == Control::ResetStage) {
            GradeStage stage = colorPanel_->shownStage();
            stage.correction = {};
            colorPanel_->changeStage(stage);
        } else if (control == Control::GradeKey) {
            colorPanel_->toggleKey();
        }
    }
}

SurfaceState MainWindow::surfaceState() const {
    SurfaceState state;
    if (colorPanel_->isVisible() && colorPanel_->hasClip()) {
        const ColorCorrection correction = colorPanel_->shownStage().correction;
        for (std::size_t index = 0; isGrade(static_cast<Control>(index)); ++index) {
            state.values[index] = SurfaceActions::gradeValue(correction, static_cast<Control>(index));
        }
    }
    const int frame = timelineWidget_->playheadFrame();
    const std::vector<const TimelineTrack*> tracks = audioTracks(timelineWidget_->timeline());
    for (int strip = 0; strip < SurfaceStrips && static_cast<std::size_t>(surfaceBank_ + strip) < tracks.size(); ++strip) {
        const TimelineTrack& track = *tracks[static_cast<std::size_t>(surfaceBank_ + strip)];
        state.names[static_cast<std::size_t>(strip)] = QString::fromStdString(track.name);
        for (const Control first : {Control::Fader1, Control::Pan1, Control::Mute1, Control::Solo1}) {
            state[stripControl(first, strip)] = SurfaceActions::stripValue(processing_.audioMix.track(track.id), stripControl(first, strip), frame);
        }
    }
    state[Control::MasterFader] = processing_.audioMix.masterGainDb();
    state[Control::PlayPause] = timelineWidget_->isPlaying() ? 1.0F : 0.0F;
    state[Control::Record] = recording_->isActive() ? 1.0F : 0.0F;
    state.timecode = timelineWidget_->timeline().timecode().at(frame);
    return state;
}
