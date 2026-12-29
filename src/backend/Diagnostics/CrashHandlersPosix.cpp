// macOS and Linux: signals, on a stack of their own. Only functions that are
// safe within a signal handler, and backtrace(), which install() has called
// once so that it needs no loading any more.

#include <QFile>
#include <QString>

#include "CrashInternals.h"

#include <execinfo.h>
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

#include <csignal>
#include <cstdlib>
#include <ctime>
#include <exception>

namespace {

constexpr std::array<int, 5> Signals{SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
constexpr std::size_t HandlerStackBytes = 128 * 1024;

char directoryPath[1024] = {};
alignas(16) char handlerStack[HandlerStackBytes];
std::atomic_flag taken = ATOMIC_FLAG_INIT;

const char* nameOf(int signal) {
    switch (signal) {
    case SIGSEGV: return "access violation";
    case SIGBUS: return "bus error";
    case SIGILL: return "illegal instruction";
    case SIGFPE: return "arithmetic error";
    case SIGABRT: return "abort";
    default: return "signal";
    }
}

template <std::size_t Size>
void write(int file, const crash::TextBuffer<Size>& text) {
    [[maybe_unused]] const auto written = ::write(file, text.data.data(), text.length);
}

void handle(int signal, siginfo_t* information, void*) {
    if (taken.test_and_set()) {
        for (;;) {
            pause(); // another thread writes the report and ends the program
        }
    }
    const std::time_t now = std::time(nullptr);
    std::tm time{};
    gmtime_r(&now, &time);
    const auto date = [&](auto& text, const char* dash, const char* between, const char* colon) {
        text.number(static_cast<std::uint64_t>(time.tm_year + 1900), 10, 4).text(dash).number(static_cast<std::uint64_t>(time.tm_mon + 1), 10, 2)
            .text(dash).number(static_cast<std::uint64_t>(time.tm_mday), 10, 2).text(between).number(static_cast<std::uint64_t>(time.tm_hour), 10, 2)
            .text(colon).number(static_cast<std::uint64_t>(time.tm_min), 10, 2).text(colon).number(static_cast<std::uint64_t>(time.tm_sec), 10, 2);
    };
    crash::TextBuffer<1200> path;
    path.text(directoryPath).text("/crash-");
    date(path, "", "-", "");
    path.text("-").number(static_cast<std::uint64_t>(getpid())).text(".txt");
    if (const int file = open(path.data.data(), O_WRONLY | O_CREAT | O_TRUNC, 0600); file >= 0) {
        crash::Shared& shared = crash::shared();
        write(file, shared.header);
        crash::TextBuffer<1024> about;
        about.text("Cause: ").text(shared.exceptionText[0] != '\0' ? "uncaught C++ exception" : nameOf(signal)).text(" (").number(
            static_cast<std::uint64_t>(signal)).text(")");
        if (signal == SIGSEGV || signal == SIGBUS) {
            about.text(" at ").hex(reinterpret_cast<std::uintptr_t>(information->si_addr));
        }
        if (shared.exceptionText[0] != '\0') {
            about.text(": ").text(shared.exceptionText);
        }
        about.text("\nTime: ");
        date(about, "-", " ", ":");
        write(file, about.text(" UTC\n\nStack:\n"));
        void* frames[crash::MaximumFrames];
        backtrace_symbols_fd(frames, backtrace(frames, crash::MaximumFrames), file);
        crash::TextBuffer<32> title;
        write(file, title.text("\nLast messages:\n"));
        const std::uint32_t end = shared.notes.next.load(std::memory_order_relaxed);
        for (std::uint32_t index = end > crash::NotedLines ? end - crash::NotedLines : 0; index < end; ++index) {
            crash::TextBuffer<crash::NotedLength + 4> line;
            write(file, line.text("  ").text(shared.notes.lines[index % crash::NotedLines].data()).text("\n"));
        }
        close(file);
    }
    // The system goes on with its own report.
    std::signal(signal, SIG_DFL);
    raise(signal);
}

[[noreturn]] void terminated() {
    if (const std::exception_ptr current = std::current_exception()) {
        std::strncpy(crash::shared().exceptionText, "unknown", sizeof(crash::Shared::exceptionText) - 1);
        try {
            std::rethrow_exception(current);
        } catch (const std::exception& error) {
            std::strncpy(crash::shared().exceptionText, error.what(), sizeof(crash::Shared::exceptionText) - 1);
        } catch (...) {
        }
    }
    std::abort();
}

} // namespace

void crash::reportAbort() {
    std::abort();
}

bool crash::installHandlers(const QString& directory) {
    const QByteArray path = QFile::encodeName(directory);
    if (path.size() >= static_cast<qsizetype>(sizeof(directoryPath))) {
        return false;
    }
    std::memcpy(directoryPath, path.constData(), static_cast<std::size_t>(path.size()) + 1);
    void* warmUp[2];
    backtrace(warmUp, 2);
    stack_t stack{};
    stack.ss_sp = handlerStack;
    stack.ss_size = HandlerStackBytes;
    sigaltstack(&stack, nullptr); // of this thread, the one deep recursion happens on
    struct sigaction action {};
    action.sa_sigaction = handle;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    for (const int signal : Signals) {
        if (sigaction(signal, &action, nullptr) != 0) {
            return false;
        }
    }
    std::set_terminate(terminated);
    return true;
}
