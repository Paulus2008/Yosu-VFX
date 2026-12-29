#pragma once

class QWindow;

// What the screen a window lies on can show at the moment, as the system says.
struct ScreenLight {
    bool known = false; // false: the system was not asked or does not know
    bool hdr = false;   // it is switched to HDR
    float peakNits = 100.0F;

    // A few milliseconds: not for every frame. GUI thread.
    static ScreenLight of(const QWindow& window);
};
