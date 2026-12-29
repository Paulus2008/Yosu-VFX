#include "ExtensionSuites.h"

#include "../Support/CodedClip.h"
#include "../Support/TestCheck.h"
#include "App/MainWindow.h"
#include "App/Scripting/GraphScript.h"
#include "App/Scripting/ScriptArguments.h"
#include "App/Scripting/ScriptRunner.h"
#include "App/Scripting/TimelineScript.h"
#include "App/Timeline/TimelineWidget.h"
#include "backend/Viewer/Decode/VideoProbe.h"

#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <cstdio>

using fxtest::check;
using fxtest::require;

namespace {

QString text(const char* value) { return QString::fromUtf8(value); }

void write(const QString& path, const QByteArray& content) {
    QFile file(path);
    require(file.open(QIODevice::WriteOnly) && file.write(content) == content.size(), path);
}

// --- Data -----------------------------------------------------------------------

QJsonArray list(std::initializer_list<QJsonObject> edits) {
    QJsonArray result;
    for (const QJsonObject& edit : edits) {
        result.append(edit);
    }
    return result;
}

template <typename Edit>
bool refused(Edit edit) {
    try {
        edit();
    } catch (const ScriptError& error) {
        return !error.text.isEmpty();
    }
    return false;
}

std::optional<SourceRange> source(const QString& path) {
    SourceRange range;
    range.path = path.toStdString();
    range.duration = 100;
    if (path == QLatin1String("film")) {
        range.rate = FrameRate(24, 1);
        range.frameCount = 100;
        range.audio = true;
        return range;
    }
    return path == QLatin1String("still") ? std::optional(range) : std::nullopt;
}

void timelineEdits() {
    TimelineModel timeline;
    const QString add = text("add");
    const QJsonArray made = TimelineScript::edit(timeline,
                                                 list({{{"do", add}, {"media", "film"}, {"track", "V2"}, {"start", 10}, {"source_start", 5}, {"duration", 50}},
                                                       {{"do", "split"}, {"clip", "$0"}, {"frame", 30}},
                                                       {{"do", "move"}, {"clip", "$1"}, {"start", 80}},
                                                       {{"do", "set"}, {"clip", "$1"}, {"enabled", false}, {"colour", 3}, {"fades", QJsonArray{4, 5}}},
                                                       {{"do", "mark"}, {"frame", 12}, {"label", "here"}}}),
                                                 source);
    require(made.size() == 5, text("Five results"));
    const TimelineClip* first = timeline.clipById(made.at(0).toInt());
    const TimelineClip* second = timeline.clipById(made.at(1).toInt());
    require(first && second, text("Two halves"));
    check(first->startFrame == 10 && first->durationFrames == 20 && first->sourceStartFrame == 5 && second->startFrame == 80 && second->sourceStartFrame == 25 &&
              second->disabled && second->colour == 3 && second->fadeInFrames == 4,
          text("Added, split, moved, changed"));
    check(timeline.clips().size() == 4 && timeline.markers().size() == 1 && timeline.trackById(first->trackId)->name == "V2", text("Its sound went along."));
    const QJsonObject told = TimelineScript::describe(timeline);
    check(told.value("clips").toArray().size() == 4 && told.value("clips").toArray().at(0).toObject().value("track").toString().endsWith(QLatin1Char('2')), text("As it is told"));

    const int id = first->id;
    const QJsonObject refusals[] = {{{"do", "fly"}},
                                    {},
                                    {{"do", add}, {"media", "nothing"}},
                                    {{"do", add}, {"media", "film"}, {"start", -1}},
                                    {{"do", add}, {"media", "film"}, {"start", 1.5}},
                                    {{"do", add}, {"media", "film"}, {"source_start", 100}},
                                    {{"do", add}, {"media", "film"}, {"duration", 101}},
                                    {{"do", add}, {"media", "still"}, {"track", "A1"}},
                                    {{"do", add}, {"media", "film"}, {"track", "V99"}},
                                    {{"do", "move"}, {"clip", 9999}, {"start", 0}},
                                    {{"do", "move"}, {"clip", id}, {"start", 70}},
                                    {{"do", "move"}, {"clip", id}, {"start", 0}, {"track", "A1"}},
                                    {{"do", "move"}, {"clip", "$0"}, {"start", 0}},
                                    {{"do", "trim"}, {"clip", id}, {"end", 1000}},
                                    {{"do", "trim"}, {"clip", id}, {"start", 2}},
                                    {{"do", "split"}, {"clip", id}, {"frame", 10}},
                                    {{"do", "set"}, {"clip", id}, {"speed", 0}},
                                    {{"do", "set"}, {"clip", id}, {"enabled", 1}},
                                    {{"do", "set"}, {"clip", id}, {"fades", QJsonArray{15, 15}}},
                                    {{"do", "set"}, {"clip", id}, {"transition", QJsonObject{{"kind", "none"}, {"frames", 1}}}},
                                    {{"do", "set"}, {"clip", id}, {"transition", QJsonObject{{"frames", 10}}}},
                                    {{"do", "remove"}, {"clips", id}},
                                    {{"do", "remove"}, {"clips", QJsonArray{id, 9999}}},
                                    {{"do", "unmark"}, {"frame", 13}}};
    for (const QJsonObject& each : refusals) {
        TimelineModel copy = timeline;
        if (!refused([&] { TimelineScript::edit(copy, list({each}), source); })) {
            check(false, text("Not refused: ") + QString::fromUtf8(QJsonDocument(each).toJson(QJsonDocument::Compact)));
        }
    }
    timeline.setTrackSwitch(first->trackId, TrackSwitch::Locked, true);
    check(refused([&] { TimelineScript::edit(timeline, list({{{"do", "set"}, {"clip", id}, {"colour", 1}}}), source); }), text("A locked track"));
}

void graphEdits() {
    EffectStack graph;
    const QJsonArray made = GraphScript::edit(graph,
                                              list({{{"do", "add"}, {"effect", "blur.gaussian"}},
                                                    {{"do", "set"}, {"node", "$0"}, {"parameter", "radius"}, {"value", 7}},
                                                    {{"do", "add"}, {"effect", "transform.transform"}},
                                                    {{"do", "set"}, {"node", "$2"}, {"parameter", "translateX"}, {"value", 0}, {"frame", 0}},
                                                    {{"do", "set"}, {"node", "$2"}, {"parameter", "translateX"}, {"value", 0.5}, {"frame", 10}}}),
                                              100);
    require(made.size() == 5 && graph.isConnected() && graph.renderPath().size() == 2, text("Two nodes on the path"));
    const EffectInstance& moved = graph.instances()[1];
    EffectContext context;
    context.sourceFrame = 105;
    const std::vector<EffectParameter> parameters = EffectCatalog::instance().find(moved.effectId)->parameters();
    std::size_t at = 0;
    for (const EffectParameter& parameter : parameters) {
        if (parameter.id == QLatin1String("translateX")) {
            break;
        }
        at += static_cast<std::size_t>(parameter.floatCount());
    }
    const float half = graph.valuesOf(moved, context)[at];
    check(half > 0.2F && half < 0.3F, text("Keys count from the start of the clip."));
    const QJsonObject told = GraphScript::describe(graph);
    const QJsonObject blur = told.value("nodes").toArray().at(0).toObject();
    check(blur.value("parameters").toObject().value("radius").toDouble() == 7.0 && told.value("nodes").toArray().at(1).toObject().value("animated").toArray().contains(text("translateX")) &&
              told.value("output") == made.at(2),
          text("As it is told"));
    const int node = made.at(0).toInt();
    const int last = made.at(2).toInt();
    const QJsonObject refusals[] = {{{"do", "add"}, {"effect", "no.such"}},
                                    {{"do", "remove"}, {"node", 777}},
                                    {{"do", "set"}, {"node", node}, {"parameter", "none"}, {"value", 1}},
                                    {{"do", "set"}, {"node", node}, {"parameter", "radius"}, {"value", -1e9}},
                                    {{"do", "set"}, {"node", node}, {"parameter", "radius"}, {"value", "wide"}},
                                    {{"do", "set"}, {"node", last}, {"parameter", "translateX"}, {"value", 1}},
                                    {{"do", "connect"}, {"source", last}, {"target", node}},
                                    {{"do", "connect"}, {"source", "in"}, {"target", node}, {"port", "Nose"}}};
    for (const QJsonObject& each : refusals) {
        EffectStack copy = graph;
        if (!refused([&] { GraphScript::edit(copy, list({each}), 0); })) {
            check(false, text("Not refused: ") + QString::fromUtf8(QJsonDocument(each).toJson(QJsonDocument::Compact)));
        }
    }
    check(GraphScript::catalog().size() == static_cast<qsizetype>(EffectCatalog::instance().all().size()), text("The nodes there are"));
}

// --- The process ----------------------------------------------------------------

struct Bench {
    QString output;
    QString errors;
    ScriptRunner runner{{[](const QString& call, const QJsonObject& arguments, QString* error) -> QJsonValue {
                             if (call != QLatin1String("echo")) {
                                 *error = text("no such call");
                             }
                             return arguments.value("value");
                         },
                         [this](const QString& text, bool error) { (error ? errors : output) += text; }, [] {}}};

    // Not qWaitFor(): that sleeps between two looks and would be what is measured.
    bool done(int limit = 20000) {
        QElapsedTimer clock;
        clock.start();
        while (runner.isRunning() && clock.elapsed() < limit) {
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 50);
        }
        return !runner.isRunning();
    }
    QString run(const char* code) {
        output.clear();
        errors.clear();
        runner.run(text(code));
        require(done(), text("It ends: ") + text(code));
        return output;
    }
};

void process(const QDir& folder) {
    Bench bench;
    QElapsedTimer clock;
    clock.start();
    check(bench.run("1 + 1") == text("2\n"), text("The value of an expression: ") + bench.output + bench.errors);
    std::printf("Python: %s, first answer after %lld ms\n", qPrintable(ScriptRunner::python()), static_cast<long long>(clock.elapsed()));
    bench.run("x = 'Größe ☃'");
    check(bench.run("print(x)\nx") == text("Größe ☃\n'Größe ☃'\n"), text("Variables stay, any letters"));
    check(bench.run("yosu._call('echo', value=[1, {'a': None}, 'é'])").contains(text("[1, {'a': None}, 'é']")), text("Values there and back"));
    bench.run("yosu._call('nothing')");
    check(bench.errors.contains(text("yosu.Error: no such call")) && bench.errors.contains(text("<console>")) && !bench.errors.contains(text("_serve")), text("An error of the program: ") + bench.errors);
    bench.run("def f(:");
    check(bench.errors.contains(text("SyntaxError")), text("A mistake in the script"));
    bench.run("import os; os.write(1, b'raw\\n'); import subprocess, sys; subprocess.run([sys.executable, '-c', 'print(5)'])");
    check(QTest::qWaitFor([&] { return bench.errors.contains(text("raw")) && bench.errors.contains(text("5")); }, 5000), text("What bypasses print() does not harm the messages: ") + bench.errors);
    bench.run("input()");
    check(bench.errors.contains(text("EOFError")), text("Nothing to read"));
    bench.run("import threading\nfor i in range(8): threading.Thread(target=lambda: [yosu._call('echo', value=n) for n in range(50)]).start()");
    check(bench.run("print('after')").contains(text("after")), text("Threads of a script share the line."));

    // The questions one after the other.
    clock.start();
    bench.run("for i in range(2000): yosu._call('echo', value=i)");
    std::printf("Python: a question and its answer %.3f ms\n", static_cast<double>(clock.nsecsElapsed()) * 1e-6 / 2000.0);

    // A flood does not hold up the program, a loop without end stops at once.
    double longest = 0.0;
    QElapsedTimer beat;
    QTimer timer;
    beat.start();
    QObject::connect(&timer, &QTimer::timeout, [&] {
        longest = std::max(longest, static_cast<double>(beat.nsecsElapsed()) * 1e-6);
        beat.start();
    });
    timer.start(1);
    bench.output.clear();
    bench.runner.run(text("while True: print('x' * 100)"));
    QEventLoop loop;
    QTimer::singleShot(1000, &loop, &QEventLoop::quit);
    loop.exec();
    timer.stop();
    const qsizetype printed = bench.output.size();
    clock.start();
    bench.runner.stop();
    const double stopped = static_cast<double>(clock.nsecsElapsed()) * 1e-6;
    std::printf("Python: %.1f MB printed in a second, longest pause of the program %.1f ms, stopped in %.1f ms\n", static_cast<double>(printed) * 1e-6, longest, stopped);
    check(printed > 100000 && longest < 60.0 && stopped < 60.0 && !bench.runner.isRunning(), text("A flood"));
    check(bench.run("'x' in globals()") == text("False\n"), text("Begins anew"));

    // It ends by itself, or with another one waiting.
    bench.errors.clear();
    bench.runner.run(text("import os; os._exit(3)"));
    bench.runner.run(text("print('lost')"));
    check(bench.done() && bench.errors.contains(text("(3)")), text("Python went away: ") + bench.errors);
    check(bench.run("2 * 3") == text("6\n"), text("And comes back"));

    // Files.
    write(folder.filePath(text("beside.py")), "name = 'module beside'\n");
    write(folder.filePath(text("Größe 1.py")), "import beside, sys, os\nprint(beside.name, os.path.basename(__file__), __name__)\nraise SystemExit('enough')\n");
    bench.output.clear();
    bench.errors.clear();
    bench.runner.runFile(folder.filePath(text("Größe 1.py")));
    check(bench.done() && bench.output == text("module beside Größe 1.py __main__\n") && bench.errors == text("enough\n"), text("A file: ") + bench.output + bench.errors);
    bench.runner.runFile(folder.filePath(text("none.py")));
    check(bench.done() && bench.errors.contains(text("FileNotFoundError")), text("One that is not there"));

    const QString broken = folder.filePath(text("python.exe"));
    write(broken, "nothing");
    ScriptRunner::choosePython(broken);
    Bench without;
    without.runner.run(text("1"));
    check(without.done() && !without.errors.isEmpty(), text("A Python that is none: ") + without.errors);
    ScriptRunner::choosePython({});
}

// --- The program ----------------------------------------------------------------

struct Window {
    MainWindow window;
    QPlainTextEdit* output = window.findChild<QPlainTextEdit*>(text("scriptOutput"));
    QPlainTextEdit* input = window.findChild<QPlainTextEdit*>(text("scriptInput"));
    QPushButton* stop = window.findChild<QPushButton*>(text("scriptStop"));
    TimelineWidget* timeline = nullptr;

    Window() {
        window.resize(1280, 800);
        window.show();
        for (QWidget* each : window.findChildren<QWidget*>()) {
            if (auto* found = dynamic_cast<TimelineWidget*>(each)) {
                timeline = found;
            }
        }
        require(output && input && stop && timeline, text("The console and the timeline"));
        window.findChild<QDockWidget*>(text("scriptDock"))->show();
    }
    QString run(const QString& code, int limit = 60000) {
        output->clear();
        input->setPlainText(code);
        QTest::keyClick(input, Qt::Key_Return);
        require(QTest::qWaitFor([this] { return !stop->isEnabled(); }, limit), text("It ends: ") + output->toPlainText());
        return output->toPlainText().section(QLatin1Char('\n'), code.count(QLatin1Char('\n')) + 1);
    }
};

void program(const QDir& folder) {
    const QString film = folder.filePath(text("film one.mov"));
    require(fxtest::writeCodedClip(film, ExportCodec::ProRes422Proxy, QSize(320, 180), 60), text("A clip of 60 frames"));
    Window window;
    const auto quoted = [](const QString& path) { return QStringLiteral("r'%1'").arg(path); };
    check(window.run(text("p = yosu.project()\nf = p.import_media(%1)[0]\nt = p.timeline\nc = t.add_clip(f, 'V1', 0, duration=40)\nt.frames, c.duration, len(t.clips)").arg(quoted(film)))
              .startsWith(text("(40, 40")),
          text("A clip: ") + window.output->toPlainText());
    require(!window.timeline->clips().empty(), text("On the timeline"));
    // A broken picture is an error of the script, never a window that waits for a click.
    const QString broken = folder.filePath(text("broken.png"));
    QFile file(broken);
    require(file.open(QIODevice::WriteOnly) && file.write("no picture") > 0, broken);
    file.close();
    check(window.run(text("try:\n    p.import_media(%1)\nexcept yosu.Error as e:\n    print('refused', e)\n").arg(quoted(broken)), 5000).contains(text("refused Could not read")),
          text("A broken picture: ") + window.output->toPlainText());
    // The path as Python writes it on this system, and as a pathlib.Path.
    check(window.run(text("import pathlib\nw = pathlib.Path(f)\na = t.add_clip(str(w), 'V2', 0, duration=5, audio=False)\nb = t.add_clip(w, 'V2', 10, duration=5, audio=False)\ng = (a.media == f, b.media == f)\na.remove()\nb.remove()\ng")).startsWith(text("(True, True)")),
          text("Paths of the system: ") + window.output->toPlainText());
    check(window.run(text("h = c.split(20)\nh.speed = 0.5\nh.move(100)\nb = c.graph.add('blur.gaussian')\nb['radius'] = 3\nb['radius'], c.graph.connected, h.start, h.speed")).startsWith(text("(3, True, 100, 0.5)")) ||
              window.output->toPlainText().contains(text("(3.0, True, 100, 0.5)")),
          text("Split, moved, a node: ") + window.output->toPlainText());

    // One step of Undo for many edits, none for those that fail.
    const std::size_t clips = window.timeline->clips().size();
    window.run(text("t.apply([{'do': 'add', 'media': f, 'track': 'V1', 'start': 300 + 60 * i} for i in range(100)], 'Hundred')"));
    check(window.timeline->clips().size() >= clips + 100 && window.timeline->history().undoLabel() && *window.timeline->history().undoLabel() == text("Hundred"), text("A hundred at once"));
    window.run(text("p.undo()"));
    check(window.timeline->clips().size() == clips, text("And away with one step"));
    check(window.run(text("t.apply([{'do': 'remove', 'clips': [c.id]}, {'do': 'remove', 'clips': [c.id]}])")).contains(text("yosu.Error")) && window.timeline->clips().size() == clips,
          text("All or none"));

    // A window that asks something is not worked behind.
    QDialog question(&window.window);
    question.setModal(true);
    question.show();
    check(window.run(text("t.add_marker(3)")).contains(text("busy")), text("Busy: ") + window.output->toPlainText());
    question.close();

    // Timelines, saving, opening.
    const QString saved = folder.filePath(text("made by script"));
    check(window.run(text("n = p.add_timeline('Wide', 23.976, (640, 360))\nn.add_clip(f, 'V1')\np.save(%1)\nn.rate, n.size, p.changed, [x.name for x in p.timelines]").arg(quoted(saved)))
              .contains(text("((24000, 1001), (640, 360), False, ['Timeline 1', 'Wide'])")),
          text("Another timeline: ") + window.output->toPlainText());
    check(window.run(text("t.add_marker(5)\np.new()")).contains(text("not saved")), text("Changes are not lost by mistake."));
    check(window.run(text("p.open(p.path, discard_changes=True)\nlen(p.timelines), p.changed")).startsWith(text("(2, False)")), text("Opened again: ") + window.output->toPlainText());
    check(window.run(text("p.open(%1)").arg(quoted(film))).contains(text("yosu.Error")), text("That is no project."));

    // Exports: two one after the other, the second of another timeline.
    const QString first = folder.filePath(text("first.mkv"));
    const QString second = folder.filePath(text("second.mkv"));
    window.run(text("a = yosu.render(%1, codec='ffv1', size=(320, 180), timeline=p.timelines[1])\nb = yosu.render(%2, codec='ffv1', size=(320, 180), timeline=p.timelines[1])\n"
                    "p.timelines[1].remove_clips(p.timelines[1].clips)\nb.wait()\nprint(a.state, b.state, a.progress)")
                   .arg(quoted(first), quoted(second)));
    check(window.output->toPlainText().contains(text("done done 1")), text("Two exports: ") + window.output->toPlainText());
    VideoMetadata metadata;
    check(VideoProbe::read(second, &metadata) && std::abs(metadata.frameCount - 60) <= 1, text("As the timeline was then: %1 frames").arg(metadata.frameCount));
    check(window.run(text("yosu.render(%1, codec='h264')").arg(quoted(film))).contains(text("yosu.Error")), text("Not over the footage"));
    check(window.run(text("yosu.render(%1, codec='mpeg1')").arg(quoted(first))).contains(text("There is no codec")), text("An unknown codec"));

    // The window closes over a script that never ends.
    window.input->setPlainText(text("while True: pass"));
    QTest::keyClick(window.input, Qt::Key_Return);
    QTest::qWait(100);
    check(window.stop->isEnabled(), text("It runs"));
}

} // namespace

void extensiontests::testPython() {
    timelineEdits();
    graphEdits();
    QTemporaryDir directory;
    require(directory.isValid(), text("A folder"));
    if (ScriptRunner::python().isEmpty()) {
        std::printf("Python: none installed, the scripts were not run\n");
        return;
    }
    process(QDir(directory.path()));
    program(QDir(directory.path()));
}
