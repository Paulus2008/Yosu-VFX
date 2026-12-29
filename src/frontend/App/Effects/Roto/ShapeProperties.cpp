#include "ShapeProperties.h"

#include "App/Effects/KeyframeCurveEditor.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>

#include <algorithm>
#include <array>

namespace {

struct Way {
    KeyframeInterpolation interpolation;
    const char* name;
};
constexpr std::array<Way, 4> Ways{{{KeyframeInterpolation::EaseInOut, QT_TRANSLATE_NOOP("ShapeProperties", "Smooth")},
                                   {KeyframeInterpolation::Linear, QT_TRANSLATE_NOOP("ShapeProperties", "Linear")},
                                   {KeyframeInterpolation::Bezier, QT_TRANSLATE_NOOP("ShapeProperties", "Curve")},
                                   {KeyframeInterpolation::Hold, QT_TRANSLATE_NOOP("ShapeProperties", "Hold")}}};

} // namespace

ShapeProperties::ShapeProperties(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("shapeProperties"));
    const auto text = [](const char* source) { return QCoreApplication::translate("ShapeProperties", source); };
    combine_ = new QComboBox(this);
    combine_->setObjectName(QStringLiteral("rotoShapeCombine"));
    combine_->addItems({text("Add"), text("Subtract"), text("Intersect")});
    combine_->setToolTip(text("How the shape combines with the shapes before it"));
    const auto box = [this](const char* name, const QString& label, const QString& tip) {
        auto* result = new QCheckBox(label, this);
        result->setObjectName(QLatin1String(name));
        result->setToolTip(tip);
        return result;
    };
    closed_ = box("rotoShapeClosed", text("Closed"), text("Open: a stroke of the node's Open Path Width"));
    broken_ = box("rotoPointBroken", text("Broken handles"),
                  text("The two handles of the selected point move independently (Alt + drag in the viewer)"));
    pointFollows_ = box("rotoPointFollow", text("Point follows tracker"), text("The tracker on the node's Tracker input moves the selected point"));
    feather_ = new QDoubleSpinBox(this);
    feather_->setObjectName(QStringLiteral("rotoPointFeather"));
    feather_->setRange(0.0, 100.0);
    feather_->setDecimals(2);
    feather_->setSuffix(QStringLiteral(" %"));
    feather_->setToolTip(text("How far the edge runs out at the selected point, of the picture's height"));
    key_ = new QPushButton(this);
    key_->setObjectName(QStringLiteral("rotoShapeKey"));
    key_->setToolTip(text("Set or delete a key of the whole shape at this frame"));
    interpolation_ = new QComboBox(this);
    interpolation_->setObjectName(QStringLiteral("rotoShapeInterpolation"));
    for (const Way& way : Ways) {
        interpolation_->addItem(text(way.name));
    }
    interpolation_->setToolTip(text("How the shape goes on from the key at or before this frame.\nCurve: as drawn below"));
    curve_ = new KeyframeCurveEditor(this);
    curve_->setObjectName(QStringLiteral("rotoShapeTiming"));
    curve_->setToolTip(text("The poses of the shape (1, 2, ...) over time: move keys, pull tangents"));

    auto* grid = new QGridLayout(this);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->addWidget(new QLabel(text("Combine"), this), 0, 0);
    grid->addWidget(combine_, 0, 1);
    grid->addWidget(closed_, 1, 1);
    grid->addWidget(key_, 2, 0);
    grid->addWidget(interpolation_, 2, 1);
    grid->addWidget(curve_, 3, 0, 1, 2);
    grid->addWidget(new QLabel(text("Point feather"), this), 4, 0);
    grid->addWidget(feather_, 4, 1);
    grid->addWidget(broken_, 5, 0, 1, 2);
    grid->addWidget(pointFollows_, 6, 0, 1, 2);
    grid->setColumnStretch(1, 1);

    connect(combine_, &QComboBox::currentIndexChanged, this,
            [this](int index) { report([index](RotoShape& shape) { shape.combine = static_cast<ShapeCombine>(index); }); });
    connect(closed_, &QCheckBox::toggled, this, [this](bool on) { report([on](RotoShape& shape) { shape.closed = on; }); });
    connect(key_, &QPushButton::clicked, this, [this] { report([frame = frame_](RotoShape& shape) { shape.toggleKey(frame); }); });
    connect(interpolation_, &QComboBox::currentIndexChanged, this, [this](int index) {
        report([way = Ways[static_cast<std::size_t>(index)].interpolation, frame = keyFrame_](RotoShape& shape) {
            shape.setInterpolation(frame, way);
        });
    });
    curve_->setChangedHandler([this](const KeyframeTrack& track) { report([track](RotoShape& shape) { shape.setTiming(track); }); });
    connect(feather_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        // Of this frame like a drag in the viewer.
        report([point = point_, frame = frame_, feather = static_cast<float>(value / 100.0)](RotoShape& shape) {
            RotoShape::Points points = shape.at(static_cast<double>(frame));
            if (point < static_cast<int>(points.size())) {
                points[static_cast<std::size_t>(point)].feather = feather;
                shape.set(points, frame, RotoShape::Edit::Key);
            }
        });
    });
    connect(broken_, &QCheckBox::toggled, this, [this](bool on) {
        reportPoint([on](BezierPoint& point) {
            point.broken = on;
            if (!on) { // back in line
                BezierPath path;
                path.shapes.push_back({{point}, false, ShapeCombine::Add});
                path.setHandle(0, 0, true, point.outX, point.outY, QSize(1, 1));
                point = path.shapes[0].points[0];
            }
        });
    });
    connect(pointFollows_, &QCheckBox::toggled, this, [this](bool on) { reportPoint([on](BezierPoint& point) { point.follow = on; }); });
}

void ShapeProperties::setRange(std::int64_t first, std::int64_t count) { curve_->setRange(first, count); }

void ShapeProperties::setShape(const RotoShape& shape, int point, std::int64_t frame) {
    const std::array<QSignalBlocker, 6> blockers{QSignalBlocker(combine_), QSignalBlocker(closed_),       QSignalBlocker(broken_),
                                                 QSignalBlocker(feather_), QSignalBlocker(pointFollows_), QSignalBlocker(interpolation_)};
    point_ = std::clamp(point, 0, std::max(0, shape.pointCount() - 1));
    frame_ = frame;
    combine_->setCurrentIndex(static_cast<int>(shape.combine));
    closed_->setChecked(shape.closed);
    const bool here = shape.hasKey(frame);
    const bool keyed = !shape.timing().isEmpty();
    key_->setText(here    ? QCoreApplication::translate("ShapeProperties", "◆ Delete Key")
                  : keyed ? QCoreApplication::translate("ShapeProperties", "◇ Set Key")
                          : QCoreApplication::translate("ShapeProperties", "Set Key"));
    const Keyframe* key = nullptr;
    for (const Keyframe& candidate : shape.timing().keys()) {
        key = !key || candidate.frame <= frame ? &candidate : key;
    }
    interpolation_->setEnabled(key != nullptr);
    if (key) {
        keyFrame_ = key->frame;
        const auto way = std::find_if(Ways.begin(), Ways.end(), [key](const Way& w) { return w.interpolation == key->interpolation; });
        interpolation_->setCurrentIndex(static_cast<int>(way - Ways.begin()));
    }
    curve_->setVisible(shape.isAnimated());
    curve_->setPlayhead(frame);
    curve_->setTrack(shape.timing(), 0.0F, static_cast<float>(shape.poses().size() - 1));
    const RotoShape::Points points = shape.at(static_cast<double>(frame));
    const bool valid = point_ < static_cast<int>(points.size());
    for (QWidget* widget : std::initializer_list<QWidget*>{feather_, broken_, pointFollows_}) {
        widget->setEnabled(valid);
    }
    if (valid) {
        const BezierPoint& selected = points[static_cast<std::size_t>(point_)];
        feather_->setValue(static_cast<double>(selected.feather) * 100.0);
        broken_->setChecked(selected.broken);
        pointFollows_->setChecked(selected.follow);
    }
}

void ShapeProperties::report(const Change& change) {
    if (handler_) {
        handler_(change);
    }
}

void ShapeProperties::reportPoint(const std::function<void(BezierPoint&)>& change) {
    report([change, point = static_cast<std::size_t>(point_)](RotoShape& shape) {
        shape.change([&](RotoShape::Points& points) {
            if (point < points.size()) {
                change(points[point]);
            }
        });
    });
}
