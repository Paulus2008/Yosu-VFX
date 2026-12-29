#include "ShortcutSettingsPage.h"

#include "App/Theme/UiMetrics.h"

#include "App/Shortcuts/ShortcutManager.h"

#include <QHeaderView>
#include <QKeySequenceEdit>
#include <QTableWidget>
#include <QVBoxLayout>

ShortcutSettingsPage::ShortcutSettingsPage(ShortcutManager* shortcutManager,
                                           QWidget* parent)
    : QWidget(parent),
      shortcutManager_(shortcutManager),
      table_(new QTableWidget(this)) {
    setObjectName(QStringLiteral("shortcutSettingsPage"));
    table_->setObjectName(QStringLiteral("shortcutTable"));
    table_->setColumnCount(2);
    table_->setHorizontalHeaderLabels({tr("Feature"), tr("Shortcut")});
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    table_->verticalHeader()->setDefaultSectionSize(UiMetrics::scaled(font(), 2.13));
    table_->setAlternatingRowColors(true);
    table_->setShowGrid(false);
    table_->setSelectionMode(QAbstractItemView::NoSelection);

    const QList<ShortcutBinding> bindings = shortcutManager_
        ? shortcutManager_->bindings() : QList<ShortcutBinding>();
    table_->setRowCount(bindings.size());
    int row = 0;
    for (const ShortcutBinding& binding : bindings) {
        table_->setItem(row, 0, new QTableWidgetItem(binding.label));
        auto* editor = new QKeySequenceEdit(binding.sequence, table_);
        editor->setClearButtonEnabled(true);
        table_->setCellWidget(row, 1, editor);
        editors_.insert(binding.id, editor);
        ++row;
    }

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(table_);
}

void ShortcutSettingsPage::restoreDefaults() {
    if (!shortcutManager_) {
        return;
    }
    for (const ShortcutBinding& binding : shortcutManager_->bindings()) {
        if (QKeySequenceEdit* editor = editors_.value(binding.id, nullptr)) {
            editor->setKeySequence(binding.defaultSequence);
        }
    }
}

bool ShortcutSettingsPage::apply(QString* errorMessage) {
    if (!shortcutManager_) {
        return true;
    }
    QHash<QString, QKeySequence> sequences;
    for (auto editor = editors_.cbegin(); editor != editors_.cend(); ++editor) {
        sequences.insert(editor.key(), editor.value()->keySequence());
    }
    return shortcutManager_->setSequences(sequences, errorMessage);
}
