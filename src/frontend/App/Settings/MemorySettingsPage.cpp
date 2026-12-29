#include "MemorySettingsPage.h"

#include <QCheckBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

MemorySettingsPage::MemorySettingsPage(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("memorySettingsPage"));
    auto* layout = new QVBoxLayout(this);

    auto* memory = new QGroupBox(tr("Memory"), this);
    auto* memoryForm = new QFormLayout(memory);
    hostPercent_ = new QSpinBox(memory);
    hostPercent_->setObjectName(QStringLiteral("memoryHostPercent"));
    hostPercent_->setRange(10, 90);
    hostPercent_->setSuffix(tr(" % of the free RAM"));
    memoryForm->addRow(tr("Frame caches"), hostPercent_);
    layout->addWidget(memory);

    auto* scratch = new QGroupBox(tr("Scratch drive"), this);
    auto* scratchForm = new QFormLayout(scratch);
    spill_ = new QCheckBox(tr("Move cached frames that are not in use to the drive"), scratch);
    spill_->setObjectName(QStringLiteral("memorySpill"));
    auto* folder = new QWidget(scratch);
    auto* folderLayout = new QHBoxLayout(folder);
    folderLayout->setContentsMargins(0, 0, 0, 0);
    directory_ = new QLineEdit(folder);
    directory_->setObjectName(QStringLiteral("memoryScratchDirectory"));
    directory_->setPlaceholderText(QDir::toNativeSeparators(QDir::tempPath()));
    auto* browse = new QPushButton(tr("Browse..."), folder);
    folderLayout->addWidget(directory_, 1);
    folderLayout->addWidget(browse);
    gigabytes_ = new QSpinBox(scratch);
    gigabytes_->setObjectName(QStringLiteral("memoryScratchLimit"));
    gigabytes_->setRange(1, 4096);
    gigabytes_->setSuffix(tr(" GB"));
    scratchForm->addRow(spill_);
    scratchForm->addRow(tr("Folder"), folder);
    scratchForm->addRow(tr("At most"), gigabytes_);
    auto* note = new QLabel(tr("A fast NVMe drive works best. The file disappears when the program ends. "
                               "Changes to the scratch drive apply at the next start. Baked simulations are kept in the "
                               "same folder (without one: in the application data) until they are deleted."), scratch);
    note->setWordWrap(true);
    scratchForm->addRow(note);
    layout->addWidget(scratch);

    auto* exports = new QGroupBox(tr("Export"), this);
    auto* exportForm = new QFormLayout(exports);
    exportGigabytes_ = new QSpinBox(exports);
    exportGigabytes_->setObjectName(QStringLiteral("memoryExportLimit"));
    exportGigabytes_->setRange(1, 256);
    exportGigabytes_->setSuffix(tr(" GB"));
    partMinutes_ = new QSpinBox(exports);
    partMinutes_->setObjectName(QStringLiteral("memoryPartMinutes"));
    partMinutes_->setRange(1, 60);
    partMinutes_->setSuffix(tr(" min"));
    exportForm->addRow(tr("Caches at most"), exportGigabytes_);
    exportForm->addRow(tr("Save a part every"), partMinutes_);
    auto* why = new QLabel(tr("A little leaves the RAM to the pictures and the encoder; simulations continue on the scratch drive. "
                              "An export in parts goes on after the last one if it stops, by itself or when you start it again."), exports);
    why->setWordWrap(true);
    exportForm->addRow(why);
    layout->addWidget(exports);

    auto* failures = new QGroupBox(tr("After a failure"), this);
    auto* failureForm = new QFormLayout(failures);
    mostTries_ = new QSpinBox(failures);
    mostTries_->setObjectName(QStringLiteral("memoryMostTries"));
    mostTries_->setRange(1, 99);
    mostTries_->setSuffix(tr(" times"));
    failureForm->addRow(tr("Try at most"), mostTries_);
    auto* tries = new QLabel(tr("For exports that stop and for the graphics driver when it crashes: Yosu goes on by itself with less at a time, "
                                "and shows a warning once this is reached."), failures);
    tries->setWordWrap(true);
    failureForm->addRow(tries);
    layout->addWidget(failures);
    layout->addStretch(1);

    connect(browse, &QPushButton::clicked, this, [this] { chooseDirectory(); });
    connect(spill_, &QCheckBox::toggled, gigabytes_, &QWidget::setEnabled);
    setSettings({});
}

void MemorySettingsPage::chooseDirectory() {
    const QString chosen = QFileDialog::getExistingDirectory(
        this, tr("Folder of the scratch file"),
        directory_->text().isEmpty() ? QDir::tempPath() : directory_->text());
    if (!chosen.isEmpty()) {
        directory_->setText(QDir::toNativeSeparators(chosen));
    }
}

void MemorySettingsPage::setSettings(const MemorySettings& settings) {
    hostPercent_->setValue(settings.hostPercent);
    spill_->setChecked(settings.spill);
    directory_->setText(QDir::toNativeSeparators(settings.scratchDirectory));
    gigabytes_->setValue(settings.scratchGigabytes);
    exportGigabytes_->setValue(settings.exportGigabytes);
    partMinutes_->setValue(settings.partMinutes);
    mostTries_->setValue(settings.mostTries);
}

MemorySettings MemorySettingsPage::settings() const {
    MemorySettings result;
    result.hostPercent = hostPercent_->value();
    result.spill = spill_->isChecked();
    result.scratchDirectory = QDir::fromNativeSeparators(directory_->text().trimmed());
    result.scratchGigabytes = gigabytes_->value();
    result.exportGigabytes = exportGigabytes_->value();
    result.partMinutes = partMinutes_->value();
    result.mostTries = mostTries_->value();
    return result;
}
