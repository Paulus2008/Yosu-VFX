#include "ControlSurfaceDialog.h"

#include "App/Theme/UiMetrics.h"
#include "ControlSurfaces.h"
#include "backend/ControlSurface/MidiPort.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QTimer>
#include <QVBoxLayout>

ControlSurfaceDialog::ControlSurfaceDialog(ControlSurfaces& surfaces, QWidget* parent) : QDialog(parent), surfaces_(surfaces) {
    setObjectName(QStringLiteral("controlSurfaceDialog"));
    setWindowTitle(tr("Control Surfaces"));
    const auto ports = [this](const char* name, const QStringList& found, const QString& chosen) {
        auto* box = new QComboBox(this);
        box->setObjectName(QLatin1String(name));
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        box->setMinimumContentsLength(20);
        box->addItem(tr("None"), QString());
        for (const QString& port : found) {
            box->addItem(port, port);
        }
        if (!chosen.isEmpty() && !found.contains(chosen)) {
            box->addItem(tr("%1 (not connected)").arg(chosen), chosen);
        }
        box->setCurrentIndex(box->findData(chosen.isEmpty() ? QString() : chosen));
        return box;
    };
    input_ = ports("surfaceInput", MidiPort::inputs(), surfaces_.setup().midiInput);
    output_ = ports("surfaceOutput", MidiPort::outputs(), surfaces_.setup().midiOutput);
    output_->setToolTip(tr("For motor faders, lamps and displays"));
    tangent_ = new QCheckBox(tr("Tangent panels (Tangent Hub)"), this);
    tangent_->setObjectName(QStringLiteral("surfaceTangent"));
    tangent_->setToolTip(tr("Ripple, Wave and Element. The Tangent Hub has to be installed on this computer."));
    tangent_->setChecked(surfaces_.setup().tangent);
    state_ = new QLabel(this);
    state_->setObjectName(QStringLiteral("surfaceState"));
    state_->setWordWrap(true);
    state_->setMinimumWidth(UiMetrics::scaled(font(), 22.0));
    state_->setMinimumHeight(UiMetrics::scaled(font(), 3.0));
    auto* form = new QFormLayout;
    form->addRow(tr("Mackie Control input"), input_);
    form->addRow(tr("Mackie Control output"), output_);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    auto* column = new QVBoxLayout(this);
    column->addLayout(form);
    column->addWidget(tangent_);
    column->addWidget(state_, 1);
    column->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(input_, &QComboBox::activated, this, [this] { change(); });
    connect(output_, &QComboBox::activated, this, [this] { change(); });
    connect(tangent_, &QCheckBox::clicked, this, [this] { change(); });
    auto* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] { refresh(); });
    timer->start(500);
    refresh();
}

void ControlSurfaceDialog::change() {
    const ControlSurfaces::Setup setup{input_->currentData().toString(), output_->currentData().toString(), tangent_->isChecked()};
    setup.save();
    surfaces_.connectTo(setup);
    refresh();
}

void ControlSurfaceDialog::refresh() {
    const QStringList lines = surfaces_.status();
    state_->setText(lines.isEmpty() ? tr("Trackballs and knobs move the chosen stage of the Color page, faders the audio tracks.") : lines.join(QLatin1Char('\n')));
}
