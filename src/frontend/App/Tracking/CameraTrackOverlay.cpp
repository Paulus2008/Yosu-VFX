#include "CameraTrackOverlay.h"

#include "backend/Tracking/Camera/CameraGeometry.h"

#include <QCoreApplication>
#include <QFontMetrics>
#include <QPainter>
#include <QPen>
#include <QPolygonF>
#include <QTransform>

#include <algorithm>
#include <cmath>
#include <limits>

using namespace CameraGeometry;

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("CameraTrackOverlay", text);
}

} // namespace

void CameraTrackOverlay::setAnalysis(std::shared_ptr<const CameraTrackAnalysis> analysis, double threshold) {
    // Called on every viewer update: the frame geometry is kept unless the
    // analysis really changed (the old one is still held here, so a new one
    // cannot have its address; the reset guards a later reuse).
    if (analysis != analysis_) {
        scene_.analysis = nullptr;
    }
    analysis_ = std::move(analysis);
    threshold_ = threshold > 0.0 ? threshold : 2.0;
}

QPointF CameraTrackOverlay::featureInPicture(float x, float y, const QSize& picture) const {
    const int w = analysis_ ? std::max(1, analysis_->features.width) : 1;
    const int h = analysis_ ? std::max(1, analysis_->features.height) : 1;
    return {(x + 0.5) * picture.width() / w, (y + 0.5) * picture.height() / h};
}

std::optional<QPointF> CameraTrackOverlay::projectToPicture(const double world[3], const QSize& picture) const {
    if (!analysis_) {
        return std::nullopt;
    }
    const CameraTrackData& data = analysis_->solve;
    const CameraTrackFrame* frame = data.solvedAt(frame_);
    if (!frame || data.width <= 0) {
        return std::nullopt;
    }
    CameraLens lens = data.lens;
    lens.focalMm = frame->focalMm;
    const Intrinsics k = intrinsicsOf(lens, data.width, data.height);
    double u = 0.0;
    double v = 0.0;
    if (!k.project(fromTrackFrame(*frame).toCamera({world[0], world[1], world[2]}), &u, &v)) {
        return std::nullopt;
    }
    return featureInPicture(static_cast<float>(u), static_cast<float>(v), picture);
}

double CameraTrackOverlay::errorOf(std::int32_t id) const {
    if (!analysis_) {
        return -1.0;
    }
    const FeatureFrame* features = analysis_->features.at(frame_);
    const CameraTrackPoint* point = analysis_->solve.point(id);
    const CameraTrackFrame* frame = analysis_->solve.solvedAt(frame_);
    if (!features || !point || !frame) {
        return -1.0;
    }
    for (const FeatureObservation& o : features->points) {
        if (o.id == id) {
            CameraLens lens = analysis_->solve.lens;
            lens.focalMm = frame->focalMm;
            const Intrinsics k = intrinsicsOf(lens, analysis_->solve.width, analysis_->solve.height);
            double u = 0.0;
            double v = 0.0;
            if (!k.project(fromTrackFrame(*frame).toCamera({point->position[0], point->position[1], point->position[2]}),
                           &u, &v)) {
                return -1.0;
            }
            return std::hypot(u - o.x, v - o.y);
        }
    }
    return -1.0;
}

QString CameraTrackOverlay::statusText() const {
    if (!analysis_ || analysis_->features.isEmpty()) {
        return tr("Camera Tracker (3D): not analyzed");
    }
    const CameraTrackFrame* frame = analysis_->solve.at(frame_);
    const FeatureFrame* features = analysis_->features.at(frame_);
    if (!features) {
        return tr("Frame %1: outside the analyzed range").arg(frame_);
    }
    if (frame && frame->solved()) {
        return tr("Frame %1: solved, %2 px, %3 tracks, segment %4%5")
            .arg(frame_)
            .arg(frame->error, 0, 'f', 2)
            .arg(frame->tracks)
            .arg(frame->segment + 1)
            .arg(frame->flags & CameraTrackFlags::HighError ? tr(" (high error)") : QString());
    }
    const std::uint32_t flags = frame ? frame->flags : features->flags;
    if (flags & CameraTrackFlags::Dark) {
        return tr("Frame %1: no camera (too dark)").arg(frame_);
    }
    if (flags & CameraTrackFlags::Blurred) {
        return tr("Frame %1: no camera (blurred)").arg(frame_);
    }
    if (analysis_->solve.isEmpty()) {
        return tr("Frame %1: %2 features, not solved yet").arg(frame_).arg(features->points.size());
    }
    return tr("Frame %1: no camera (too few features)").arg(frame_);
}

void CameraTrackOverlay::rebuild(const QSize& picture) const {
    Scene& scene = scene_;
    scene = Scene();
    scene.analysis = analysis_.get();
    scene.frame = frame_;
    scene.picture = picture;
    scene.options = options_;
    scene.selected = selected_;
    scene.threshold = threshold_;
    const CameraTrackData& data = analysis_->solve;
    const CameraTrackFrame* solved = data.solvedAt(frame_);
    std::optional<Intrinsics> k;
    std::optional<Pose> pose;
    if (solved && data.width > 0) {
        CameraLens lens = data.lens;
        lens.focalMm = solved->focalMm;
        k = intrinsicsOf(lens, data.width, data.height);
        pose = fromTrackFrame(*solved);
    }
    // One camera for the whole frame (projectToPicture per point rebuilt
    // the intrinsics every time).
    const auto project = [&](const V3& world) -> std::optional<QPointF> {
        double u = 0.0;
        double v = 0.0;
        if (!k || !k->project(pose->toCamera(world), &u, &v)) {
            return std::nullopt;
        }
        return featureInPicture(static_cast<float>(u), static_cast<float>(v), picture);
    };

    // Ground grid, origin, axes.
    if (options_.reference && k) {
        for (int i = -5; i <= 5; ++i) {
            for (int axis = 0; axis < 2; ++axis) {
                std::optional<QPointF> previous;
                for (int s = -10; s <= 10; ++s) {
                    const double t = s * 0.5;
                    const V3 point{axis == 0 ? t : static_cast<double>(i), 0.0, axis == 0 ? static_cast<double>(i) : t};
                    const std::optional<QPointF> current = project(point);
                    if (previous && current) {
                        scene.grid.append(QLineF(*previous, *current));
                    }
                    previous = current;
                }
            }
        }
        if (const std::optional<QPointF> o = project({0.0, 0.0, 0.0})) {
            scene.origin = *o;
            const V3 axes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
            for (int a = 0; a < 3; ++a) {
                if (const std::optional<QPointF> end = project(axes[a])) {
                    scene.axes[a] = QLineF(*o, *end);
                }
            }
        }
    }

    const FeatureFrame* features = analysis_->features.at(frame_);
    if (!features) {
        return;
    }
    // Trails: the same ids in the frames before, found through an id-sorted
    // index of each earlier frame (not a search per feature and frame).
    if (options_.trails) {
        std::vector<QPointF> last;
        std::vector<char> alive(features->points.size(), 1);
        last.reserve(features->points.size());
        for (const FeatureObservation& o : features->points) {
            last.push_back(featureInPicture(o.x, o.y, picture));
        }
        std::vector<std::pair<std::int32_t, std::size_t>> index;
        for (int back = 1; back <= TrailLength; ++back) {
            const FeatureFrame* before = analysis_->features.at(frame_ - back);
            if (!before || before->segment != features->segment) {
                break;
            }
            index.clear();
            for (std::size_t i = 0; i < before->points.size(); ++i) {
                index.emplace_back(before->points[i].id, i);
            }
            std::sort(index.begin(), index.end());
            bool any = false;
            for (std::size_t i = 0; i < features->points.size(); ++i) {
                if (!alive[i]) {
                    continue;
                }
                const auto found = std::lower_bound(index.begin(), index.end(),
                                                    std::make_pair(features->points[i].id, std::size_t{0}));
                if (found == index.end() || found->first != features->points[i].id) {
                    alive[i] = 0; // a trail ends at its first gap
                    continue;
                }
                const FeatureObservation& p = before->points[found->second];
                const QPointF next = featureInPicture(p.x, p.y, picture);
                scene.trails.append(QLineF(last[i], next));
                last[i] = next;
                any = true;
            }
            if (!any) {
                break;
            }
        }
    }
    // Features by error class, error lines.
    for (const FeatureObservation& o : features->points) {
        const QPointF tracked = featureInPicture(o.x, o.y, picture);
        int group = Grey;
        const CameraTrackPoint* point = k ? data.point(o.id) : nullptr;
        if (const std::optional<QPointF> projected = point ? project({point->position[0], point->position[1],
                                                                       point->position[2]})
                                                           : std::nullopt) {
            // The error in analysis pixels, as errorOf measures it.
            const double sx = static_cast<double>(picture.width()) / std::max(1, analysis_->features.width);
            const double sy = static_cast<double>(picture.height()) / std::max(1, analysis_->features.height);
            const double error = std::hypot((projected->x() - tracked.x()) / sx, (projected->y() - tracked.y()) / sy);
            group = error < 0.5 * threshold_ ? Good : error <= threshold_ ? Fair : Bad;
            if (options_.errors) {
                scene.errors[group].append(QLineF(tracked, tracked + (*projected - tracked) * ErrorScale));
            }
        }
        if (options_.features) {
            if (o.id == selected_) {
                scene.selectedAt = tracked;
                scene.selectedGroup = group;
            } else {
                scene.features[group].append(tracked);
            }
        }
    }
}

void CameraTrackOverlay::paint(QPainter& painter, const ViewerMapping& mapping) const {
    if (!mapping.isValid() || !analysis_) {
        return;
    }
    const QSize picture = mapping.picture();
    const Scene& scene = scene_;
    if (scene.analysis != analysis_.get() || scene.frame != frame_ || scene.picture != picture ||
        scene.options.features != options_.features || scene.options.trails != options_.trails ||
        scene.options.errors != options_.errors || scene.options.reference != options_.reference ||
        scene.selected != selected_ || scene.threshold != threshold_) {
        rebuild(picture);
        ++rebuilds_;
    }
    // Picture -> widget is one matrix (pan, zoom and the clip's transform never
    // rebuild).
    const double scale = mapping.scale();
    const QTransform& toWidget = mapping.toWidget();
    const auto lines = [&toWidget](const QVector<QLineF>& in) {
        QVector<QLineF> out;
        out.reserve(in.size());
        for (const QLineF& line : in) {
            out.append(toWidget.map(line));
        }
        return out;
    };
    // Level of detail: zoomed far out (features closer than a few widget
    // pixels) the trails and grid draw without antialiasing and features
    // as dots.
    const bool coarse = scale < 0.5;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, !coarse);
    painter.setBrush(Qt::NoBrush);
    if (!scene.grid.isEmpty()) {
        painter.setPen(QPen(QColor(150, 190, 255, 90), 1.0));
        painter.drawLines(lines(scene.grid));
    }
    if (scene.origin) {
        const QColor colours[3] = {QColor(235, 80, 80), QColor(110, 214, 120), QColor(90, 140, 255)};
        for (int a = 0; a < 3; ++a) {
            if (!scene.axes[a].isNull()) {
                painter.setPen(QPen(colours[a], 2.0));
                painter.drawLine(toWidget.map(scene.axes[a]));
            }
        }
        painter.setPen(QPen(Qt::white, 1.5));
        painter.drawEllipse(toWidget.map(*scene.origin), 4.0, 4.0);
    }
    if (!scene.trails.isEmpty()) {
        painter.setPen(QPen(QColor(255, 255, 255, 70), 1.0));
        painter.drawLines(lines(scene.trails));
    }
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QColor colours[GroupCount] = {QColor(110, 214, 160), QColor(240, 200, 90), QColor(235, 80, 80),
                                        QColor(170, 170, 170)};
    for (int group = 0; group < GroupCount; ++group) {
        if (!scene.errors[group].isEmpty()) {
            painter.setPen(QPen(colours[group], 1.0));
            painter.drawLines(lines(scene.errors[group]));
        }
        if (scene.features[group].isEmpty()) {
            continue;
        }
        if (coarse) {
            QPen dot(colours[group], 3.0);
            dot.setCapStyle(Qt::RoundCap);
            painter.setPen(dot);
            painter.drawPoints(toWidget.map(QPolygonF(scene.features[group])));
        } else {
            painter.setPen(QPen(colours[group], 1.2));
            for (const QPointF& at : scene.features[group]) {
                painter.drawEllipse(toWidget.map(at), 2.5, 2.5);
            }
        }
    }
    if (scene.selectedAt) {
        const QPointF at = toWidget.map(*scene.selectedAt);
        painter.setPen(QPen(colours[scene.selectedGroup], 2.5));
        painter.drawEllipse(at, 5.0, 5.0);
        painter.drawText(at + QPointF(7.0, -7.0), QStringLiteral("#%1").arg(selected_));
    }

    // Status line.
    const QString status = statusText();
    const bool solved = analysis_->solve.solvedAt(frame_) != nullptr;
    const QRectF area = mapping.widgetRect(); // the shown picture
    QFont font = painter.font();
    font.setPointSizeF(9.0);
    painter.setFont(font);
    const QFontMetrics metrics(font);
    const QRectF box(area.left() + 8.0, area.top() + 8.0, metrics.horizontalAdvance(status) + 12.0,
                     metrics.height() + 6.0);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(0, 0, 0, 150));
    painter.drawRoundedRect(box, 3.0, 3.0);
    painter.setPen(solved ? QColor(220, 230, 240) : QColor(240, 170, 120));
    painter.drawText(box, Qt::AlignCenter, status);
    painter.restore();
}

std::int32_t CameraTrackOverlay::featureAt(const QPointF& picturePoint, const QSize& picture, double radius) const {
    if (!analysis_) {
        return -1;
    }
    const FeatureFrame* features = analysis_->features.at(frame_);
    if (!features) {
        return -1;
    }
    std::int32_t best = -1;
    double bestDistance = radius;
    for (const FeatureObservation& o : features->points) {
        const QPointF at = featureInPicture(o.x, o.y, picture);
        const double distance = std::hypot(at.x() - picturePoint.x(), at.y() - picturePoint.y());
        if (distance <= bestDistance) {
            bestDistance = distance;
            best = o.id;
        }
    }
    return best;
}

bool CameraTrackOverlay::press(const QPointF& point, const ViewerMapping& mapping, Qt::KeyboardModifiers) {
    if (!mapping.isValid() || !options_.features) {
        return false;
    }
    const double radius = 8.0 / std::max(1e-9, mapping.scale());
    const std::int32_t id = featureAt(mapping.toPicture(point), mapping.picture(), radius);
    if (id < 0) {
        return false;
    }
    selected_ = id;
    if (pick_) {
        pick_(id);
    }
    return true;
}

Qt::CursorShape CameraTrackOverlay::cursorAt(const QPointF& point, const ViewerMapping& mapping) const {
    if (!mapping.isValid() || !options_.features) {
        return Qt::ArrowCursor;
    }
    const double radius = 8.0 / std::max(1e-9, mapping.scale());
    return featureAt(mapping.toPicture(point), mapping.picture(), radius) >= 0 ? Qt::PointingHandCursor
                                                                                : Qt::ArrowCursor;
}
