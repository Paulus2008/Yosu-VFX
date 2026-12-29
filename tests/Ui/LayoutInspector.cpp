#include "LayoutInspector.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDockWidget>
#include <QFontMetrics>
#include <QHeaderView>
#include <QLabel>
#include <QMainWindow>
#include <QLineEdit>
#include <QListView>
#include <QMenuBar>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyle>
#include <QStyleOptionButton>
#include <QStyleOptionComboBox>
#include <QTabBar>
#include <QTabWidget>
#include <QTextDocumentFragment>
#include <QToolButton>
#include <QTreeView>

#include <algorithm>

namespace LayoutInspector {

namespace {

QString nameOf(const QWidget& widget) {
    QString name;
    for (const QWidget* each = &widget; each; each = each->parentWidget()) {
        // Strips, viewports and the like count up: one name for all of them.
        static const QRegularExpression number(QStringLiteral("_[0-9]+$"));
        const QString own = QString(each->objectName()).replace(number, QStringLiteral("_#"));
        const bool named = !own.isEmpty() && !own.startsWith(QLatin1String("qt_"));
        const QString part = named ? own : QString::fromLatin1(each->metaObject()->className());
        name = name.isEmpty() ? part : part + QLatin1Char('/') + name;
        if (named && each != &widget) {
            break;
        }
    }
    QString text;
    if (const auto* button = qobject_cast<const QAbstractButton*>(&widget)) {
        text = button->text();
    } else if (const auto* label = qobject_cast<const QLabel*>(&widget)) {
        text = label->text();
    }
    return text.isEmpty() ? name : name + QStringLiteral(" \"%1\"").arg(text.left(48));
}

// Widgets Qt itself composes: their parts lie on top of each other.
bool isComposite(const QWidget& widget) {
    return qobject_cast<const QLineEdit*>(&widget) || qobject_cast<const QAbstractSpinBox*>(&widget) ||
           qobject_cast<const QComboBox*>(&widget) || qobject_cast<const QTabBar*>(&widget) ||
           qobject_cast<const QTabWidget*>(&widget) || qobject_cast<const QHeaderView*>(&widget) ||
           qobject_cast<const QMenuBar*>(&widget);
}

// The viewport of a scroll area: what is larger can be scrolled to.
const QAbstractScrollArea* scrollerOf(const QWidget& viewport) {
    const auto* area = qobject_cast<const QAbstractScrollArea*>(viewport.parentWidget());
    return area && area->viewport() == &viewport ? area : nullptr;
}

QString plain(const QString& text) {
    return Qt::mightBeRichText(text) ? QTextDocumentFragment::fromHtml(text).toPlainText() : text;
}

int widthOf(const QFont& font, const QString& text) {
    const QFontMetrics metrics(font);
    int widest = 0;
    for (const QString& line : text.split(QLatin1Char('\n'))) {
        QString shown = line;
        shown.remove(QLatin1Char('&'));
        widest = std::max(widest, metrics.horizontalAdvance(shown));
    }
    return widest;
}

class Inspection {
public:
    std::vector<Finding> findings;

    void add(const QWidget& widget, const char* rule, int missing) {
        if (missing > 0) {
            findings.push_back({nameOf(widget), QString::fromLatin1(rule), missing});
        }
    }

    void visit(const QWidget& parent) {
        std::vector<const QWidget*> children;
        for (QObject* object : parent.children()) {
            const auto* child = qobject_cast<const QWidget*>(object);
            // A main window parks the tab bars of docks it has no use for outside.
            const bool parked = child && child->inherits("QTabBar") && qobject_cast<const QMainWindow*>(&parent) &&
                                !child->geometry().intersects(parent.rect());
            if (child && child->isVisible() && !child->isWindow() && !parked) {
                children.push_back(child);
            }
        }
        if (!isComposite(parent)) {
            siblings(children);
            inside(parent, children);
        }
        for (const QWidget* child : children) {
            text(*child);
            if (!isComposite(*child)) {
                visit(*child);
            }
        }
    }

private:
    void siblings(const std::vector<const QWidget*>& children) {
        for (std::size_t a = 0; a < children.size(); ++a) {
            for (std::size_t b = a + 1; b < children.size(); ++b) {
                const QRect common = children[a]->geometry() & children[b]->geometry();
                if (!common.isEmpty()) {
                    findings.push_back({nameOf(*children[a]) + QStringLiteral(" and ") + nameOf(*children[b]),
                                        QStringLiteral("overlap"), std::min(common.width(), common.height())});
                }
            }
        }
    }

    void inside(const QWidget& parent, const std::vector<const QWidget*>& children) {
        const QAbstractScrollArea* const scroller = scrollerOf(parent);
        const bool acrossScrolls = scroller && scroller->horizontalScrollBarPolicy() != Qt::ScrollBarAlwaysOff;
        const bool downScrolls = scroller && scroller->verticalScrollBarPolicy() != Qt::ScrollBarAlwaysOff;
        for (const QWidget* child : children) {
            const QRect area = child->geometry();
            if (area.isEmpty()) {
                continue;
            }
            if (!acrossScrolls) {
                add(*child, "leaves its parent on the right", area.right() - parent.rect().right());
                add(*child, "leaves its parent on the left", -area.left());
            }
            if (!downScrolls) {
                add(*child, "leaves its parent at the bottom", area.bottom() - parent.rect().bottom());
                add(*child, "leaves its parent at the top", -area.top());
            }
        }
    }

    void text(const QWidget& widget) {
        if (const auto* label = qobject_cast<const QLabel*>(&widget)) {
            labelText(*label);
        } else if (const auto* button = qobject_cast<const QAbstractButton*>(&widget)) {
            buttonText(*button);
        } else if (const auto* combo = qobject_cast<const QComboBox*>(&widget)) {
            QStyleOptionComboBox option;
            option.initFrom(combo);
            option.editable = combo->isEditable();
            const QRect field = combo->style()->subControlRect(QStyle::CC_ComboBox, &option,
                                                               QStyle::SC_ComboBoxEditField, combo);
            const int icon = combo->itemIcon(combo->currentIndex()).isNull() ? 0 : combo->iconSize().width() + 4;
            add(widget, "text clipped", widthOf(combo->font(), combo->currentText()) + icon - field.width());
            add(widget, "text cut in height", QFontMetrics(combo->font()).height() - combo->height());
        } else if (const auto* spin = qobject_cast<const QAbstractSpinBox*>(&widget)) {
            // The widest value of its range, not only the one shown now.
            add(widget, "value clipped", spin->minimumSizeHint().width() - spin->width());
            add(widget, "value cut in height", QFontMetrics(spin->font()).height() - spin->height());
        } else if (const auto* tabs = qobject_cast<const QTabBar*>(&widget)) {
            for (int index = 0; index < tabs->count(); ++index) {
                add(widget, "tab clipped",
                    widthOf(tabs->font(), tabs->tabText(index)) - tabs->tabRect(index).width());
            }
            add(widget, "tabs elide", tabs->elideMode() == Qt::ElideNone ? 0 : 1);
            add(widget, "tabs do not scroll", tabs->usesScrollButtons() ? 0 : 1);
        } else if (const auto* dock = qobject_cast<const QDockWidget*>(&widget)) {
            add(widget, "dock title clipped", widthOf(dock->font(), dock->windowTitle()) - dock->width());
        } else if (const auto* items = qobject_cast<const QAbstractItemView*>(&widget)) {
            itemTexts(*items);
        }
    }

    void labelText(const QLabel& label) {
        const QString shown = plain(label.text());
        if (shown.isEmpty()) {
            return;
        }
        const QRect area = label.contentsRect().adjusted(label.margin(), label.margin(), -label.margin(),
                                                         -label.margin());
        const QFontMetrics metrics(label.font());
        if (label.wordWrap()) {
            // No single word may be wider, and all lines have to fit.
            int word = 0;
            static const QRegularExpression breaks(QStringLiteral("[\\s\\x{200B}]+"));
            for (const QString& each : shown.split(breaks)) {
                word = std::max(word, metrics.horizontalAdvance(each));
            }
            add(label, "word clipped", word - area.width());
            add(label, "lines cut at the bottom", label.heightForWidth(label.width()) - label.height());
            return;
        }
        add(label, "text clipped", widthOf(label.font(), shown) - area.width());
        const int lines = static_cast<int>(shown.count(QLatin1Char('\n'))) + 1;
        add(label, "text cut in height", lines * metrics.height() - area.height());
    }

    void buttonText(const QAbstractButton& button) {
        if (button.text().isEmpty() && button.icon().isNull()) {
            return;
        }
        // QTabBar's scroll buttons and the like show an arrow only.
        const auto* tool = qobject_cast<const QToolButton*>(&button);
        if (tool && (tool->arrowType() != Qt::NoArrow || tool->toolButtonStyle() == Qt::ToolButtonIconOnly) &&
            (tool->arrowType() != Qt::NoArrow || !tool->icon().isNull())) {
            return;
        }
        int needed = widthOf(button.font(), button.text());
        int room = button.width();
        if (qobject_cast<const QCheckBox*>(&button) || qobject_cast<const QRadioButton*>(&button)) {
            needed = button.sizeHint().width();
        } else if (tool) {
            // Text and frame as the style draws them.
            needed = tool->sizeHint().width();
        } else if (qobject_cast<const QPushButton*>(&button)) {
            QStyleOptionButton option;
            option.initFrom(&button);
            option.text = button.text();
            option.icon = button.icon();
            option.iconSize = button.iconSize();
            room = button.style()->subElementRect(QStyle::SE_PushButtonContents, &option, &button).width();
            if (!button.icon().isNull()) {
                needed += button.iconSize().width() + (button.text().isEmpty() ? 0 : 4);
            }
        }
        add(button, "text clipped", needed - room);
        if (button.text().isEmpty()) {
            return; // an icon alone
        }
        add(button, "text cut in height", QFontMetrics(button.font()).height() - button.height());
    }

    // Lists scroll sideways to long entries; a column of a tree may not be
    // narrower than its entries.
    void itemTexts(const QAbstractItemView& items) {
        if (const auto* list = qobject_cast<const QListView*>(&items)) {
            const bool reachable = list->horizontalScrollBarPolicy() != Qt::ScrollBarAlwaysOff;
            if (!reachable && list->model() && list->model()->rowCount() > 0) {
                add(items, "entry clipped", list->sizeHintForColumn(0) - list->viewport()->width());
            }
        } else if (const auto* tree = qobject_cast<const QTreeView*>(&items); tree && tree->model()) {
            for (int column = 0; column < tree->model()->columnCount(); ++column) {
                add(items, "column clipped",
                    static_cast<const QAbstractItemView*>(tree)->sizeHintForColumn(column) -
                        tree->columnWidth(column));
            }
        }
    }
};

} // namespace

std::vector<Finding> inspect(const QWidget& root) {
    Inspection inspection;
    inspection.visit(root);
    return std::move(inspection.findings);
}

std::vector<Finding> inspectPopups(QWidget& root) {
    Inspection inspection;
    for (QComboBox* combo : root.findChildren<QComboBox*>()) {
        if (!combo->isVisible() || combo->count() == 0) {
            continue;
        }
        int longest = 0;
        for (int index = 0; index < combo->count(); ++index) {
            const int icon = combo->itemIcon(index).isNull() ? 0 : combo->iconSize().width() + 4;
            longest = std::max(longest, widthOf(combo->view()->font(), combo->itemText(index)) + icon);
        }
        combo->showPopup();
        QApplication::processEvents();
        const QWidget* const list = combo->view()->viewport();
        inspection.add(*combo, "popup narrower than its longest entry",
                       std::max(longest, combo->view()->sizeHintForColumn(0)) - list->width());
        combo->hidePopup();
        QApplication::processEvents();
    }
    return std::move(inspection.findings);
}

} // namespace LayoutInspector
