#include "Cea708Decoder.h"

#include <QStringList>

#include <algorithm>
#include <utility>
#include <vector>

void Cea708Decoder::add(const std::uint8_t* triplets, std::size_t bytes, double seconds) {
    for (std::size_t at = 0; at + 3 <= bytes; at += 3) {
        const int type = triplets[at] & 3;
        if ((triplets[at] & 4) == 0 || type < 2) {
            continue; // not valid, or CEA-608
        }
        if (type == 3) { // begins a packet
            filled_ = 0;
            const std::size_t size = triplets[at + 1] & 0x3FU;
            expected_ = size == 0 ? packet_.size() : size * 2;
        }
        if (expected_ == 0) {
            continue; // in the middle of one
        }
        for (std::size_t i = 1; i <= 2 && filled_ < expected_; ++i) {
            packet_[filled_++] = triplets[at + i];
        }
        if (filled_ == expected_) {
            packet(seconds);
            expected_ = 0;
        }
    }
}

TimedTexts Cea708Decoder::finish(double seconds) {
    for (Window& window : windows_) {
        window = {};
    }
    show(seconds);
    return std::exchange(done_, {});
}

void Cea708Decoder::packet(double seconds) {
    for (std::size_t at = 1; at < expected_;) {
        const int number = packet_[at] >> 5;
        const std::size_t size = packet_[at] & 0x1FU;
        ++at;
        if (number == 0 || size == 0) {
            break;
        }
        if (number == 7) {
            ++at; // extended number: not service 1
        }
        if (number == 1 && at + size <= expected_) {
            service(packet_.data() + at, size);
        }
        at += size;
    }
    show(seconds);
}

void Cea708Decoder::service(const std::uint8_t* data, std::size_t size) {
    for (std::size_t at = 0; at < size;) {
        const std::uint8_t code = data[at];
        if (code == 0x10) {
            at += extended(data + at, size - at);
        } else if (code < 0x20 || (code >= 0x80 && code < 0xA0)) {
            at += control(data + at, size - at);
        } else {
            write(code == 0x7F ? QChar(0x266A) : QChar(code)); // G0 (ASCII with a note), G1 (Latin-1)
            ++at;
        }
    }
}

// C0 and C1; returns the bytes of the command.
std::size_t Cea708Decoder::control(const std::uint8_t* data, std::size_t size) {
    const std::uint8_t code = data[0];
    Window& window = windows_[current_];
    const auto each = [&](const auto& change) {
        for (std::size_t i = 0; i < windows_.size() && size > 1; ++i) {
            if ((data[1] >> i & 1) != 0) {
                change(windows_[i]);
            }
        }
        return std::size_t(2);
    };
    if (code < 0x20) {
        if (code == 0x08) {
            window.text.chop(1);
        } else if (code == 0x0C) {
            window.text.clear();
        } else if (code == 0x0D) {
            newLine();
        } else if (code == 0x0E) {
            window.text.truncate(window.text.lastIndexOf(QLatin1Char('\n')) + 1);
        }
        return code >= 0x18 ? 3 : code >= 0x11 ? 2 : 1;
    }
    if (code <= 0x87) {
        current_ = code & 7U;
        return 1;
    }
    if (code >= 0x98) { // define a window; it becomes the current one
        if (size < 7) {
            return size;
        }
        current_ = code & 7U;
        Window& defined = windows_[current_];
        if (!defined.defined) {
            defined = {};
        }
        defined.defined = true;
        defined.visible = (data[1] & 0x20) != 0;
        defined.anchor = data[2] & 0x7F;
        defined.rows = (data[4] & 0x0F) + 1;
        return 7;
    }
    switch (code) {
    case 0x88: return each([](Window& w) { w.text.clear(); });
    case 0x89: return each([](Window& w) { w.visible = w.defined; });
    case 0x8A: return each([](Window& w) { w.visible = false; });
    case 0x8B: return each([](Window& w) { w.visible = w.defined && !w.visible; });
    case 0x8C: return each([](Window& w) { w = {}; });
    case 0x8D: return 2; // delay
    case 0x8F: windows_.fill({}); return 1;
    case 0x90: return 3; // pen attributes
    case 0x91: return 4; // pen colour
    case 0x92:           // pen location: another row is another line
        if (size > 1 && !window.text.isEmpty() && (data[1] & 0x0F) != window.text.count(QLatin1Char('\n'))) {
            newLine();
        }
        return 3;
    case 0x97: return 5; // window attributes
    default: return 1;
    }
}

// The two-byte codes: G2 has some characters, the rest is skipped by its length.
std::size_t Cea708Decoder::extended(const std::uint8_t* data, std::size_t size) {
    if (size < 2) {
        return size;
    }
    const std::uint8_t code = data[1];
    if (code < 0x20) {
        return 2U + code / 8U;
    }
    if (code >= 0x80 && code < 0xA0) {
        return code < 0x88 ? 6 : code < 0x90 ? 7 : size > 2 ? 3 + (data[2] & 0x1FU) : size;
    }
    static constexpr std::pair<std::uint8_t, char16_t> G2[] = {
        {0x20, u' '},    {0x21, 0x00A0}, {0x25, 0x2026}, {0x2A, 0x0160}, {0x2C, 0x0152}, {0x30, 0x2588}, {0x31, 0x2018}, {0x32, 0x2019},
        {0x33, 0x201C},  {0x34, 0x201D}, {0x35, 0x2022}, {0x39, 0x2122}, {0x3A, 0x0161}, {0x3C, 0x0153}, {0x3D, 0x2120}, {0x3F, 0x0178},
        {0x76, 0x215B},  {0x77, 0x215C}, {0x78, 0x215D}, {0x79, 0x215E}};
    const auto known = std::find_if(std::begin(G2), std::end(G2), [code](const auto& entry) { return entry.first == code; });
    write(known == std::end(G2) ? QChar(u'_') : QChar(known->second));
    return 2;
}

void Cea708Decoder::write(QChar character) {
    if (windows_[current_].defined) {
        windows_[current_].text += character;
    }
}

// The window rolls up when its rows are full.
void Cea708Decoder::newLine() {
    Window& window = windows_[current_];
    window.text += QLatin1Char('\n');
    while (window.text.count(QLatin1Char('\n')) >= window.rows) {
        window.text.remove(0, window.text.indexOf(QLatin1Char('\n')) + 1);
    }
}

// What the visible windows say now, as one text from top to bottom.
void Cea708Decoder::show(double seconds) {
    std::vector<const Window*> visible;
    for (const Window& window : windows_) {
        if (window.visible) {
            visible.push_back(&window);
        }
    }
    std::stable_sort(visible.begin(), visible.end(), [](const Window* a, const Window* b) { return a->anchor < b->anchor; });
    QStringList lines;
    for (const Window* window : visible) {
        for (const QString& line : window->text.split(QLatin1Char('\n'))) {
            if (const QString words = line.simplified(); !words.isEmpty()) {
                lines.append(words);
            }
        }
    }
    const QString text = lines.join(QLatin1Char('\n'));
    if (text == shown_.text) {
        return;
    }
    if (!shown_.text.isEmpty() && text.startsWith(shown_.text)) {
        shown_.text = text; // written letter by letter: one caption
        return;
    }
    if (!shown_.text.isEmpty() && seconds > shown_.start) {
        shown_.end = seconds;
        done_.push_back(shown_);
    }
    shown_ = {seconds, seconds, text};
}
