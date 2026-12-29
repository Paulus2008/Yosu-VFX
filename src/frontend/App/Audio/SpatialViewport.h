#pragma once

#include "SpatialProjection.h"
#include "SpeakerStates.h"
#include "backend/Audio/Mix/SpeakerSends.h"
#include "backend/Audio/Spatial/SoundfieldRotation.h"
#include "backend/Audio/Spatial/SpatialPanner.h"
#include "backend/Audio/Spatial/SpatialTrack.h"
#include "backend/Audio/Spatial/SpeakerLayout.h"

#include <QColor>
#include <QPixmap>
#include <QString>
#include <QWidget>

#include <array>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

// The room of the surround mix, from above or in perspective: speakers of
// the project layout, and every surround track as a coloured node with its
// radius and its path over time. The speakers are boxes with their level; those
// a Direct track goes to glow in its colour and hang on it. A view only: it
// reports what the mouse wants (handlers) and shows what it is given.
//
// Everything with keys follows the playhead: the node with its radius, the way
// it came during the last second, and a line to every speaker the panner puts
// it on, as strong as its share. A sound field is a globe with an arrow to its
// front. What does not move is drawn once; a frame of playback allocates
// nothing here.
//
// Mouse: drag a node to move it (perspective: over its height plane, with
// Shift up and down), drag the edge handle of the selected node or turn the
// wheel over a node to change its radius. In perspective, dragging the empty
// room orbits and the wheel there zooms. A click on a speaker, with Shift or
// the right button, goes to the speaker handler; a node that lies on it can
// still be dragged away.
class SpatialViewport final : public QWidget {
public:
    // What the track plays. Bed: every channel has its speaker, the place in
    // the room is not heard. Field: only `turn` counts.
    enum class Source { Mono, Stereo, Bed, Field };
    struct Node {
        int trackId = -1;
        QString name;
        QColor color;
        SpatialTrack path;
        RotationTrack turn;
        Source source = Source::Stereo;
        bool audible = true; // neither muted nor behind the solo of another track
        bool inRoom = false; // plays from its place; else a drag takes it there
    };
    using SelectHandler = std::function<void(int trackId)>;
    using MoveHandler = std::function<void(int trackId, const SpatialPosition& position)>;
    // The chosen track, if it is Direct.
    struct Route {
        QString name;
        QColor color;
        SpeakerSends sends;
        bool active = false;
    };
    enum class SpeakerClick { Assign, Toggle, Menu };
    using SpeakerHandler = std::function<void(int channel, SpeakerClick click, const QPoint& globalPosition)>;

    explicit SpatialViewport(QWidget* parent = nullptr);

    void setLayout(SpeakerLayout layout);
    void setNodes(std::vector<Node> nodes);
    void setSelected(int trackId);
    void setPlayhead(int frame);
    // The last drag met the end of what the path can move.
    void setPathHeld(bool held);
    // Why moving this track is not heard as one expects; empty if it is.
    QString noticeFor(const Node& node) const;
    void setPerspective(bool perspective);
    bool isPerspective() const noexcept { return view_.perspective; }
    void setRoute(Route route);
    // Linear peaks since the last call (~30 Hz), by channel of the layout. Shown
    // falling; another layout or a hidden room begins again in silence.
    void setSpeakerLevels(const std::array<float, MaxSpeakers>& peaks);
    float shownLevelDb(int channel) const noexcept { return shownDb_[static_cast<std::size_t>(channel)]; }
    void setSpeakerStates(const SpeakerStates& states);
    void setSpeakerHandler(SpeakerHandler handler) { speakerHandler_ = std::move(handler); }
    // The box of a speaker, in pixels. The LFE has no direction: its box stands
    // in the corner.
    QRectF speakerBox(int channel) const;
    void setSelectHandler(SelectHandler handler) { selectHandler_ = std::move(handler); }
    void setMoveHandler(MoveHandler handler) { moveHandler_ = std::move(handler); }

    // What is shown at the playhead: the gain of each speaker for a node (0 for
    // all if the panner does not place it), and where the front of a field is.
    SpatialPanner::Gains speakerShares(const Node& node) const noexcept;
    std::array<float, 3> fieldFront(const Node& node, double frame) const noexcept;
    const std::vector<Node>& nodes() const noexcept { return nodes_; }
    SpatialPosition positionOf(const Node& node) const noexcept { return node.path.at(playhead_); }

    // The current view, at the widget's size.
    SpatialProjection projection() const;
    // Pixel of the radius handle of `position`.
    static QPointF radiusHandle(const SpatialProjection& view, const SpatialPosition& position);

    QSize sizeHint() const override { return {320, 240}; }
    QSize minimumSizeHint() const override { return {180, 140}; }

protected:
    bool event(QEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;

private:
    // Speaker: a box was pressed, and it is not clear yet whether it is a click.
    enum class Drag { None, Move, Radius, Orbit, Speaker };

    // Nodes with a place in the room: no fields.
    const Node* find(int trackId) const;
    const Node* nodeAt(const QPointF& pixel) const;
    // Room, speakers and paths change: draws them again with the next paint.
    void invalidate();
    void drawBackdrop(const SpatialProjection& view);
    void drawRoom(QPainter& painter, const SpatialProjection& view) const;
    void drawSpeakers(QPainter& painter, const SpatialProjection& view) const;
    void drawRoute(QPainter& painter) const;
    int speakerAt(const QPointF& pixel) const; // -1: none
    void drawPath(QPainter& painter, const SpatialProjection& view, const Node& node) const;
    void drawNode(QPainter& painter, const SpatialProjection& view, const Node& node) const;
    void drawTrail(QPainter& painter, const SpatialProjection& view, const Node& node) const;
    void drawShares(QPainter& painter, const SpatialProjection& view, const Node& node) const;
    void drawField(QPainter& painter, const SpatialProjection& view, const Node& node) const;
    // Pixel of the node, or of the front of its field, at `frame`.
    QPointF pixelAt(const SpatialProjection& view, const Node& node, double frame) const;

    SpatialProjection view_; // size is filled in by projection()
    // Not QWidget::layout(): the channel layout.
    SpeakerLayout speakers_ = SpeakerLayout::Stereo;
    const SpatialPanner* panner_ = nullptr; // of speakers_
    std::vector<Node> nodes_;
    std::vector<std::pair<double, const Node*>> order_; // of painting, by depth
    int selected_ = -1;
    int playhead_ = 0;
    bool pathHeld_ = false;
    // Everything that does not follow the playhead; null: to be drawn.
    QPixmap backdrop_;
    Drag drag_ = Drag::None;
    QPointF last_;       // of the mouse
    QPointF grabOffset_; // node minus mouse at the press
    QPointF pressed_;
    int pressedSpeaker_ = -1;
    Route route_;
    std::array<float, MaxSpeakers> shownDb_{}; // falling
    SpeakerStates states_;
    SpeakerHandler speakerHandler_;
    SelectHandler selectHandler_;
    MoveHandler moveHandler_;
};
