#pragma once

#include <QObject>
#include <QString>

#include <functional>

class QKeyEvent;

// Transport by keyboard and wheel: J-K-L with K held (single frames, jog) and
// timecode typed on the number pad. It only translates input into the calls of
// a Target; the timeline and the source monitor are targets.
//
// J, K and L arrive through the ShortcutManager (configurable keys). A
// QShortcut knows neither auto-repeat nor release, so this class watches the
// application's key events for both.
class TransportControl final : public QObject {
public:
    struct Target {
        std::function<void(int direction)> shuttle; // 1 forward, -1 backward; again = faster
        std::function<void()> pause;
        std::function<void(int frames)> step;
        std::function<void()> toggle; // play / pause
        std::function<void()> markIn;
        std::function<void()> markOut;
        // The timecode being typed; null once the entry is over.
        std::function<void(const QString& text)> showEntry;
        // Enter: go there; `move` (Shift+Enter): move the selection instead.
        std::function<void(const QString& text, bool move)> enter;
    };

    // `target`: asked per key, what the input acts on now.
    explicit TransportControl(std::function<const Target&()> target, QObject* parent = nullptr);

    // The J and L keys (-1, 1): shuttle, or one frame while K is held.
    void shuttle(int direction);
    // The K key: stops at once and stays "held" until its release.
    void pause();
    // What the input acts on now.
    const Target& target() const { return target_(); }
    bool isPauseHeld() const noexcept { return heldKey_ != 0; }

    // Mouse way per frame while jogging (K + drag).
    static constexpr int JogPixelsPerFrame = 6;

    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    // Whether the timecode entry takes this key.
    bool takesKey(const QKeyEvent& event) const;
    void typeKey(const QKeyEvent& event);
    void jog(double frames);

    std::function<const Target&()> target_;
    int lastKey_ = 0;
    bool lastKeyRepeats_ = false;
    int heldKey_ = 0;        // K while it is down
    double jogRest_ = 0.0;   // part of a frame not yet stepped
    double jogX_ = 0.0;      // last mouse position of a drag
    QString entry_;          // typed timecode, empty = none
};
