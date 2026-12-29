#pragma once

#include <QDateTime>
#include <QString>

#include <vector>

// Writes a report when the program crashes: what happened, the call stack as
// module + offset (names: CrashSymbols) and the last messages of the log; on
// Windows also a minidump.
// Reports stay on this computer, nothing is sent anywhere.
//
// All memory and the writing thread exist before the crash, since neither the
// heap nor the stack of the crashed thread can be trusted afterwards.
namespace CrashReporter {

struct Report {
    QString path; // text; a minidump of the same name may lie beside it
    QDateTime time;
    QString cause;
};

constexpr int KeptReports = 10;

QString defaultDirectory();
// Once, before anything else can crash. Takes over the messages of Qt (they go
// on to the former handler). False if the directory cannot be written.
bool install(const QString& directory, const QString& version);
// A line for the "Last messages" of a report. From any thread, never waits.
void note(const char* line) noexcept;

// Newest first. Older ones than KeptReports are deleted by install().
std::vector<Report> reports(const QString& directory);
void remove(const Report& report);

} // namespace CrashReporter
