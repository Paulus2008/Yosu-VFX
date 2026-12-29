#include "SpatialPanel.h"

#include "App/Color/Controls/DragSpinBox.h"
#include "backend/Audio/Spatial/SpeakerLayout.h"

#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidgetAction>

#include <algorithm>
#include <cmath>

namespace {

// By the place of the track in the mixer, so a track keeps its colour.
QColor trackColor(std::size_t index) {
    static const std::array<QColor, 6> colors{
        QColor(0x4f, 0xa3, 0xe3), QColor(0xe6, 0x8a, 0x3c), QColor(0x5f, 0xc4, 0x7a),
        QColor(0xd4, 0x6f, 0xb8), QColor(0xe0, 0xc2, 0x4a), QColor(0x8f, 0x86, 0xe8)};
    return colors[index % colors.size()];
}

struct Field {
    QString label;
    QString tip;
    double minimum;
    double maximum;
    double step;
};

std::vector<Field> fieldsOf(bool soundField) {
    if (soundField) {
        constexpr double Yaw = static_cast<double>(SoundfieldRotation::MaximumYaw);
        constexpr double Tilt = static_cast<double>(SoundfieldRotation::MaximumTilt);
        return {{QObject::tr("Yaw"), QObject::tr("Turns the sound field to the right, in degrees"), -Yaw, Yaw, 1.0},
                {QObject::tr("Pitch"), QObject::tr("Tilts the front of the sound field up, in degrees"), -Tilt, Tilt, 1.0},
                {QObject::tr("Roll"), QObject::tr("Tilts the sound field to the right, in degrees"), -Tilt, Tilt, 1.0}};
    }
    return {{QObject::tr("X"), QObject::tr("Left (-1) to right (1)"), -1.0, 1.0, 0.01},
            {QObject::tr("Y"), QObject::tr("Behind (-1) to front (1)"), -1.0, 1.0, 0.01},
            {QObject::tr("Z"), QObject::tr("Ear height (0) to above (1)"), 0.0, 1.0, 0.01},
            {QObject::tr("Radius"), QObject::tr("Mono source: a point (0) to all speakers (1)\n"
                                                "Stereo source: how far left and right are apart"), 0.0, 1.0, 0.01}};
}

} // namespace

SpatialPanel::SpatialPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("spatialPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 4, 6, 4);
    layout->setSpacing(4);

    const auto button = [this](const QString& text, const char* name, const QString& tip) {
        auto* result = new QToolButton(this);
        result->setText(text);
        result->setObjectName(QLatin1String(name));
        result->setToolTip(tip);
        return result;
    };
    trackCombo_ = new QComboBox(this);
    trackCombo_->setObjectName(QStringLiteral("spatialTrack"));
    perspectiveButton_ = button(tr("3D"), "spatialPerspective",
                                tr("Perspective view: drag the room to turn it, wheel to zoom,\n"
                                   "Shift + drag moves a track up and down"));
    perspectiveButton_->setCheckable(true);
    autoKeyButton_ = button(tr("Auto-Key"), "spatialAutoKey",
                            tr("On: every move sets a key at the playhead.\n"
                               "Off: no move sets a key. On a key it changes that key,\n"
                               "elsewhere the whole path moves along."));
    autoKeyButton_->setCheckable(true);
    connect(autoKeyButton_, &QToolButton::toggled, this, [this] { viewport_->setPathHeld(false); });
    headphonesButton_ = button(tr("Headphones"), "spatialHeadphones",
                               tr("On: for headphones. Both ears hear every speaker, as in a room;\n"
                                  "on loudspeakers a sound on the far right then seems to come from both.\n"
                                  "Off: for loudspeakers. Two of them cannot play behind or above:\n"
                                  "there, only left and right are heard to move."));
    headphonesButton_->setCheckable(true);
    distanceButton_ = button(tr("Distance"), "spatialDistance",
                             tr("On: the track gets louder near the listener and quieter far away,\n"
                                "6 dB for every doubling. At distance 1 its level is that of the fader.\n"
                                "Part of the mix and of every export."));
    distanceButton_->setCheckable(true);
    previousButton_ = button(QStringLiteral("◀"), "spatialPreviousKey", tr("Previous key"));
    keyButton_ = button(QStringLiteral("◆"), "spatialKey", tr("Set or remove the key at the playhead"));
    keyButton_->setCheckable(true);
    nextButton_ = button(QStringLiteral("▶"), "spatialNextKey", tr("Next key"));
    clearButton_ = button(tr("Clear"), "spatialClearKeys",
                          tr("Remove all keys; the track stays where it is now"));
    auto* header = new QHBoxLayout;
    header->setSpacing(4);
    header->addWidget(trackCombo_, 1);
    header->addWidget(perspectiveButton_);
    header->addWidget(headphonesButton_);
    header->addWidget(distanceButton_);
    header->addWidget(autoKeyButton_);
    layout->addLayout(header);

    viewport_ = new SpatialViewport(this);
    layout->addWidget(viewport_, 1);

    // Two rows, with the keys beside them: the whole room stays in sight in a
    // narrow column.
    auto* values = new QGridLayout;
    values->setSpacing(4);
    const std::array<const char*, SpatialPosition::Values> names{"spatialX", "spatialY", "spatialZ",
                                                                 "spatialRadius"};
    for (std::size_t index = 0; index < fields_.size(); ++index) {
        auto* label = new QLabel(this);
        auto* field = new DragSpinBox(this);
        field->setObjectName(QLatin1String(names[index]));
        field->setDecimals(2);
        labels_[index] = label;
        label->setBuddy(field);
        const int row = static_cast<int>(index) / 2;
        const int column = static_cast<int>(index) % 2 * 2;
        values->addWidget(label, row, column);
        values->addWidget(field, row, column + 1);
        values->setColumnStretch(column + 1, 1);
        fields_[index] = field;
        connect(field, &QDoubleSpinBox::valueChanged, this,
                [this, index](double value) { setValue(index, static_cast<float>(value)); });
    }
    int keyColumn = 4;
    for (QToolButton* each : {previousButton_, keyButton_, nextButton_}) {
        values->addWidget(each, 0, keyColumn++);
    }
    clearButton_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    values->addWidget(clearButton_, 1, 4, 1, 3);
    layout->addLayout(values);

    connect(trackCombo_, &QComboBox::currentIndexChanged, this, [this] {
        trackId_ = trackCombo_->currentData().toInt();
        refresh();
    });
    connect(perspectiveButton_, &QToolButton::toggled, this,
            [this](bool on) { viewport_->setPerspective(on); });
    connect(headphonesButton_, &QToolButton::clicked, this, [this](bool on) {
        if (headphonesHandler_) {
            headphonesHandler_(on);
        }
    });
    connect(distanceButton_, &QToolButton::clicked, this, [this](bool on) {
        AudioTrackMix strip = mix_.track(trackId_);
        strip.levelByDistance = on;
        take(strip);
    });
    connect(keyButton_, &QToolButton::clicked, this, [this] {
        editKeys([this](auto& track) {
            if (track.hasKey(playhead_)) {
                track.removeKey(playhead_);
            } else {
                track.addKey(playhead_);
            }
        });
    });
    connect(clearButton_, &QToolButton::clicked, this, [this] {
        AudioTrackMix strip = mix_.track(trackId_);
        visitValues(strip, [this](auto& track) { track.clearKeys(playhead_); });
        take(strip);
    });
    const auto jump = [this](bool forward) {
        AudioTrackMix strip = mix_.track(trackId_);
        std::optional<std::int64_t> key;
        visitValues(strip, [&](const auto& track) {
            key = forward ? track.nextKey(playhead_) : track.previousKey(playhead_);
        });
        if (key && seekHandler_) {
            seekHandler_(static_cast<int>(*key));
        }
    };
    connect(previousButton_, &QToolButton::clicked, this, [jump] { jump(false); });
    connect(nextButton_, &QToolButton::clicked, this, [jump] { jump(true); });
    viewport_->setSelectHandler([this](int trackId) { selectTrack(trackId); });
    viewport_->setMoveHandler(
        [this](int trackId, const SpatialPosition& position) { moveTo(trackId, position); });
    viewport_->setSpeakerHandler([this](int channel, SpatialViewport::SpeakerClick click, const QPoint& at) {
        if (click == SpatialViewport::SpeakerClick::Menu) {
            showSpeakerMenu(channel, at);
        } else {
            sendTo(speakerLayoutInfo(mix_.layout()).speakers[static_cast<std::size_t>(channel)].maskBit,
                   click == SpatialViewport::SpeakerClick::Toggle);
        }
    });
    refresh();
}

void SpatialPanel::sendTo(int maskBit, bool toggle) {
    if (trackId_ < 0) {
        return;
    }
    AudioTrackMix strip = mix_.track(trackId_);
    if (toggle && strip.mode == AudioTrackMode::Direct) {
        if (strip.speakers.gainDb(maskBit)) {
            strip.speakers.remove(maskBit);
        } else {
            strip.speakers.set(maskBit, 0.0F);
        }
    } else {
        const float gain = strip.speakers.gainDb(maskBit).value_or(0.0F); // a level set before stays
        strip.speakers.clear();
        strip.speakers.set(maskBit, gain);
        strip.mode = AudioTrackMode::Direct;
    }
    take(strip);
}

void SpatialPanel::showSpeakerMenu(int channel, const QPoint& globalPosition) {
    const Speaker& speaker = speakerLayoutInfo(mix_.layout()).speakers[static_cast<std::size_t>(channel)];
    const std::uint64_t bit = std::uint64_t{1} << speaker.maskBit;
    auto* menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("speakerMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addSection(QString::fromLatin1(speaker.label));
    const auto state = [&](const QString& text, const char* name, std::uint64_t* speakers) {
        QAction* const action = menu->addAction(text);
        action->setObjectName(QLatin1String(name));
        action->setCheckable(true);
        action->setChecked((*speakers & bit) != 0);
        connect(action, &QAction::toggled, this, [this, speakers, bit](bool on) {
            *speakers = on ? *speakers | bit : *speakers & ~bit;
            showSpeakerStates();
        });
    };
    state(tr("Solo (listening only)"), "speakerSolo", &soloedSpeakers_);
    state(tr("Mute (listening only)"), "speakerMute", &mutedSpeakers_);
    if (mutedSpeakers_ != 0 || soloedSpeakers_ != 0) {
        connect(menu->addAction(tr("Hear all speakers")), &QAction::triggered, this, [this] {
            mutedSpeakers_ = 0;
            soloedSpeakers_ = 0;
            showSpeakerStates();
        });
    }
    if (trackId_ >= 0) {
        const AudioTrackMix strip = mix_.track(trackId_);
        const bool direct = strip.mode == AudioTrackMode::Direct;
        const std::optional<float> gain = direct ? strip.speakers.gainDb(speaker.maskBit) : std::nullopt;
        menu->addSection(trackCombo_->currentText());
        QAction* const send = menu->addAction(gain ? tr("Remove from this speaker") : tr("Send to this speaker as well"));
        send->setObjectName(QStringLiteral("speakerSend"));
        connect(send, &QAction::triggered, this, [this, maskBit = int{speaker.maskBit}] { sendTo(maskBit, true); });
        if (gain) {
            auto* row = new QWidget(menu);
            auto* rowLayout = new QHBoxLayout(row);
            auto* level = new DragSpinBox(row);
            level->setObjectName(QStringLiteral("speakerLevel"));
            level->setRange(static_cast<double>(SpeakerSends::MinimumGainDb), static_cast<double>(SpeakerSends::MaximumGainDb));
            level->setSingleStep(0.1);
            level->setDecimals(1);
            level->setSuffix(tr(" dB"));
            level->setValue(static_cast<double>(*gain));
            rowLayout->addWidget(new QLabel(tr("Level"), row));
            rowLayout->addWidget(level, 1);
            auto* action = new QWidgetAction(menu);
            action->setDefaultWidget(row);
            menu->addAction(action);
            connect(level, &QDoubleSpinBox::valueChanged, this, [this, maskBit = int{speaker.maskBit}](double value) {
                AudioTrackMix changed = mix_.track(trackId_);
                changed.speakers.set(maskBit, static_cast<float>(value));
                take(changed);
            });
        }
    }
    menu->popup(globalPosition);
}

void SpatialPanel::showSpeakerStates() {
    const SpeakerLayoutInfo& info = speakerLayoutInfo(mix_.layout());
    SpeakerStates states; // a solo on a speaker this layout does not have silences nothing
    for (int channel = 0; channel < info.channels; ++channel) {
        const int bit = info.speakers[static_cast<std::size_t>(channel)].maskBit;
        states.muted |= static_cast<std::uint32_t>(mutedSpeakers_ >> bit & 1U) << channel;
        states.soloed |= static_cast<std::uint32_t>(soloedSpeakers_ >> bit & 1U) << channel;
    }
    viewport_->setSpeakerStates(states);
    if (statesHandler_) {
        statesHandler_(states);
    }
}

void SpatialPanel::setSpeakerStates(const SpeakerStates& states) {
    const SpeakerLayoutInfo& info = speakerLayoutInfo(mix_.layout());
    for (int channel = 0; channel < info.channels; ++channel) {
        const std::uint64_t bit = std::uint64_t{1} << info.speakers[static_cast<std::size_t>(channel)].maskBit;
        mutedSpeakers_ = states.isMuted(channel) ? mutedSpeakers_ | bit : mutedSpeakers_ & ~bit;
        soloedSpeakers_ = states.isSoloed(channel) ? soloedSpeakers_ | bit : soloedSpeakers_ & ~bit;
    }
    showSpeakerStates();
}

void SpatialPanel::setHeadphones(bool on) {
    headphonesButton_->setChecked(on);
}

void SpatialPanel::setSpeakerLevels(const std::array<float, MaxSpeakers>& peaks) {
    viewport_->setSpeakerLevels(peaks);
}

void SpatialPanel::setTracks(std::vector<std::pair<int, QString>> tracks) {
    tracks_ = std::move(tracks);
    refresh();
}

void SpatialPanel::setMix(const AudioMix& mix) {
    if (mix_ != mix) {
        mix_ = mix;
        refresh();
    }
}

void SpatialPanel::selectTrack(int trackId) {
    const bool known = std::any_of(tracks_.begin(), tracks_.end(),
                                   [trackId](const auto& track) { return track.first == trackId; });
    if (known && trackId != trackId_) {
        trackId_ = trackId;
        viewport_->setPathHeld(false);
        refresh();
    }
}

void SpatialPanel::setPlayhead(int timelineFrame) {
    if (playhead_ == timelineFrame) {
        return;
    }
    playhead_ = timelineFrame;
    viewport_->setPlayhead(timelineFrame);
    showPosition();
}

void SpatialPanel::setSources(const std::map<int, SourceChannels>& sources) {
    bool changed = false;
    for (const auto& [id, source] : sources) {
        const MultichannelKind routing = mix_.track(id).multichannel;
        const SpatialViewport::Source kind = !source.isMultichannel() ? (source.mono ? SpatialViewport::Source::Mono : SpatialViewport::Source::Stereo)
                              : routing == MultichannelKind::Object ? SpatialViewport::Source::Stereo
                              : source.orderAs(routing) > 0 ? SpatialViewport::Source::Field : SpatialViewport::Source::Bed;
        const auto [entry, added] = sources_.try_emplace(id, kind);
        changed = changed || added || entry->second != kind;
        entry->second = kind;
    }
    if (changed) {
        refresh();
    }
}

bool SpatialPanel::isField(int trackId) const {
    const auto found = sources_.find(trackId);
    return found != sources_.end() && found->second == SpatialViewport::Source::Field;
}

void SpatialPanel::refresh() {
    std::vector<SpatialViewport::Node> nodes;
    SpatialViewport::Route route;
    {
        const QSignalBlocker blocker(trackCombo_);
        trackCombo_->clear();
        for (std::size_t index = 0; index < tracks_.size(); ++index) {
            const auto& [id, name] = tracks_[index];
            trackCombo_->addItem(name, id);
        }
        // The chosen track, else the first one.
        trackCombo_->setCurrentIndex(
            trackCombo_->count() == 0 ? -1 : std::max(0, trackCombo_->findData(trackId_)));
        trackId_ = trackCombo_->count() == 0 ? -1 : trackCombo_->currentData().toInt();
    }
    for (std::size_t index = 0; index < tracks_.size(); ++index) {
        const auto& [id, name] = tracks_[index];
        AudioTrackMix strip = mix_.track(id);
        const bool inRoom = strip.mode == AudioTrackMode::Surround;
        if (id == trackId_ && strip.mode == AudioTrackMode::Direct) {
            route = {name, trackColor(index), std::move(strip.speakers), true};
        } else if (inRoom || id == trackId_) {
            // Pale: still Stereo, a drag takes it into the room.
            const QColor color = inRoom ? trackColor(index) : trackColor(index).darker(180);
            const auto source = sources_.find(id);
            nodes.push_back({id, name, color, std::move(strip.spatial), std::move(strip.rotation),
                             source == sources_.end() ? SpatialViewport::Source::Stereo : source->second,
                             mix_.trackLevel(id) > 0.0F, inRoom});
        }
    }
    viewport_->setLayout(mix_.layout());
    viewport_->setRoute(std::move(route));
    viewport_->setNodes(std::move(nodes));
    showSpeakerStates();
    viewport_->setSelected(trackId_);
    showPosition();
}

void SpatialPanel::showPosition() {
    const std::vector<Field> fields = fieldsOf(isField(trackId_));
    const AudioTrackMix& strip = mix_.track(trackId_);
    // A Direct track goes past the room.
    const bool direct = strip.mode == AudioTrackMode::Direct;
    for (QToolButton* button : {autoKeyButton_, previousButton_, keyButton_, nextButton_, clearButton_}) {
        button->setEnabled(!direct);
    }
    for (DragSpinBox* field : fields_) {
        field->setEnabled(!direct);
    }
    distanceButton_->setEnabled(!direct && !isField(trackId_));
    distanceButton_->setChecked(strip.levelByDistance);
    visitValues(strip, [&](const auto& track) {
        const auto values = track.at(playhead_).values();
        for (std::size_t index = 0; index < fields_.size(); ++index) {
            const bool used = index < fields.size();
            labels_[index]->setVisible(used);
            fields_[index]->setVisible(used);
            if (!used) {
                continue;
            }
            const QSignalBlocker blocker(fields_[index]);
            labels_[index]->setText(fields[index].label);
            fields_[index]->setToolTip(fields[index].tip);
            fields_[index]->setRange(fields[index].minimum, fields[index].maximum);
            fields_[index]->setSingleStep(fields[index].step);
            fields_[index]->setValue(values[index]);
        }
        keyButton_->setChecked(track.hasKey(playhead_));
    });
}

void SpatialPanel::setValue(std::size_t index, float value) {
    if (trackId_ < 0) {
        return;
    }
    // Only this value: the others keep their full precision.
    const auto with = [&](const auto& here) {
        auto values = here.values();
        if (index < values.size()) {
            values[index] = value;
        }
        return here.fromValues(values);
    };
    AudioTrackMix strip = mix_.track(trackId_);
    const bool autoKey = autoKeyButton_->isChecked();
    if (isField(trackId_)) {
        strip.turnField(playhead_, with(strip.rotation.at(playhead_)), autoKey);
    } else {
        strip.moveInRoom(playhead_, with(strip.spatial.at(playhead_)), autoKey);
    }
    take(strip);
}

void SpatialPanel::moveTo(int trackId, const SpatialPosition& position) {
    if (trackId < 0) {
        return;
    }
    trackId_ = trackId;
    AudioTrackMix strip = mix_.track(trackId);
    strip.moveInRoom(playhead_, position, autoKeyButton_->isChecked());
    take(strip);
    // A path moves as a whole and stops where its first key meets the edge.
    // Without a word that looks as if the drag did nothing.
    const auto wanted = position.clamped().values();
    const auto reached = strip.spatial.at(playhead_).values();
    viewport_->setPathHeld(!std::equal(wanted.begin(), wanted.end(), reached.begin(),
                                       [](float a, float b) { return std::abs(a - b) < 0.01F; }));
}

void SpatialPanel::take(const AudioTrackMix& strip) {
    if (trackId_ < 0) {
        return;
    }
    mix_.setTrack(trackId_, strip);
    refresh();
    if (changedHandler_) {
        changedHandler_(mix_);
    }
}
