#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QString>

#include <deque>
#include <functional>

class QProcess;

// Runs Python scripts in a process of their own: one that hangs, crashes or fills its
// memory does nothing to the program, and stops at once. The process stays for the
// next script, so the console keeps its variables. It gets the module `yosu`
// (resources/scripting/yosu.py) over its input and asks the program over its output,
// one question at a time, as lines of JSON; what it prints is such a question too, so
// it never runs ahead of the console. GUI thread; nothing here waits.
class ScriptRunner final : public QObject {
public:
    struct Host {
        // An answer to yosu.py; `error` set: the script gets it as yosu.Error.
        std::function<QJsonValue(const QString& call, const QJsonObject& arguments, QString* error)> answer;
        std::function<void(const QString& text, bool error)> print;
        std::function<void()> stateChanged; // running or not
    };
    explicit ScriptRunner(Host host, QObject* parent = nullptr);
    ~ScriptRunner() override;

    // Python 3.8 or later: the one chosen, else the newest installed; empty: none.
    static QString python();
    static void choosePython(const QString& program);

    void run(const QString& code);     // in the console: variables stay
    void runFile(const QString& path); // with variables of its own
    bool isRunning() const noexcept { return running_; }
    void stop(); // with what waits, and the variables of the console

private:
    void add(const QJsonObject& job);
    void next();
    bool start();
    void read();
    void take(const QJsonObject& message);
    void send(const QJsonObject& message);
    void ended(const QString& why);

    Host host_;
    QProcess* process_ = nullptr;
    QByteArray input_;
    std::deque<QJsonObject> waiting_;
    bool ready_ = false;
    bool running_ = false;
};
