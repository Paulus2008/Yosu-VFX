// Control surfaces without one: the messages of a Mackie Control and of the Tangent
// Hub byte by byte, the way to the grade and the mix, and the whole program at a Hub
// this test plays.

#include "HdrSuites.h"

#include "../Support/TestCheck.h"
#include "../Support/StartingTracks.h"
#include "App/Color/ColorPanel.h"
#include "App/ControlSurfaces/SurfaceActions.h"
#include "App/MainWindow.h"
#include "App/Timeline/TimelineWidget.h"
#include "backend/ControlSurface/MackieProtocol.h"
#include "backend/ControlSurface/MidiPort.h"
#include "backend/ControlSurface/SurfaceInbox.h"
#include "backend/ControlSurface/TangentHub.h"
#include "backend/Effects/Catalog/EffectCatalog.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QXmlStreamReader>
#include <QtEndian>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <thread>

using fxtest::check;
using fxtest::require;
using Control = SurfaceControl;
using Kind = SurfaceEvent::Kind;

namespace {

QString text(const char* value) { return QString::fromUtf8(value); }

bool is(const std::optional<SurfaceEvent>& event, Control control, Kind kind, float value = 0.0F) {
    return event && event->control == control && event->kind == kind && std::abs(event->value - value) < 1e-4F;
}

void controls() {
    // The one source of the limits is the catalog.
    const EffectDefinition* definition = EffectCatalog::instance().find(ColorCorrection::effectId());
    const std::map<QString, Control> same{{text("lift"), Control::Lift},         {text("power"), Control::Gamma},         {text("slope"), Control::Gain},
                                          {text("offset"), Control::Offset},     {text("exposure"), Control::Exposure},   {text("contrast"), Control::Contrast},
                                          {text("pivot"), Control::Pivot},       {text("saturation"), Control::Saturation}, {text("softClip"), Control::SoftClip}};
    for (const EffectParameter& parameter : definition->parameters()) {
        if (const auto found = same.find(parameter.id); found != same.end()) {
            const SurfaceRange& range = surfaceRange(found->second);
            const float neutral = parameter.kind == EffectParameter::Kind::Color ? parameter.defaultColor[0] : parameter.defaultValue;
            check(range.least == parameter.minimum && range.most == parameter.maximum && range.neutral == neutral,
                  text("Limits of %1: %2 to %3").arg(parameter.id).arg(parameter.minimum).arg(parameter.maximum));
        }
    }
    check(surfaceRange(Control::Fader1).least == AudioMix::MinimumGainDb && surfaceRange(Control::MasterFader).most == AudioMix::MaximumGainDb, text("Limits of the faders"));
    check(QLatin1String(surfaceRange(Control::Fader8).name) == QLatin1String("Fader") && QLatin1String(surfaceRange(Control::Pan8).name) == QLatin1String("Pan") &&
              QLatin1String(surfaceRange(Control::Solo8).name) == QLatin1String("Solo") && QLatin1String(surfaceRange(Control::Jog).name) == QLatin1String("Jog") &&
              QLatin1String(surfaceRange(Control::BankLeft).name) == QLatin1String("Bank <") && QLatin1String(surfaceRange(Control::GradeKey).name) == QLatin1String("Key"),
          text("Names by control"));

    // Grade.
    ColorCorrection grade;
    check(SurfaceActions::apply({Control::GainX, Kind::Turn, 0.5F}, &grade) && std::abs(SurfaceActions::gradeValue(grade, Control::GainX) - 0.5F) < 1e-5F &&
              std::abs(SurfaceActions::gradeValue(grade, Control::Gain) - 1.0F) < 1e-5F && grade.slope[0] != grade.slope[1],
          text("A ball moves the colour, not the brightness."));
    SurfaceActions::apply({Control::GainY, Kind::Turn, 5.0F}, &grade);
    check(std::hypot(SurfaceActions::gradeValue(grade, Control::GainX), SurfaceActions::gradeValue(grade, Control::GainY)) < 1.0001F, text("The puck stays in the wheel."));
    SurfaceActions::apply({Control::GainX, Kind::Reset}, &grade);
    SurfaceActions::apply({Control::GainY, Kind::Reset}, &grade);
    check(std::abs(grade.slope[0] - 1.0F) < 1e-5F && std::abs(grade.slope[2] - 1.0F) < 1e-5F, text("Reset"));
    check(SurfaceActions::apply({Control::Exposure, Kind::Turn, 100.0F}, &grade) && grade.exposureStops == surfaceRange(Control::Exposure).most &&
              !SurfaceActions::apply({Control::Exposure, Kind::Turn, 1.0F}, &grade) && !SurfaceActions::apply({Control::Exposure, Kind::Turn, NAN}, &grade) &&
              !SurfaceActions::apply({Control::Fader1, Kind::Turn, 1.0F}, &grade),
          text("At the end, not a number, not a grade"));

    // Mix, with and without keys.
    AudioTrackMix track;
    check(SurfaceActions::apply({stripControl(Control::Fader1, 3), Kind::Set, -12.0F}, &track, 10) && track.gain.at(0) == -12.0F &&
              SurfaceActions::apply({stripControl(Control::Mute1, 3), Kind::Press}, &track, 10) && track.mute && !track.solo &&
              SurfaceActions::apply({stripControl(Control::Pan1, 3), Kind::Turn, -2.0F}, &track, 10) && track.pan == -1.0F && SurfaceActions::stripOf(Control::Solo8) == 7 &&
              SurfaceActions::stripOf(Control::Jog) == -1,
          text("A strip"));
    track.gain.toggleKey(0);
    SurfaceActions::apply({Control::Fader1, Kind::Set, 0.0F}, &track, 50);
    check(track.gain.hasKey(50) && track.gain.at(0) == -12.0F, text("A fader with keys sets one."));
}

void inbox() {
    int woken = 0;
    SurfaceInbox box([&] { ++woken; });
    box.put({Control::Lift, Kind::Turn, 0.1F});
    box.put({Control::Gain, Kind::Turn, 0.5F});
    box.put({Control::Lift, Kind::Turn, 0.2F});
    box.put({Control::Undo, Kind::Press});
    box.put({Control::Undo, Kind::Press});
    box.put({Control::Lift, Kind::Turn, 0.4F});
    box.put({Control::Fader1, Kind::Set, -3.0F});
    box.put({Control::Fader1, Kind::Set, -5.0F});
    const std::vector<SurfaceEvent> events = box.take();
    check(woken == 1 && events.size() == 6 && std::abs(events[0].value - 0.3F) < 1e-6F && events[1].control == Control::Gain && events[2].control == Control::Undo &&
              events[3].control == Control::Undo && events[4].value == 0.4F && events[5].value == -5.0F && box.take().empty(),
          text("Turns are bundled, buttons keep their place: %1").arg(events.size()));
    // From another thread, faster than anybody turns.
    std::thread hand([&] {
        for (int index = 0; index < 20000; ++index) {
            box.put({Control::Lift, Kind::Turn, 1.0F});
            if (index % 500 == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
    });
    double sum = 0.0;
    QElapsedTimer clock;
    clock.start();
    while (sum < 20000.0 && clock.elapsed() < 5000) {
        for (const SurfaceEvent& event : box.take()) {
            sum += static_cast<double>(event.value);
        }
    }
    hand.join();
    check(sum == 20000.0, text("Nothing is lost: %1").arg(sum));
}

void mackie() {
    for (int position = 0; position <= 16383; position += 7) {
        require(std::abs(MackieProtocol::positionOf(MackieProtocol::decibelsOf(position)) - position) <= 1, text("Fader law at %1").arg(position));
    }
    check(MackieProtocol::decibelsOf(0) == -60.0F && MackieProtocol::decibelsOf(16383) == 10.0F && MackieProtocol::positionOf(24.0F) == 16383 && MackieProtocol::positionOf(NAN) == 0,
          text("Ends of the fader"));
    MackieProtocol desk;
    check(is(desk.receive(0xE2, 0x7F, 0x7F), stripControl(Control::Fader1, 2), Kind::Set, 10.0F) && is(desk.receive(0xE8, 0, 0), Control::MasterFader, Kind::Set, -60.0F) &&
              is(desk.receive(0x90, 0x5E, 0x7F), Control::PlayPause, Kind::Press) && !desk.receive(0x90, 0x5E, 0) && !desk.receive(0x80, 0x5E, 0x40) &&
              is(desk.receive(0xB0, 0x3C, 0x03), Control::Jog, Kind::Turn, 3.0F) && is(desk.receive(0xB0, 0x3C, 0x42), Control::Jog, Kind::Turn, -2.0F) &&
              is(desk.receive(0xB0, 0x11, 0x41), stripControl(Control::Pan1, 1), Kind::Turn, -0.02F) && is(desk.receive(0x90, 0x13, 0x7F), stripControl(Control::Mute1, 3), Kind::Press) &&
              !desk.receive(0xE9, 1, 1) && !desk.receive(0xF8, 0, 0) && !desk.receive(0x90, 0x7F, 0x7F),
          text("What the desk says"));
    SurfaceState state;
    state[Control::Fader1] = 0.0F;
    state[Control::Pan1] = 1.0F;
    state[Control::Mute1] = 1.0F;
    state[Control::MasterFader] = 10.0F;
    state.names[0] = text("Döalog long");
    state.timecode = text("01:02:03:04");
    std::vector<MackieProtocol::Bytes> all = desk.show(state);
    const auto has = [&](const MackieProtocol::Bytes& message) { return std::find(all.begin(), all.end(), message) != all.end(); };
    const int unity = MackieProtocol::positionOf(0.0F);
    check(has({0xE0, static_cast<std::uint8_t>(unity & 0x7F), static_cast<std::uint8_t>(unity >> 7)}) && has({0xE8, 0x7F, 0x7F}) && has({0x90, 0x10, 0x7F}) && has({0xB0, 0x30, 0x1B}) &&
              has({0xB0, 0x40, '4'}) && has({0xB0, 0x42, '3' | 0x40}),
          text("What the desk shows"));
    const auto line = std::find_if(all.begin(), all.end(), [](const auto& message) { return message[0] == 0xF0; });
    require(line != all.end(), text("The display"));
    bool plain = line->back() == 0xF7;
    for (std::size_t index = 1; index + 1 < line->size(); ++index) {
        plain = plain && (*line)[index] < 0x80;
    }
    check(plain && (*line)[7] == 'D' && (*line)[8] == '?' && line->size() == 7 + 112 + 1, text("Text of seven bits"));
    check(desk.show(state).empty(), text("Nothing changed, nothing is sent."));
    // A hand on the fader: the motor lets go.
    desk.receive(0x90, 0x68, 0x7F);
    state[Control::Fader1] = -20.0F;
    all = desk.show(state);
    check(all.empty(), text("Not against the finger"));
    desk.receive(0x90, 0x68, 0);
    all = desk.show(state);
    check(all.size() == 1 && all[0][0] == 0xE0, text("Then it follows."));
    // The pots on the grade.
    desk.receive(0x90, 0x2C, 0x7F);
    check(desk.potsGrade() && is(desk.receive(0xB0, 0x14, 0x05), Control::Exposure, Kind::Turn, 0.1F) && is(desk.receive(0x90, 0x24, 0x7F), Control::Exposure, Kind::Reset), text("The grade on the pots"));
    MidiPort::inputs();
    MidiPort::outputs();
    QString error;
    check(!MidiPort::open(text("no such device"), {}, [](auto, auto, auto) {}, &error) && !error.isEmpty(), text("A device that is not there"));
}

QByteArray number(quint32 value) {
    QByteArray bytes(4, '\0');
    qToBigEndian(value, bytes.data());
    return bytes;
}
QByteArray number(float value) {
    quint32 raw = 0;
    std::memcpy(&raw, &value, 4);
    return number(raw);
}
QByteArray framed(const QByteArray& commands) { return number(static_cast<quint32>(commands.size())) + commands; }
quint32 idOf(Control control) { return 0x00100000U + static_cast<quint32>(control); }

void tangent() {
    std::vector<SurfaceEvent> events;
    std::vector<Control> asked;
    int panels = -1;
    const TangentProtocol::Handlers handlers{[&](const SurfaceEvent& event) { events.push_back(event); }, [&](int count) { panels = count; }, [&](Control control) { asked.push_back(control); }};
    // Everything there is, several commands in a message, in pieces of every size.
    const QByteArray stream = framed(number(1U) + number(6U) + number(2U) + number(0x0AU) + number(7U) + number(0x11U) + number(8U)) +
                              framed(number(2U) + number(idOf(Control::GammaX)) + number(0.25F) + number(9U) + number(0x00010001U) + number(8U) + number(idOf(Control::Stop)) +
                                     number(11U) + number(idOf(Control::Stop)) + number(10U) + number(static_cast<quint32>(-3)) + number(0U)) +
                              framed(number(3U) + number(idOf(Control::Gamma)) + number(4U) + number(idOf(Control::Gain)) + number(0x30U) + QByteArray(24, 'x') + number(0x33U) +
                                     QByteArray(12, 'x') + number(5U) + QByteArray(8, 'x') + number(8U) + number(idOf(Control::PlayForward))) +
                              framed(number(0x7777U) + QByteArray(9, 'x')) + framed(number(8U) + number(0x12345678U)) + framed(number(2U) + number(idOf(Control::Gain)) + number(NAN)) +
                              framed(number(8U) + number(idOf(Control::MarkIn)));
    for (const int piece : {1, 3, 7, 1000}) {
        events.clear();
        asked.clear();
        TangentProtocol protocol;
        bool good = true;
        for (qsizetype at = 0; at < stream.size(); at += piece) {
            good = good && protocol.receive(stream.mid(at, piece), handlers);
        }
        check(good && panels == 2 && events.size() == 6 && is(events[0], Control::GammaX, Kind::Turn, 0.25F) && is(events[1], Control::Stop, Kind::Press) &&
                  is(events[2], Control::Jog, Kind::Turn, -3.0F) && is(events[3], Control::Gamma, Kind::Reset) && is(events[4], Control::PlayForward, Kind::Press) &&
                  is(events[5], Control::MarkIn, Kind::Press) && asked == std::vector<Control>{Control::Gain},
              text("Pieces of %1: %2 events").arg(piece).arg(events.size()));
    }
    TangentProtocol broken;
    check(!broken.receive(QByteArray("HTTP/1.1 200 OK"), handlers), text("Another service at the port"));
    TangentProtocol shortened;
    check(!shortened.receive(framed(number(1U) + number(6U) + number(0xFFFFFFFFU)), handlers), text("More panels than there are bytes"));

    // The files: well formed, every id a control or a function of the Hub.
    const std::vector<TangentProtocol::File> files = TangentProtocol::files();
    std::set<QString> known;
    int mapped = 0;
    for (const TangentProtocol::File& file : files) {
        QXmlStreamReader xml(file.content);
        std::set<QString> places;
        while (!xml.atEnd()) {
            if (xml.readNext() != QXmlStreamReader::StartElement) {
                continue;
            }
            if (xml.name() == QStringLiteral("Parameter") || xml.name() == QStringLiteral("Action")) {
                check(known.insert(xml.attributes().value(QStringLiteral("id")).toString()).second, text("An id twice"));
            } else if (xml.name() == QStringLiteral("Bank")) {
                places.clear();
            } else if (xml.name() == QStringLiteral("Control")) {
                check(places.insert(xml.attributes().value(QStringLiteral("type")).toString() + xml.attributes().value(QStringLiteral("number")).toString()).second,
                      text("%1: a control of the panel twice").arg(file.name));
            } else if (xml.name() == QStringLiteral("Key")) {
                const QString key = xml.readElementText();
                ++mapped;
                check(known.count(key) == 1 || key.startsWith(QStringLiteral("0x80")) || key.startsWith(QStringLiteral("0x81")), text("%1 maps %2").arg(file.name, key));
            }
        }
        check(!xml.hasError(), file.name + QStringLiteral(": ") + xml.errorString());
    }
    check(files.size() == 7 && files[0].name == QStringLiteral("controls.xml") && known.size() == SurfaceControlCount - 1 && mapped > 100, text("%1 controls").arg(known.size()));
}

// The Hub, as far as the program sees it.
struct FakeHub {
    QTcpServer server;
    QTcpSocket* program = nullptr;
    QByteArray bytes;
    QString folder;
    std::map<quint32, float> values;

    bool listen(quint16 port) { return server.listen(QHostAddress::LocalHost, port); }
    void read() {
        if (!program && (program = server.nextPendingConnection())) {
            program->write(framed(number(1U) + number(6U) + number(1U) + number(0x11U) + number(1U)));
        }
        if (!program) {
            return;
        }
        bytes += program->readAll();
        while (bytes.size() >= 4 && bytes.size() >= 4 + qFromBigEndian<qint32>(bytes.constData())) {
            const QByteArray message = bytes.mid(4, qFromBigEndian<qint32>(bytes.constData()));
            bytes.remove(0, 4 + message.size());
            const auto at = [&](qsizetype index) { return qFromBigEndian<quint32>(message.constData() + index); };
            if (at(0) == 0x81) {
                const qsizetype name = at(4);
                folder = QString::fromUtf8(message.mid(12 + name, at(8 + name)));
            } else if (at(0) == 0x82) {
                const quint32 raw = at(8);
                std::memcpy(&values[at(4)], &raw, 4);
            }
        }
    }
    bool wait(const std::function<bool()>& done, int ms = 8000) {
        return QTest::qWaitFor([&] {
            read();
            return done();
        }, ms);
    }
};

void hub() {
    QTemporaryDir folder;
    FakeHub fake;
    require(fake.listen(0), text("A port for the Hub"));
    std::vector<SurfaceEvent> events;
    TangentHub device(folder.filePath(text("a/Tangent")), [&](const SurfaceEvent& event) { events.push_back(event); }, fake.server.serverPort());
    SurfaceState state;
    state[Control::Exposure] = 1.5F;
    device.show(state);
    check(fake.wait([&] { return fake.values.count(idOf(Control::Exposure)) != 0; }) && fake.values.at(idOf(Control::Exposure)) == 1.5F && fake.values.count(idOf(Control::Lift)) == 0 &&
              QFile::exists(fake.folder + QStringLiteral("/controls.xml")) && device.status().contains(QLatin1String("1 panel")),
          text("Greeting, folder and values: %1").arg(device.status()));
    fake.program->write(framed(number(2U) + number(idOf(Control::Lift)) + number(0.1F)));
    check(fake.wait([&] { return events.size() == 1; }) && is(events[0], Control::Lift, Kind::Turn, 0.1F), text("A turn arrives."));
    // The Hub is started again.
    fake.program->abort();
    fake.program = nullptr;
    fake.bytes.clear();
    fake.values.clear();
    check(fake.wait([&] { return fake.values.count(idOf(Control::Exposure)) != 0; }), text("It is found again."));
}

void program() {
    FakeHub fake;
    if (!fake.listen(TangentProtocol::Port)) {
        std::printf("the port of the Tangent Hub is taken: the program is not tried at a Hub\n");
        return;
    }
    QTemporaryDir folder;
    const QString picture = folder.filePath(text("grey.png"));
    QImage image(320, 180, QImage::Format_RGB32);
    image.fill(Qt::gray);
    require(image.save(picture), text("A picture"));
    MainWindow window;
    window.resize(1600, 1000);
    window.show();
    TimelineWidget* timeline = nullptr;
    for (QWidget* widget : window.findChildren<QWidget*>()) {
        timeline = timeline ? timeline : dynamic_cast<TimelineWidget*>(widget);
    }
    require(timeline, text("The timeline"));
    window.importMediaPaths({picture});
    QString error;
    require(timeline->loadClips(QJsonArray{QJsonObject{{text("source"), picture}, {text("trackId"), fxtest::FirstVideoTrack}, {text("startFrame"), 0}, {text("durationFrames"), 96}, {text("sourceStartFrame"), 0}}}, &error), error);
    timeline->seekToFrame(0);
    QAction* open = window.findChild<QAction*>(text("controlSurfacesAction"));
    require(open, text("The menu entry"));
    const auto choose = [&](bool on) {
        QTimer::singleShot(0, &window, [&, on] {
            auto* dialog = QApplication::activeModalWidget();
            auto* box = dialog ? dialog->findChild<QCheckBox*>(text("surfaceTangent")) : nullptr;
            if (box && box->isChecked() != on) {
                box->click();
            }
            if (dialog) {
                dialog->close();
            }
        });
        open->trigger();
    };
    choose(true);
    const auto say = [&](const QByteArray& commands) { fake.program->write(framed(commands)); };
    check(fake.wait([&] { return fake.values.count(idOf(Control::MasterFader)) != 0; }), text("The program greets the Hub."));
    if (fake.program) {
        say(number(2U) + number(idOf(Control::MasterFader)) + number(-6.0F));
        check(fake.wait([&] { return std::abs(fake.values[idOf(Control::MasterFader)] + 6.0F) < 1e-4F; }), text("The master moves and is shown."));
        say(number(10U) + number(12U) + number(0U));
        check(fake.wait([&] { return timeline->playheadFrame() == 12; }), text("The jog wheel: frame %1").arg(timeline->playheadFrame()));
        say(number(8U) + number(idOf(Control::NextEdit)));
        check(fake.wait([&] { return timeline->playheadFrame() == 95; }), text("To the end, the last frame: %1").arg(timeline->playheadFrame()));
        timeline->seekToFrame(5);
        // Not in sight the Color page does not take part.
        auto* color = window.findChild<QWidget*>(text("colorPanel"));
        require(color, text("The Color panel"));
        auto* page = window.findChild<QAbstractButton*>(text("page_color"));
        require(page, text("The button of the Color page"));
        page->click();
        if (color->isVisible()) {
            check(fake.wait([&] { return fake.values.count(idOf(Control::Exposure)) != 0; }), text("The grade is shown."));
            for (int turn = 0; turn < 50; ++turn) {
                say(number(2U) + number(idOf(Control::Exposure)) + number(0.02F));
            }
            check(fake.wait([&] { return std::abs(fake.values[idOf(Control::Exposure)] - 1.0F) < 1e-3F; }) && timeline->timeline().clips()[0].grade &&
                      std::abs(timeline->timeline().clips()[0].grade->stages[0].correction.exposureStops - 1.0F) < 1e-3F,
                  text("Fifty notches of exposure: %1").arg(fake.values[idOf(Control::Exposure)]));
            say(number(8U) + number(idOf(Control::Undo)));
            check(fake.wait([&] { return fake.values[idOf(Control::Exposure)] == 0.0F; }), text("One step back: they were one edit."));
        } else {
            check(false, text("The Color page did not open."));
        }
    }
    choose(false);
}

} // namespace

void hdrtests::testControlSurfaces() {
    controls();
    inbox();
    mackie();
    tangent();
    hub();
    program();
}
