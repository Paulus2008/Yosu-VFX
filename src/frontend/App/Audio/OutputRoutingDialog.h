#pragma once

#include "backend/Audio/Spatial/SpeakerLayout.h"

#include <QDialog>
#include <QString>

#include <array>
#include <vector>

class QComboBox;
class SpeakerLevelBar;

// Which output of the audio device each speaker of the mix is played on, with
// its level: all in a row from one output on, or one by one. An output has one channel; who
// takes it gives his own in exchange.
class OutputRoutingDialog final : public QDialog {
public:
    // `outputs`: names of the outputs of the device. `routing` as in
    // DirectOutput::Target; the speakers of `layout` are listed.
    OutputRoutingDialog(const std::vector<QString>& outputs, const std::vector<int>& routing, SpeakerLayout layout,
                        QWidget* parent = nullptr);

    // Empty: every channel on the output of its number.
    std::vector<int> routing() const;
    void setLevels(const std::array<float, MaxSpeakers>& peaks); // linear, since the last call

private:
    void route(std::size_t channel, int output);
    void display();

    int outputs_;
    std::vector<int> routing_; // MaxSpeakers entries
    QComboBox* first_ = nullptr;
    std::vector<QComboBox*> channels_;
    std::vector<SpeakerLevelBar*> levels_; // of the speakers of the layout
};
