#pragma once

#include <QString>

// Turns the addresses of a crash report into names. Done when the report is
// read and not when the program crashes: symbols need memory and files, and
// whoever reads it has time.
namespace CrashSymbols {

// The report with "function (file:line)" behind each frame whose module has
// symbols and is still the one that crashed; the rest stays as it was. Reads
// the program database beside the program, tens of MB: for a worker thread.
QString named(const QString& report);

} // namespace CrashSymbols
