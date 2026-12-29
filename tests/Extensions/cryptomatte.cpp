#include "ExtensionSuites.h"

#include "../Support/StartingTracks.h"
#include "../Support/TestCheck.h"
#include "App/Effects/EffectsPanel.h"
#include "App/MainWindow.h"
#include "App/Timeline/TimelineWidget.h"
#include "App/Viewer/ImageViewer.h"
#include "App/Viewer/ViewerOverlay.h"
#include "backend/Effects/Channels/CryptoOutput.h"
#include "backend/ImageIO/Cryptomatte.h"
#include "backend/ImageIO/MediaAddress.h"
#include "backend/Viewer/Decode/SequenceStream.h"

#include <QAbstractButton>
#include <QAction>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QListWidget>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <cstdio>
#include <cstring>

using fxtest::check;
using fxtest::require;
using Request = Cryptomatte::Request;
using Selection = Cryptomatte::Selection;

namespace {

QString text(const char* value) { return QString::fromUtf8(value); }

float asFloat(std::uint32_t id) {
    float value = 0.0F;
    std::memcpy(&value, &id, sizeof(value));
    return value;
}

const QString Names[] = {text("ground"), text("/scene/chär/head"), text("lamp;1=a")};

// Three objects as vertical bands: between them the edge pixel shows both, and one
// column three of them, over two layers. x 0..39 ground, 40 half ground half head,
// 41..79 head, 80 a third of each, the rest lamp; the last 10 columns are empty.
struct Ranks {
    std::array<std::pair<int, float>, 3> entries{{{-1, 0.0F}, {-1, 0.0F}, {-1, 0.0F}}}; // sorted by coverage
};
Ranks ranksAt(int x, int width) {
    if (x >= width - 10) return {};
    if (x < 40) return {{{{0, 1.0F}, {-1, 0.0F}, {-1, 0.0F}}}};
    if (x == 40) return {{{{1, 0.625F}, {0, 0.375F}, {-1, 0.0F}}}};
    if (x < 80) return {{{{1, 1.0F}, {-1, 0.0F}, {-1, 0.0F}}}};
    if (x == 80) return {{{{2, 0.5F}, {1, 0.25F}, {0, 0.25F}}}};
    return {{{{2, 1.0F}, {-1, 0.0F}, {-1, 0.0F}}}};
}

enum class Manifest { Inside, Beside, None };

void writeFile(const QString& path, const QSize& size, Manifest manifest) {
    const auto width = static_cast<std::size_t>(size.width());
    const std::size_t pixels = width * static_cast<std::size_t>(size.height());
    std::vector<float> beauty(pixels * 4, 0.5F);
    std::vector<float> ranks(pixels * 8, 0.0F);
    for (std::size_t at = 0; at < pixels; ++at) {
        const Ranks here = ranksAt(static_cast<int>(at % width), size.width());
        for (std::size_t rank = 0; rank < 3; ++rank) {
            const auto& [object, coverage] = here.entries[rank];
            ranks[at * 8 + rank * 2] = object < 0 ? 0.0F : asFloat(Cryptomatte::idOf(Names[object]));
            ranks[at * 8 + rank * 2 + 1] = coverage;
        }
        beauty[at * 4 + 3] = 1.0F;
    }
    ExrPart part;
    for (std::size_t c = 0; c < 4; ++c) {
        part.planes.push_back({std::string(1, "RGBA"[c]), beauty.data() + c, 4, width * 4, true});
    }
    const char* leaves[] = {"red", "green", "blue", "alpha"}; // as Arnold names them
    for (std::size_t c = 0; c < 8; ++c) {
        part.planes.push_back({"CryptoObject0" + std::to_string(c / 4) + "." + leaves[c % 4], ranks.data() + c, 8, width * 8, false});
    }
    QJsonObject names;
    for (const QString& name : Names) {
        names[name] = Cryptomatte::hexOf(Cryptomatte::idOf(name));
    }
    const QByteArray json = QJsonDocument(names).toJson(QJsonDocument::Compact);
    ExrWriteOptions options;
    options.data = {0, 0, size.width(), size.height()};
    options.texts = {{"cryptomatte/abc1234/name", "CryptoObject"}, {"cryptomatte/abc1234/hash", "MurmurHash3_32"}, {"cryptomatte/fff0000/name", "CryptoMaterial"}, {"cryptomatte/fff0000/manifest", "{}"}};
    if (manifest == Manifest::Inside) {
        options.texts.emplace_back("cryptomatte/abc1234/manifest", json.toStdString());
    } else if (manifest == Manifest::Beside) {
        options.texts.emplace_back("cryptomatte/abc1234/manif_file", "../../elsewhere/names.json");
        QFile file(QFileInfo(path).path() + text("/names.json"));
        require(file.open(QIODevice::WriteOnly) && file.write(json) == json.size(), text("The names beside the file"));
    }
    std::string error;
    require(ExrFile::write(path.toStdString(), {part}, options, &error), QString::fromStdString(error));
}

void ids() {
    // Reference values of MurmurHash3_x86_32 with seed 0.
    check(Cryptomatte::idOf(text("hello")) == 0x248bfa47U && Cryptomatte::idOf(text("The quick brown fox jumps over the lazy dog")) == 0x2e4ff723U, text("The hash"));
    bool finite = true;
    for (int number = 0; number < 200000; ++number) {
        const float value = asFloat(Cryptomatte::idOf(QString::number(number)));
        finite = finite && std::isnormal(value);
    }
    check(finite, text("Every id is a normal float."));
    check(Cryptomatte::setsOf({text(""), text("depth"), text("CryptoObject00"), text("CryptoObject01"), text("crypto_material00"), text("diffuse00")}) ==
              QStringList({text("CryptoObject"), text("crypto_material")}),
          text("Sets of a file"));
    const Request request{text("CryptoObject"), Request::Kind::Matte, {7U, 0xffffffffU, 3U}};
    const std::optional<Request> read = Request::parse(request.toLayer());
    check(read && read->set == request.set && read->ids == std::vector<std::uint32_t>{3U, 7U, 0xffffffffU} && !Request::parse(text("depth")) && !Request::parse(text("?matte=1")) &&
              !Request::parse(text("a?other")) && Request::parse(text("a?matte=zz,,1"))->ids.size() == 1,
          text("Layers that are made"));
    Selection selection{text("CryptoObject"), {}};
    for (const QString& name : Names) {
        selection.toggle({Cryptomatte::idOf(name), name});
    }
    check(Selection::parse(selection.toString()).objects == selection.objects && Selection::parse({}).objects.empty(), text("The text of the node keeps every name."));
    selection.toggle({Cryptomatte::idOf(Names[1]), {}});
    check(selection.objects.size() == 2, text("Taken out again"));
}

void mattes(const QDir& folder) {
    const QSize size(130, 24);
    const QString file = folder.filePath(text("one.exr"));
    writeFile(file, size, Manifest::Inside);
    SequenceStream stream(nullptr);
    QString error;
    const std::uint32_t head = Cryptomatte::idOf(Names[1]);
    const std::uint32_t ground = Cryptomatte::idOf(Names[0]);
    const auto picture = [&](const Request& request) {
        SequenceStream reader(nullptr);
        DecodedFrame frame;
        require(reader.open(MediaAddress::withLayer(file, request.toLayer()), &error) && reader.frameAt(0, &frame, &error, {}), error);
        return frame.picture;
    };
    const auto at = [](const VideoFrameDescriptor& frame, int x) { return reinterpret_cast<const float*>(frame.externalPlanes[0] + 11 * frame.yStride) + x * 4; };
    const VideoFrameDescriptor one = picture({text("CryptoObject"), Request::Kind::Matte, {head}});
    check(at(one, 39)[3] == 0.0F && at(one, 40)[3] == 0.625F && at(one, 41)[0] == 1.0F && at(one, 80)[1] == 0.25F && at(one, 81)[3] == 0.0F && at(one, 125)[3] == 0.0F,
          text("The matte of one object, the edge as it is covered"));
    const VideoFrameDescriptor two = picture({text("CryptoObject"), Request::Kind::Matte, {head, ground}});
    check(at(two, 0)[3] == 1.0F && at(two, 40)[3] == 1.0F && at(two, 80)[3] == 0.5F && at(two, 100)[3] == 0.0F, text("Two of them, without a seam between them"));
    check(at(picture({text("CryptoObject"), Request::Kind::Matte, {}}), 10)[3] == 0.0F, text("None chosen"));
    const VideoFrameDescriptor colours = picture({text("CryptoObject"), Request::Kind::Colours, {}});
    check(at(colours, 10)[3] == 1.0F && std::memcmp(at(colours, 10), at(colours, 20), 12) == 0 && std::memcmp(at(colours, 10), at(colours, 60), 12) != 0 && at(colours, 125)[0] == 0.0F,
          text("Object colours"));
    check(!stream.open(MediaAddress::withLayer(file, text("CryptoAsset?colours")), &error), text("A set it does not have"));

    ExrInfo info;
    std::string message;
    require(ExrFile::info(file.toStdString(), &info, &message), QString::fromStdString(message));
    const auto idAt = [&](int x, int y) { return Cryptomatte::idAt(file.toStdString(), info, "CryptoObject", x, y, &message); };
    check(idAt(40, 3) == head && idAt(0, 23) == ground && !idAt(125, 3) && !idAt(-1, 0) && !idAt(130, 0), text("Which object it is"));
    check(Cryptomatte::nameOf(file.toStdString(), text("CryptoObject"), head) == Names[1] && Cryptomatte::nameOf(file.toStdString(), text("CryptoObject"), 5U).isEmpty() &&
              Cryptomatte::nameOf(file.toStdString(), text("CryptoMaterial"), head).isEmpty(),
          text("Its name by the manifest"));
    const QString other = folder.filePath(text("two.exr"));
    writeFile(other, size, Manifest::Beside);
    check(Cryptomatte::nameOf(other.toStdString(), text("CryptoObject"), head) == Names[1], text("A manifest beside the file, and only there"));

    // Cost at UHD.
    const QString large = folder.filePath(text("large.exr"));
    writeFile(large, {3840, 2160}, Manifest::None);
    require(ExrFile::info(large.toStdString(), &info, &message), QString::fromStdString(message));
    std::vector<float> pixels(3840U * 2160U * 4U);
    double read = 1e9;
    double matte = 1e9;
    for (int round = 0; round < 3; ++round) {
        QElapsedTimer clock;
        clock.start();
        require(ExrFile::read(large.toStdString(), info, *info.find("CryptoObject00"), pixels.data(), 3840U * 4U, &message) &&
                    ExrFile::read(large.toStdString(), info, *info.find("CryptoObject01"), pixels.data(), 3840U * 4U, &message),
                QString::fromStdString(message));
        read = std::min(read, static_cast<double>(clock.nsecsElapsed()) * 1e-6);
        clock.start();
        require(Cryptomatte::read(large.toStdString(), info, {text("CryptoObject"), Request::Kind::Matte, {head, ground}}, pixels.data(), &message), QString::fromStdString(message));
        matte = std::min(matte, static_cast<double>(clock.nsecsElapsed()) * 1e-6);
    }
    std::printf("Cryptomatte UHD, two layers: %.0f ms, reading alone %.0f ms\n", matte, read);
    check(matte < read * 2.0 + 30.0, text("The matte costs little beside reading the file."));
}

void window(const QDir& root) {
    const QSize size(160, 90);
    require(root.mkpath(text("shot")), text("A folder"));
    const QDir folder(root.filePath(text("shot")));
    for (int number = 1; number <= 3; ++number) {
        writeFile(folder.filePath(text("s.%1.exr").arg(number, 4, 10, QLatin1Char('0'))), size, Manifest::Inside);
    }
    MediaAddress address = MediaAddress::parse(folder.filePath(text("s.%04d.exr")));
    address.rate = FrameRate(24, 1);
    const QString source = address.toString();
    MainWindow window;
    window.resize(1500, 950);
    window.show();
    const auto part = [&window](auto* kind) {
        using Widget = std::remove_pointer_t<decltype(kind)>;
        for (QWidget* widget : window.findChildren<QWidget*>()) {
            if (auto* match = dynamic_cast<Widget*>(widget)) {
                return match;
            }
        }
        require(false, text("A part of the main window"));
        return kind;
    };
    auto* timeline = part(static_cast<TimelineWidget*>(nullptr));
    auto* effects = part(static_cast<EffectsPanel*>(nullptr));
    window.importMediaPaths({source});
    QString error;
    // The picture is moved before the node: the click has to follow that.
    EffectStack graph;
    graph.append(text("transform.transform"));
    graph.append(QLatin1String(CryptoNodeId));
    require(graph.editValue(0, 5, 20.0F / 90.0F, 0, false) != KeyedEdit::Rejected, text("A Transform that moves to the right"));
    require(timeline->loadClips(QJsonArray{QJsonObject{{text("source"), source}, {text("trackId"), fxtest::FirstVideoTrack}, {text("startFrame"), 0}, {text("durationFrames"), 3},
                                                       {text("sourceStartFrame"), 0}, {text("sourceRate"), text("24")}, {text("sourceFrameCount"), 3}, {text("effects"), graph.toJson()}}}, &error), error);
    window.findChild<QAbstractButton*>(text("page_effects"))->click();
    timeline->seekToFrame(1);
    QTest::qWait(200);
    constexpr int Node = 1;
    effects->selectNode(Node);
    const auto selection = [&] { return Selection::parse(effects->stack().instances()[Node].text); };
    check(QTest::qWaitFor([&] { return selection().set == text("CryptoObject"); }, 5000), text("A new node takes the set of the file."));
    std::shared_ptr<ViewerOverlay> overlay;
    check(QTest::qWaitFor([&] {
        for (QWidget* widget : window.findChildren<QWidget*>()) {
            if (auto* viewer = dynamic_cast<ImageViewer*>(widget); viewer && viewer->overlay()) {
                overlay = viewer->overlay();
            }
        }
        return overlay != nullptr;
    }, 5000), text("The picker is there with the node."));
    require(overlay != nullptr, text("The crosshair"));
    const ViewerMapping mapping(ViewerTransform{}, size, size * 5);
    const auto click = [&](int x, Qt::KeyboardModifiers keys) {
        const QString before = effects->stack().instances()[Node].text;
        const QPointF point((x + 0.5) * 5.0, 40.0 * 5.0);
        require(overlay->press(point, mapping, keys), text("A click"));
        overlay->release(point, mapping);
        return QTest::qWaitFor([&] { return effects->stack().instances()[Node].text != before; }, 10000);
    };
    // Where the picture is now is asked of it, not computed: head is 39 wide.
    check(click(50, Qt::NoModifier), text("A click chooses: ") + window.statusBar()->currentMessage());
    const std::vector<Selection::Object> first = selection().objects;
    check(first.size() == 1 && (first[0].name == Names[0] || first[0].name == Names[1]), text("One object with its name"));
    check(click(130, Qt::ShiftModifier) && selection().objects.size() == 2 && selection().objects[1].name == Names[2], text("Shift adds"));
    check(click(130, Qt::ShiftModifier) && selection().objects == first, text("and takes out."));
    check(click(130, Qt::NoModifier) && selection().objects.size() == 1 && selection().objects[0].name == Names[2], text("A click alone takes only this one."));
    // With the picture moved by 20 the edge between head and ground at x = 40 is
    // elsewhere: 45 is ground now, in the file it is head.
    check(click(45, Qt::NoModifier) && selection().objects[0].name == Names[0], text("The click follows the Transform: %1").arg(selection().objects.empty() ? QString() : selection().objects[0].label()));
    // By name, in the panel.
    auto* name = window.findChild<QLineEdit*>(text("cryptoName"));
    auto* list = window.findChild<QListWidget*>(text("cryptoObjects"));
    require(name && list, text("The panel"));
    name->setText(Names[1]);
    QTest::keyClick(name, Qt::Key_Return);
    check(selection().objects.size() == 2 && list->count() == 2 && selection().objects[1].id == Cryptomatte::idOf(Names[1]), text("Added by name"));
    window.findChild<QAbstractButton*>(text("cryptoClear"))->click();
    check(selection().objects.empty() && selection().set == text("CryptoObject"), text("Cleared"));
}

} // namespace

void extensiontests::testCryptomatte() {
    QTemporaryDir directory;
    require(directory.isValid() && ExrFile::available(), text("A folder and EXR"));
    ids();
    mattes(QDir(directory.path()));
    window(QDir(directory.path()));
}
