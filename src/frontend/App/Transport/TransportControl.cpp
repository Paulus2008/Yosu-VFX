#include "TransportControl.h"

#include <QAbstractItemView>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <QWheelEvent>

#include <cmath>

namespace {

constexpr int MaximumEntryLength = 12; // -01:02:15:00

// The focus is where digits mean something else.
bool isTyping() {
    const QWidget* focus = QApplication::focusWidget();
    return QApplication::activeModalWidget() || QApplication::activePopupWidget() ||
           qobject_cast<const QLineEdit*>(focus) || qobject_cast<const QAbstractSpinBox*>(focus) ||
           qobject_cast<const QTextEdit*>(focus) || qobject_cast<const QPlainTextEdit*>(focus) ||
           qobject_cast<const QComboBox*>(focus) || qobject_cast<const QAbstractItemView*>(focus);
}

} // namespace

TransportControl::TransportControl(std::function<const Target&()> target, QObject* parent)
    : QObject(parent), target_(std::move(target)) {
    qApp->installEventFilter(this);
}

void TransportControl::shuttle(int direction) {
    if (isPauseHeld()) {
        target_().step(direction); // held keys repeat: slow motion
    } else if (!lastKeyRepeats_) {
        target_().shuttle(direction);
    }
}

void TransportControl::pause() {
    if (heldKey_ == 0) {
        heldKey_ = lastKey_;
        jogRest_ = 0.0;
        target_().pause();
    }
}

void TransportControl::jog(double frames) {
    jogRest_ += frames;
    // Sixths of a frame add up to a little less than one.
    const int whole = static_cast<int>(std::trunc(jogRest_ + std::copysign(1e-6, jogRest_)));
    if (whole != 0) {
        jogRest_ -= whole;
        target_().step(whole);
    }
}

bool TransportControl::takesKey(const QKeyEvent& event) const {
    if (isTyping() || (event.modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
        return false;
    }
    const int key = event.key();
    const bool digit = key >= Qt::Key_0 && key <= Qt::Key_9;
    if (entry_.isEmpty()) {
        return (event.modifiers() & Qt::KeypadModifier) && (digit || key == Qt::Key_Plus || key == Qt::Key_Minus);
    }
    return digit || key == Qt::Key_Colon || key == Qt::Key_Semicolon || key == Qt::Key_Period ||
           key == Qt::Key_Comma || key == Qt::Key_Backspace || key == Qt::Key_Escape || key == Qt::Key_Enter ||
           key == Qt::Key_Return;
}

void TransportControl::typeKey(const QKeyEvent& event) {
    const Target& target = target_();
    switch (event.key()) {
    case Qt::Key_Enter:
    case Qt::Key_Return: {
        const QString text = std::exchange(entry_, QString());
        target.showEntry(QString());
        target.enter(text, event.modifiers() & Qt::ShiftModifier);
        return;
    }
    case Qt::Key_Escape:
        entry_.clear();
        break;
    case Qt::Key_Backspace:
        entry_.chop(1);
        break;
    case Qt::Key_Plus:
        entry_ = QStringLiteral("+");
        break;
    case Qt::Key_Minus:
        entry_ = QStringLiteral("-");
        break;
    default:
        if (entry_.size() < MaximumEntryLength) {
            const bool digit = event.key() >= Qt::Key_0 && event.key() <= Qt::Key_9;
            // The pad has no colon: its decimal key separates the fields.
            entry_ += digit ? QChar(event.key()) : QLatin1Char(event.key() == Qt::Key_Semicolon ? ';' : ':');
        }
        break;
    }
    target.showEntry(entry_.isEmpty() ? QString() : entry_);
}

// Key, wheel and mouse events reach the window before its widgets; whatever
// is used here stops at the first of them, so nothing acts twice.
bool TransportControl::eventFilter(QObject* watched, QEvent* event) {
    switch (event->type()) {
    case QEvent::ShortcutOverride: {
        const auto* key = static_cast<QKeyEvent*>(event);
        lastKey_ = key->key();
        lastKeyRepeats_ = key->isAutoRepeat();
        if (takesKey(*key)) {
            event->accept(); // no shortcut: the key press follows
            return true;
        }
        break;
    }
    case QEvent::KeyPress:
        if (const auto* key = static_cast<QKeyEvent*>(event); takesKey(*key)) {
            typeKey(*key);
            return true;
        }
        break;
    case QEvent::KeyRelease:
        if (const auto* key = static_cast<QKeyEvent*>(event); !key->isAutoRepeat() && key->key() == heldKey_) {
            heldKey_ = 0;
        }
        break;
    case QEvent::ApplicationDeactivate:
        heldKey_ = 0; // the release goes to another program
        break;
    case QEvent::Wheel:
        if (isPauseHeld()) {
            jog(static_cast<const QWheelEvent*>(event)->angleDelta().y() / 120.0);
            return true;
        }
        break;
    case QEvent::MouseButtonPress:
        if (isPauseHeld()) {
            jogX_ = static_cast<const QMouseEvent*>(event)->globalPosition().x();
            return true;
        }
        break;
    case QEvent::MouseMove:
        if (const auto* mouse = static_cast<const QMouseEvent*>(event);
            isPauseHeld() && (mouse->buttons() & Qt::LeftButton)) {
            const double x = mouse->globalPosition().x();
            jog((x - jogX_) / JogPixelsPerFrame);
            jogX_ = x;
            return true;
        }
        break;
    default:
        break;
    }
    return QObject::eventFilter(watched, event);
}
