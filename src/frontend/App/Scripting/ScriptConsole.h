#pragma once

#include <QStringList>
#include <QWidget>

#include <functional>

class QLabel;
class QPlainTextEdit;
class QPushButton;

// Where scripts print and commands are typed. Enter runs them, Shift+Enter begins a
// new line; Up and Down go through what was typed before.
class ScriptConsole final : public QWidget {
public:
    struct Host {
        std::function<void(const QString& code)> run;
        std::function<void()> openFile;
        std::function<void()> stop;
        std::function<void()> choosePython;
    };
    explicit ScriptConsole(Host host, QWidget* parent = nullptr);

    void print(const QString& text, bool error);
    void showState(bool running, const QString& python);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void run();
    bool recall(int step); // false: there is none

    // Old lines go: a script may print for hours.
    static constexpr int MostLines = 5000;
    static constexpr int MostCommands = 200;

    Host host_;
    QPlainTextEdit* output_ = nullptr;
    QPlainTextEdit* input_ = nullptr;
    QLabel* state_ = nullptr;
    QPushButton* stop_ = nullptr;
    QStringList commands_;
    qsizetype shown_ = 0; // in commands_; its size: the new one
};
