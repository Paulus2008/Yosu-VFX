#pragma once

#include <QHash>
#include <QKeySequence>
#include <QList>
#include <QString>

#include <functional>
#include <memory>

class QShortcut;
class QWidget;

struct ShortcutBinding {
    QString id;
    QString label;
    QKeySequence defaultSequence;
    QKeySequence sequence;
};

// Keyboard shortcuts of the main window. Defaults come from bind(); the
// shipped file (configPath) or, once saved, the user file
// (AppConfigLocation/shortcuts.json) override them per action id, so a
// user's keys survive restarts. A new action whose default key is already
// taken (by a user setting or an earlier action) starts unassigned instead
// of stealing it; setSequences refuses duplicates.
class ShortcutManager final {
public:
    explicit ShortcutManager(QWidget* window, const QString& configPath);
    ~ShortcutManager();

    // `available`: asked when the key is pressed; while false the key keeps
    // its normal meaning (Tab moves the focus where no node graph is shown).
    void bind(const QString& actionId, const QString& label,
              const QKeySequence& defaultSequence,
              std::function<void()> callback,
              std::function<bool()> available = {});
    QList<ShortcutBinding> bindings() const;
    // Another top-level window (a tool window such as Composition) whose
    // keys trigger the same bindings while it is active.
    void addWindow(QWidget* window);
    bool setSequences(const QHash<QString, QKeySequence>& sequences,
                      QString* errorMessage);

private:
    void loadConfiguration(const QString& configPath);
    bool isTaken(const QKeySequence& sequence, const QString& actionId) const;
    void rebuildShortcuts();
    bool saveConfiguration(const QHash<QString, QKeySequence>& sequences,
                           QString* errorMessage) const;

    struct RegisteredBinding {
        ShortcutBinding details;
        std::function<void()> callback;
        std::function<bool()> available;
    };
    // Sees every key before the shortcuts do (QEvent::ShortcutOverride).
    class KeyFilter;

    std::unique_ptr<KeyFilter> filter_;
    QWidget* window_ = nullptr;
    QList<QWidget*> extraWindows_;
    QHash<QString, QKeySequence> configuredSequences_;
    QString userConfigPath_;
    QList<RegisteredBinding> bindings_;
    QList<QShortcut*> shortcuts_;
};
