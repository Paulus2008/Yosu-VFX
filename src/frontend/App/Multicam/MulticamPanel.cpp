#include "MulticamPanel.h"

#include "App/Theme/UiMetrics.h"
#include "App/Viewer/PartnerFrameSource.h"
#include "App/Workspace/ScrollPanel.h"
#include "backend/ImageIO/MediaAddress.h"
#include "backend/ImageRendering/CpuVideoFrameRenderer.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
constexpr int Gap = 4;
constexpr int LostMs = 1000;   // a picture that never comes: ask for the next
constexpr int RetireMs = 25;   // between two decoders that go
}

MulticamPanel::MulticamPanel(Host host, QWidget* parent) : QWidget(parent), host_(std::move(host)) {
    setObjectName(QStringLiteral("multicamPanel"));
    clock_.start();
    auto* row = new QWidget;
    auto* rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    choice_ = new QComboBox(row);
    choice_->setObjectName(QStringLiteral("multicamChoice"));
    choice_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    place_ = new QPushButton(tr("Add to Timeline"), row);
    place_->setObjectName(QStringLiteral("multicamPlace"));
    more_ = new QPushButton(QStringLiteral("⋯"), row);
    more_->setObjectName(QStringLiteral("multicamMore"));
    auto* menu = new QMenu(more_);
    menu->addAction(tr("Rename..."), this, [this] { host_.rename(chosenGroup()); });
    menu->addAction(tr("Delete"), this, [this] { host_.remove(chosenGroup()); });
    more_->setMenu(menu);
    rowLayout->addWidget(choice_);
    rowLayout->addWidget(place_);
    rowLayout->addWidget(more_);
    shift_ = new QWidget(row);
    shift_->setObjectName(QStringLiteral("multicamShift"));
    shift_->setToolTip(tr("The shown angle against the others, where it is out of step"));
    auto* shiftLayout = new QHBoxLayout(shift_);
    shiftLayout->setContentsMargins(0, 0, 0, 0);
    shiftLayout->addWidget(new QLabel(tr("Offset"), shift_));
    for (const int frames : {-5, -1, 1, 5}) {
        auto* button = new QPushButton(frames > 0 ? QStringLiteral("+%1").arg(frames) : QString::number(frames), shift_);
        button->setObjectName(QStringLiteral("multicamShift%1").arg(frames));
        button->setAutoRepeat(true);
        button->setToolTip(tr("Shows its picture %n frame(s) %1", nullptr, std::abs(frames)).arg(frames > 0 ? tr("later") : tr("earlier")));
        connect(button, &QPushButton::clicked, this, [this, frames] { host_.shift(active_, frames); });
        shiftLayout->addWidget(button);
    }
    rowLayout->addWidget(shift_);
    rowLayout->addStretch(1);
    bar_ = new ScrollPanel(ScrollPanel::Kind::Row, row, this);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(Gap, Gap, Gap, Gap);
    layout->addWidget(bar_);
    layout->addStretch(1);
    setMinimumHeight(UiMetrics::scaled(font(), UiMetrics::PanelHeight));
    setToolTip(tr("Click an angle (or its number key): cut to it at the playhead. Alt+click: the whole clip shows it."));
    connect(choice_, &QComboBox::currentIndexChanged, this, [this] {
        if (!onClip_) {
            setGroup(groups_.find(chosenGroup()));
            request();
        }
        showButtons();
    });
    connect(place_, &QPushButton::clicked, this, [this] { host_.place(chosenGroup()); });
    showButtons();
}

MulticamPanel::~MulticamPanel() = default;

int MulticamPanel::chosenGroup() const { return choice_->currentData().toInt(); }

void MulticamPanel::choose(int group) { choice_->setCurrentIndex(std::max(0, choice_->findData(group))); }

void MulticamPanel::setGroups(const MulticamGroups& groups) {
    const int chosen = chosenGroup();
    groups_ = groups;
    {
        const QSignalBlocker blocker(choice_);
        choice_->clear();
        for (const MulticamGroup& group : groups_.all()) {
            choice_->addItem(group.name, group.id);
        }
        choice_->setCurrentIndex(std::max(choice_->count() > 0 ? 0 : -1, choice_->findData(chosen)));
    }
    setGroup(groups_.find(onClip_ ? group_.id : chosenGroup()));
    mediaChanged(); // the group may be the same and its files another
    request();
    showButtons();
}

void MulticamPanel::showButtons() {
    place_->setEnabled(choice_->count() > 0);
    more_->setEnabled(choice_->count() > 0);
    shift_->setEnabled(onClip_ && active_ >= 0);
}

void MulticamPanel::setGroup(const MulticamGroup* group) {
    const MulticamGroup next = group ? *group : MulticamGroup();
    if (next == group_) {
        return;
    }
    const bool sameFiles = next.id == group_.id &&
                           std::equal(next.angles.begin(), next.angles.end(), group_.angles.begin(), group_.angles.end(),
                                      [](const MulticamAngle& a, const MulticamAngle& b) { return a.path == b.path; });
    group_ = next;
    if (!sameFiles) {
        retire();
        active_ = -1;
    }
    update();
}

void MulticamPanel::retire() {
    int after = 0;
    for (Angle& angle : angles_) {
        if (angle.source) {
            PartnerFrameSource* const source = angle.source.release();
            source->setReadyHandler({});
            source->clear();
            source->setParent(this); // the panel may go before
            QTimer::singleShot(after += RetireMs, source, &QObject::deleteLater);
        }
    }
    angles_.clear();
    angles_.resize(group_.angles.size());
    for (std::size_t index = 0; index < angles_.size(); ++index) {
        angles_[index].media = host_.media(group_.angles[index].path);
    }
}

void MulticamPanel::mediaChanged() {
    bool changed = false;
    for (std::size_t index = 0; index < angles_.size(); ++index) {
        const Host::Media media = host_.media(group_.angles[index].path);
        Angle& angle = angles_[index];
        changed = changed || media.file != angle.media.file || media.lengthUs != angle.media.lengthUs || media.missing != angle.media.missing;
        angle.media = media;
    }
    if (changed) {
        update();
        request();
    }
}

bool MulticamPanel::covers(std::size_t index, qint64 timeUs) const {
    const qint64 inside = timeUs - group_.angles[index].offsetUs;
    const qint64 length = angles_[index].media.lengthUs;
    return inside >= 0 && (length <= 0 || inside < length);
}

// The beginning of the angle with which most of them run.
qint64 MulticamPanel::fullestUs() const {
    qint64 best = 0;
    std::ptrdiff_t most = 0;
    for (const MulticamAngle& candidate : group_.angles) {
        std::ptrdiff_t running = 0;
        for (std::size_t index = 0; index < angles_.size(); ++index) {
            running += covers(index, candidate.offsetUs) ? 1 : 0;
        }
        if (running > most) {
            most = running;
            best = candidate.offsetUs;
        }
    }
    return best;
}

QString MulticamPanel::reasonOf(std::size_t index) const {
    const Angle& angle = angles_[index];
    if (angle.media.missing) {
        return tr("Not in the project");
    }
    if (angle.media.file.isEmpty()) {
        return tr("Sound only");
    }
    if (angle.covers) {
        return tr("Loading ...");
    }
    const auto seconds = [](qint64 us) { return QString::number(static_cast<double>(us) / 1.0e6, 'f', 1); };
    const qint64 begins = group_.angles[index].offsetUs - timeUs_;
    return begins > 0 ? tr("Begins in %1 s").arg(seconds(begins)) : tr("Ended %1 s ago").arg(seconds(-begins - angle.media.lengthUs));
}

void MulticamPanel::show(int group, int active, qint64 timeUs, bool playing) {
    const MulticamGroup* found = groups_.find(group);
    onClip_ = found != nullptr;
    if (found) {
        choose(group);
    }
    setGroup(found ? found : groups_.find(chosenGroup()));
    playing_ = playing;
    if (onClip_) {
        if (std::exchange(timeUs_, timeUs) != timeUs && std::any_of(angles_.begin(), angles_.end(), [](const Angle& angle) { return !angle.covers; })) {
            update(); // how long until it begins
        }
    }
    if (active_ != active) {
        active_ = active;
        update();
    }
    showButtons();
    request();
}

void MulticamPanel::request() {
    if (!isVisible()) {
        return;
    }
    if (!onClip_) {
        timeUs_ = fullestUs();
    }
    for (std::size_t index = 0; index < angles_.size(); ++index) {
        Angle& angle = angles_[index];
        const bool covers = this->covers(index, timeUs_);
        if (covers != angle.covers) {
            angle.covers = covers;
            update(tileOf(static_cast<int>(index)));
        }
        if (!covers || angle.media.file.isEmpty()) {
            continue;
        }
        if (playing_ && angle.source && angle.source->isWaiting() && clock_.elapsed() - angle.askedMs < LostMs) {
            continue; // refresh() goes on from the time it is then
        }
        if (!angle.source) {
            angle.source = std::make_unique<PartnerFrameSource>();
            angle.source->setReadyHandler([this, index] { refresh(index); });
        }
        angle.source->setResolution(forcedResolution(4), playing_);
        refresh(index);
    }
}

void MulticamPanel::refresh(std::size_t index) {
    Angle& angle = angles_[index];
    const MulticamAngle& of = group_.angles[index];
    std::shared_ptr<const VideoFrameDescriptor> frame = angle.source->frame(angle.media.file, timeUs_ - of.offsetUs);
    angle.askedMs = clock_.elapsed();
    const QRect tile = tileOf(static_cast<int>(index));
    if (!frame || (frame == angle.frame && !angle.picture.isNull()) || tile.isEmpty()) {
        return;
    }
    angle.frame = std::move(frame);
    // Converted and coloured are only the pixels that are seen.
    const qreal ratio = devicePixelRatioF();
    const QSize room = tile.size() * ratio;
    const QImage reduced = CpuVideoFrameRenderer::renderReduced(*angle.frame, room);
    const QImage small = reduced.scaled(room, Qt::KeepAspectRatio, Qt::FastTransformation);
    angle.picture = host_.colour ? host_.colour(small) : small;
    angle.picture.setDevicePixelRatio(ratio);
    update(tile);
}

int MulticamPanel::picturesShown() const {
    return static_cast<int>(std::count_if(angles_.begin(), angles_.end(), [](const Angle& angle) { return !angle.picture.isNull(); }));
}

int MulticamPanel::columns() const {
    // The number that leaves 16:9 tiles largest.
    const QRect area = grid();
    const int count = std::max<int>(1, static_cast<int>(group_.angles.size()));
    int best = 1;
    double largest = 0.0;
    for (int columns = 1; columns <= count; ++columns) {
        const int rows = (count + columns - 1) / columns;
        const double width = std::min(area.width() / static_cast<double>(columns), area.height() / static_cast<double>(rows) * 16.0 / 9.0);
        if (width > largest) {
            largest = width;
            best = columns;
        }
    }
    return best;
}

QRect MulticamPanel::grid() const {
    const int top = bar_->geometry().bottom() + 1 + Gap;
    return QRect(Gap, top, width() - 2 * Gap, std::max(0, height() - top - Gap));
}

QRect MulticamPanel::tileOf(int index) const {
    const QRect area = grid();
    const int across = columns();
    const int rows = (static_cast<int>(group_.angles.size()) + across - 1) / across;
    const int wide = area.width() / across;
    const int high = area.height() / std::max(1, rows);
    return QRect(area.x() + index % across * wide, area.y() + index / across * high, wide, high).adjusted(1, 1, -1, -1);
}

void MulticamPanel::paintEvent(QPaintEvent* event) {
    QPainter painter(this);
    const QRect area = grid();
    if (group_.angles.empty()) {
        painter.setPen(palette().color(QPalette::PlaceholderText));
        painter.drawText(area, Qt::AlignCenter | Qt::TextWordWrap, tr("Select two or more recordings in the Media Bin and choose Create Multicam in their menu."));
        return;
    }
    const int line = fontMetrics().height() + 4;
    for (int index = 0; index < static_cast<int>(angles_.size()); ++index) {
        const QRect tile = tileOf(index);
        if (!event->rect().intersects(tile)) {
            continue;
        }
        const Angle& angle = angles_[static_cast<std::size_t>(index)];
        painter.fillRect(tile, Qt::black);
        if (angle.covers && !angle.picture.isNull()) {
            const QSizeF size = angle.picture.deviceIndependentSize();
            painter.drawImage(QPointF(tile.x() + (tile.width() - size.width()) / 2.0, tile.y() + (tile.height() - size.height()) / 2.0), angle.picture);
        } else {
            painter.setPen(QColor(150, 150, 150));
            const QRect above = tile.adjusted(0, 0, 0, -line);
            painter.setClipRect(above);
            painter.drawText(above, Qt::AlignCenter | Qt::TextWordWrap,
                             reasonOf(static_cast<std::size_t>(index)));
            painter.setClipping(false);
        }
        const QRect label(tile.x(), tile.bottom() + 1 - line, tile.width(), line);
        painter.fillRect(label, QColor(0, 0, 0, 150));
        painter.setPen(Qt::white);
        const QString sound = index == group_.sound ? QStringLiteral("  ♪") : QString();
        painter.save();
        painter.setClipRect(label);
        painter.drawText(label.adjusted(4, 0, 0, 0), Qt::AlignVCenter | Qt::AlignLeft,
                         QStringLiteral("%1  %2%3").arg(index + 1).arg(MediaAddress::displayName(group_.angles[static_cast<std::size_t>(index)].path), sound));
        painter.restore();
        if (index == active_) {
            painter.setPen(QPen(QColor(240, 170, 60), 3));
            painter.drawRect(tile.adjusted(1, 1, -2, -2));
        }
    }
}

void MulticamPanel::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) {
        return;
    }
    for (int index = 0; index < static_cast<int>(angles_.size()); ++index) {
        if (tileOf(index).contains(event->position().toPoint())) {
            host_.switchTo(index, event->modifiers().testFlag(Qt::AltModifier));
            return;
        }
    }
}

void MulticamPanel::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    for (Angle& angle : angles_) {
        angle.picture = {};
    }
    request();
}

void MulticamPanel::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    request();
}

void MulticamPanel::hideEvent(QHideEvent* event) {
    QWidget::hideEvent(event);
    retire();
}
