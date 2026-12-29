#include "AppTheme.h"

#include "UiMetrics.h"

#include <QApplication>
#include <QComboBox>
#include <QEvent>
#include <QListView>
#include <QPalette>
#include <QProxyStyle>
#include <QSplitter>
#include <QTabBar>
#include <QTreeView>

namespace AppTheme {

namespace {

// Colours: background levels and one accent.
//   #1b1d21 field, #25272b window, #2b2e33 panel, #3a3d42 control,
//   #4a4e55 hover, #51555c border, #3177be accent, #e8ebef text.
// Room around texts in em: Qt takes 1em as the line height, like UiMetrics.
constexpr const char* StyleSheet = R"(
QWidget { color: #e8ebef; }
QMainWindow { background-color: #25272b; }
QMenuBar, QToolBar, QStatusBar { background-color: #2b2b2b; color: #e8ebef; }
QMenuBar::item { padding: 0.31em 0.56em; background: transparent; }
QMenuBar::item:selected, QMenu::item:selected { background-color: #3177be; color: #ffffff; }
QMenu { background-color: #2b2e33; color: #e8ebef; border: 1px solid #51555c; }
QMenu::item { padding: 0.31em 1.5em 0.31em 0.63em; }
QMenu::item:disabled { color: #8c9098; }
QMenu::separator { height: 1px; background: #44474d; margin: 4px 6px; }
QToolBar { spacing: 5px; border: none; padding: 4px; }
QToolTip { color: #e8ebef; background-color: #2b2e33; border: 1px solid #51555c; padding: 4px; }

/* Buttons: one style for push buttons, tool buttons and dialog buttons. */
QPushButton, QToolButton {
    color: #e8ebef; background-color: #3a3d42;
    border: 1px solid #51555c; border-radius: 3px; padding: 0.25em 0.63em; min-height: 1.13em;
}
QToolButton { padding: 0.25em 0.38em; }
QPushButton:hover, QToolButton:hover { background-color: #4a4e55; border-color: #6a7079; }
QPushButton:pressed, QToolButton:pressed { background-color: #2a6bb0; }
QPushButton:checked, QToolButton:checked { background-color: #3177be; border-color: #73b5ed; color: #ffffff; }
QPushButton:disabled, QToolButton:disabled { color: #8c9098; background-color: #2e3035; border-color: #44474d; }
QPushButton:default { border-color: #73b5ed; }
QPushButton:focus, QToolButton:focus { outline: none; }
QToolButton::menu-indicator { image: none; }

/* Tabs look like the buttons (settings dialog, side panels). */
QTabWidget::pane { border: 1px solid #44474d; border-radius: 3px; top: -1px; background: #25272b; }
QTabBar::tab {
    color: #c3c9d1; background-color: #3a3d42; border: 1px solid #51555c;
    padding: 0.31em 0.88em; margin-right: 3px; border-top-left-radius: 3px; border-top-right-radius: 3px;
}
QTabBar::tab:hover:!selected { background-color: #4a4e55; color: #ffffff; }
QTabBar::tab:selected { background-color: #3177be; border-color: #73b5ed; color: #ffffff; }

/* Input fields. */
QLineEdit, QSpinBox, QDoubleSpinBox, QPlainTextEdit, QTextEdit, QKeySequenceEdit {
    color: #e8ebef; background-color: #1b1d21; border: 1px solid #51555c;
    border-radius: 3px; padding: 0.19em 0.38em; selection-background-color: #3177be;
}
/* Search icon and clear button inside a field are no buttons of their own. */
QLineEdit QToolButton { background: transparent; border: none; padding: 0px; min-height: 0px; }
QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus { border-color: #73b5ed; }
QLineEdit:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled { color: #8c9098; background-color: #2a2c30; }
QSpinBox::up-button, QDoubleSpinBox::up-button, QSpinBox::down-button, QDoubleSpinBox::down-button {
    width: 1em; background-color: #3a3d42; border-left: 1px solid #51555c;
}
QSpinBox::up-button:hover, QDoubleSpinBox::up-button:hover,
QSpinBox::down-button:hover, QDoubleSpinBox::down-button:hover { background-color: #4a4e55; }
QSpinBox::up-arrow, QDoubleSpinBox::up-arrow { image: url(:/workspace/chevron-up.svg); width: 9px; height: 9px; }
QSpinBox::down-arrow, QDoubleSpinBox::down-arrow { image: url(:/workspace/chevron-down.svg); width: 9px; height: 9px; }

/* Combo boxes and their popups: light text on a dark list, clear selection. */
QComboBox {
    color: #e8ebef; background-color: #3a3d42; border: 1px solid #51555c;
    border-radius: 3px; padding: 0.19em 1.5em 0.19em 0.5em; min-height: 1.13em;
}
QComboBox:hover { border-color: #73b5ed; background-color: #43474d; }
QComboBox:disabled { color: #8c9098; background-color: #2e3035; border-color: #44474d; }
QComboBox::drop-down { border: none; width: 1.25em; }
QComboBox::down-arrow { image: url(:/workspace/chevron-down.svg); width: 10px; height: 10px; }
QComboBox QAbstractItemView {
    color: #e8ebef; background-color: #1f2226; border: 1px solid #73b5ed;
    selection-background-color: #3177be; selection-color: #ffffff; outline: none; padding: 2px;
}
QComboBox QAbstractItemView::item { min-height: 1.5em; padding: 0.13em 0.5em; color: #e8ebef; }
QComboBox QAbstractItemView::item:hover { background-color: #3a3d42; color: #ffffff; }
QComboBox QAbstractItemView::item:selected { background-color: #3177be; color: #ffffff; }
QComboBox QAbstractItemView::item:disabled { color: #7a7f87; }

QCheckBox, QRadioButton { spacing: 0.38em; }
QCheckBox::indicator { width: 14px; height: 14px; border: 1px solid #6a7079; border-radius: 3px; background: #1b1d21; }
QCheckBox::indicator:hover { border-color: #73b5ed; }
QCheckBox::indicator:checked { background: #3177be; border-color: #73b5ed; image: url(:/workspace/check.svg); }

QSlider::groove:horizontal { height: 4px; background: #44474d; border-radius: 2px; }
QSlider::sub-page:horizontal { background: #3177be; border-radius: 2px; }
QSlider::handle:horizontal { width: 12px; margin: -5px 0; border-radius: 6px; background: #d6dbe1; border: 1px solid #51555c; }
QSlider::handle:horizontal:hover { background: #ffffff; }

QGroupBox { border: 1px solid #44474d; border-radius: 4px; margin-top: 0.63em; padding-top: 0.38em; }
QGroupBox::title { subcontrol-origin: margin; left: 8px; padding: 0 4px; color: #cfd5dc; }

QListWidget, QTreeWidget, QTableWidget, QTreeView, QListView {
    color: #e8ebef; background-color: #1b1d21; alternate-background-color: #24272b; border: none;
    selection-background-color: #3177be; selection-color: #ffffff; outline: none;
}
QHeaderView::section { color: #cfd5dc; background-color: #2b2e33; border: none; border-right: 1px solid #44474d; padding: 0.25em 0.38em; }
QScrollArea { border: none; }
QScrollBar:horizontal, QScrollBar:vertical { background: #1d1f23; border: none; }
QScrollBar:horizontal { height: 12px; }
QScrollBar:vertical { width: 12px; }
QScrollBar::handle { background: #4a4e55; border-radius: 4px; min-width: 24px; min-height: 24px; margin: 2px; }
QScrollBar::handle:hover { background: #5d626a; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0px; height: 0px; }
QScrollBar::add-page, QScrollBar::sub-page { background: none; }
QDockWidget { color: #e8ebef; }
QDialog { background-color: #25272b; }
QProgressBar { border: 1px solid #51555c; border-radius: 3px; background: #1b1d21; text-align: center; }
QProgressBar::chunk { background-color: #3177be; }
)";

// Layout rules every widget of a kind follows, wherever it is made. polish()
// runs once per widget, the popup is sized once per opening: nothing here
// costs anything while painting.
class LayoutStyle final : public QProxyStyle {
public:
    LayoutStyle() : QProxyStyle(QStringLiteral("Fusion")) {}

    using QProxyStyle::polish;
    void polish(QWidget* widget) override {
        QProxyStyle::polish(widget);
        if (auto* const tabs = qobject_cast<QTabBar*>(widget)) {
            tabs->setElideMode(Qt::ElideNone);
            tabs->setUsesScrollButtons(true);
        } else if (auto* const splitter = qobject_cast<QSplitter*>(widget)) {
            splitter->setChildrenCollapsible(false);
        } else if (qobject_cast<QListView*>(widget) || qobject_cast<QTreeView*>(widget)) {
            static_cast<QAbstractItemView*>(widget)->setTextElideMode(Qt::ElideNone);
        } else if (auto* const combo = qobject_cast<QComboBox*>(widget)) {
            // As wide as its longest entry, also after the entries changed.
            combo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
            QSizePolicy policy = combo->sizePolicy();
            policy.setHorizontalPolicy(static_cast<QSizePolicy::Policy>(policy.horizontalPolicy() & ~QSizePolicy::ShrinkFlag));
            combo->setSizePolicy(policy);
        } else if (widget->inherits("QComboBoxPrivateContainer")) {
            widget->installEventFilter(this);
        }
    }

    // Only the popup window of a combo box is watched, for the moment before
    // it shows. (Its width cannot come from subControlRect(): the application
    // stylesheet answers that itself.)
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::Show) {
            auto* const popup = static_cast<QWidget*>(watched);
            if (const auto* const combo = qobject_cast<QComboBox*>(popup->parentWidget())) {
                popup->setGeometry(UiMetrics::adjustPopupWidth(*combo, popup->geometry()));
            }
        }
        return QProxyStyle::eventFilter(watched, event);
    }
};

} // namespace

void apply(QApplication& application) {
    application.setStyle(new LayoutStyle);
    QPalette palette;
    palette.setColor(QPalette::Window, QColor(37, 39, 43));
    palette.setColor(QPalette::WindowText, QColor(232, 235, 239));
    palette.setColor(QPalette::Base, QColor(27, 29, 33));
    palette.setColor(QPalette::AlternateBase, QColor(36, 39, 43));
    palette.setColor(QPalette::Text, QColor(232, 235, 239));
    palette.setColor(QPalette::PlaceholderText, QColor(140, 144, 152));
    palette.setColor(QPalette::Button, QColor(58, 61, 66));
    palette.setColor(QPalette::ButtonText, QColor(232, 235, 239));
    palette.setColor(QPalette::Highlight, QColor(49, 119, 190));
    palette.setColor(QPalette::HighlightedText, Qt::white);
    palette.setColor(QPalette::ToolTipBase, QColor(43, 46, 51));
    palette.setColor(QPalette::ToolTipText, QColor(232, 235, 239));
    palette.setColor(QPalette::Disabled, QPalette::Text, QColor(140, 144, 152));
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(140, 144, 152));
    palette.setColor(QPalette::Disabled, QPalette::WindowText, QColor(140, 144, 152));
    application.setPalette(palette);
    application.setStyleSheet(QString::fromLatin1(StyleSheet));
}

} // namespace AppTheme
