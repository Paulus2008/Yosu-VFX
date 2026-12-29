#include "SpeakerList.h"

#include "SpeakerLevelBar.h"

#include <QGridLayout>
#include <QLabel>
#include <QToolButton>
#include <QVBoxLayout>

SpeakerList::SpeakerList(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("speakerList"));
    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    build();
}

QString SpeakerList::nameOf(const Speaker& speaker) {
    return QStringLiteral("%1  %2").arg(QString::fromLatin1(speaker.label), tr(speaker.name));
}

void SpeakerList::setLayout(SpeakerLayout layout) {
    if (speakers_ != layout) {
        speakers_ = layout;
        build();
    }
}

void SpeakerList::build() {
    delete rowsArea_;
    rows_.clear();
    rowsArea_ = new QWidget(this);
    auto* grid = new QGridLayout(rowsArea_);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(4);
    grid->setVerticalSpacing(2);
    grid->setColumnStretch(1, 1);
    const SpeakerLayoutInfo& info = speakerLayoutInfo(speakers_);
    for (int channel = 0; channel < info.channels; ++channel) {
        const Speaker& speaker = info.speakers[static_cast<std::size_t>(channel)];
        const QString label = QString::fromLatin1(speaker.label);
        const auto button = [&](const QString& text, const char* name, const QString& tip) {
            auto* made = new QToolButton(rowsArea_);
            made->setObjectName(QLatin1String(name) + label);
            made->setText(text);
            made->setToolTip(tip);
            return made;
        };
        Row row;
        row.level = new SpeakerLevelBar(rowsArea_);
        row.level->setObjectName(QStringLiteral("speakerLevel") + label);
        row.solo = button(tr("S"), "speakerSolo", tr("Hear only this speaker (listening only, not in the mix)"));
        row.mute = button(tr("M"), "speakerMute", tr("Do not hear this speaker (listening only, not in the mix)"));
        row.output = button(QString(), "speakerOutput", tr("Output this channel is played on; click to assign the outputs"));
        for (QToolButton* each : {row.solo, row.mute}) {
            each->setCheckable(true);
        }
        connect(row.solo, &QToolButton::clicked, this, [this, channel](bool on) {
            const std::uint32_t bit = 1U << channel;
            states_.soloed = on ? states_.soloed | bit : states_.soloed & ~bit;
            showStates();
            if (statesHandler_) {
                statesHandler_(states_);
            }
        });
        connect(row.mute, &QToolButton::clicked, this, [this, channel](bool on) {
            const std::uint32_t bit = 1U << channel;
            states_.muted = on ? states_.muted | bit : states_.muted & ~bit;
            showStates();
            if (statesHandler_) {
                statesHandler_(states_);
            }
        });
        connect(row.output, &QToolButton::clicked, this, [this] {
            if (outputHandler_) {
                outputHandler_();
            }
        });
        grid->addWidget(new QLabel(nameOf(speaker), rowsArea_), channel, 0);
        grid->addWidget(row.level, channel, 1);
        grid->addWidget(row.solo, channel, 2);
        grid->addWidget(row.mute, channel, 3);
        grid->addWidget(row.output, channel, 4);
        rows_.push_back(row);
    }
    grid->setRowStretch(info.channels, 1); // few speakers stay at the top
    static_cast<QVBoxLayout*>(QWidget::layout())->addWidget(rowsArea_);
    rowsArea_->show();
    outputs_.clear(); // of the other channels
    showStates();
}

void SpeakerList::setLevels(const std::array<float, MaxSpeakers>& peaks) {
    for (std::size_t channel = 0; channel < rows_.size(); ++channel) {
        rows_[channel].level->setPeak(peaks[channel]);
    }
}

void SpeakerList::setStates(const SpeakerStates& states) {
    if (!(states == states_)) {
        states_ = states;
        showStates();
    }
}

void SpeakerList::showStates() {
    for (std::size_t index = 0; index < rows_.size(); ++index) {
        const int channel = static_cast<int>(index);
        rows_[index].solo->setChecked(states_.isSoloed(channel));
        rows_[index].mute->setChecked(states_.isMuted(channel));
        rows_[index].level->setSilent(states_.isSilent(channel));
    }
}

void SpeakerList::setOutputs(const std::vector<QString>& outputs) {
    if (outputs == outputs_) {
        return;
    }
    outputs_ = outputs;
    for (std::size_t channel = 0; channel < rows_.size() && channel < outputs_.size(); ++channel) {
        rows_[channel].output->setText(outputs_[channel]);
    }
}
