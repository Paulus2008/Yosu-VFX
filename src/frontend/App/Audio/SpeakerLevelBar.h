#pragma once

#include "MeterScale.h"

#include <QWidget>

// Lying peak meter of one speaker with its level in dB, on the scale and with
// the fall of the other meters of the Audio page (MeterScale).
class SpeakerLevelBar final : public QWidget {
public:
    explicit SpeakerLevelBar(QWidget* parent = nullptr);

    void setPeak(float peak); // linear, since the last call (~30 Hz)
    void setSilent(bool silent); // grey: it has a level, but nobody hears it
    float shownDb() const noexcept { return shownDb_; }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void hideEvent(QHideEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    float shownDb_ = MeterScale::FloorDb;
    bool silent_ = false;
};
