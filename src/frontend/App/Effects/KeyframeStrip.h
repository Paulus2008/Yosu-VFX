#pragma once

#include "FrameAxis.h"

#include <QWidget>

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

// Key time line of the Effects page: one row as wide as the panel that
// spans exactly the edited clip (its source frames, the time base of
// EffectKeyframes: whole frames of the timeline rate counted from the
// source start). It draws
//  - a frame ruler scaled to the clip length (the full width = the clip),
//  - a white vertical line at every frame where the selected node has a
//    key (EffectAnimation::keyFrames, nothing else is counted),
//  - the playhead as a red line.
// A click or drag moves the playhead (seek handler, source frame); with a move
// handler a drag that begins on a key takes the key along.
class KeyframeStrip final : public QWidget {
public:
    using SeekHandler = std::function<void(std::int64_t sourceFrame)>;

    explicit KeyframeStrip(QWidget* parent = nullptr);

    // The clip: first source frame and length in frames (0 = no clip).
    void setRange(std::int64_t firstFrame, std::int64_t frameCount);
    void setPlayhead(std::int64_t sourceFrame);
    // Key frames of the selected node (source frames); empty = none.
    void setKeys(std::vector<std::int64_t> frames);
    void setSeekHandler(SeekHandler handler);
    using MoveHandler = std::function<void(std::int64_t from, std::int64_t to)>;
    void setMoveHandler(MoveHandler handler) { moveHandler_ = std::move(handler); }

    std::int64_t firstFrame() const noexcept { return first_; }
    std::int64_t frameCount() const noexcept { return count_; }
    std::int64_t playhead() const noexcept { return playhead_; }
    const std::vector<std::int64_t>& keys() const noexcept { return keys_; }
    // Geometry (tests): x of the middle of `frame`, the frame under `x`.
    double xOfFrame(std::int64_t frame) const;
    std::int64_t frameAt(double x) const;
    // The keys inside the clip, as drawn (x positions of the white lines).
    std::vector<double> keyPositions() const;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    FrameAxis axis() const { return {first_, count_, static_cast<double>(width())}; }
    void seek(double x);

    std::int64_t first_ = 0;
    std::int64_t count_ = 0;
    std::int64_t playhead_ = 0;
    std::vector<std::int64_t> keys_;
    SeekHandler seekHandler_;
    MoveHandler moveHandler_;
    std::optional<std::int64_t> held_; // the key that is dragged, and where it is now
    std::int64_t heldAt_ = 0;
};
