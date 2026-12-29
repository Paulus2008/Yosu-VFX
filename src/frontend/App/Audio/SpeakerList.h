#pragma once

#include "SpeakerStates.h"
#include "backend/Audio/Spatial/SpeakerLayout.h"

#include <QString>
#include <QWidget>

#include <array>
#include <functional>
#include <vector>

class QGridLayout;
class QToolButton;
class SpeakerLevelBar;

// Every speaker of the project layout, one row each: its name, its level as it
// is heard, solo and mute (listening only) and the output it is played on. In
// the master strip and in the menu of the audio output. A view: what is clicked
// goes to the handlers.
class SpeakerList final : public QWidget {
public:
    using StatesHandler = std::function<void(const SpeakerStates&)>;

    explicit SpeakerList(QWidget* parent = nullptr);

    void setLayout(SpeakerLayout layout); // not QWidget::layout(): the channel layout
    void setLevels(const std::array<float, MaxSpeakers>& peaks); // linear, since the last call
    void setStates(const SpeakerStates& states);
    // What each channel is played on, in words.
    void setOutputs(const std::vector<QString>& outputs);
    void setStatesHandler(StatesHandler handler) { statesHandler_ = std::move(handler); }
    void setOutputHandler(std::function<void()> handler) { outputHandler_ = std::move(handler); }

    // "Lb  Left rear"
    static QString nameOf(const Speaker& speaker);

private:
    struct Row {
        SpeakerLevelBar* level = nullptr;
        QToolButton* solo = nullptr;
        QToolButton* mute = nullptr;
        QToolButton* output = nullptr;
    };

    void build();
    void showStates();

    SpeakerLayout speakers_ = SpeakerLayout::Stereo;
    QWidget* rowsArea_ = nullptr; // made anew with every layout
    std::vector<Row> rows_;
    std::vector<QString> outputs_;
    SpeakerStates states_;
    StatesHandler statesHandler_;
    std::function<void()> outputHandler_;
};
