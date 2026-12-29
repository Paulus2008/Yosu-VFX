#include "ProcessingPanel.h"

#include "EqCurveView.h"

#include "App/Color/Controls/DragSpinBox.h"
#include "App/Theme/UiMetrics.h"

#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

// How far a gate or a compressor turns the track down now: a bar from the right,
// and the number.
class ProcessingPanel::ReductionMeter final : public QWidget {
public:
    explicit ReductionMeter(const char* name, QWidget* parent) : QWidget(parent) {
        setObjectName(QLatin1String(name));
        setToolTip(tr("Gain reduction"));
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setMinimumWidth(UiMetrics::textWidth(font(), QStringLiteral("-88.8 dB ")) + UiMetrics::scaled(font(), 1.0));
        setFixedHeight(UiMetrics::scaled(font(), 1.1));
    }
    // Linear gain; falls back slowly.
    void setGain(float gain) {
        const float now = std::clamp(-20.0F * std::log10(std::max(gain, 1e-4F)), 0.0F, Range * 2.0F);
        const float shown = std::max(now, shownDb_ - 1.0F);
        if (std::abs(shown - shownDb_) > 0.02F) {
            shownDb_ = shown;
            update();
        }
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.fillRect(rect(), QColor(0x1b, 0x1e, 0x22));
        const double share = std::clamp(static_cast<double>(shownDb_ / Range), 0.0, 1.0);
        painter.fillRect(QRectF(width() * (1.0 - share), 0.0, width() * share, height()), QColor(0xc8, 0x7a, 0x2c));
        painter.setPen(QColor(0xe8, 0xeb, 0xef));
        painter.drawText(rect(), Qt::AlignCenter, tr("%1 dB").arg(shownDb_ < 0.05F ? 0.0 : -static_cast<double>(shownDb_), 0, 'f', 1));
    }

private:
    static constexpr float Range = 24.0F;
    float shownDb_ = 0.0F;
};

ProcessingPanel::ProcessingPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("processingPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 4, 6, 4);
    layout->setSpacing(6);
    targetCombo_ = new QComboBox(this);
    targetCombo_->setObjectName(QStringLiteral("processingTarget"));
    targetCombo_->setToolTip(tr("The track, or the master, whose processing is shown"));
    targetCombo_->addItem(tr("Master"), AudioMixer::Master);
    layout->addWidget(targetCombo_, 0, Qt::AlignLeft);
    buildEqualizer(layout);
    trackArea_ = new QWidget(this);
    auto* track = new QVBoxLayout(trackArea_);
    track->setContentsMargins(0, 0, 0, 0);
    buildTrack(track);
    layout->addWidget(trackArea_);
    roomArea_ = new QWidget(this);
    auto* room = new QVBoxLayout(roomArea_);
    room->setContentsMargins(0, 0, 0, 0);
    buildRoom(room);
    layout->addWidget(roomArea_);
    layout->addStretch();
    connect(targetCombo_, &QComboBox::currentIndexChanged, this, [this] {
        target_ = targetCombo_->currentData().toInt();
        showTarget();
    });
    showTarget();
}

void ProcessingPanel::buildEqualizer(QVBoxLayout* layout) {
    curve_ = new EqCurveView(this);
    layout->addWidget(curve_, 1);
    Section section = makeSection("eqSection");
    layout->addWidget(section.widget);
    bandCombo_ = new QComboBox(section.widget);
    bandCombo_->setObjectName(QStringLiteral("eqBand"));
    for (const QString& name : {tr("1 Low cut"), tr("2 Low"), tr("3 Low mid"), tr("4 High mid"), tr("5 High"), tr("6 High cut")}) {
        bandCombo_->addItem(name);
    }
    const auto button = [&](const char* name, const QString& text, const QString& tip) {
        auto* result = new QToolButton(section.widget);
        result->setObjectName(QLatin1String(name));
        result->setText(text);
        result->setToolTip(tip);
        result->setCheckable(true);
        return result;
    };
    bandOn_ = button("eqBandOn", tr("On"), tr("The band is part of the sound"));
    bandListen_ = button("eqBandListen", tr("Listen"), tr("Hear only what this band works on (Alt + drag in the curve)"));
    shapeCombo_ = new QComboBox(section.widget);
    shapeCombo_->setObjectName(QStringLiteral("eqShape"));
    shapeCombo_->addItems({tr("Bell"), tr("Low shelf"), tr("High shelf")});
    slopeCombo_ = new QComboBox(section.widget);
    slopeCombo_->setObjectName(QStringLiteral("eqSlope"));
    for (const int slope : {12, 24, 48}) {
        slopeCombo_->addItem(tr("%1 dB/oct").arg(slope), slope);
    }
    const auto field = [&](const char* name, double low, double high, double step, int decimals, const QString& unit, const QString& tip) {
        auto* box = new DragSpinBox(section.widget);
        box->setObjectName(QLatin1String(name));
        box->setRange(low, high);
        box->setSingleStep(step);
        box->setDecimals(decimals);
        box->setSuffix(unit);
        box->setToolTip(tip);
        return box;
    };
    bandHz_ = field("eqHz", 20.0, 22000.0, 5.0, 0, tr(" Hz"), tr("Frequency"));
    bandGain_ = field("eqGain", -24.0, 24.0, 0.1, 1, tr(" dB"), tr("Gain"));
    bandQ_ = field("eqQ", 0.1, 16.0, 0.05, 2, QString(), tr("Q: the higher, the narrower"));
    bandQ_->setPrefix(tr("Q "));
    QGridLayout& grid = *section.grid;
    grid.addWidget(bandCombo_, 0, 0);
    grid.addWidget(bandOn_, 0, 1);
    grid.addWidget(bandListen_, 0, 2);
    // A cut has a slope where a full band has its shape.
    grid.addWidget(shapeCombo_, 0, 3);
    grid.addWidget(slopeCombo_, 0, 3);
    grid.addWidget(bandHz_, 1, 0);
    grid.addWidget(bandGain_, 1, 1, 1, 2);
    grid.addWidget(bandQ_, 1, 3);

    curve_->setChangedHandler([this](const EqSettings& eq) {
        Values changed = values();
        changed.strip.strip.eq = eq;
        take(changed);
    });
    curve_->setBandHandler([this](int band) {
        band_ = band;
        showBand(values().strip.strip.eq);
    });
    curve_->setAuditionHandler([this](int band) {
        if (auditionHandler_) {
            auditionHandler_(target_, band);
        }
    });
    connect(bandCombo_, &QComboBox::currentIndexChanged, this, [this](int band) {
        band_ = band;
        showBand(values().strip.strip.eq);
        if (bandListen_->isChecked() && auditionHandler_) {
            auditionHandler_(target_, band_);
        }
    });
    connect(bandListen_, &QToolButton::toggled, this, [this](bool on) {
        if (auditionHandler_) {
            auditionHandler_(target_, on ? band_ : -1);
        }
    });
    connect(bandOn_, &QToolButton::toggled, this, [this](bool on) { changeBand([on](EqBand& band) { band.on = on; }); });
    connect(shapeCombo_, &QComboBox::currentIndexChanged, this, [this](int shape) {
        changeBand([shape](EqBand& band) { band.shape = static_cast<EqBand::Shape>(shape); });
    });
    connect(slopeCombo_, &QComboBox::currentIndexChanged, this, [this] {
        changeBand([this](EqBand& band) { band.slope = slopeCombo_->currentData().toInt(); });
    });
    connect(bandHz_, &QDoubleSpinBox::valueChanged, this, [this](double hz) { changeBand([hz](EqBand& band) { band.hz = static_cast<float>(hz); }); });
    connect(bandGain_, &QDoubleSpinBox::valueChanged, this, [this](double gain) { changeBand([gain](EqBand& band) { band.gainDb = static_cast<float>(gain); }); });
    connect(bandQ_, &QDoubleSpinBox::valueChanged, this, [this](double q) { changeBand([q](EqBand& band) { band.q = static_cast<float>(q); }); });
}

ProcessingPanel::Section ProcessingPanel::makeSection(const char* name) {
    Section section;
    section.widget = new QWidget(this);
    section.widget->setObjectName(QLatin1String(name));
    section.grid = new QGridLayout(section.widget);
    section.grid->setContentsMargins(0, 2, 0, 2);
    section.grid->setHorizontalSpacing(6);
    section.grid->setVerticalSpacing(3);
    return section;
}

ProcessingPanel::Switch& ProcessingPanel::addSwitch(Section& section, const char* name, const QString& text, const QString& tip,
                                                    bool (*get)(const Values&), void (*set)(Values&, bool)) {
    auto* button = new QToolButton(section.widget);
    button->setObjectName(QLatin1String(name));
    button->setText(text);
    button->setToolTip(tip);
    button->setCheckable(true);
    connect(button, &QToolButton::toggled, this, [this, set](bool on) {
        Values changed = values();
        set(changed, on);
        take(changed);
    });
    switches_.push_back({button, get, set});
    return switches_.back();
}

// Two fields in a row, under the switch of the section.
void ProcessingPanel::addField(Section& section, const char* name, const QString& text, const QString& tip, double low, double high,
                               double step, int decimals, const QString& unit, double (*get)(const Values&), void (*set)(Values&, double)) {
    auto* box = new DragSpinBox(section.widget);
    box->setObjectName(QLatin1String(name));
    box->setRange(low, high);
    box->setSingleStep(step);
    box->setDecimals(decimals);
    box->setSuffix(unit);
    box->setToolTip(tip);
    auto* label = new QLabel(text, section.widget);
    label->setToolTip(tip);
    label->setBuddy(box);
    const int row = 1 + section.cells / 2;
    const int column = section.cells % 2 * 2;
    section.grid->addWidget(label, row, column);
    section.grid->addWidget(box, row, column + 1);
    section.grid->setColumnStretch(column + 1, 1);
    ++section.cells;
    connect(box, &QDoubleSpinBox::valueChanged, this, [this, set](double value) {
        Values changed = values();
        set(changed, value);
        take(changed);
    });
    fields_.push_back({box, get, set});
}

// A field of a member of the strip, in the unit it is stored in.
#define FX_STRIP_FIELD(MEMBER)                                                                                        \
    [](const Values& values) { return static_cast<double>(values.strip.MEMBER); },                                    \
        [](Values& values, double value) { values.strip.MEMBER = static_cast<float>(value); }
#define FX_STRIP_SWITCH(MEMBER)                                                                                       \
    [](const Values& values) { return values.strip.MEMBER; }, [](Values& values, bool on) { values.strip.MEMBER = on; }

void ProcessingPanel::buildTrack(QVBoxLayout* layout) {
    const QString db = tr(" dB");
    const QString ms = tr(" ms");
    Section gate = makeSection("gateSection");
    gate.grid->addWidget(addSwitch(gate, "gateOn", tr("Noise gate"), tr("Closes in the pauses"), FX_STRIP_SWITCH(strip.gate.on)).button, 0, 0, 1, 2);
    gateMeter_ = new ReductionMeter("gateReduction", gate.widget);
    gate.grid->addWidget(gateMeter_, 0, 2, 1, 2);
    addField(gate, "gateThreshold", tr("Threshold"), tr("Louder than this opens it"), -80, 0, 0.5, 1, db, FX_STRIP_FIELD(strip.gate.thresholdDb));
    addField(gate, "gateRange", tr("Range"), tr("What a closed gate lets through"), -80, 0, 0.5, 1, db, FX_STRIP_FIELD(strip.gate.rangeDb));
    addField(gate, "gateAttack", tr("Attack"), tr("How fast it opens"), 0.1, 100, 0.1, 1, ms, FX_STRIP_FIELD(strip.gate.attackMs));
    addField(gate, "gateHold", tr("Hold"), tr("How long it stays open without a signal"), 0, 1000, 5, 0, ms, FX_STRIP_FIELD(strip.gate.holdMs));
    addField(gate, "gateRelease", tr("Release"), tr("How fast it closes"), 10, 2000, 5, 0, ms, FX_STRIP_FIELD(strip.gate.releaseMs));
    layout->addWidget(gate.widget);

    Section compressor = makeSection("compressorSection");
    compressor.grid->addWidget(addSwitch(compressor, "compressorOn", tr("Compressor"), tr("Evens out loud and quiet"),
                                         FX_STRIP_SWITCH(strip.compressor.on)).button, 0, 0, 1, 2);
    compressorMeter_ = new ReductionMeter("compressorReduction", compressor.widget);
    compressor.grid->addWidget(compressorMeter_, 0, 2, 1, 2);
    addField(compressor, "compressorThreshold", tr("Threshold"), tr("From here on it turns down"), -60, 0, 0.5, 1, db,
             FX_STRIP_FIELD(strip.compressor.thresholdDb));
    addField(compressor, "compressorRatio", tr("Ratio"), tr("dB in per dB out above the threshold"), 1, 20, 0.1, 1, tr(":1"),
             FX_STRIP_FIELD(strip.compressor.ratio));
    addField(compressor, "compressorAttack", tr("Attack"), tr("How fast it turns down"), 0.1, 100, 0.1, 1, ms, FX_STRIP_FIELD(strip.compressor.attackMs));
    addField(compressor, "compressorRelease", tr("Release"), tr("How fast it lets go"), 10, 1000, 5, 0, ms, FX_STRIP_FIELD(strip.compressor.releaseMs));
    addField(compressor, "compressorKnee", tr("Soft knee"), tr("Width of the bend around the threshold"), 0, 24, 0.5, 1, db,
             FX_STRIP_FIELD(strip.compressor.kneeDb));
    compressor.grid->addWidget(addSwitch(compressor, "compressorMakeup", tr("Auto makeup"), tr("Gives back half of what a signal at 0 dBFS loses"),
                                         FX_STRIP_SWITCH(strip.compressor.autoMakeup)).button, 3, 2, 1, 2);
    layout->addWidget(compressor.widget);

    Section sub = makeSection("subSection");
    sub.grid->addWidget(addSwitch(sub, "subOn", tr("Sub-harmonics"), tr("Adds one and two octaves below what sounds between 40 and 160 Hz"),
                                  FX_STRIP_SWITCH(strip.sub.on)).button, 0, 0, 1, 2);
    addField(sub, "subOctave1", tr("-1 octave"), tr("At -60 dB off"), -60, 12, 0.5, 1, db, FX_STRIP_FIELD(strip.sub.octave1Db));
    addField(sub, "subOctave2", tr("-2 octaves"), tr("At -60 dB off"), -60, 12, 0.5, 1, db, FX_STRIP_FIELD(strip.sub.octave2Db));
    addField(sub, "subDrive", tr("Drive"), tr("Tube saturation: overtones that small speakers can play"), 0, 100, 1, 0, tr(" %"),
             [](const Values& values) { return static_cast<double>(values.strip.strip.sub.drive) * 100.0; },
             [](Values& values, double value) { values.strip.strip.sub.drive = static_cast<float>(value / 100.0); });
    addField(sub, "subCrossover", tr("Low-pass"), tr("Nothing above this comes from the generator"), 60, 150, 1, 0, tr(" Hz"),
             FX_STRIP_FIELD(strip.sub.crossoverHz));
    addField(sub, "subMix", tr("Dry / sub"), tr("0 %: only the sound, 50 %: both in full, 100 %: only the sub"), 0, 100, 1, 0, tr(" %"),
             [](const Values& values) { return static_cast<double>(values.strip.strip.sub.mix) * 100.0; },
             [](Values& values, double value) { values.strip.strip.sub.mix = static_cast<float>(value / 100.0); });
    addField(sub, "subLfe", tr("LFE boost"), tr("The sub goes to the LFE channel as well; at -60 dB it does not"), -60, 12, 0.5, 1, db,
             FX_STRIP_FIELD(strip.sub.lfeDb));
    layout->addWidget(sub.widget);

    Section send = makeSection("roomSendSection");
    send.grid->addWidget(addSwitch(send, "roomByDistance", tr("By distance"),
                                   tr("Surround (3D): the closer the track is to the listener, the less it sends"),
                                   FX_STRIP_SWITCH(roomByDistance)).button, 0, 2, 1, 2);
    auto* title = new QLabel(tr("3D reverb send"), send.widget);
    send.grid->addWidget(title, 0, 0, 1, 2);
    addField(send, "roomSend", tr("Send"), tr("What the track sends to the room, after its fader; at -60 dB nothing.\nThe room itself is set under Master."),
             -60, 12, 0.5, 1, db, FX_STRIP_FIELD(roomSendDb));
    layout->addWidget(send.widget);
}

#undef FX_STRIP_FIELD
#undef FX_STRIP_SWITCH

void ProcessingPanel::buildRoom(QVBoxLayout* layout) {
    Section room = makeSection("roomSection");
    room.grid->addWidget(new QLabel(tr("Room"), room.widget), 0, 0);
    roomCombo_ = new QComboBox(room.widget);
    roomCombo_->setObjectName(QStringLiteral("roomKind"));
    roomCombo_->setToolTip(tr("The room of the project; every track sends to it as much as it is told to"));
    roomCombo_->addItems({tr("Off"), tr("Small room"), tr("Scoring stage / hall"), tr("Concrete tunnel"), tr("Open canyon")});
    room.grid->addWidget(roomCombo_, 0, 1, 1, 3);
    connect(roomCombo_, &QComboBox::currentIndexChanged, this, [this](int kind) {
        Values changed = values();
        RoomSettings chosen = RoomSettings::of(static_cast<RoomKind>(kind));
        chosen.preDelayMs = changed.room.preDelayMs;
        chosen.levelDb = changed.room.levelDb;
        changed.room = chosen;
        take(changed);
    });
    addField(room, "roomPreDelay", tr("Pre-delay"), tr("Until the room answers"), 0, static_cast<double>(RoomSettings::MaximumPreDelayMs), 1, 0, tr(" ms"),
             [](const Values& values) { return static_cast<double>(values.room.preDelayMs); },
             [](Values& values, double value) { values.room.preDelayMs = static_cast<float>(value); });
    addField(room, "roomDecay", tr("Decay"), tr("Until it is 60 dB quieter"), 0.2, static_cast<double>(RoomSettings::MaximumDecay), 0.05, 2, tr(" s"),
             [](const Values& values) { return static_cast<double>(values.room.decaySeconds); },
             [](Values& values, double value) { values.room.decaySeconds = static_cast<float>(value); });
    addField(room, "roomDamping", tr("High damping"), tr("How much faster the highs die away"), 0, 100, 1, 0, tr(" %"),
             [](const Values& values) { return static_cast<double>(values.room.damping) * 100.0; },
             [](Values& values, double value) { values.room.damping = static_cast<float>(value / 100.0); });
    addField(room, "roomLevel", tr("Level"), tr("Of everything that comes back"), -60, 12, 0.5, 1, tr(" dB"),
             [](const Values& values) { return static_cast<double>(values.room.levelDb); },
             [](Values& values, double value) { values.room.levelDb = static_cast<float>(value); });
    layout->addWidget(room.widget);
}

ProcessingPanel::Values ProcessingPanel::values() const {
    Values result;
    result.room = mix_.room();
    if (target_ == AudioMixer::Master) {
        result.strip.strip.eq = mix_.eq();
    } else {
        result.strip = mix_.track(target_);
    }
    return result;
}

void ProcessingPanel::take(const Values& values) {
    mix_.setRoom(values.room);
    if (target_ == AudioMixer::Master) {
        mix_.setEq(values.strip.strip.eq);
    } else {
        mix_.setTrack(target_, values.strip);
    }
    showValues(this->values()); // as the mix keeps it, within its limits
    if (changedHandler_) {
        changedHandler_(mix_);
    }
}

void ProcessingPanel::changeBand(const std::function<void(EqBand&)>& change) {
    Values changed = values();
    change(changed.strip.strip.eq.bands[static_cast<std::size_t>(band_)]);
    take(changed);
}

void ProcessingPanel::showValues(const Values& values) {
    for (const Field& field : fields_) {
        const QSignalBlocker blocker(field.box);
        field.box->setValue(field.get(values));
    }
    for (const Switch& each : switches_) {
        const QSignalBlocker blocker(each.button);
        each.button->setChecked(each.get(values));
    }
    const QSignalBlocker blocker(roomCombo_);
    roomCombo_->setCurrentIndex(static_cast<int>(values.room.kind));
    curve_->setSettings(values.strip.strip.eq);
    showBand(values.strip.strip.eq);
}

void ProcessingPanel::showBand(const EqSettings& eq) {
    const EqBand& band = eq.bands[static_cast<std::size_t>(band_)];
    const bool cut = EqSettings::isCut(band_);
    const auto range = EqSettings::range(band_);
    const QSignalBlocker b1(bandCombo_), b2(bandOn_), b3(shapeCombo_), b4(slopeCombo_), b5(bandHz_), b6(bandGain_), b7(bandQ_);
    bandCombo_->setCurrentIndex(band_);
    bandOn_->setChecked(band.on);
    shapeCombo_->setVisible(!cut);
    slopeCombo_->setVisible(cut);
    shapeCombo_->setCurrentIndex(static_cast<int>(band.shape));
    slopeCombo_->setCurrentIndex(slopeCombo_->findData(band.slope));
    bandHz_->setRange(static_cast<double>(range[0]), static_cast<double>(range[1]));
    bandHz_->setValue(static_cast<double>(band.hz));
    bandGain_->setValue(static_cast<double>(band.gainDb));
    bandGain_->setEnabled(!cut);
    bandQ_->setValue(static_cast<double>(band.q));
    bandQ_->setEnabled(!cut);
    curve_->setBand(band_);
}

void ProcessingPanel::showTarget() {
    const bool master = target_ == AudioMixer::Master;
    trackArea_->setVisible(!master);
    roomArea_->setVisible(master);
    if (bandListen_->isChecked()) {
        bandListen_->setChecked(false); // of the track shown before
    }
    curve_->clearSpectrum();
    showValues(values());
}

void ProcessingPanel::setTracks(const std::vector<std::pair<int, QString>>& tracks) {
    {
        const QSignalBlocker blocker(targetCombo_);
        targetCombo_->clear();
        for (const auto& [id, name] : tracks) {
            targetCombo_->addItem(name, id);
        }
        targetCombo_->addItem(tr("Master"), AudioMixer::Master);
        const int kept = targetCombo_->findData(target_);
        targetCombo_->setCurrentIndex(std::max(0, kept));
        if (kept >= 0) {
            return;
        }
        target_ = targetCombo_->currentData().toInt();
    }
    showTarget();
}

void ProcessingPanel::setMix(const AudioMix& mix) {
    if (mix_ != mix) {
        mix_ = mix;
        showValues(values());
    }
}

void ProcessingPanel::selectTrack(int trackId) {
    if (const int index = targetCombo_->findData(trackId); index >= 0) {
        targetCombo_->setCurrentIndex(index);
    }
}

void ProcessingPanel::setLevels(const AudioMixer::Levels& levels) {
    const auto found = levels.reductions.find(target_);
    const ChannelStrip::Reduction reduction = found == levels.reductions.end() ? ChannelStrip::Reduction() : found->second;
    gateMeter_->setGain(reduction.gate);
    compressorMeter_->setGain(reduction.compressor);
}

void ProcessingPanel::addSamples(const float* samples, int frames, int sampleRate) {
    curve_->addSamples(samples, frames, sampleRate);
}
