#include "ShortcutManager.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QSaveFile>
#include <QShortcut>
#include <QStandardPaths>
#include <QWidget>
#include <QDebug>

class ShortcutManager::KeyFilter final : public QObject {
public:
    explicit KeyFilter(const ShortcutManager& manager) : manager_(manager) { qApp->installEventFilter(this); }

    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() != QEvent::ShortcutOverride) {
            return QObject::eventFilter(watched, event);
        }
        const QKeySequence keys(static_cast<QKeyEvent*>(event)->keyCombination());
        for (const RegisteredBinding& binding : manager_.bindings_) {
            if (binding.available && binding.details.sequence == keys && !binding.available()) {
                event->accept(); // no shortcut: an ordinary key press follows
                return true;
            }
        }
        return false;
    }

private:
    const ShortcutManager& manager_;
};

ShortcutManager::~ShortcutManager() = default;

ShortcutManager::ShortcutManager(QWidget* window, const QString& configPath)
    : filter_(std::make_unique<KeyFilter>(*this)), window_(window) {
    userConfigPath_ = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) +
                      QStringLiteral("/shortcuts.json");
    loadConfiguration(configPath);
}

void ShortcutManager::bind(const QString& actionId, const QString& label,
                           const QKeySequence& defaultSequence,
                           std::function<void()> callback, std::function<bool()> available) {
    QKeySequence sequence = configuredSequences_.value(actionId, defaultSequence);
    if (!configuredSequences_.contains(actionId) && isTaken(sequence, actionId)) {
        // A new action's default never takes a key the user (or an earlier
        // action) already owns: it starts unassigned and can be set in the
        // settings.
        qInfo().noquote() << "Shortcut" << actionId << "left unassigned, its default"
                          << defaultSequence.toString(QKeySequence::PortableText)
                          << "is in use";
        sequence = QKeySequence();
    }
    bindings_.append({{actionId, label, defaultSequence, sequence}, std::move(callback), std::move(available)});
    rebuildShortcuts();
}

bool ShortcutManager::isTaken(const QKeySequence& sequence, const QString& actionId) const {
    if (sequence.isEmpty()) {
        return false;
    }
    for (const RegisteredBinding& binding : bindings_) {
        if (binding.details.id != actionId && binding.details.sequence == sequence) {
            return true;
        }
    }
    for (auto entry = configuredSequences_.constBegin(); entry != configuredSequences_.constEnd();
         ++entry) {
        if (entry.key() != actionId && entry.value() == sequence) {
            return true;
        }
    }
    return false;
}

QList<ShortcutBinding> ShortcutManager::bindings() const {
    QList<ShortcutBinding> result;
    result.reserve(bindings_.size());
    for (const RegisteredBinding& binding : bindings_) {
        result.append(binding.details);
    }
    return result;
}

bool ShortcutManager::setSequences(const QHash<QString, QKeySequence>& sequences,
                                   QString* errorMessage) {
    QList<QKeySequence> usedSequences;
    QList<QString> sequenceOwners;
    for (const RegisteredBinding& binding : bindings_) {
        const QKeySequence sequence = sequences.value(binding.details.id,
                                                       binding.details.sequence);
        if (sequence.isEmpty()) {
            continue;
        }
        const int duplicateIndex = usedSequences.indexOf(sequence);
        if (duplicateIndex >= 0) {
            if (errorMessage) {
                *errorMessage = QObject::tr("The shortcut \"%1\" is assigned to both \"%2\" and \"%3\".")
                                    .arg(sequence.toString(QKeySequence::PortableText),
                                         sequenceOwners.at(duplicateIndex),
                                         binding.details.label);
            }
            return false;
        }
        usedSequences.append(sequence);
        sequenceOwners.append(binding.details.label);
    }

    if (!saveConfiguration(sequences, errorMessage)) {
        return false;
    }
    for (RegisteredBinding& binding : bindings_) {
        binding.details.sequence = sequences.value(binding.details.id,
                                                    binding.details.sequence);
    }
    rebuildShortcuts();
    return true;
}

void ShortcutManager::loadConfiguration(const QString& configPath) {
    QString sourcePath = userConfigPath_;
    if (!QFileInfo::exists(sourcePath)) {
        sourcePath = configPath;
    }

    QFile file(sourcePath);
    if (!file.open(QIODevice::ReadOnly)) {
        qWarning().noquote() << "Could not read keyboard shortcut file:"
                             << sourcePath << file.errorString();
        return;
    }

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        qWarning().noquote() << "Invalid keyboard shortcut file:"
                             << sourcePath << parseError.errorString();
        return;
    }

    // Ids of actions that were renamed: their keys would count as taken.
    static const QHash<QString, QString> renamed{
        {QStringLiteral("graphUndo"), QStringLiteral("undo")},
        {QStringLiteral("graphRedo"), QStringLiteral("redoAlternative")}};
    const QJsonObject shortcuts = document.object();
    for (auto entry = shortcuts.constBegin(); entry != shortcuts.constEnd(); ++entry) {
        if (!entry.value().isString()) {
            qWarning().noquote() << "Shortcut must be a key sequence string:" << entry.key();
            continue;
        }

        const QString id = renamed.value(entry.key(), entry.key());
        const QString keyText = entry.value().toString().trimmed();
        if (keyText.isEmpty()) {
            configuredSequences_.insert(id, QKeySequence());
            continue;
        }

        const QKeySequence sequence =
            QKeySequence::fromString(keyText, QKeySequence::PortableText);
        if (sequence.isEmpty()) {
            qWarning().noquote() << "Invalid keyboard shortcut for" << entry.key()
                                 << ':' << keyText;
            continue;
        }
        configuredSequences_.insert(id, sequence);
    }
}

void ShortcutManager::addWindow(QWidget* window) {
    if (window && window != window_ && !extraWindows_.contains(window)) {
        extraWindows_.append(window);
        rebuildShortcuts();
    }
}

void ShortcutManager::rebuildShortcuts() {
    for (QShortcut* shortcut : shortcuts_) {
        delete shortcut;
    }
    shortcuts_.clear();
    QList<QKeySequence> registeredSequences;
    for (const RegisteredBinding& binding : bindings_) {
        const QKeySequence& sequence = binding.details.sequence;
        if (sequence.isEmpty()) {
            continue;
        }
        if (registeredSequences.contains(sequence)) {
            qWarning().noquote() << "Ignoring duplicate shortcut for"
                                 << binding.details.id << ':'
                                 << sequence.toString(QKeySequence::PortableText);
            continue;
        }

        QList<QWidget*> windows{window_};
        windows.append(extraWindows_);
        for (QWidget* target : std::as_const(windows)) {
            auto* shortcut = new QShortcut(sequence, target);
            shortcut->setContext(Qt::WindowShortcut);
            QObject::connect(shortcut, &QShortcut::activated, target,
                             [callback = binding.callback] { callback(); });
            shortcuts_.append(shortcut);
        }
        registeredSequences.append(sequence);
    }
}

bool ShortcutManager::saveConfiguration(
    const QHash<QString, QKeySequence>& sequences, QString* errorMessage) const {
    const QFileInfo targetInfo(userConfigPath_);
    if (!QDir().mkpath(targetInfo.absolutePath())) {
        if (errorMessage) {
            *errorMessage = QObject::tr("Could not create the user configuration directory.");
        }
        return false;
    }

    QJsonObject shortcuts;
    for (const RegisteredBinding& binding : bindings_) {
        const QKeySequence sequence = sequences.value(binding.details.id,
                                                       binding.details.sequence);
        shortcuts.insert(binding.details.id,
                         sequence.toString(QKeySequence::PortableText));
    }

    QSaveFile file(userConfigPath_);
    if (!file.open(QIODevice::WriteOnly)) {
        if (errorMessage) {
            *errorMessage = file.errorString();
        }
        return false;
    }
    const QByteArray json = QJsonDocument(shortcuts).toJson(QJsonDocument::Indented);
    if (file.write(json) != json.size() || !file.commit()) {
        if (errorMessage) {
            *errorMessage = file.errorString();
        }
        return false;
    }
    return true;
}
