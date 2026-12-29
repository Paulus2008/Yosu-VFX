#pragma once

// Minimal check helpers shared by the tests: check() records a failure and
// goes on, require() stops the test program. Each test's main() returns
// fxtest::finish("name").

#include <QString>

#include <cstdio>
#include <cstdlib>

namespace fxtest {

inline int& failureCount() {
    static int failures = 0;
    return failures;
}

inline bool check(bool condition, const QString& message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", qPrintable(message));
        std::fflush(stderr);
        ++failureCount();
    }
    return condition;
}

inline void require(bool condition, const QString& message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", qPrintable(message));
        std::exit(1);
    }
}

inline int finish(const char* name) {
    if (failureCount() > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failureCount());
        return 1;
    }
    std::printf("%s passed\n", name);
    return 0;
}

} // namespace fxtest
