#pragma once

#include <QHash>
#include <QKeySequence>
#include <QWidget>

class QKeySequenceEdit;
class QTableWidget;
class ShortcutManager;

// Settings page listing every registered action with an editable shortcut.
class ShortcutSettingsPage final : public QWidget {
public:
    explicit ShortcutSettingsPage(ShortcutManager* shortcutManager,
                                  QWidget* parent = nullptr);

    void restoreDefaults();
    // Validates and stores the edited shortcuts. Duplicate bindings are
    // rejected; *errorMessage then explains which ones.
    bool apply(QString* errorMessage);

private:
    ShortcutManager* shortcutManager_ = nullptr;
    QTableWidget* table_ = nullptr;
    QHash<QString, QKeySequenceEdit*> editors_;
};
