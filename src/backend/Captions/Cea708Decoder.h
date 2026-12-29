#pragma once

#include "TimedText.h"

#include <array>
#include <cstddef>
#include <cstdint>

// CEA-708 (DTVCC) captions of service 1 as text: windows, rows and the characters of
// G0 to G2; colours, fonts and places are left out. Fed with the cc_data triplets of a
// stream (cc_valid | cc_type, two bytes), as video frames and .mcc files hold them.
// CEA-608 pairs among them are not looked at.
class Cea708Decoder final {
public:
    // The triplets shown at `seconds`; times must not go back.
    void add(const std::uint8_t* triplets, std::size_t bytes, double seconds);
    // Ends what is still shown.
    TimedTexts finish(double seconds);

private:
    struct Window {
        bool defined = false;
        bool visible = false;
        int rows = 1;
        int anchor = 0; // vertical, orders the windows
        QString text;
    };

    void packet(double seconds);
    void service(const std::uint8_t* data, std::size_t size);
    std::size_t control(const std::uint8_t* data, std::size_t size);
    std::size_t extended(const std::uint8_t* data, std::size_t size);
    void write(QChar character);
    void newLine();
    void show(double seconds);

    std::array<std::uint8_t, 128> packet_{};
    std::size_t filled_ = 0;
    std::size_t expected_ = 0;
    std::array<Window, 8> windows_;
    std::size_t current_ = 0;
    TimedText shown_;
    TimedTexts done_;
};
