#pragma once

// Reading text files in place, line by line: no allocation, no locale.

#include <cmath>
#include <string>
#include <utility>

struct Cursor {
    const char* p;
    const char* end;

    void skipSpaces() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r')) {
            ++p;
        }
    }
    // The next whitespace-separated token (may be empty at the line end).
    std::pair<const char*, const char*> token() {
        skipSpaces();
        const char* start = p;
        while (p < end && *p != ' ' && *p != '\t' && *p != '\r') {
            ++p;
        }
        return {start, p};
    }
    // What is left of the line, without the spaces around it.
    std::string rest() {
        skipSpaces();
        const char* last = end;
        while (last > p && (last[-1] == ' ' || last[-1] == '\t' || last[-1] == '\r')) {
            --last;
        }
        return std::string(p, last);
    }
};

// Locale-independent decimal parser ([+-]digits[.digits][e[+-]digits]).
inline bool parseFloat(const char*& p, const char* end, float* value) {
    const char* start = p;
    bool negative = false;
    if (p < end && (*p == '+' || *p == '-')) {
        negative = *p == '-';
        ++p;
    }
    double mantissa = 0.0;
    int exponent = 0;
    bool digits = false;
    while (p < end && *p >= '0' && *p <= '9') {
        mantissa = mantissa * 10.0 + (*p - '0');
        ++p;
        digits = true;
    }
    if (p < end && *p == '.') {
        ++p;
        while (p < end && *p >= '0' && *p <= '9') {
            mantissa = mantissa * 10.0 + (*p - '0');
            --exponent;
            ++p;
            digits = true;
        }
    }
    if (!digits) {
        p = start;
        return false;
    }
    if (p < end && (*p == 'e' || *p == 'E')) {
        const char* exponentStart = p++;
        bool exponentNegative = false;
        if (p < end && (*p == '+' || *p == '-')) {
            exponentNegative = *p == '-';
            ++p;
        }
        int e = 0;
        bool exponentDigits = false;
        while (p < end && *p >= '0' && *p <= '9') {
            e = e < 10000 ? e * 10 + (*p - '0') : e;
            ++p;
            exponentDigits = true;
        }
        if (exponentDigits) {
            exponent += exponentNegative ? -e : e;
        } else {
            p = exponentStart;
        }
    }
    double result = exponent == 0 ? mantissa : mantissa * std::pow(10.0, exponent);
    *value = static_cast<float>(negative ? -result : result);
    return true;
}
