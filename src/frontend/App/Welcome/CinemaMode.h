#pragma once

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QPointer>

#include <functional>

class QMainWindow;
class QWidget;

// Only the picture: panels, bars and menus of the window go away until a key, a click or
// end() brings them back as they were.
class CinemaMode final : public QObject {
public:
    explicit CinemaMode(QMainWindow* window);

    // `viewer` stays; `ended` is called once, whoever ended it.
    void begin(QWidget* viewer, std::function<void()> ended);
    void end();
    bool isOn() const noexcept { return on_; }

    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void hide(QWidget* widget);

    QMainWindow* window_;
    QByteArray state_;
    QList<QPointer<QWidget>> hidden_;
    std::function<void()> ended_;
    bool on_ = false;
};
