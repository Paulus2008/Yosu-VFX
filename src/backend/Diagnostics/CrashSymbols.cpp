#include "CrashSymbols.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>

#ifdef Q_OS_WIN

#include <QHash>

#include <windows.h>
#include <dbghelp.h>

#include <mutex>
#include <optional>

namespace {

// DbgHelp works for one caller at a time. A handle of our own keeps this
// apart from what else in the program may use it.
class Symbols final {
public:
    Symbols() {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS);
        const std::wstring folder = QDir::toNativeSeparators(QCoreApplication::applicationDirPath()).toStdWString();
        ready_ = SymInitializeW(handle(), folder.c_str(), FALSE) != FALSE;
    }
    ~Symbols() {
        if (ready_) {
            SymCleanup(handle());
        }
    }
    Symbols(const Symbols&) = delete;
    Symbols& operator=(const Symbols&) = delete;

    QString nameAt(const QString& module, quint32 stamp, quint64 offset) {
        const DWORD64 base = ready_ ? load(module, stamp) : 0;
        if (base == 0) {
            return {};
        }
        alignas(SYMBOL_INFOW) char room[sizeof(SYMBOL_INFOW) + MAX_SYM_NAME * sizeof(wchar_t)] = {};
        auto* symbol = reinterpret_cast<SYMBOL_INFOW*>(room);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFOW);
        symbol->MaxNameLen = MAX_SYM_NAME;
        DWORD64 inside = 0;
        if (!SymFromAddrW(handle(), base + offset, &inside, symbol)) {
            return {};
        }
        QString name = QString::fromWCharArray(symbol->Name);
        IMAGEHLP_LINEW64 line{};
        line.SizeOfStruct = sizeof(line);
        DWORD column = 0;
        if (SymGetLineFromAddrW64(handle(), base + offset, &column, &line) && line.FileName) {
            name += QStringLiteral(" (%1:%2)").arg(QFileInfo(QDir::fromNativeSeparators(QString::fromWCharArray(line.FileName))).fileName()).arg(line.LineNumber);
        }
        return name;
    }

private:
    HANDLE handle() { return this; }

    // Where its image is in the symbols; 0: another build, or gone.
    DWORD64 load(const QString& module, quint32 stamp) {
        if (const auto known = bases_.constFind(module); known != bases_.cend()) {
            return *known;
        }
        const auto native = [](const QString& path) { return QDir::toNativeSeparators(path).toStdWString(); };
        QString path = QDir(QCoreApplication::applicationDirPath()).filePath(module);
        if (!QFileInfo::exists(path)) { // of the system, or of a driver
            wchar_t loaded[MAX_PATH] = {};
            const HMODULE handle = GetModuleHandleW(native(module).c_str());
            path = handle && GetModuleFileNameW(handle, loaded, MAX_PATH - 1) > 0 ? QString::fromWCharArray(loaded) : QString();
        }
        // Read as data: no code of it runs.
        DWORD64 base = 0;
        const HMODULE image = path.isEmpty() ? nullptr : LoadLibraryExW(native(path).c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
        if (image) {
            const auto* start = reinterpret_cast<const char*>(reinterpret_cast<ULONG_PTR>(image) & ~static_cast<ULONG_PTR>(3));
            const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS*>(start + reinterpret_cast<const IMAGE_DOS_HEADER*>(start)->e_lfanew);
            if (headers->FileHeader.TimeDateStamp == stamp) {
                nextBase_ += 0x100000000ULL;
                base = SymLoadModuleExW(handle(), nullptr, native(path).c_str(), nullptr, nextBase_, headers->OptionalHeader.SizeOfImage, nullptr, 0);
            }
            FreeLibrary(image);
        }
        bases_.insert(module, base);
        return base;
    }

    bool ready_ = false;
    DWORD64 nextBase_ = 0x10000000000ULL;
    QHash<QString, DWORD64> bases_;
};

} // namespace

QString CrashSymbols::named(const QString& report) {
    static std::mutex turn;
    const std::lock_guard lock(turn);
    static const QRegularExpression frame(QStringLiteral(R"(^  (\d+)  (.+) \+ 0x([0-9a-f]+) \[([0-9a-f]+)\]$)"));
    std::optional<Symbols> symbols; // read only if there is something to name
    QStringList lines = report.split(QLatin1Char('\n'));
    for (QString& line : lines) {
        const QRegularExpressionMatch match = frame.match(line);
        if (!match.hasMatch()) {
            continue;
        }
        if (!symbols) {
            symbols.emplace();
        }
        // All but the first are return addresses: the call lies before.
        const quint64 offset = match.captured(3).toULongLong(nullptr, 16) - (match.captured(1).toInt() > 0 ? 1 : 0);
        if (const QString name = symbols->nameAt(match.captured(2), match.captured(4).toUInt(nullptr, 16), offset); !name.isEmpty()) {
            line += QStringLiteral("  ") + name;
        }
    }
    return lines.join(QLatin1Char('\n'));
}

#else

#include <cxxabi.h>

#include <cstdlib>
#include <memory>

// The report has the names dladdr() knew; only their spelling is the linker's.
QString CrashSymbols::named(const QString& report) {
    static const QRegularExpression mangled(QStringLiteral("_{1,2}Z[A-Za-z0-9_$.]+"));
    QString text = report;
    for (QRegularExpressionMatch match = mangled.match(text); match.hasMatch();) {
        const QByteArray name = match.captured().toLatin1();
        int status = 0;
        const std::unique_ptr<char, decltype(&std::free)> plain(abi::__cxa_demangle(name.startsWith("__Z") ? name.constData() + 1 : name.constData(), nullptr, nullptr, &status), &std::free);
        const QString shown = status == 0 && plain ? QString::fromUtf8(plain.get()) : match.captured();
        text.replace(match.capturedStart(), match.capturedLength(), shown);
        match = mangled.match(text, match.capturedStart() + shown.size());
    }
    return text;
}

#endif
