#include "AudioMixerPanel.h"

#include "AudioLevelMeter.h"
#include "OutputRoutingDialog.h"
#include "SpeakerList.h"

#include "App/Theme/UiMetrics.h"
#include "App/Workspace/ScrollPanel.h"

#include <QActionGroup>
#include <QComboBox>
#include <QDial>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidgetAction>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <utility>

namespace {

// Faders move in 0.1 dB steps; the bottom position is -inf (silent).
int faderPosition(float gainDb) {
    return static_cast<int>(std::lround(gainDb * 10.0F));
}

float faderGain(int position) {
    return static_cast<float>(position) / 10.0F;
}

QString gainText(float gainDb) {
    return gainDb <= AudioMix::MinimumGainDb ? QStringLiteral("-inf dB")
                                             : QStringLiteral("%1 dB").arg(gainDb, 0, 'f', 1);
}

QString levelText(float value) {
    return Loudness::isValid(value) ? QStringLiteral("%1").arg(value, 0, 'f', 1) : QStringLiteral("-inf");
}

QSlider* fader(QWidget* parent) {
    auto* slider = new QSlider(Qt::Vertical, parent);
    slider->setRange(faderPosition(AudioMix::MinimumGainDb), faderPosition(AudioMix::MaximumGainDb));
    slider->setPageStep(30);
    slider->setTickPosition(QSlider::TicksBothSides);
    slider->setTickInterval(60);
    slider->setMinimumHeight(UiMetrics::scaled(slider->font(), 6.0)); // still a usable travel
    return slider;
}

QToolButton* toggle(const QString& text, const QString& name, QWidget* parent) {
    auto* button = new QToolButton(parent);
    button->setObjectName(name);
    button->setText(text);
    button->setCheckable(true);
    return button;
}

} // namespace

// One track: name, pan, mute / solo, LFE send, fader with value, meter, mode.
struct AudioMixerPanel::Strip final : QWidget {
    explicit Strip(const Track& track, QWidget* parent) : QWidget(parent), trackId(track.id) {
        setObjectName(QStringLiteral("mixerStrip_%1").arg(track.id));
        setAttribute(Qt::WA_StyledBackground);
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(6, 4, 6, 4);
        layout->setSpacing(4);
        name = new QLabel(track.name, this);
        name->setAlignment(Qt::AlignCenter);
        name->setObjectName(QStringLiteral("panelTitle"));
        pan = new QDial(this);
        pan->setObjectName(QStringLiteral("mixerPan"));
        pan->setRange(-100, 100);
        const int dial = UiMetrics::scaled(font(), 2.5);
        pan->setFixedSize(dial, dial);
        pan->setNotchesVisible(true);
        pan->setToolTip(tr("Stereo: pan. Surround (3D): left and right in the room, with keys at the playhead\n"
                           "once the track moves."));
        auto* buttons = new QHBoxLayout;
        mute = toggle(QStringLiteral("M"), QStringLiteral("mixerMute"), this);
        mute->setToolTip(tr("Mute"));
        solo = toggle(QStringLiteral("S"), QStringLiteral("mixerSolo"), this);
        solo->setToolTip(tr("Solo"));
        buttons->addWidget(mute);
        buttons->addWidget(solo);
        // Send to the LFE bus; only where the project has one.
        lfeRow = new QWidget(this);
        auto* lfeLayout = new QHBoxLayout(lfeRow);
        lfeLayout->setContentsMargins(0, 0, 0, 0);
        lfeLayout->setSpacing(2);
        lfe = new QDial(lfeRow);
        lfe->setObjectName(QStringLiteral("mixerLfe"));
        lfe->setRange(faderPosition(LevelAutomation::MinimumDb), faderPosition(LevelAutomation::MaximumDb));
        lfe->setPageStep(30);
        const int small = UiMetrics::scaled(font(), 1.9);
        lfe->setFixedSize(small, small);
        lfe->setToolTip(tr("LFE send: how much of the track also goes to the LFE channel, after the "
                           "fader (-inf to +10 dB).\nWith keys, turning sets one at the playhead."));
        lfeKey = toggle(QString::fromUtf8("\xE2\x97\x86"), QStringLiteral("mixerLfeKey"), lfeRow);
        lfeKey->setToolTip(tr("Key of the LFE send at the playhead"));
        lfeLayout->addStretch();
        lfeLayout->addWidget(lfe);
        lfeLayout->addWidget(lfeKey);
        lfeLayout->addStretch();
        lfeValue = new QLabel(this);
        lfeValue->setObjectName(QStringLiteral("mixerLfeValue"));
        lfeValue->setAlignment(Qt::AlignCenter);
        UiMetrics::applyMinWidth(*lfeValue, tr("LFE %1").arg(QStringLiteral("-88.8")));
        auto* faderRow = new QHBoxLayout;
        gain = fader(this);
        gain->setObjectName(QStringLiteral("mixerFader"));
        meter = new AudioLevelMeter(this);
        faderRow->addWidget(gain);
        faderRow->addWidget(meter);
        value = new QLabel(this);
        value->setAlignment(Qt::AlignCenter);
        UiMetrics::applyMinWidth(*value, QStringLiteral("-88.8 dB"));
        gainKey = toggle(QString::fromUtf8("\xE2\x97\x86"), QStringLiteral("mixerGainKey"), this);
        gainKey->setToolTip(tr("Key of the volume at the playhead. With keys, moving the fader sets one there."));
        layout->addWidget(name);
        layout->addWidget(pan, 0, Qt::AlignHCenter);
        layout->addLayout(buttons);
        layout->addWidget(lfeRow);
        layout->addWidget(lfeValue);
        layout->addLayout(faderRow, 1);
        layout->addWidget(value);
        layout->addWidget(gainKey, 0, Qt::AlignHCenter);
        mode = new QComboBox(this);
        mode->setObjectName(QStringLiteral("mixerMode"));
        mode->addItem(tr("Stereo"), static_cast<int>(AudioTrackMode::Stereo));
        mode->addItem(tr("Surround (3D)"), static_cast<int>(AudioTrackMode::Surround));
        mode->addItem(tr("Direct"), static_cast<int>(AudioTrackMode::Direct));
        mode->setItemData(mode->count() - 1, tr("Direct channel assignment"), Qt::ToolTipRole);
        mode->setToolTip(tr("Stereo: left and right with pan.\n"
                            "Direct: past the panner to the speakers chosen in the room beside the mixer.\n"
                            "Surround (3D): one source, placed in the room beside the mixer.\n"
                            "Files with more than two channels are a bed there, every channel on its "
                            "own speaker, or a sound field (Ambisonics)."));
        layout->addWidget(mode);
        // What a source with more than two channels is taken for.
        source = new QToolButton(this);
        source->setObjectName(QStringLiteral("mixerSource"));
        source->setPopupMode(QToolButton::InstantPopup);
        source->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        source->setToolTip(tr("Bed: every channel of the file plays from its own speaker; the place in the room is not heard.\n"
                              "3D object: the file is folded to stereo and moves through the room.\n"
                              "Ambisonics: a sound field (AmbiX), decoded for the speakers of the project;\n"
                              "it can be turned beside the mixer.\n"
                              "Files with 4, 9 or 16 channels can be both. Pick it here if the guess is wrong."));
        auto* kinds = new QMenu(source);
        auto* group = new QActionGroup(kinds);
        for (const auto& [text, kind] : {std::pair(tr("Routing: Auto"), MultichannelKind::Automatic),
                                         std::pair(tr("Bed (fixed speakers)"), MultichannelKind::Speakers),
                                         std::pair(tr("Ambisonics (AmbiX)"), MultichannelKind::Ambisonics),
                                         std::pair(tr("3D object (downmix and pan)"), MultichannelKind::Object)}) {
            QAction* const action = kinds->addAction(text);
            action->setCheckable(true);
            action->setData(static_cast<int>(kind));
            group->addAction(action);
        }
        source->setMenu(kinds);
        QSizePolicy place = source->sizePolicy();
        place.setRetainSizeWhenHidden(true);
        source->setSizePolicy(place);
        source->hide();
        layout->addWidget(source);
    }

    void display(const AudioTrackMix& mix, int frame) {
        const QSignalBlocker b1(gain), b2(pan), b3(mute), b4(solo), b5(mode), b6(gainKey);
        const float level = mix.gain.at(frame);
        gain->setValue(faderPosition(level));
        gainKey->setChecked(mix.gain.hasKey(frame));
        const float side = mix.mode == AudioTrackMode::Stereo ? mix.pan : mix.spatial.at(frame).x;
        pan->setValue(static_cast<int>(std::lround(side * 100.0F)));
        pan->setEnabled(mix.mode != AudioTrackMode::Direct);
        mute->setChecked(mix.mute);
        solo->setChecked(mix.solo);
        value->setText(gainText(level));
        mode->setCurrentIndex(mode->findData(static_cast<int>(mix.mode)));
        for (QAction* const action : source->menu()->actions()) {
            action->setChecked(action->data().toInt() == static_cast<int>(mix.multichannel));
        }
    }

    void displaySource(const SourceChannels& channels, const AudioTrackMix& mix) {
        source->setVisible(channels.isMultichannel());
        const int order = channels.orderAs(mix.multichannel);
        source->setText(mix.multichannel == MultichannelKind::Object ? tr("3D object, %1 ch").arg(channels.count)
                        : order == 0                                 ? tr("Bed, %1 ch").arg(channels.count)
                                                                     : tr("Ambisonics, order %1").arg(order));
        for (QAction* const action : source->menu()->actions()) {
            action->setEnabled(action->data().toInt() != static_cast<int>(MultichannelKind::Ambisonics) ||
                               channels.orderAs(MultichannelKind::Ambisonics) > 0);
        }
    }

    int trackId = -1;
    QLabel* name = nullptr;
    QDial* pan = nullptr;
    QToolButton* mute = nullptr;
    QToolButton* solo = nullptr;
    QSlider* gain = nullptr;
    QToolButton* gainKey = nullptr;
    QLabel* value = nullptr;
    QComboBox* mode = nullptr;
    QWidget* lfeRow = nullptr;
    QDial* lfe = nullptr;
    QToolButton* lfeKey = nullptr;
    QLabel* lfeValue = nullptr;
    QToolButton* source = nullptr;
    AudioLevelMeter* meter = nullptr;
};

AudioMixerPanel::AudioMixerPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("audioMixerPanel"));
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(6, 4, 6, 4);
    // As many strips as there are audio tracks: they scroll, the master stays.
    stripArea_ = new QWidget(this);
    strips_ = new QHBoxLayout(stripArea_);
    strips_->setContentsMargins(0, 0, 0, 0);
    strips_->setSpacing(2);
    auto* scroll = new ScrollPanel(ScrollPanel::Kind::Row, stripArea_, this);
    scroll->setObjectName(QStringLiteral("mixerStrips"));
    scroll->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    layout->addWidget(scroll);

    // Master: fader and meter of the finished sum (before the monitoring
    // volume).
    auto* master = new QWidget(this);
    master->setObjectName(QStringLiteral("mixerMaster"));
    master->setAttribute(Qt::WA_StyledBackground);
    buildMaster(master);
    layout->addWidget(master);
    layout->addStretch(1);
}

void AudioMixerPanel::buildMaster(QWidget* master) {
    auto* columns = new QHBoxLayout(master);
    columns->setContentsMargins(6, 4, 6, 4);
    auto* masterLayout = new QVBoxLayout;
    columns->addLayout(masterLayout);
    auto* title = new QLabel(tr("Master"), master);
    title->setObjectName(QStringLiteral("panelTitle"));
    title->setAlignment(Qt::AlignCenter);
    masterFader_ = fader(master);
    masterFader_->setObjectName(QStringLiteral("mixerMasterFader"));
    masterMeter_ = new AudioLevelMeter(master);
    masterValue_ = new QLabel(gainText(0.0F), master);
    masterValue_->setAlignment(Qt::AlignCenter);
    UiMetrics::applyMinWidth(*masterValue_, QStringLiteral("-88.8 dB"));
    layoutCombo_ = new QComboBox(master);
    layoutCombo_->setObjectName(QStringLiteral("mixerLayout"));
    layoutCombo_->setToolTip(tr("Channels of the project mix"));
    for (const SpeakerLayout layout : speakerLayouts()) {
        layoutCombo_->addItem(QString::fromLatin1(speakerLayoutInfo(layout).label),
                              static_cast<int>(layout));
    }
    monitorCombo_ = new QComboBox(master);
    monitorCombo_->setObjectName(QStringLiteral("mixerMonitor"));
    monitorCombo_->addItem(tr("Speakers"), static_cast<int>(AudioMixer::MonitorMode::Downmix));
    monitorCombo_->addItem(tr("Headphones"), static_cast<int>(AudioMixer::MonitorMode::Binaural));
    monitorCombo_->setToolTip(tr("How surround is heard on a stereo output, here and in the source monitor:\n"
                                 "Speakers: ITU stereo downmix\n"
                                 "Headphones: binaural, every speaker from its direction\n"
                                 "Outputs with two channels begin with headphones, others with speakers.\n"
                                 "Never part of an export."));
    hrtfButton_ = new QToolButton(master);
    hrtfButton_->setObjectName(QStringLiteral("mixerHrtf"));
    hrtfButton_->setText(QStringLiteral("..."));
    hrtfButton_->setPopupMode(QToolButton::InstantPopup);
    auto* heads = new QMenu(hrtfButton_);
    QAction* const standard = heads->addAction(tr("Standard head (calculated)"));
    standard->setObjectName(QStringLiteral("mixerHrtfStandard"));
    QAction* const load = heads->addAction(tr("Load SOFA file..."));
    hrtfButton_->setMenu(heads);
    const auto chooseHead = [this](const QString& path) {
        AudioMixer::Monitoring monitoring = monitoring_;
        monitoring.hrtfFile = path;
        pick(monitoring);
    };
    connect(standard, &QAction::triggered, this, [chooseHead] { chooseHead(QString()); });
    connect(load, &QAction::triggered, this, [this, chooseHead] {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Load Head-Related Responses"),
            monitoring_.hrtfFile.isEmpty() ? QString() : QFileInfo(monitoring_.hrtfFile).absolutePath(),
            tr("SOFA files (*.sofa)"));
        if (!path.isEmpty()) {
            chooseHead(path);
        }
    });
    auto* monitorRow = new QHBoxLayout;
    monitorRow->addWidget(monitorCombo_, 1);
    monitorRow->addWidget(hrtfButton_);
    outputButton_ = new QToolButton(master);
    outputButton_->setObjectName(QStringLiteral("mixerOutput"));
    outputButton_->setPopupMode(QToolButton::InstantPopup);
    outputButton_->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    outputButton_->setMenu(new QMenu(outputButton_));
    connect(outputButton_->menu(), &QMenu::aboutToShow, this, [this] { fillOutputMenu(); });
    auto* exportButton = new QPushButton(tr("Export..."), master);
    exportButton->setObjectName(QStringLiteral("mixerExport"));
    exportButton->setToolTip(tr("Export only the audio of the timeline"));
    auto* row = new QHBoxLayout;
    row->addWidget(masterFader_);
    row->addWidget(masterMeter_);
    // Every speaker of the layout beside the fader, where it is in sight; not a
    // column at the end, which a narrow mixer cuts off.
    speakers_ = new SpeakerList;
    row->addWidget(new ScrollPanel(ScrollPanel::Kind::Column, speakers_, master), 1);
    masterLayout->addWidget(title);
    masterLayout->addLayout(row, 1);
    masterLayout->addWidget(masterValue_);
    masterLayout->addWidget(layoutCombo_);
    masterLayout->addLayout(monitorRow);
    masterLayout->addWidget(outputButton_);
    masterLayout->addWidget(exportButton);
    buildMastering(master, columns);
    speakers_->setStatesHandler([this](const SpeakerStates& states) {
        if (statesHandler_) {
            statesHandler_(states);
        }
    });
    speakers_->setOutputHandler([this] {
        if (monitoring_.output.device.id.isEmpty()) {
            outputButton_->showMenu(); // a device with outputs of its own comes first
        } else {
            assignOutputs();
        }
    });
    setMonitoring({});
    displayMaster();
    connect(masterFader_, &QSlider::valueChanged, this, [this](int position) {
        mix_.setMasterGainDb(faderGain(position));
        masterValue_->setText(gainText(mix_.masterGainDb()));
        notifyChanged();
    });
    connect(layoutCombo_, &QComboBox::currentIndexChanged, this, [this] {
        mix_.setLayout(static_cast<SpeakerLayout>(layoutCombo_->currentData().toInt()));
        displayMaster();
        for (Strip* strip : stripWidgets_) {
            displayLfe(*strip);
        }
        notifyChanged();
    });
    connect(monitorCombo_, &QComboBox::currentIndexChanged, this, [this] {
        AudioMixer::Monitoring monitoring = monitoring_;
        monitoring.mode = static_cast<AudioMixer::MonitorMode>(monitorCombo_->currentData().toInt());
        pick(monitoring);
    });
    connect(exportButton, &QPushButton::clicked, this, [this] {
        if (exportHandler_) {
            exportHandler_();
        }
    });
}

// What happens to the finished mix: LFE filter, limiter, and its loudness.
void AudioMixerPanel::buildMastering(QWidget* master, QHBoxLayout* row) {
    auto* column = new QVBoxLayout;
    row->addLayout(column);
    lfeFilterCombo_ = new QComboBox(master);
    lfeFilterCombo_->setObjectName(QStringLiteral("mixerLfeFilter"));
    lfeFilterCombo_->addItem(tr("Off"), static_cast<int>(LfeFilter::Off));
    lfeFilterCombo_->addItem(tr("80 Hz"), static_cast<int>(LfeFilter::Hz80));
    lfeFilterCombo_->addItem(tr("120 Hz"), static_cast<int>(LfeFilter::Hz120));
    lfeFilterCombo_->setToolTip(tr("Low-pass of the whole LFE channel (Linkwitz-Riley, 24 dB per octave)"));
    limiterCombo_ = new QComboBox(master);
    limiterCombo_->setObjectName(QStringLiteral("mixerLimiter"));
    limiterCombo_->addItem(tr("Off"));
    limiterCombo_->addItem(tr("-1 dBTP"), -1.0);
    limiterCombo_->addItem(tr("-2 dBTP"), -2.0);
    limiterCombo_->setToolTip(tr("True-peak limiter of the master, all channels alike; also in exports"));
    column->addWidget(new QLabel(tr("LFE low-pass"), master));
    column->addWidget(lfeFilterCombo_);
    column->addWidget(new QLabel(tr("Limiter"), master));
    column->addWidget(limiterCombo_);

    auto* values = new QGridLayout;
    values->setHorizontalSpacing(6);
    const auto measured = [&](const QString& name, const char* objectName, const QString& tip) {
        const int line = values->rowCount();
        auto* title = new QLabel(name, master);
        title->setToolTip(tip);
        auto* value = new QLabel(master);
        value->setObjectName(QLatin1String(objectName));
        value->setToolTip(tip);
        value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        UiMetrics::applyMinWidth(*value, QStringLiteral("-88.8 LUFS"));
        values->addWidget(title, line, 0);
        values->addWidget(value, line, 1);
        return value;
    };
    reduction_ = measured(tr("GR"), "mixerReduction", tr("Gain reduction of the limiter"));
    integrated_ = measured(tr("I"), "mixerIntegrated",
                           tr("Integrated loudness since the last reset (ITU-R BS.1770-4)"));
    shortTerm_ = measured(tr("S"), "mixerShortTerm", tr("Short-term loudness of the last 3 seconds"));
    truePeak_ = measured(tr("TP"), "mixerTruePeak", tr("Highest true peak since the last reset"));
    column->addLayout(values);
    auto* reset = new QPushButton(tr("Reset"), master);
    reset->setObjectName(QStringLiteral("mixerLoudnessReset"));
    reset->setToolTip(tr("Start the loudness measurement again"));
    column->addWidget(reset);
    column->addStretch(1);

    connect(lfeFilterCombo_, &QComboBox::currentIndexChanged, this, [this] {
        mix_.setLfeFilter(static_cast<LfeFilter>(lfeFilterCombo_->currentData().toInt()));
        notifyChanged();
    });
    connect(limiterCombo_, &QComboBox::currentIndexChanged, this, [this] {
        const QVariant ceiling = limiterCombo_->currentData();
        mix_.setLimiterCeiling(ceiling.isValid() ? std::optional<float>(ceiling.toFloat()) : std::nullopt);
        notifyChanged();
    });
    connect(reset, &QPushButton::clicked, this, [this] {
        if (loudnessResetHandler_) {
            loudnessResetHandler_();
        }
    });
}

// The master strip from mix_, without reporting a change.
void AudioMixerPanel::displayMaster() {
    const QSignalBlocker b1(masterFader_), b2(layoutCombo_), b3(lfeFilterCombo_), b4(limiterCombo_);
    masterFader_->setValue(faderPosition(mix_.masterGainDb()));
    masterValue_->setText(gainText(mix_.masterGainDb()));
    layoutCombo_->setCurrentIndex(layoutCombo_->findData(static_cast<int>(mix_.layout())));
    lfeFilterCombo_->setCurrentIndex(lfeFilterCombo_->findData(static_cast<int>(mix_.lfeFilter())));
    lfeFilterCombo_->setEnabled(hasLowFrequency(mix_.layout()));
    int limiter = 0;
    if (const std::optional<float> ceiling = mix_.limiterCeiling()) {
        // A project may bring another ceiling than the two offered.
        limiter = limiterCombo_->findData(static_cast<double>(*ceiling));
        if (limiter < 0) {
            limiterCombo_->addItem(tr("%1 dBTP").arg(static_cast<double>(*ceiling)),
                                   static_cast<double>(*ceiling));
            limiter = limiterCombo_->count() - 1;
        }
    }
    limiterCombo_->setCurrentIndex(limiter);
    speakers_->setLayout(mix_.layout());
    speakers_->setOutputs(outputs());
}

void AudioMixerPanel::displayLfe(Strip& strip) {
    const bool shown = hasLowFrequency(mix_.layout());
    strip.lfeRow->setVisible(shown);
    strip.lfeValue->setVisible(shown);
    const LevelAutomation& send = mix_.track(strip.trackId).lfeSend;
    const float level = send.at(playhead_);
    const QSignalBlocker b1(strip.lfe), b2(strip.lfeKey);
    strip.lfe->setValue(faderPosition(level));
    strip.lfeKey->setChecked(send.hasKey(playhead_));
    strip.lfeValue->setText(tr("LFE %1").arg(level <= LevelAutomation::MinimumDb
        ? QStringLiteral("-inf") : QString::number(static_cast<double>(level), 'f', 1)));
}

void AudioMixerPanel::editStrip(Strip& strip, const std::function<void(AudioTrackMix&)>& change) {
    AudioTrackMix track = mix_.track(strip.trackId);
    change(track);
    mix_.setTrack(strip.trackId, track);
    strip.display(track, playhead_);
    displayLfe(strip);
    notifyChanged();
}

void AudioMixerPanel::setPlayhead(int timelineFrame) {
    playhead_ = timelineFrame;
    for (Strip* strip : stripWidgets_) {
        const auto found = mix_.tracks().find(strip->trackId);
        if (found == mix_.tracks().end()) {
            continue;
        }
        if (found->second.gain.isAnimated() || found->second.spatial.isAnimated()) {
            strip->display(found->second, playhead_);
        }
        if (found->second.lfeSend.isAnimated()) {
            displayLfe(*strip);
        }
    }
}

void AudioMixerPanel::setMonitoring(const AudioMixer::Monitoring& monitoring) {
    monitoring_ = monitoring;
    const QSignalBlocker blocker(monitorCombo_);
    monitorCombo_->setCurrentIndex(monitorCombo_->findData(static_cast<int>(monitoring.mode)));
    hrtfButton_->setToolTip(tr("Head for the headphones: %1").arg(
        monitoring.hrtfFile.isEmpty() ? tr("Standard (calculated)") : QFileInfo(monitoring.hrtfFile).fileName()));
    const DirectOutput::Device& device = monitoring.output.device;
    const QString name = device.id.isEmpty() ? tr("System output") : device.name;
    outputButton_->setText(name);
    outputButton_->setToolTip(tr("Plays on: %1\n"
                                 "A device picked here belongs to this program while it plays. It gets\n"
                                 "every channel of the mix on an output of its own, if it has as many.").arg(name));
}

void AudioMixerPanel::setOutputLists(DeviceList devices, OutputList outputs) {
    deviceList_ = std::move(devices);
    outputList_ = std::move(outputs);
}

void AudioMixerPanel::chooseMonitorMode(AudioMixer::MonitorMode mode) {
    AudioMixer::Monitoring monitoring = monitoring_;
    monitoring.mode = mode;
    pick(monitoring);
}

void AudioMixerPanel::pick(const AudioMixer::Monitoring& monitoring) {
    setMonitoring(monitoring);
    if (monitoringHandler_) {
        monitoringHandler_(monitoring);
    }
}

void AudioMixerPanel::assignOutputs() {
    AudioMixer::Monitoring monitoring = monitoring_;
    OutputRoutingDialog dialog(outputList_(monitoring.output.device.id), monitoring.output.routing, mix_.layout(), this);
    routingDialog_ = &dialog;
    if (dialog.exec() == QDialog::Accepted) {
        monitoring.output.routing = dialog.routing();
        pick(monitoring);
    }
}

void AudioMixerPanel::fillOutputMenu() {
    QMenu* const menu = outputButton_->menu();
    menu->clear();
    const auto add = [&](const DirectOutput::Device& device, const QString& label) {
        QAction* const action = menu->addAction(label);
        action->setCheckable(true);
        action->setChecked(device.id == monitoring_.output.device.id);
        connect(action, &QAction::triggered, this, [this, device] {
            if (device.id != monitoring_.output.device.id) {
                AudioMixer::Monitoring monitoring = monitoring_;
                monitoring.output = {device, {}};
                // Headphones are on one device, not on all.
                monitoring.mode = modeOf_ ? modeOf_(device.id) : AudioMixer::MonitorMode::Downmix;
                pick(monitoring);
            }
        });
    };
    add({}, tr("System output"));
    if (deviceList_) {
        menu->addSection(tr("Direct, all channels"));
        for (const DirectOutput::Device& device : deviceList_()) {
            add(device, device.name);
        }
        menu->addSeparator();
        QAction* const assign = menu->addAction(tr("Assign outputs..."), this, [this] { assignOutputs(); });
        assign->setObjectName(QStringLiteral("mixerAssignOutputs"));
        assign->setEnabled(!monitoring_.output.device.id.isEmpty());
    }
    menu->addSection(tr("Speakers of the mix (%1)").arg(QString::fromLatin1(speakerLayoutInfo(mix_.layout()).label)));
    auto* list = new SpeakerList;
    list->setObjectName(QStringLiteral("outputMenuSpeakers"));
    list->setContentsMargins(8, 2, 8, 4);
    list->setLayout(mix_.layout());
    list->setStates(speakerStates_);
    list->setStatesHandler([this](const SpeakerStates& states) {
        if (statesHandler_) {
            statesHandler_(states);
        }
    });
    list->setOutputHandler([this, menu] {
        if (!monitoring_.output.device.id.isEmpty()) {
            menu->close();
            QMetaObject::invokeMethod(this, [this] { assignOutputs(); }, Qt::QueuedConnection);
        }
    });
    auto* action = new QWidgetAction(menu); // clear() deletes both
    action->setDefaultWidget(list);
    menu->addAction(action);
    menuSpeakers_ = list;
    list->setOutputs(outputs());
}

std::vector<QString> AudioMixerPanel::outputs() const {
    const SpeakerLayoutInfo& info = speakerLayoutInfo(mix_.layout());
    const bool everyChannel = levels_.output == mix_.layout();
    const std::vector<int>& routing = monitoring_.output.routing;
    std::vector<QString> names;
    for (int channel = 0; channel < info.channels; ++channel) {
        const auto index = static_cast<std::size_t>(channel);
        if (everyChannel) {
            const int output = monitoring_.output.device.id.isEmpty() || index >= routing.size() ? channel : routing[index];
            names.push_back(output < 0 ? tr("None") : tr("Output %1").arg(output + 1));
        } else if (monitoring_.mode == AudioMixer::MonitorMode::Binaural) {
            names.push_back(tr("Headphones"));
        } else {
            names.push_back(info.speakers[index].lowFrequency ? tr("Not in downmix") : tr("Downmix"));
        }
    }
    return names;
}

void AudioMixerPanel::setSpeakerStates(const SpeakerStates& states) {
    speakerStates_ = states;
    speakers_->setStates(states);
    if (menuSpeakers_) {
        menuSpeakers_->setStates(states);
    }
}

void AudioMixerPanel::setTracks(const std::vector<Track>& tracks) {
    // A strip belongs to its track: it stays, in its new place and with its
    // new name, for as long as the track does.
    std::vector<Strip*> strips;
    strips.reserve(tracks.size());
    for (const Track& track : tracks) {
        const auto found = std::find_if(stripWidgets_.begin(), stripWidgets_.end(),
                                        [&track](const Strip* strip) { return strip && strip->trackId == track.id; });
        strips.push_back(found == stripWidgets_.end() ? makeStrip(track) : std::exchange(*found, nullptr));
        strips.back()->name->setText(track.name);
    }
    for (Strip* strip : stripWidgets_) {
        delete strip;
    }
    stripWidgets_ = std::move(strips);
    for (std::size_t index = 0; index < stripWidgets_.size(); ++index) {
        strips_->insertWidget(static_cast<int>(index), stripWidgets_[index]);
    }
}

void AudioMixerPanel::setMix(const AudioMix& mix) {
    mix_ = mix;
    for (Strip* strip : stripWidgets_) {
        strip->display(mix_.track(strip->trackId), playhead_);
        displayLfe(*strip);
    }
    displayMaster();
}

void AudioMixerPanel::setChangedHandler(ChangedHandler handler) {
    changedHandler_ = std::move(handler);
}

void AudioMixerPanel::setLevels(const AudioMixer::Levels& levels) {
    for (Strip* strip : stripWidgets_) {
        const auto found = levels.tracks.find(strip->trackId);
        const std::array<float, 2> peak =
            found == levels.tracks.end() ? std::array<float, 2>{0.0F, 0.0F} : found->second;
        strip->meter->setPeaks(peak.data(), 2);
        const auto source = levels.sources.find(strip->trackId);
        strip->displaySource(source == levels.sources.end() ? SourceChannels() : source->second,
                             mix_.track(strip->trackId));
    }
    const float reduction = AudioMix::gainToDecibels(levels.limiterGain);
    reduction_->setText(tr("%1 dB").arg(reduction > -0.05F ? 0.0 : static_cast<double>(reduction), 0, 'f', 1));
    integrated_->setText(tr("%1 LUFS").arg(levelText(levels.loudness.integrated)));
    shortTerm_->setText(tr("%1 LUFS").arg(levelText(levels.loudness.shortTerm)));
    truePeak_->setText(tr("%1 dBTP").arg(levelText(levels.loudness.truePeak)));
    masterMeter_->setPeaks(levels.master.data(), speakerCount(levels.layout));
    levels_ = levels;
    for (SpeakerList* const list : {speakers_, menuSpeakers_.data()}) {
        if (list && levels.layout == mix_.layout()) {
            list->setOutputs(outputs());
            list->setLevels(levels.master);
        }
    }
    if (routingDialog_) {
        routingDialog_->setLevels(levels.master);
    }
}

AudioMixerPanel::Strip* AudioMixerPanel::makeStrip(const Track& track) {
    auto* strip = new Strip(track, stripArea_);
    strip->display(mix_.track(track.id), playhead_);
    displayLfe(*strip);
    connect(strip->lfe, &QDial::valueChanged, this, [this, strip](int position) {
        editStrip(*strip, [&](AudioTrackMix& track) { track.lfeSend.edit(playhead_, faderGain(position)); });
    });
    connect(strip->lfeKey, &QToolButton::clicked, this, [this, strip] {
        editStrip(*strip, [&](AudioTrackMix& track) { track.lfeSend.toggleKey(playhead_); });
    });
    connect(strip->gain, &QSlider::valueChanged, this, [this, strip](int position) {
        editStrip(*strip, [&](AudioTrackMix& track) { track.gain.edit(playhead_, faderGain(position)); });
    });
    connect(strip->gainKey, &QToolButton::clicked, this, [this, strip] {
        editStrip(*strip, [&](AudioTrackMix& track) { track.gain.toggleKey(playhead_); });
    });
    connect(strip->pan, &QDial::valueChanged, this, [this, strip](int position) {
        editStrip(*strip, [&](AudioTrackMix& track) {
            const float side = static_cast<float>(position) / 100.0F;
            if (track.mode == AudioTrackMode::Stereo) {
                track.pan = side;
            } else {
                SpatialPosition place = track.spatial.at(playhead_);
                place.x = side;
                track.moveInRoom(playhead_, place, false);
            }
        });
    });
    connect(strip->mute, &QToolButton::toggled, this, [this, strip](bool on) {
        editStrip(*strip, [on](AudioTrackMix& track) { track.mute = on; });
    });
    connect(strip->solo, &QToolButton::toggled, this, [this, strip](bool on) {
        editStrip(*strip, [on](AudioTrackMix& track) { track.solo = on; });
    });
    connect(strip->mode, &QComboBox::currentIndexChanged, this, [this, strip] {
        editStrip(*strip, [this, strip](AudioTrackMix& track) {
            track.setMode(static_cast<AudioTrackMode>(strip->mode->currentData().toInt()), mix_.layout());
        });
    });
    connect(strip->source->menu(), &QMenu::triggered, this, [this, strip](const QAction* action) {
        editStrip(*strip, [action](AudioTrackMix& track) {
            track.multichannel = static_cast<MultichannelKind>(action->data().toInt());
        });
    });
    return strip;
}

void AudioMixerPanel::notifyChanged() {
    if (changedHandler_) {
        changedHandler_(mix_);
    }
}
