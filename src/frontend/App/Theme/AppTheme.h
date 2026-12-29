#pragma once

class QApplication;

// The application's look in one place: Fusion style, dark palette and one
// stylesheet for every control (buttons, tool buttons, tabs, combo boxes
// with their popups, spin boxes, line edits, check boxes, sliders). Panels
// do not style controls themselves; they only set object names for the few
// special cases (page bar, mixer toggles).
//
// The style also holds the layout rules of whole widget classes: tabs, lists
// and trees never elide, splitters never collapse a child, a combo popup is as
// wide as its longest entry. Sizes that follow the font: UiMetrics.h.
namespace AppTheme {

void apply(QApplication& application);

} // namespace AppTheme
