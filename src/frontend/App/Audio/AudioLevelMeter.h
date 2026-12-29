#pragma once

#include <QWidget>

#include <vector>

// Vertical peak meter, one bar per channel, -60 dB .. +6 dB, with a falling
// bar and a short peak hold. Fed with linear peaks (AudioMixer::takeLevels()).
class AudioLevelMeter final : public QWidget {
public:
    explicit AudioLevelMeter(QWidget* parent = nullptr);

    // Linear peaks of the last interval, one per channel; called by a timer
    // (~30 Hz). Another number of channels resizes the meter.
    void setPeaks(const float* peaks, int channels);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    struct Channel {
        float shownDb = -60.0F;
        float holdDb = -60.0F;
        int holdTicks = 0;
    };
    std::vector<Channel> channels_{2};
};
