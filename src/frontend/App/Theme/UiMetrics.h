#pragma once

#include <QAbstractItemView>
#include <QComboBox>
#include <QFont>
#include <QFontMetrics>
#include <QLayout>
#include <QScreen>
#include <QScrollBar>
#include <QString>
#include <QWidget>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>

// Sizes that follow the font. Every width of a text and every distance around
// it comes from here, never from a pixel literal, so the layout holds at 125 %
// and 150 % text size as well.
//
// GUI thread only. Meant for events (created, renamed, font changed), not for
// paint(): what is painted often keeps the result.
namespace UiMetrics {

// Smallest outer size of a main panel, in line heights. What is larger inside
// scrolls (Workspace/ScrollPanel).
inline constexpr double PanelWidth = 16.0;
inline constexpr double PanelHeight = 4.0;
// Smallest outer width of a single row of controls.
inline constexpr double RowWidth = 8.0;

// Metrics of `font`, kept: making them costs far more than using them. Valid
// until the next call.
// The application uses a handful of fonts: a few entries, searched in order,
// the oldest replaced.
inline const QFontMetrics& metricsOf(const QFont& font) {
    struct Entry {
        QFont font;
        QFontMetrics metrics;
    };
    static std::array<std::optional<Entry>, 8> entries;
    static std::size_t next = 0;
    for (const std::optional<Entry>& entry : entries) {
        if (entry && entry->font == font) {
            return entry->metrics;
        }
    }
    std::optional<Entry>& entry = entries[next];
    next = (next + 1) % entries.size();
    entry.emplace(Entry{font, QFontMetrics(font)});
    return entry->metrics;
}

inline int lineHeight(const QFont& font) {
    return metricsOf(font).height();
}

// `lines` line heights in whole pixels.
inline int scaled(const QFont& font, double lines) {
    return static_cast<int>(std::ceil(lineHeight(font) * lines));
}

// Width of the widest line of `text`.
inline int textWidth(const QFont& font, const QString& text) {
    const QFontMetrics& metrics = metricsOf(font);
    int widest = 0;
    qsizetype from = 0;
    while (from <= text.size()) {
        const qsizetype end = text.indexOf(QLatin1Char('\n'), from);
        const qsizetype length = (end < 0 ? text.size() : end) - from;
        widest = std::max(widest, length == text.size() ? metrics.horizontalAdvance(text)
                                                        : metrics.horizontalAdvance(text.mid(from, length)));
        from += length + 1;
    }
    return widest;
}

// For a text that changes while it is shown (levels, time codes): room for
// `widest` from the start, so neither the text is cut nor the layout moves.
inline void applyMinWidth(QWidget& widget, const QString& widest) {
    const QMargins frame = widget.contentsMargins();
    widget.setMinimumWidth(textWidth(widget.font(), widest) + frame.left() + frame.right() +
                           scaled(widget.font(), 0.25));
}

// The place of the popup window of `combo`, as wide as its longest entry
// needs it and still on the screen.
inline QRect adjustPopupWidth(const QComboBox& combo, QRect popup) {
    // The list knows its widest entry with icon and padding; around it the
    // frame and the scroll bar of a long list.
    const QAbstractItemView* const list = combo.view();
    int needed = list->sizeHintForColumn(combo.modelColumn()) + list->verticalScrollBar()->sizeHint().width() +
                 scaled(combo.font(), 0.5);
    needed = std::max(needed, popup.width());
    if (const QScreen* const screen = combo.screen()) {
        const QRect area = screen->availableGeometry();
        needed = std::min(needed, area.width());
        popup.moveLeft(std::max(area.left(), std::min(popup.left(), area.right() + 1 - needed)));
    }
    popup.setWidth(needed);
    return popup;
}

// Widgets of a layout overlap only when it gets less room than its minimum.
// From here on the container never does, whatever its size policy says.
inline void enforceNoOverlap(QWidget& container) {
    if (QLayout* const layout = container.layout()) {
        layout->setSizeConstraint(QLayout::SetMinimumSize);
    }
}

} // namespace UiMetrics
