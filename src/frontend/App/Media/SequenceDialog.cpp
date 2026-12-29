#include "SequenceDialog.h"

#include "App/Theme/UiMetrics.h"

#include "backend/ImageIO/ImageSequence.h"
#include "backend/Time/TimeText.h"
#include "backend/Viewer/Decode/VideoProbe.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QObject>
#include <QRegularExpression>
#include <QSpinBox>

#include <algorithm>
#include <vector>

QString editSequenceDialog(QWidget* parent, const QString& address) {
    MediaAddress wanted = MediaAddress::parse(address);
    const ImageSequence files = ImageSequence::find(wanted.path);
    VideoMetadata metadata;
    VideoProbe::read(address, &metadata);

    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("sequenceDialog"));
    dialog.setWindowTitle(QObject::tr("Picture Sequence"));
    auto* form = new QFormLayout(&dialog);
    const auto fact = [&](const QString& name, const QString& value) {
        auto* label = new QLabel(value, &dialog);
        label->setWordWrap(true);
        label->setMinimumWidth(UiMetrics::scaled(label->font(), UiMetrics::PanelWidth));
        form->addRow(name, label);
    };
    fact(QObject::tr("Files"), files.isEmpty()
        ? QObject::tr("none found")
        : QObject::tr("%1 files, %2 to %3, %4 missing").arg(files.numbers().size()).arg(files.first()).arg(files.last()).arg(files.gaps()));
    if (metadata.layers.size() > 1) {
        QStringList names = metadata.layers;
        names.replaceInStrings(QRegularExpression(QStringLiteral("^$")), QStringLiteral("rgba"));
        fact(QObject::tr("Layers"), names.join(QStringLiteral(", ")));
    }

    auto* rate = new QComboBox(&dialog);
    rate->setObjectName(QStringLiteral("sequenceRate"));
    std::vector<FrameRate> rates = FrameRate::timelinePresets();
    const FrameRate current = wanted.rate.isValid() ? wanted.rate : metadata.frameRate;
    if (current.isValid() && std::find(rates.begin(), rates.end(), current) == rates.end()) {
        rates.push_back(current);
    }
    for (const FrameRate& entry : rates) {
        rate->addItem(frameRateLabel(entry));
        if (entry == current) {
            rate->setCurrentIndex(rate->count() - 1);
        }
    }
    form->addRow(QObject::tr("Frame rate"), rate);

    const auto number = [&](const char* name, int value) {
        auto* box = new QSpinBox(&dialog);
        box->setObjectName(QLatin1String(name));
        box->setRange(0, 999'999'999);
        box->setValue(value);
        return box;
    };
    QSpinBox* first = number("sequenceFirst", wanted.hasRange() ? wanted.first : files.first());
    QSpinBox* last = number("sequenceLast", wanted.hasRange() ? wanted.last : files.last());
    QObject::connect(first, &QSpinBox::valueChanged, last, &QSpinBox::setMinimum);
    last->setMinimum(first->value());
    form->addRow(QObject::tr("First frame"), first);
    form->addRow(QObject::tr("Last frame"), last);

    auto* missing = new QComboBox(&dialog);
    missing->setObjectName(QStringLiteral("sequenceMissing"));
    missing->addItems({QObject::tr("Hold the frame before"), QObject::tr("Black"), QObject::tr("Checkerboard"), QObject::tr("Error")});
    missing->setCurrentIndex(static_cast<int>(wanted.missing));
    form->addRow(QObject::tr("Missing frames"), missing);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted) {
        return {};
    }
    wanted.rate = rates[static_cast<std::size_t>(rate->currentIndex())];
    wanted.missing = static_cast<MediaAddress::Missing>(missing->currentIndex());
    // The range of the files is none: it grows with them.
    const bool whole = first->value() == files.first() && last->value() == files.last();
    wanted.first = whole ? 0 : first->value();
    wanted.last = whole ? -1 : last->value();
    return wanted.toString();
}
