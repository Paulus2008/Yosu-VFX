#include "MarkerDialog.h"

#include "App/Theme/UiMetrics.h"

#include "backend/Time/TimeText.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QObject>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>

#include <algorithm>
#include <array>

namespace {

// Stored in projects by index: only append.
constexpr std::array<TimelinePaint, 8> Paints{{
    {QT_TRANSLATE_NOOP("QObject", "Green"), 0xff6ed6a0},
    {QT_TRANSLATE_NOOP("QObject", "Blue"), 0xff4a9eff},
    {QT_TRANSLATE_NOOP("QObject", "Cyan"), 0xff45d3e0},
    {QT_TRANSLATE_NOOP("QObject", "Yellow"), 0xfff0d050},
    {QT_TRANSLATE_NOOP("QObject", "Orange"), 0xfff0a03c},
    {QT_TRANSLATE_NOOP("QObject", "Red"), 0xffeb5050},
    {QT_TRANSLATE_NOOP("QObject", "Pink"), 0xffee78b8},
    {QT_TRANSLATE_NOOP("QObject", "Purple"), 0xffa878ee},
}};

} // namespace

const std::array<TimelinePaint, 8>& timelinePaints() { return Paints; }

QIcon TimelinePaint::icon() const {
    QPixmap swatch(14, 14);
    swatch.fill(QColor::fromRgb(colour));
    return QIcon(swatch);
}

QColor markerColour(const ClipMarker& marker) {
    if (marker.colour > 0 && marker.colour <= static_cast<int>(Paints.size())) {
        return QColor::fromRgb(Paints[static_cast<std::size_t>(marker.colour - 1)].colour);
    }
    switch (marker.kind) {
    case ClipMarkerKind::Tracking: return QColor(240, 160, 60);
    case ClipMarkerKind::SceneCut: return QColor(235, 80, 80);
    case ClipMarkerKind::Note: break;
    }
    return QColor::fromRgb(Paints[0].colour);
}

MarkerEdit editMarkerDialog(QWidget* parent, ClipMarker& marker, const FrameRate& rate) {
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("markerDialog"));
    dialog.setWindowTitle(QObject::tr("Marker"));
    auto* form = new QFormLayout(&dialog);
    auto* note = new QPlainTextEdit(QString::fromStdString(marker.label), &dialog);
    note->setObjectName(QStringLiteral("markerNote"));
    note->setTabChangesFocus(true);
    note->setFixedHeight(UiMetrics::scaled(note->font(), 5.0));
    form->addRow(QObject::tr("Note"), note);
    auto* colour = new QComboBox(&dialog);
    colour->setObjectName(QStringLiteral("markerColour"));
    for (const TimelinePaint& paint : Paints) {
        colour->addItem(paint.icon(), QObject::tr(paint.name));
    }
    colour->setCurrentIndex(std::max(0, marker.colour - 1));
    form->addRow(QObject::tr("Color"), colour);
    auto* frames = new QSpinBox(&dialog);
    frames->setObjectName(QStringLiteral("markerFrames"));
    frames->setRange(1, 1 << 24);
    frames->setSuffix(QObject::tr(" frames"));
    frames->setValue(static_cast<int>(marker.frames));
    form->addRow(QObject::tr("Duration"), frames);
    auto* length = new QLabel(&dialog);
    const auto showLength = [length, &rate](int value) { length->setText(frameTimecode(value, rate)); };
    showLength(frames->value());
    QObject::connect(frames, &QSpinBox::valueChanged, length, showLength);
    form->addRow(QString(), length);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    QPushButton* remove = buttons->addButton(QObject::tr("Delete Marker"), QDialogButtonBox::DestructiveRole);
    remove->setObjectName(QStringLiteral("markerDelete"));
    remove->setAutoDefault(false);
    form->addRow(buttons);
    constexpr int RemoveCode = 2;
    QObject::connect(remove, &QPushButton::clicked, &dialog, [&dialog] { dialog.done(RemoveCode); });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    note->setFocus();

    const int result = dialog.exec();
    if (result == RemoveCode) {
        return MarkerEdit::Removed;
    }
    if (result != QDialog::Accepted) {
        return MarkerEdit::Cancelled;
    }
    marker.label = note->toPlainText().toStdString();
    marker.colour = colour->currentIndex() + 1;
    marker.frames = frames->value();
    return MarkerEdit::Changed;
}
