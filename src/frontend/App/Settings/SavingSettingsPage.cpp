#include "SavingSettingsPage.h"

#include "App/Project/AutosaveStore.h"

#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QSettings>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>

namespace {
const QString MinutesKey = QStringLiteral("saving/autosaveMinutes");
constexpr int MaximumMinutes = 60;
}

SavingSettingsPage::SavingSettingsPage(QWidget* parent) : QWidget(parent), minutes_(new QSpinBox) {
    setObjectName(QStringLiteral("savingSettingsPage"));
    auto* layout = new QVBoxLayout(this);
    auto* box = new QGroupBox(tr("Autosave"), this);
    auto* form = new QFormLayout(box);
    minutes_->setObjectName(QStringLiteral("autosaveMinutes"));
    minutes_->setRange(0, MaximumMinutes);
    minutes_->setSpecialValueText(tr("Off"));
    minutes_->setSuffix(tr(" min after an edit"));
    form->addRow(tr("Save a copy"), minutes_);
    auto* note = new QLabel(tr("Your own file changes only when you save. The copies are kept in the application data: the last %1 "
                               "of a project are under File, Restore Version. After a crash the last one is offered.")
                                .arg(AutosaveStore::KeptVersions),
                            box);
    note->setWordWrap(true);
    form->addRow(note);
    layout->addWidget(box);
    layout->addStretch(1);
    setMinutes(DefaultMinutes);
}

int SavingSettingsPage::loadMinutes(const QSettings& settings) {
    bool valid = false;
    const int minutes = settings.value(MinutesKey, DefaultMinutes).toInt(&valid);
    return valid ? std::clamp(minutes, 0, MaximumMinutes) : DefaultMinutes;
}

void SavingSettingsPage::saveMinutes(QSettings& settings, int minutes) { settings.setValue(MinutesKey, minutes); }

int SavingSettingsPage::minutes() const { return minutes_->value(); }

void SavingSettingsPage::setMinutes(int minutes) { minutes_->setValue(minutes); }
