// Crash reports: the test starts itself as a program that crashes on purpose
// and reads what is left behind. In the end what a noted message costs.

#include "../Support/TestCheck.h"
#include "backend/Diagnostics/CrashReporter.h"
#include "backend/Diagnostics/CrashSymbols.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>

#include <csignal>
#include <cstdlib>
#include <stdexcept>
#include <thread>

using fxtest::check;
using fxtest::require;

namespace {

QString text(const char* value) { return QString::fromUtf8(value); }

#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
int recurse(int depth) {
    volatile char room[4096];
    room[0] = static_cast<char>(depth);
    return recurse(depth + 1) + room[0];
}

#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
void writeNowhere() {
    volatile int* nowhere = reinterpret_cast<volatile int*>(std::uintptr_t{16});
    *nowhere = 1;
}

[[noreturn]] void crashAs(const QString& kind) {
    qWarning("the last words of %s", qPrintable(kind));
    if (kind == text("write")) {
        writeNowhere();
    } else if (kind == text("thread")) {
        std::thread(writeNowhere).join();
    } else if (kind == text("throw")) {
        throw std::runtime_error("nobody catches this");
    } else if (kind == text("fatal")) {
        qFatal("this cannot go on");
    } else if (kind == text("abort")) {
        std::abort();
    } else if (kind == text("overflow")) {
        std::exit(recurse(0) == 0 ? 3 : 4);
    } else if (kind == text("race")) {
        std::thread other(writeNowhere);
        writeNowhere();
        other.join();
    }
    std::exit(0);
}

QString contentOf(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

void crashes() {
    const struct {
        const char* kind;
        const char* cause;
    } cases[] = {{"write", "access violation"}, {"thread", "access violation"},
                 {"throw", "nobody catches this"}, {"fatal", "abort"}, {"abort", "abort"},
                 {"overflow", "overflow"},         {"race", "access violation"}};
    for (const auto& each : cases) {
        QTemporaryDir directory;
        QProcess process;
        QElapsedTimer clock;
        clock.start();
        process.start(QCoreApplication::applicationFilePath(), {text("--crash"), text(each.kind), directory.path()});
        require(process.waitForFinished(60000), text("%1: the crashed program hangs.").arg(text(each.kind)));
        const qint64 ms = clock.elapsed();
        check(process.exitStatus() == QProcess::CrashExit || process.exitCode() != 0, text("%1 ends like a success.").arg(text(each.kind)));
        const std::vector<CrashReporter::Report> reports = CrashReporter::reports(directory.path());
        require(reports.size() == 1, text("%1: %2 reports instead of one.").arg(text(each.kind)).arg(reports.size()));
        const QString content = contentOf(reports[0].path);
#ifdef Q_OS_WIN
        check(reports[0].cause.contains(text(each.cause)), text("%1: the cause is \"%2\".").arg(text(each.kind), reports[0].cause));
        const qint64 dump = QFileInfo(reports[0].path.left(reports[0].path.size() - 4) + text(".dmp")).size();
        check(dump > 1000, text("%1: no minidump.").arg(text(each.kind)));
        check(content.count(text("crash_reporter_tests")) >= 1, text("%1: the stack does not lead to the program:\n%2").arg(text(each.kind), content));
        if (text(each.kind) == text("write")) {
            clock.restart();
            const QString named = CrashSymbols::named(content);
            std::printf("names of a report: %lld ms\n", static_cast<long long>(clock.elapsed()));
            check(named.contains(text("writeNowhere")) && named.contains(QRegularExpression(text("crash_reporter_tests\\.cpp:\\d+\\)"))),
                  text("No names in:\n%1").arg(named));
            QString other = content;
            other.replace(QRegularExpression(text("\\[[0-9a-f]{8}\\]")), text("[00000001]"));
            check(CrashSymbols::named(other) == other, text("The symbols of another build were used."));
        }
#else
        const qint64 dump = 0;
        check(!reports[0].cause.isEmpty(), text("%1: no cause.").arg(text(each.kind)));
#endif
        check(content.contains(text("Yosu VFX 9.8.7")) && content.contains(text("last words of ") + text(each.kind)),
              text("%1: version or messages are missing:\n%2").arg(text(each.kind), content));
        std::printf("%-9s ended after %lld ms, report %lld bytes, dump %lld KB\n", each.kind, static_cast<long long>(ms),
                    static_cast<long long>(content.size()), static_cast<long long>(dump / 1024));
    }
}

void keepsTheNewest() {
    QTemporaryDir directory;
    for (int index = 0; index < 14; ++index) {
        for (const char* ending : {"txt", "dmp"}) {
            QFile file(directory.filePath(text("crash-202601%1-000000-1.%2").arg(index + 1, 2, 10, QLatin1Char('0')).arg(text(ending))));
            require(file.open(QIODevice::WriteOnly), file.fileName());
            file.write("Yosu VFX\nSystem: x\nCause: number " + QByteArray::number(index) + "\n");
        }
    }
    QFile other(directory.filePath(text("notes.txt")));
    require(other.open(QIODevice::WriteOnly), other.fileName());
    other.close();
    QProcess process;
    process.start(QCoreApplication::applicationFilePath(), {text("--crash"), text("none"), directory.path()});
    require(process.waitForFinished(60000) && process.exitCode() == 0, text("A clean end is not clean."));
    const std::vector<CrashReporter::Report> reports = CrashReporter::reports(directory.path());
    check(reports.size() == CrashReporter::KeptReports && reports[0].cause == text("number 13") && reports.back().cause == text("number 4"),
          text("Not the newest ten are kept."));
    check(QDir(directory.path()).entryList(QDir::Files).size() == 2 * CrashReporter::KeptReports + 1, text("Dumps stay behind, or other files are gone."));
}

void costOfANote() {
    constexpr int Count = 1000000;
    QElapsedTimer clock;
    clock.start();
    for (int index = 0; index < Count; ++index) {
        CrashReporter::note("a message of ordinary length, as Qt writes them now and then");
    }
    const double ns = static_cast<double>(clock.nsecsElapsed()) / Count;
    std::printf("a noted message: %.0f ns\n", ns);
    check(ns < 2000.0, text("Noting a message takes %1 ns.").arg(ns));
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication application(argc, argv);
    const QStringList arguments = application.arguments();
    if (arguments.size() == 4 && arguments[1] == text("--crash")) {
        require(CrashReporter::install(arguments[3], text("9.8.7")), text("The reporter cannot be installed."));
        crashAs(arguments[2]);
    }
    crashes();
    keepsTheNewest();
    costOfANote();
    return fxtest::finish("crash_reporter_tests");
}
