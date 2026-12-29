#include "OutputRoutingDialog.h"

#include "SpeakerLevelBar.h"
#include "SpeakerList.h"
#include "App/Workspace/ScrollPanel.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QVBoxLayout>

#include <algorithm>

OutputRoutingDialog::OutputRoutingDialog(const std::vector<QString>& outputs, const std::vector<int>& routing,
                                         SpeakerLayout layout, QWidget* parent)
    : QDialog(parent), outputs_(static_cast<int>(outputs.size())), routing_(routing) {
    for (int channel = static_cast<int>(routing_.size()); channel < MaxSpeakers; ++channel) {
        routing_.push_back(channel);
    }
    setWindowTitle(tr("Assign outputs"));
    const auto label = [&](int output) {
        const QString& name = outputs[static_cast<std::size_t>(output)];
        return name.isEmpty() ? QString::number(output + 1) : QStringLiteral("%1: %2").arg(output + 1).arg(name);
    };
    auto* fields = new QWidget(this);
    auto* form = new QFormLayout(fields);
    form->setContentsMargins(0, 0, 0, 0);
    first_ = new QComboBox(this);
    first_->setObjectName(QStringLiteral("routingFirst"));
    first_->setPlaceholderText(tr("one by one"));
    for (int output = 0; output < outputs_; ++output) {
        first_->addItem(label(output), output);
    }
    form->addRow(tr("In a row from output"), first_);
    connect(first_, &QComboBox::activated, this, [this](int index) {
        for (std::size_t channel = 0; channel < routing_.size(); ++channel) {
            routing_[channel] = index + static_cast<int>(channel);
        }
        display();
    });
    const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
    for (int channel = 0; channel < MaxSpeakers; ++channel) {
        auto* combo = new QComboBox(this);
        combo->setObjectName(QStringLiteral("routing%1").arg(channel + 1));
        combo->setPlaceholderText(tr("not on this device"));
        combo->addItem(tr("None"), -1);
        for (int output = 0; output < outputs_; ++output) {
            combo->addItem(label(output), output);
        }
        if (channel < info.channels) {
            auto* row = new QHBoxLayout;
            levels_.push_back(new SpeakerLevelBar(fields));
            levels_.back()->setObjectName(QStringLiteral("routingLevel%1").arg(channel + 1));
            row->addWidget(levels_.back());
            row->addWidget(combo, 1);
            form->addRow(SpeakerList::nameOf(info.speakers[static_cast<std::size_t>(channel)]), row);
        } else {
            combo->hide(); // keeps its output for a larger layout
        }
        connect(combo, &QComboBox::activated, this, [this, combo, channel] {
            route(static_cast<std::size_t>(channel), combo->currentData().toInt());
        });
        channels_.push_back(combo);
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto* column = new QVBoxLayout(this);
    column->addWidget(new ScrollPanel(ScrollPanel::Kind::Panel, fields, this), 1);
    column->addWidget(buttons);
    display();
}

std::vector<int> OutputRoutingDialog::routing() const {
    for (std::size_t channel = 0; channel < routing_.size(); ++channel) {
        if (routing_[channel] != static_cast<int>(channel)) {
            return routing_;
        }
    }
    return {};
}

void OutputRoutingDialog::setLevels(const std::array<float, MaxSpeakers>& peaks) {
    for (std::size_t channel = 0; channel < levels_.size(); ++channel) {
        levels_[channel]->setPeak(peaks[channel]);
    }
}

void OutputRoutingDialog::route(std::size_t channel, int output) {
    const auto owner = std::find(routing_.begin(), routing_.end(), output);
    if (output >= 0 && owner != routing_.end()) {
        *owner = routing_[channel];
    }
    routing_[channel] = output;
    display();
}

void OutputRoutingDialog::display() {
    bool inRow = true;
    for (std::size_t channel = 0; channel < routing_.size(); ++channel) {
        inRow = inRow && routing_[channel] == routing_[0] + static_cast<int>(channel);
        channels_[channel]->setCurrentIndex(routing_[channel] < outputs_ ? routing_[channel] + 1 : -1);
    }
    first_->setCurrentIndex(inRow && routing_[0] < outputs_ ? routing_[0] : -1);
}
