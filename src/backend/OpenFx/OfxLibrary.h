#pragma once

#include "OfxPlugin.h"

#include <QHash>
#include <QObject>
#include <QStringList>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QProcess;

// Finds the OpenFX plugins of this computer. Every library is read by a process of its
// own, which may crash or hang without harm; what it said is kept in a file until the
// library changes. So a start of the program loads no plugin at all. GUI thread.
class OfxLibrary final : public QObject {
public:
    struct Binary {
        QString file;
        qint64 size = 0;
        qint64 modified = 0; // milliseconds
        std::vector<OfxPluginInfo> plugins;
        QString error; // why there are none
    };

    explicit OfxLibrary(QObject* parent = nullptr);
    ~OfxLibrary() override;

    // Where plugins are: OFX_PLUGIN_PATH, then the folder all programs share.
    static QStringList folders();
    // What is known from the last time goes into the catalog. Before the first window.
    static void publishKnown();
    // In main(), first: the process that reads one library. Its exit code; nothing: this
    // is the program itself.
    static std::optional<int> readIfAsked(int argc, char* argv[]);

    // Looks for new, changed and vanished ones; `changed` when the catalog has others.
    // `again`: reads all of them, also those that failed.
    void scan(bool again = false);
    bool isScanning() const noexcept { return process_ != nullptr; }
    const std::vector<Binary>& binaries() const noexcept { return binaries_; }
    void setChangedHandler(std::function<void()> changed) { changed_ = std::move(changed); }
    void setProgressHandler(std::function<void()> progress) { progress_ = std::move(progress); }

private:
    static QString storePath();
    static std::vector<Binary> load();
    void save() const;
    void readNext();
    void finish(Binary read);

    std::vector<Binary> binaries_;
    std::vector<Binary> waiting_;
    std::unique_ptr<QProcess> process_;
    bool differs_ = false;
    std::function<void()> changed_;
    std::function<void()> progress_;
};
