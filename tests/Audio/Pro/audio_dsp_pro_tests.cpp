// Recording, channel strips, direct routing, room, loudness and the sound
// library, from the single filter to the window. Every part counts the
// allocations of what runs on the audio thread: there must be none.

#include "Suites.h"

#include "Support/TestCheck.h"

#include <QApplication>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

std::atomic<long long> protests::allocations{0};

void* operator new(std::size_t size) {
    protests::allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* memory = std::malloc(size ? size : 1)) {
        return memory;
    }
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

// Without arguments everything; or parts: processing, mix, live, pages.
int main(int argc, char* argv[]) {
    std::setvbuf(stdout, nullptr, _IONBF, 0); // in order with the failures
    QApplication application(argc, argv);
    const auto wanted = [&](const char* part) {
        bool found = argc < 2;
        for (int index = 1; index < argc; ++index) {
            found = found || std::strcmp(argv[index], part) == 0;
        }
        return found;
    };
    if (wanted("processing")) {
        protests::testProcessing();
    }
    if (wanted("mix")) {
        protests::testMix();
    }
    if (wanted("live")) {
        protests::testLive();
    }
    if (wanted("pages")) {
        protests::testPages();
    }
    return fxtest::finish("audio_dsp_pro_tests");
}
