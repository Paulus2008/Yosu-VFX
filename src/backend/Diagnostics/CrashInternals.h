#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>

// What both platforms of the crash reporter share. Nothing here allocates or
// locks: it runs in a program that has already crashed.
namespace crash {

constexpr int NotedLines = 64;
constexpr int NotedLength = 240;
constexpr int MaximumFrames = 64;

// The last messages. Writers take a slot each; a line that is being written
// while the program crashes may come out torn, never unterminated.
struct NoteRing {
    std::array<std::array<char, NotedLength>, NotedLines> lines{};
    std::atomic<std::uint32_t> next{0};

    void add(const char* text) noexcept {
        auto& line = lines[next.fetch_add(1, std::memory_order_relaxed) % NotedLines];
        std::size_t length = 0;
        for (; length + 1 < line.size() && text[length] != '\0'; ++length) {
            line[length] = text[length] == '\n' ? ' ' : text[length];
        }
        line[length] = '\0';
    }
};

// Text of a fixed size: what does not fit is left out.
template <std::size_t Size>
struct TextBuffer {
    std::array<char, Size> data{};
    std::size_t length = 0;

    TextBuffer& text(const char* source) noexcept {
        while (*source != '\0' && length + 1 < Size) {
            data[length++] = *source++;
        }
        data[length] = '\0';
        return *this;
    }
    TextBuffer& number(std::uint64_t value, unsigned base = 10, int digits = 1) noexcept {
        std::array<char, 24> reversed{};
        int count = 0;
        do {
            reversed[static_cast<std::size_t>(count++)] = "0123456789abcdef"[value % base];
            value /= base;
        } while (value != 0 || count < digits);
        while (count > 0 && length + 1 < Size) {
            data[length++] = reversed[static_cast<std::size_t>(--count)];
        }
        data[length] = '\0';
        return *this;
    }
    TextBuffer& hex(std::uint64_t value) noexcept { return text("0x").number(value, 16); }
};

// Filled by install(), only read afterwards.
struct Shared {
    NoteRing notes;
    TextBuffer<512> header; // program, version, system
    char exceptionText[256] = {}; // what() of an uncaught C++ exception
};
Shared& shared() noexcept;

// Installs the handlers of the platform; `directory` in the encoding of files.
bool installHandlers(const QString& directory);
// Writes the report of a crash the program declares itself, and ends it.
[[noreturn]] void reportAbort();

} // namespace crash
