#include "ScriptRunner.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QVersionNumber>

#include <utility>

namespace {

const QString ChosenKey = QStringLiteral("scripting/python");

// The first line of the input is the module; nothing of it lies on the disk.
const QString Start = QStringLiteral(
    "import sys,json,types;"
    "m=types.ModuleType('yosu');sys.modules['yosu']=m;"
    "exec(compile(json.loads(sys.stdin.buffer.raw.readline())[0],'<yosu>','exec'),m.__dict__);m._serve()");

constexpr qsizetype LongestMessage = 256 * 1024 * 1024;

QString installedPython() {
#ifdef _WIN32
    QString newest;
    QVersionNumber version;
    for (const char* root : {"HKEY_CURRENT_USER", "HKEY_LOCAL_MACHINE"}) {
        QSettings registry(QLatin1String(root) + QStringLiteral("\\Software\\Python\\PythonCore"), QSettings::Registry64Format);
        for (const QString& name : registry.childGroups()) {
            const QVersionNumber found = QVersionNumber::fromString(name);
            const QString program = QDir(registry.value(name + QStringLiteral("/InstallPath/.")).toString()).filePath(QStringLiteral("python.exe"));
            if (found >= QVersionNumber(3, 8) && found > version && QFileInfo(program).isFile()) {
                newest = program;
                version = found;
            }
        }
    }
    if (!newest.isEmpty()) {
        return newest;
    }
#endif
    for (const char* name : {"python3", "python"}) {
        const QString program = QStandardPaths::findExecutable(QLatin1String(name));
        // Windows puts empty files there that open its shop.
        if (!program.isEmpty() && !program.contains(QLatin1String("WindowsApps"))) {
            return program;
        }
    }
    for (const char* program : {"/opt/homebrew/bin/python3", "/usr/local/bin/python3", "/usr/bin/python3"}) {
        if (QFileInfo(QLatin1String(program)).isExecutable()) {
            return QLatin1String(program);
        }
    }
    return {};
}

} // namespace

ScriptRunner::ScriptRunner(Host host, QObject* parent) : QObject(parent), host_(std::move(host)) {}

ScriptRunner::~ScriptRunner() {
    if (process_) {
        process_->disconnect(this);
        process_->kill();
        process_->waitForFinished(1000);
    }
}

QString ScriptRunner::python() {
    const QString chosen = QSettings().value(ChosenKey).toString();
    return QFileInfo(chosen).isFile() ? chosen : installedPython();
}

void ScriptRunner::choosePython(const QString& program) { QSettings().setValue(ChosenKey, program); }

void ScriptRunner::run(const QString& code) { add({{QStringLiteral("code"), code}}); }
void ScriptRunner::runFile(const QString& path) { add({{QStringLiteral("file"), QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath())}}); }

void ScriptRunner::add(const QJsonObject& job) {
    waiting_.push_back(job);
    next();
}

void ScriptRunner::next() {
    if (running_ && ready_) {
        return; // after the one that runs
    }
    if (waiting_.empty()) {
        return;
    }
    const bool began = !std::exchange(running_, true);
    if (!process_ && !start()) {
        running_ = false;
        return;
    }
    if (ready_) {
        const QJsonObject job = waiting_.front();
        waiting_.pop_front();
        send(job);
    }
    if (began) {
        host_.stateChanged();
    }
}

bool ScriptRunner::start() {
    const QString program = python();
    QFile module(QStringLiteral(":/scripting/yosu.py"));
    if (program.isEmpty() || !module.open(QIODevice::ReadOnly)) {
        waiting_.clear();
        host_.print(tr("Python 3 was not found. Install it from python.org, or choose the program with \"Python…\".\n"), true);
        return false;
    }
    process_ = new QProcess(this);
    QProcess* const process = process_;
    connect(process, &QProcess::readyReadStandardOutput, this, [this] { read(); });
    connect(process, &QProcess::readyReadStandardError, this, [this, process] { host_.print(QString::fromUtf8(process->readAllStandardError()), true); });
    connect(process, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        read(); // what it said last
        ended(status == QProcess::CrashExit ? tr("Python has crashed.\n") : tr("Python has ended (%1).\n").arg(code));
    });
    connect(process, &QProcess::errorOccurred, this, [this, process, program](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            ended(tr("%1 cannot be started: %2\n").arg(QDir::toNativeSeparators(program), process->errorString()));
        }
    });
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    // The libraries of this program are not those of Python.
    environment.remove(QStringLiteral("PYTHONHOME"));
    environment.insert(QStringLiteral("PYTHONUTF8"), QStringLiteral("1"));
    process->setProcessEnvironment(environment);
    process->setWorkingDirectory(QDir::homePath());
    // Not where the project lies: a file there could take the place of a module.
    process->start(program, {QStringLiteral("-u"), QStringLiteral("-c"), Start});
    if (!process_) {
        return false; // it failed at once, and ended() has said so
    }
    process->write(QJsonDocument(QJsonArray{QString::fromUtf8(module.readAll())}).toJson(QJsonDocument::Compact) + '\n');
    return true;
}

void ScriptRunner::send(const QJsonObject& message) {
    if (process_) {
        process_->write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
    }
}

void ScriptRunner::read() {
    if (!process_) {
        return;
    }
    input_ += process_->readAllStandardOutput();
    for (qsizetype end = input_.indexOf('\n'); end >= 0; end = input_.indexOf('\n')) {
        const QByteArray line = input_.left(end);
        input_.remove(0, end + 1);
        take(QJsonDocument::fromJson(line).object());
        if (!process_) {
            return; // stopped by what it asked for
        }
    }
    if (input_.size() > LongestMessage) {
        stop();
        host_.print(tr("The script sent too much at once.\n"), true);
    }
}

void ScriptRunner::take(const QJsonObject& message) {
    if (message.contains(QStringLiteral("call"))) {
        const QString call = message.value(QStringLiteral("call")).toString();
        const QJsonObject arguments = message.value(QStringLiteral("arguments")).toObject();
        QString error;
        QJsonValue result;
        if (call == QLatin1String("console.print")) {
            host_.print(arguments.value(QStringLiteral("text")).toString(), arguments.value(QStringLiteral("error")).toBool());
        } else {
            result = host_.answer(call, arguments, &error);
        }
        send({{QStringLiteral("answer"), error.isEmpty() ? QJsonObject{{QStringLiteral("result"), result}} : QJsonObject{{QStringLiteral("error"), error}}}});
    } else if (message.contains(QStringLiteral("ready"))) {
        ready_ = true;
        running_ = false;
        next();
    } else if (message.contains(QStringLiteral("done"))) {
        running_ = false;
        next();
        if (!running_) {
            host_.stateChanged();
        }
    }
}

void ScriptRunner::stop() {
    if (process_) {
        process_->disconnect(this);
        process_->kill();
        // Gone in a moment; until then it is nobody's.
        connect(process_, &QProcess::finished, process_, &QObject::deleteLater);
        ended(running_ ? tr("Stopped.\n") : QString());
    }
}

void ScriptRunner::ended(const QString& why) {
    QProcess* const process = std::exchange(process_, nullptr);
    if (process && process->state() == QProcess::NotRunning) {
        process->deleteLater();
    }
    input_.clear();
    waiting_.clear();
    ready_ = false;
    const bool ran = std::exchange(running_, false);
    if (ran && !why.isEmpty()) {
        host_.print(why, true);
    }
    if (ran) {
        host_.stateChanged();
    }
}
