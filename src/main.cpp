#include "App/MainWindow.h"
#include "App/Project/AutosaveStore.h"
#include "App/Project/ProjectDocument.h"
#include "App/Theme/AppTheme.h"
#include "backend/Diagnostics/CrashReporter.h"
#include "backend/OpenFx/OfxLibrary.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QFileOpenEvent>
#include <QIcon>

namespace {

void openPath(MainWindow& window, const QString& path) {
    if (ProjectDocument::isProjectPath(path)) {
        window.openProjectPath(path);
    } else {
        window.importMediaPaths({path});
    }
}

// macOS hands over a double-clicked file as an event, not as an argument.
class FileOpenFilter final : public QObject {
public:
    explicit FileOpenFilter(MainWindow& window) : window_(window) {}

    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() != QEvent::FileOpen) {
            return QObject::eventFilter(watched, event);
        }
        openPath(window_, static_cast<QFileOpenEvent*>(event)->file());
        return true;
    }

private:
    MainWindow& window_;
};

} // namespace

int main(int argc, char* argv[]) {
    // The names decide where the files of the program are, reports included.
    QCoreApplication::setApplicationName(QStringLiteral("Yosu VFX"));
    QCoreApplication::setOrganizationName(QStringLiteral("Yosu VFX"));
    QCoreApplication::setApplicationVersion(QStringLiteral(FX_VERSION));
    if (const std::optional<int> code = OfxLibrary::readIfAsked(argc, argv)) {
        return *code;
    }
    const QString crashReports = CrashReporter::defaultDirectory();
    CrashReporter::install(crashReports, QStringLiteral(FX_VERSION));
    QApplication application(argc, argv);
    application.setWindowIcon(QIcon(QStringLiteral(":/brand/YosuVFX.ico")));
    AppTheme::apply(application);

    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addPositionalArgument(QStringLiteral("file"), QObject::tr("Project or media file to open on startup."));
    parser.process(application);

    OfxLibrary::publishKnown();
    MainWindow window;
    FileOpenFilter fileOpen(window);
    application.installEventFilter(&fileOpen);
    window.startAutosave(AutosaveStore::defaultRoot());
    window.show();
    window.offerRecovery(crashReports);
    window.loadPlugins();
    if (!parser.positionalArguments().isEmpty()) {
        openPath(window, parser.positionalArguments().constFirst());
    } else {
        window.welcome();
    }
    return application.exec();
}
