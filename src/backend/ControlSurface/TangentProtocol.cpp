#include "TangentProtocol.h"

#include <QtEndian>

#include <cmath>
#include <cstring>
#include <initializer_list>
#include <utility>

namespace {

using Control = SurfaceControl;
using Kind = SurfaceEvent::Kind;

constexpr quint32 ModeId = 0x00010001;
constexpr quint32 FirstId = 0x00100000; // of a control: this plus its number
constexpr quint32 MostBytes = 1 << 20;  // of a message
// Functions of the Hub itself.
constexpr quint32 Alternative = 0x80000001;
constexpr quint32 NextKnobs = 0x80000002;
constexpr quint32 PreviousKnobs = 0x80000003;
constexpr quint32 NextBalls = 0x80000006;
constexpr quint32 TransportRing = 0x81000001;

enum FromHub : quint32 {
    Greeting = 0x01,
    ParameterChange = 0x02,
    ParameterReset = 0x03,
    ParameterRequest = 0x04,
    MenuChange = 0x05,
    MenuReset = 0x06,
    MenuRequest = 0x07,
    ActionOn = 0x08,
    ModeChange = 0x09,
    Transport = 0x0A,
    ActionOff = 0x0B,
    PanelCapabilities = 0x30,
    ButtonDown = 0x31,
    ButtonUp = 0x32,
    EncoderChange = 0x33,
    DisplayRefresh = 0x34,
    PanelState = 0x35
};
enum ToHub : quint32 { Definition = 0x81, ParameterValue = 0x82, ModeValue = 0x85 };

void append(QByteArray& bytes, quint32 number) {
    char raw[4];
    qToBigEndian(number, raw);
    bytes.append(raw, 4);
}

void append(QByteArray& bytes, const QString& words) {
    const QByteArray raw = words.toUtf8();
    append(bytes, static_cast<quint32>(raw.size()));
    bytes.append(raw);
}

QByteArray message(const QByteArray& commands) {
    QByteArray result;
    append(result, static_cast<quint32>(commands.size()));
    return result + commands;
}

struct Reader {
    const char* at;
    const char* end;

    bool number(quint32* value) {
        if (end - at < 4) {
            return false;
        }
        *value = qFromBigEndian<quint32>(at);
        at += 4;
        return true;
    }
    bool skip(quint64 bytes) {
        if (static_cast<quint64>(end - at) < bytes) {
            return false;
        }
        at += bytes;
        return true;
    }
};

Control controlOf(quint32 id) {
    return id >= FirstId && id < FirstId + SurfaceControlCount ? static_cast<Control>(id - FirstId) : Control::Count;
}

quint32 idOf(Control control) { return FirstId + static_cast<quint32>(control); }

QByteArray hex(quint32 id) { return QByteArrayLiteral("0x") + QByteArray::number(id, 16).rightJustified(8, '0'); }

QByteArray escaped(const QString& words) { return words.toHtmlEscaped().toUtf8(); }

QByteArray nameOf(Control control) {
    QString name = QString::fromLatin1(surfaceRange(control).name);
    for (const Control first : {Control::Fader1, Control::Pan1, Control::Mute1, Control::Solo1}) {
        const int strip = static_cast<int>(control) - static_cast<int>(first);
        if (strip >= 0 && strip < SurfaceStrips) {
            name += QLatin1Char(' ') + QString::number(strip + 1);
        }
    }
    return escaped(name);
}

QByteArray controlsFile() {
    QByteArray xml = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<TangentWave fileType=\"ControlSystem\" fileVersion=\"3.0\">\n"
                     "<Capabilities><Jog enabled=\"true\"/><Shuttle enabled=\"false\"/><StatusDisplay lineCount=\"3\"/></Capabilities>\n"
                     "<DefaultGlobalSettings><KnobSensitivity std=\"3\" alt=\"5\"/><JogDialSensitivity std=\"1\" alt=\"5\"/><TrackerballSensitivity std=\"1\" alt=\"5\"/>"
                     "<TrackerballDialSensitivity std=\"1\" alt=\"5\"/><IndependentPanelBanks enabled=\"false\"/></DefaultGlobalSettings>\n"
                     "<Modes><Mode id=\"" + hex(ModeId) + "\"><Name>Yosu VFX</Name></Mode></Modes>\n<Controls>\n";
    const auto group = [&](const char* title, int from, int to) {
        xml += QByteArrayLiteral("<Group name=\"") + title + "\">\n";
        for (int index = from; index < to; ++index) {
            const auto control = static_cast<Control>(index);
            if (control == Control::Jog) {
                continue; // the transport ring of the Hub
            }
            const QByteArray name = "<Name>" + nameOf(control) + "</Name>";
            if (isButton(control)) {
                xml += "<Action id=\"" + hex(idOf(control)) + "\">" + name + "</Action>\n";
                continue;
            }
            const SurfaceRange& range = surfaceRange(control);
            const auto digits = [](float value) { return QByteArray::number(static_cast<double>(value), 'f', 6); };
            xml += "<Parameter id=\"" + hex(idOf(control)) + "\">" + name + "<MinValue>" + digits(range.least) + "</MinValue><MaxValue>" + digits(range.most) +
                   "</MaxValue><StepSize>" + digits(range.step) + "</StepSize></Parameter>\n";
        }
        xml += "</Group>\n";
    };
    group("Grade", 0, static_cast<int>(Control::Fader1));
    group("Mixer", static_cast<int>(Control::Fader1), static_cast<int>(Control::PlayPause));
    group("Editing", static_cast<int>(Control::PlayPause), static_cast<int>(Control::Count));
    xml += "</Controls>\n<DefaultControls/>\n<ControlBindings>\n";
    const std::pair<const char*, Control> balls[] = {{"Lift", Control::LiftX}, {"Gamma", Control::GammaX}, {"Gain", Control::GainX}, {"Offset", Control::OffsetX}};
    for (const auto& [name, first] : balls) {
        xml += QByteArrayLiteral("<Binding name=\"") + name + "\"><Member id=\"" + hex(idOf(first)) + "\"/><Member id=\"" + hex(idOf(stripControl(first, 1))) + "\"/></Binding>\n";
    }
    return xml + "</ControlBindings>\n</TangentWave>\n";
}

// What a control of a panel does, alone and with the ALT key.
struct Place {
    const char* type; // Button or Encoder
    int number;
    quint32 plain;
    quint32 alternative; // 0: the same
};
struct Bank {
    const char* id;
    std::vector<std::vector<Place>> pages;
};

quint32 id(Control control) { return idOf(control); }

QByteArray mapFile(const char* panel, const std::vector<Bank>& banks) {
    QByteArray xml = QByteArrayLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<TangentWave fileType=\"PanelMap\" fileVersion=\"3.0\">\n<Panels><Panel type=\"") + panel +
                     "\"><Mode id=\"" + hex(ModeId) + "\">\n";
    for (const Bank& bank : banks) {
        xml += QByteArrayLiteral("<ControlBank id=\"") + bank.id + "\">\n";
        for (const std::vector<Place>& page : bank.pages) {
            xml += "<Bank>\n";
            for (const Place& place : page) {
                xml += QByteArrayLiteral("<Control type=\"") + place.type + "\" number=\"" + QByteArray::number(place.number) + "\"><Mapping mode=\"Std\"><Key>" + hex(place.plain) +
                       "</Key></Mapping><Mapping mode=\"Alt\"><Key>" + hex(place.alternative ? place.alternative : place.plain) + "</Key></Mapping></Control>\n";
            }
            xml += "</Bank>\n";
        }
        xml += "</ControlBank>\n";
    }
    return xml + "</Mode></Panel></Panels>\n</TangentWave>\n";
}

// Three balls with their dials; `x`: the number of the x axis, `dial`: of the dial.
std::vector<Place> balls(std::initializer_list<int> x, std::initializer_list<int> dial, std::initializer_list<Control> tones, bool offset) {
    std::vector<Place> places;
    auto d = dial.begin();
    auto tone = tones.begin();
    for (const int at : x) {
        const quint32 first = id(*tone++);
        // With ALT the middle one is the offset.
        const quint32 other = offset && at == *(x.begin() + 1) ? id(Control::OffsetX) : 0;
        places.push_back({"Encoder", at, first, other});
        places.push_back({"Encoder", at + 1, first + 1, other ? other + 1 : 0});
        places.push_back({"Encoder", *d++, first + 2, other ? other + 2 : 0});
    }
    return places;
}

} // namespace

bool TangentProtocol::receive(const QByteArray& bytes, const Handlers& handlers) {
    pending_ += bytes;
    qsizetype done = 0;
    while (pending_.size() - done >= 4) {
        const auto size = qFromBigEndian<quint32>(pending_.constData() + done);
        if (size > MostBytes) {
            return false;
        }
        if (pending_.size() - done - 4 < static_cast<qsizetype>(size)) {
            break;
        }
        Reader read{pending_.constData() + done + 4, pending_.constData() + done + 4 + size};
        done += 4 + static_cast<qsizetype>(size);
        quint32 command = 0;
        while (read.number(&command)) {
            quint32 a = 0;
            quint32 b = 0;
            switch (command) {
            case Greeting:
                if (!read.number(&a) || !read.number(&b) || !read.skip(quint64(b) * 8)) {
                    return false;
                }
                handlers.connected(static_cast<int>(b));
                break;
            case ParameterChange: {
                if (!read.number(&a) || !read.number(&b)) {
                    return false;
                }
                float change = 0.0F;
                std::memcpy(&change, &b, sizeof(change));
                const Control control = controlOf(a);
                if (control != Control::Count && !isButton(control) && std::isfinite(change)) {
                    handlers.event({control, Kind::Turn, change});
                }
                break;
            }
            case ParameterReset:
            case ParameterRequest:
            case ActionOn: {
                if (!read.number(&a)) {
                    return false;
                }
                const Control control = controlOf(a);
                if (control == Control::Count || isButton(control) != (command == ActionOn)) {
                    break;
                }
                if (command == ParameterRequest) {
                    handlers.asked(control);
                } else {
                    handlers.event({control, command == ActionOn ? Kind::Press : Kind::Reset, 0.0F});
                }
                break;
            }
            case Transport:
                if (!read.number(&a) || !read.number(&b)) {
                    return false;
                }
                if (a != 0) {
                    handlers.event({Control::Jog, Kind::Turn, static_cast<float>(static_cast<qint32>(a))});
                }
                break;
            // Known, of no use here; how long they are matters.
            case MenuReset:
            case MenuRequest:
            case ModeChange:
            case ActionOff:
            case DisplayRefresh:
                if (!read.skip(4)) {
                    return false;
                }
                break;
            case MenuChange:
            case ButtonDown:
            case ButtonUp:
            case PanelState:
                if (!read.skip(8)) {
                    return false;
                }
                break;
            case EncoderChange:
                if (!read.skip(12)) {
                    return false;
                }
                break;
            case PanelCapabilities:
                if (!read.skip(24)) {
                    return false;
                }
                break;
            default:
                read.at = read.end; // of a newer Hub: the rest of this message
                break;
            }
        }
    }
    pending_.remove(0, done);
    return true;
}

QByteArray TangentProtocol::define(const QString& application, const QString& folder) {
    QByteArray commands;
    append(commands, Definition);
    append(commands, application);
    append(commands, folder);
    append(commands, QString());
    return message(commands);
}

QByteArray TangentProtocol::value(SurfaceControl control, float value) {
    QByteArray commands;
    append(commands, ParameterValue);
    append(commands, idOf(control));
    quint32 raw = 0;
    std::memcpy(&raw, &value, sizeof(raw));
    append(commands, raw);
    append(commands, quint32(value == surfaceRange(control).neutral ? 1 : 0));
    return message(commands);
}

QByteArray TangentProtocol::mode() {
    QByteArray commands;
    append(commands, ModeValue);
    append(commands, ModeId);
    return message(commands);
}

std::vector<TangentProtocol::File> TangentProtocol::files() {
    // Numbers of the controls as the Hub counts them on each panel.
    const auto tones = {Control::LiftX, Control::GammaX, Control::GainX};
    const std::vector<Place> threeBalls = balls({0, 3, 6}, {2, 5, 8}, tones, true);
    const std::vector<Bank> twoKeys = {{"Standard", {{{"Button", 0, Alternative, Alternative}, {"Button", 7, NextBalls, id(Control::ResetStage)}}}}, {"Trackerball", {threeBalls}}};

    std::vector<Place> wave = balls({13, 15, 17}, {9, 10, 11}, tones, true);
    for (const Place& place : std::initializer_list<Place>{{"Encoder", 12, TransportRing, 0},
                                                           {"Button", 9, Alternative, Alternative},
                                                           {"Button", 10, id(Control::Undo), id(Control::Redo)},
                                                           {"Button", 11, id(Control::PreviousStage), 0},
                                                           {"Button", 12, id(Control::NextStage), 0},
                                                           {"Button", 15, id(Control::GradeKey), 0},
                                                           {"Button", 16, id(Control::ResetStage), 0},
                                                           {"Button", 17, id(Control::AddMarker), 0},
                                                           {"Button", 25, PreviousKnobs, 0},
                                                           {"Button", 26, NextKnobs, 0},
                                                           {"Button", 33, id(Control::MarkIn), 0},
                                                           {"Button", 34, id(Control::MarkOut), 0},
                                                           {"Button", 36, id(Control::StepBack), id(Control::PreviousEdit)},
                                                           {"Button", 37, id(Control::StepForward), id(Control::NextEdit)},
                                                           {"Button", 38, id(Control::PlayReverse), 0},
                                                           {"Button", 39, id(Control::Stop), 0},
                                                           {"Button", 40, id(Control::PlayForward), 0}}) {
        wave.push_back(place);
    }
    const auto knobs = [](std::initializer_list<Control> controls) {
        std::vector<Place> places;
        for (const Control control : controls) {
            places.push_back({"Encoder", static_cast<int>(places.size()), id(control), 0});
        }
        return places;
    };
    const std::vector<Place> values = knobs({Control::Exposure, Control::Contrast, Control::Pivot, Control::Saturation, Control::SoftClip, Control::Lift, Control::Gamma,
                                             Control::Gain, Control::Offset, Control::MasterFader});
    std::vector<Place> mix;
    for (int strip = 0; strip < SurfaceStrips; ++strip) {
        mix.push_back({"Encoder", strip, id(stripControl(Control::Fader1, strip)), id(stripControl(Control::Pan1, strip))});
    }
    std::vector<Place> multi = {{"Encoder", 0, id(Control::OffsetX), 0},
                                {"Encoder", 1, id(Control::OffsetY), 0},
                                {"Encoder", 2, id(Control::Offset), TransportRing},
                                {"Button", 12, Alternative, Alternative},
                                {"Button", 13, id(Control::PlayReverse), 0},
                                {"Button", 14, id(Control::Stop), 0},
                                {"Button", 15, id(Control::PlayForward), 0},
                                {"Button", 16, id(Control::StepBack), id(Control::PreviousEdit)},
                                {"Button", 17, id(Control::StepForward), id(Control::NextEdit)}};
    std::vector<Place> keys;
    int number = 0;
    for (const Control control : {Control::Undo, Control::Redo, Control::AddMarker, Control::PreviousStage, Control::NextStage, Control::GradeKey, Control::MarkIn, Control::MarkOut,
                                  Control::ResetStage, Control::BankLeft, Control::BankRight, Control::Record}) {
        keys.push_back({"Button", number++, id(control), 0});
    }
    multi.insert(multi.end(), keys.begin(), keys.end());
    return {{QStringLiteral("controls.xml"), controlsFile()},
            {QStringLiteral("ripple-map.xml"), mapFile("Ripple", twoKeys)},
            {QStringLiteral("element-tk-map.xml"), mapFile("Element-Tk", twoKeys)},
            {QStringLiteral("wave-map.xml"), mapFile("Wave", {{"Standard", {wave}}, {"Encoder", {knobs({Control::Exposure, Control::Contrast, Control::Pivot, Control::Saturation}), knobs({Control::SoftClip, Control::Fader1, stripControl(Control::Fader1, 1), Control::MasterFader})}}})},
            {QStringLiteral("element-kb-map.xml"), mapFile("Element-Kb", {{"Standard", {{{"Button", 12, PreviousKnobs, Alternative}, {"Button", 13, NextKnobs, 0}}}}, {"Encoder", {values, mix}}})},
            {QStringLiteral("element-mf-map.xml"), mapFile("Element-Mf", {{"Standard", {multi}}})},
            {QStringLiteral("element-bt-map.xml"), mapFile("Element-Bt", {{"Standard", {keys}}})}};
}
