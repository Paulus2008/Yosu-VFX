#include "CrashReporter.h"

#include "CrashInternals.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QSysInfo>

#include <cstdio>
#include <utility>

namespace {

constexpr char CauseKey[] = "Cause: ";

QtMessageHandler formerHandler = nullptr;

void noteMessage(QtMsgType type, const QMessageLogContext& context, const QString& message) {
    static constexpr const char* names[] = {"debug", "warning", "critical", "fatal", "info"};
    const auto index = static_cast<std::size_t>(type);
    crash::TextBuffer<crash::NotedLength> line;
    line.text(index < std::size(names) ? names[index] : "message").text(": ").text(message.toUtf8().constData());
    crash::shared().notes.add(line.data.data());
    if (formerHandler) {
        formerHandler(type, context, message);
    } else {
        std::fprintf(stderr, "%s\n", qPrintable(message));
    }
    if (type == QtFatalMsg) {
        crash::reportAbort(); // Qt would end the program past every handler
    }
}

QString dumpOf(const QString& path) {
    return path.left(path.size() - 4) + QStringLiteral(".dmp");
}

} // namespace

crash::Shared& crash::shared() noexcept {
    static Shared state;
    return state;
}

namespace CrashReporter {

QString defaultDirectory() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(QStringLiteral("crashes"));
}

void note(const char* line) noexcept {
    crash::shared().notes.add(line);
}

bool install(const QString& directory, const QString& version) {
    static bool installed = false;
    if (installed || !QDir().mkpath(directory) || !QFileInfo(directory).isWritable()) {
        return installed;
    }
    const std::vector<Report> present = reports(directory);
    for (std::size_t index = KeptReports; index < present.size(); ++index) {
        remove(present[index]);
    }
    crash::shared().header.text(QStringLiteral("Yosu VFX %1, crash report\nSystem: %2 (%3)\n")
                                    .arg(version, QSysInfo::prettyProductName(), QSysInfo::currentCpuArchitecture())
                                    .toUtf8()
                                    .constData());
    if (!crash::installHandlers(QDir::toNativeSeparators(QDir(directory).absolutePath()))) {
        return false;
    }
    formerHandler = qInstallMessageHandler(noteMessage);
    installed = true;
    return true;
}

std::vector<Report> reports(const QString& directory) {
    std::vector<Report> found;
    // The names hold the time, so the order of the names is the order in time.
    const QFileInfoList files = QDir(directory).entryInfoList({QStringLiteral("crash-*.txt")}, QDir::Files, QDir::Name | QDir::Reversed);
    found.reserve(static_cast<std::size_t>(files.size()));
    for (const QFileInfo& file : files) {
        Report report;
        report.path = file.absoluteFilePath();
        report.time = file.lastModified();
        if (QFile text(report.path); text.open(QIODevice::ReadOnly)) {
            for (int line = 0; line < 8 && report.cause.isEmpty(); ++line) {
                const QByteArray content = text.readLine(1024).trimmed();
                if (content.startsWith(CauseKey)) {
                    report.cause = QString::fromUtf8(content.mid(static_cast<qsizetype>(sizeof(CauseKey)) - 1));
                }
            }
        }
        found.push_back(std::move(report));
    }
    return found;
}

void remove(const Report& report) {
    QFile::remove(report.path);
    QFile::remove(dumpOf(report.path));
}

} // namespace CrashReporter
