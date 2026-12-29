// Windows: the crashed thread wakes a thread that has waited since the start
// and writes the report from outside.

#include <QString>

#include "CrashInternals.h"

#include <windows.h>
#include <dbghelp.h>

#include <csignal>
#include <cstdlib>
#include <cwchar>
#include <exception>

namespace {

constexpr DWORD WriterWaitMs = 20000;
constexpr DWORD CppException = 0xE0465831;  // uncaught, or std::terminate
constexpr DWORD AbortException = 0xE0465832; // abort(), also of qFatal
constexpr ULONG OverflowReserve = 32 * 1024; // left on the stack for the handler

struct Handler {
    HANDLE wake = nullptr;
    HANDLE done = nullptr;
    DWORD writerThread = 0;
    wchar_t directory[MAX_PATH * 2] = {};
    std::atomic_flag taken = ATOMIC_FLAG_INIT;
    // About the crash; set before `wake`.
    EXCEPTION_POINTERS* exception = nullptr;
    DWORD thread = 0;
    ULONG_PTR stackLow = 0;
    ULONG_PTR stackHigh = 0;
} handler;

template <std::size_t Size>
void write(HANDLE file, const crash::TextBuffer<Size>& text) {
    DWORD written = 0;
    WriteFile(file, text.data.data(), static_cast<DWORD>(text.length), &written, nullptr);
}

const char* nameOf(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "access violation";
    case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "division by zero";
    case EXCEPTION_IN_PAGE_ERROR: return "a file or page could not be read";
    case EXCEPTION_BREAKPOINT: return "breakpoint";
    case CppException: return "uncaught C++ exception";
    case AbortException: return "abort";
    default: return "exception";
    }
}

void writeFrame(HANDLE file, int index, DWORD64 address) {
    crash::TextBuffer<MAX_PATH + 80> line;
    line.text("  ").number(static_cast<std::uint64_t>(index), 10, 2).text("  ");
    PVOID base = nullptr;
    RtlPcToFileHeader(reinterpret_cast<PVOID>(address), &base);
    char path[MAX_PATH] = {};
    if (base && GetModuleFileNameA(static_cast<HMODULE>(base), path, MAX_PATH - 1) > 0) {
        const char* name = std::strrchr(path, '\\');
        // The time it was linked says which build it is (CrashSymbols).
        const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS*>(static_cast<const char*>(base) + static_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        line.text(name ? name + 1 : path).text(" + ").hex(address - reinterpret_cast<DWORD64>(base))
            .text(" [").number(headers->FileHeader.TimeDateStamp, 16, 8).text("]");
    } else {
        line.hex(address);
    }
    write(file, line.text("\n"));
}

void writeStack(HANDLE file) {
#if defined(__x86_64__) || defined(_M_X64)
    CONTEXT context = *handler.exception->ContextRecord;
    for (int index = 0; index < crash::MaximumFrames && context.Rip != 0; ++index) {
        writeFrame(file, index, context.Rip);
        if (context.Rsp < handler.stackLow || context.Rsp + sizeof(DWORD64) > handler.stackHigh) {
            break; // a broken stack is not followed out of its memory
        }
        DWORD64 image = 0;
        if (PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(context.Rip, &image, nullptr)) {
            PVOID data = nullptr;
            DWORD64 establisher = 0;
            const DWORD64 before = context.Rsp;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context.Rip, function, &context, &data, &establisher, nullptr);
            if (context.Rsp <= before) {
                break;
            }
        } else { // a leaf: the return address lies on top
            context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
            context.Rsp += sizeof(DWORD64);
        }
    }
#else
    writeFrame(file, 0, reinterpret_cast<DWORD64>(handler.exception->ExceptionRecord->ExceptionAddress));
#endif
}

void writeReport() {
    SYSTEMTIME now;
    GetSystemTime(&now);
    wchar_t name[std::size(handler.directory) + 64];
    const auto openAs = [&](const wchar_t* ending) {
        std::swprintf(name, std::size(name), L"%ls\\crash-%04u%02u%02u-%02u%02u%02u-%lu%ls", handler.directory, now.wYear, now.wMonth,
                      now.wDay, now.wHour, now.wMinute, now.wSecond, static_cast<unsigned long>(GetCurrentProcessId()), ending);
        return CreateFileW(name, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    };
    const HANDLE file = openAs(L".txt");
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    crash::Shared& shared = crash::shared();
    write(file, shared.header);
    const EXCEPTION_RECORD& record = *handler.exception->ExceptionRecord;
    crash::TextBuffer<1024> about;
    about.text("Cause: ").text(nameOf(record.ExceptionCode)).text(" (").hex(record.ExceptionCode).text(")");
    if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= 2) {
        const ULONG_PTR kind = record.ExceptionInformation[0];
        about.text(kind == 0 ? ", reading " : kind == 1 ? ", writing " : ", executing ").hex(record.ExceptionInformation[1]);
    }
    if (shared.exceptionText[0] != '\0') {
        about.text(": ").text(shared.exceptionText);
    }
    about.text("\nTime: ").number(now.wYear, 10, 4).text("-").number(now.wMonth, 10, 2).text("-").number(now.wDay, 10, 2)
        .text(" ").number(now.wHour, 10, 2).text(":").number(now.wMinute, 10, 2).text(":").number(now.wSecond, 10, 2)
        .text(" UTC\nThread: ").number(handler.thread).text("\n\nStack:\n");
    write(file, about);
    writeStack(file);

    crash::TextBuffer<32> title;
    write(file, title.text("\nLast messages:\n"));
    const std::uint32_t end = shared.notes.next.load(std::memory_order_relaxed);
    for (std::uint32_t index = end > crash::NotedLines ? end - crash::NotedLines : 0; index < end; ++index) {
        crash::TextBuffer<crash::NotedLength + 4> line;
        write(file, line.text("  ").text(shared.notes.lines[index % crash::NotedLines].data()).text("\n"));
    }
    FlushFileBuffers(file);
    CloseHandle(file);

    if (const HANDLE dump = openAs(L".dmp"); dump != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION information{handler.thread, handler.exception, FALSE};
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), dump,
                          static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules),
                          &information, nullptr, nullptr);
        CloseHandle(dump);
    }
}

DWORD WINAPI waitForCrash(LPVOID) {
    WaitForSingleObject(handler.wake, INFINITE);
    writeReport();
    SetEvent(handler.done);
    return 0;
}

// Hands the crash over and ends the program. A second thread that crashes
// meanwhile only waits for the end.
[[noreturn]] void report(EXCEPTION_POINTERS* exception) {
    if (GetCurrentThreadId() != handler.writerThread) {
        if (handler.taken.test_and_set()) {
            Sleep(INFINITE);
        }
        handler.exception = exception;
        handler.thread = GetCurrentThreadId();
        GetCurrentThreadStackLimits(&handler.stackLow, &handler.stackHigh);
        SetEvent(handler.wake);
        WaitForSingleObject(handler.done, WriterWaitMs);
    }
    TerminateProcess(GetCurrentProcess(), exception->ExceptionRecord->ExceptionCode);
    std::abort(); // never reached
}

LONG WINAPI unhandled(EXCEPTION_POINTERS* exception) {
    report(exception);
}

[[noreturn]] void reportHere(DWORD code) {
    CONTEXT context{};
    RtlCaptureContext(&context);
    EXCEPTION_RECORD record{};
    record.ExceptionCode = code;
#if defined(__x86_64__) || defined(_M_X64)
    record.ExceptionAddress = reinterpret_cast<PVOID>(context.Rip);
#endif
    EXCEPTION_POINTERS pointers{&record, &context};
    report(&pointers);
}

[[noreturn]] void terminated() {
    if (const std::exception_ptr current = std::current_exception()) {
        try {
            std::rethrow_exception(current);
        } catch (const std::exception& error) {
            std::strncpy(crash::shared().exceptionText, error.what(), sizeof(crash::Shared::exceptionText) - 1);
        } catch (...) {
        }
    }
    reportHere(CppException);
}

void aborted(int) {
    reportHere(AbortException);
}

} // namespace

void crash::reportAbort() {
    reportHere(AbortException);
}

bool crash::installHandlers(const QString& directory) {
    if (directory.size() >= static_cast<qsizetype>(std::size(handler.directory))) {
        return false;
    }
    directory.toWCharArray(handler.directory);
    handler.wake = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    handler.done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const HANDLE writer = handler.wake && handler.done
        ? CreateThread(nullptr, 256 * 1024, waitForCrash, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, &handler.writerThread)
        : nullptr;
    if (!writer) {
        return false;
    }
    CloseHandle(writer);
    ULONG reserve = OverflowReserve;
    SetThreadStackGuarantee(&reserve);
    SetUnhandledExceptionFilter(unhandled);
    std::set_terminate(terminated);
    std::signal(SIGABRT, aborted);
    return true;
}
