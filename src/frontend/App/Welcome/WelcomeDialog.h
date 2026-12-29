#pragma once

#include <QDialog>

#include <functional>

// What the program begins with. It does not hold anything up: the window behind it is
// ready, and the space bar, Return, Escape or one of its buttons closes it.
class WelcomeDialog final : public QDialog {
public:
    struct Handlers {
        std::function<void()> playDemo;
        std::function<void()> openProject;
    };
    WelcomeDialog(Handlers handlers, QWidget* parent);

    // The user's choice, kept between sessions; on at first.
    static bool wantedAtStart();

protected:
    void paintEvent(QPaintEvent* event) override;
};
