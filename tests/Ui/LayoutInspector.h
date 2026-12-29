#pragma once

#include <QString>

#include <vector>

class QWidget;

// The layout rules every page has to keep (docs/ARCHITECTURE.md, "Layout"),
// checked on the widgets as they are shown. It measures the texts itself and
// knows nothing of UiMetrics, so a mistake there cannot excuse itself here.
namespace LayoutInspector {

struct Finding {
    QString widget; // object names from the nearest named ancestor down
    QString rule;
    int missing = 0; // pixels
};

// Every visible widget below `root`: siblings that overlap, texts and values
// wider or higher than their widget, children that leave their parent (only a
// scrolling viewport may be smaller than its content), tabs that elide.
std::vector<Finding> inspect(const QWidget& root);

// Opens the popup of every visible combo box below `root` and compares it
// with its longest entry.
std::vector<Finding> inspectPopups(QWidget& root);

} // namespace LayoutInspector
