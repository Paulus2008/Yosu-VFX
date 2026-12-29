#include "CaptionLane.h"

#include <QCoreApplication>
#include <QFontMetrics>
#include <QPainter>

#include <algorithm>
#include <cstdlib>
#include <limits>

namespace {

constexpr int GrabWidth = 5;

} // namespace

CaptionLane::Hit CaptionLane::hit(const CaptionTrack& track, int x, std::int64_t frame, const FrameToX& toX) {
    const auto next = std::upper_bound(track.captions.begin(), track.captions.end(), frame,
                                       [](std::int64_t value, const Caption& caption) { return value < caption.start; });
    const int at = static_cast<int>(next - track.captions.begin()) - 1;
    // The one at the frame first; an edge can also be taken from just outside.
    for (const int index : {at, at + 1}) {
        if (index < 0 || index >= static_cast<int>(track.captions.size())) {
            continue;
        }
        const Caption& caption = track.captions[static_cast<std::size_t>(index)];
        const int left = toX(caption.start);
        const int right = toX(caption.end);
        if (std::abs(x - left) <= GrabWidth && (x < left || right - left > 3 * GrabWidth)) {
            return {index, Part::Start};
        }
        if (std::abs(x - right) <= GrabWidth && (x >= right || right - left > 3 * GrabWidth)) {
            return {index, Part::End};
        }
        if (x >= left && x < right) {
            return {index, Part::Body};
        }
    }
    return {};
}

void CaptionLane::paint(QPainter& painter, const CaptionTrack& track, const QRect& area, int header, const QRect& exposed, std::int64_t first,
                        std::int64_t last, int selected, const FrameToX& toX) {
    painter.save();
    painter.fillRect(area, QColor(33, 35, 40));
    painter.setPen(QColor(57, 60, 66));
    painter.drawLine(area.left(), area.bottom(), area.right(), area.bottom());
    painter.setClipRect(QRect(area.left() + header, area.top(), area.width() - header, area.height()).intersected(exposed));
    const QFontMetrics metrics = painter.fontMetrics();
    auto caption = std::lower_bound(track.captions.begin(), track.captions.end(), first,
                                    [](const Caption& c, std::int64_t value) { return c.end <= value; });
    int filled = std::numeric_limits<int>::min(); // far out many captions share a pixel
    for (; caption != track.captions.end() && caption->start <= last; ++caption) {
        const int left = toX(caption->start);
        const int right = std::max(left + 1, toX(caption->end));
        const bool chosen = caption - track.captions.begin() == selected;
        if (right <= filled && !chosen) {
            continue;
        }
        filled = right;
        const QRect box(left, area.top() + 2, right - left, area.height() - 5);
        painter.fillRect(box, chosen ? QColor(214, 170, 74) : track.shown ? QColor(126, 98, 160) : QColor(80, 78, 88));
        if (box.width() > 6) {
            painter.setPen(QColor(24, 25, 28));
            painter.drawRect(box.adjusted(0, 0, -1, -1));
        }
        if (box.width() > 24) {
            painter.setPen(chosen ? QColor(24, 25, 28) : QColor(240, 240, 244));
            painter.drawText(box.adjusted(5, 0, -3, 0), Qt::AlignVCenter | Qt::AlignLeft,
                             metrics.elidedText(caption->text.simplified(), Qt::ElideRight, box.width() - 8));
        }
    }
    painter.setClipping(false);
    if (exposed.left() < area.left() + header) {
        const QRect box(area.left(), area.top(), header - 2, area.height() - 1);
        painter.fillRect(box, QColor(43, 45, 50));
        painter.setPen(QColor(170, 176, 185));
        painter.drawText(box.adjusted(10, 0, 0, 0), Qt::AlignVCenter | Qt::AlignLeft, QCoreApplication::translate("CaptionLane", "Captions"));
    }
    painter.restore();
}

CaptionTrack CaptionLane::dragged(const CaptionTrack& track, const Hit& hit, std::int64_t distance) {
    CaptionTrack result = track;
    if (hit.index < 0 || hit.index >= static_cast<int>(track.captions.size())) {
        return result;
    }
    const auto index = static_cast<std::size_t>(hit.index);
    Caption& caption = result.captions[index];
    const std::int64_t before = index > 0 ? track.captions[index - 1].end : 0;
    const std::int64_t behind = index + 1 < track.captions.size() ? track.captions[index + 1].start : std::numeric_limits<int>::max();
    if (hit.part == Part::Start) {
        caption.start = std::clamp(caption.start + distance, before, caption.end - 1);
    } else if (hit.part == Part::End) {
        caption.end = std::clamp(caption.end + distance, caption.start + 1, behind);
    } else {
        distance = std::clamp(distance, before - caption.start, behind - caption.end);
        caption.start += distance;
        caption.end += distance;
    }
    return result;
}
