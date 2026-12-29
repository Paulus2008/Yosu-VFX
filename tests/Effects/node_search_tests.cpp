// The node search: ranking, reasons and speed of NodeSearch, the search field
// of the library, then the Tab popup and its shortcut in the main window
// (offscreen platform).
#include "Support/TestCheck.h"
#include "Support/StartingTracks.h"

#include "App/Effects/EffectNodeGraph.h"
#include "App/Effects/EffectsPanel.h"
#include "App/Effects/NodeLibraryPanel.h"
#include "App/Effects/NodeSearchPopup.h"
#include "App/Effects/NodeUsage.h"
#include "App/MainWindow.h"
#include "App/Viewer/ViewportModeBar.h"
#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Catalog/NodeSearch.h"

#include <QAction>
#include <QApplication>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

using fxtest::check;
using fxtest::require;

namespace {

QString text(const char* message) { return QString::fromUtf8(message); }

QString first(const QString& query, const NodeSearch::Usage& usage = {}) {
    const std::vector<NodeSearch::Match> matches = NodeSearch::instance().find(query, usage);
    return matches.empty() ? QString() : matches.front().effect->id();
}

void testRanking() {
    const std::pair<const char*, const char*> queries[] = {
        {"mrg", "composite.merge"},     {"merge", "composite.merge"},      {"ibk", "key.ibk"},
        {"IBK", "key.ibk"},             {"image based", "key.ibk"},        {"glow", "stylize.glow"},
        {"glw", "stylize.glow"},        {"blur", "blur.gaussian"},         {"gaus", "blur.gaussian"},
        {"despill", "key.despill"},     {"clean", "key.plate"},            {"bloom", "stylize.glow"},
        {"premult", "composite.premultiply"}, {"unpremult", "composite.unpremultiply"},
        {"edge ext", "key.edge"},       {"guided", "key.refine"},          {"keying luma", "mask.luma"},
        {"roto", "mask.bezier"},        {"r3d", "scene3d.render"},         {"gssn", "blur.gaussian"}};
    for (const auto& [query, id] : queries) {
        const QString found = first(QString::fromLatin1(query));
        check(found == QLatin1String(id),
              QStringLiteral("\"%1\" finds %2, not %3").arg(QLatin1String(query), QLatin1String(id), found));
    }
    check(first(QStringLiteral("zzqx")).isEmpty(), text("Nonsense finds nothing."));

    // Use decides within a class of match, never across: an exact name wins.
    const QString query = QStringLiteral("mask");
    const NodeSearch::Usage used{{QStringLiteral("mask.spline"), 12}};
    check(first(query, used) == QLatin1String("mask.spline"), text("The node in use comes first."));
    check(first(QStringLiteral("glow"), {{QStringLiteral("key.edge"), 100000}}) == QLatin1String("stylize.glow"),
          text("Use never beats an exact name."));
    check(first({}, used) == QLatin1String("mask.spline"), text("Without a query the most used node is first."));

    // Transitions belong to the Edit page, media to the Media Bin.
    for (const NodeSearch::Match& match : NodeSearch::instance().find({}, {}, 1000)) {
        check(match.effect->category() != EffectCategory::Transition && !match.effect->usesMedia(),
              QStringLiteral("%1 is offered.").arg(match.effect->id()));
    }
    for (const auto& [id, words] : NodeSearch::tags()) {
        check(EffectCatalog::instance().find(id) && !words.isEmpty(), QStringLiteral("Tags for %1").arg(id));
    }

    QElapsedTimer timer;
    timer.start();
    constexpr int Rounds = 500;
    for (int i = 0; i < Rounds; ++i) {
        for (const auto& [text, id] : queries) {
            (void)NodeSearch::instance().find(QString::fromLatin1(text), used);
        }
    }
    const double microseconds = static_cast<double>(timer.nsecsElapsed()) / 1000.0 / (Rounds * std::size(queries));
    std::printf("node search: %.1f us per key press\n", microseconds);
    check(microseconds < 2000.0, text("A search stays far below a frame."));
}

template <typename T> T* descendant(QWidget& root) {
    for (QWidget* widget : root.findChildren<QWidget*>()) {
        if (auto* match = dynamic_cast<T*>(widget)) {
            return match;
        }
    }
    return nullptr;
}

// What the library marks: letters of the name, else the word that matched.
void testReasons() {
    const auto reason = [](const char* id, const char* query) {
        return NodeSearch::instance().reason(*EffectCatalog::instance().find(QString::fromLatin1(id)),
                                             QString::fromLatin1(query));
    };
    check(reason("blur.gaussian", "blur").letters == QList<int>{9, 10, 11, 12}, text("A word of the name"));
    check(reason("key.ibk", "ibk").letters == QList<int>{0, 6, 12}, text("Initials, past the hyphen"));
    check(reason("key.ibk", "keyer image").letters == QList<int>{0, 1, 2, 3, 4, 12, 13, 14, 15, 16},
          text("Two words in any order"));
    const NodeSearch::Reason tag = reason("composite.merge", "mrg");
    check(tag.letters.isEmpty() && tag.word == QLatin1String("mrg"), text("A search word is named."));
    check(reason("key.despill", "").letters.isEmpty(), text("Nothing without a query"));
    // Every match can be explained, and only with letters that exist.
    for (const char* query : {"b", "key", "mask", "mv", "green", "gssn", "3d cam"}) {
        for (const NodeSearch::Match& match : NodeSearch::instance().find(QString::fromLatin1(query), {}, 1000)) {
            for (const int at : NodeSearch::instance().reason(*match.effect, QString::fromLatin1(query)).letters) {
                check(at >= 0 && at < match.effect->name().size() && match.effect->name()[at].isLetterOrNumber(),
                      QStringLiteral("%1 in %2").arg(QLatin1String(query), match.effect->name()));
            }
        }
    }
}

void testLibrary() {
    NodeLibraryPanel library;
    library.resize(240, 500);
    library.show();
    auto* field = library.findChild<QLineEdit*>(QStringLiteral("librarySearch"));
    auto* status = library.findChild<QLabel*>(QStringLiteral("librarySearchStatus"));
    auto* tree = library.findChild<QTreeWidget*>(QStringLiteral("effectLibrary"));
    require(field && status && tree, text("Field, line and tree"));
    int picks = 0;
    library.setPickHandler([&] { ++picks; });
    const auto shown = [&] {
        QStringList names;
        for (QTreeWidgetItemIterator it(tree, QTreeWidgetItemIterator::NotHidden); *it; ++it) {
            if ((*it)->childCount() == 0) {
                names << (*it)->text(0);
            }
        }
        return names;
    };
    const QStringList all = shown();
    check(!status->isVisible() && library.currentEffect().isEmpty(), text("Quiet without a search."));
    QTest::keyClick(field, Qt::Key_Return);
    check(picks == 0, text("Enter in the empty field adds nothing."));
    tree->topLevelItem(0)->setExpanded(false); // Color, folded by the user

    QTest::keyClicks(field, QStringLiteral("despill"));
    check(shown() == QStringList{QStringLiteral("Despill")}, text("Only the match is left."));
    check(library.currentEffect() == QLatin1String("key.despill"), text("It is chosen."));
    check(status->isVisible() && status->text().contains(QLatin1String("1 node")) &&
              status->text().contains(QLatin1String("Despill")),
          text("The line counts the nodes and names what Enter adds."));
    QTest::keyClick(field, Qt::Key_Return);
    check(picks == 1 && field->text() == QLatin1String("despill"), text("Enter adds it, the search stays."));

    field->setText(QStringLiteral("mask"));
    check(shown().contains(QStringLiteral("Ellipse Mask")) && !shown().contains(QStringLiteral("Image-Based Keyer")),
          text("Scattered letters do not count beside real matches."));
    field->setText(QStringLiteral("gssn"));
    check(shown() == QStringList{QStringLiteral("Gaussian Blur")}, text("Alone they do."));
    field->setText(QStringLiteral("color"));
    check(tree->topLevelItem(0)->isExpanded(), text("A folded group opens for its matches."));
    check(shown().size() > 1 && shown().size() < all.size(), text("Several matches"));
    const QString best = library.currentEffect();
    check(best == first(QStringLiteral("color"), NodeUsage::load()), text("The best one is the one Tab finds."));
    QTest::keyClick(field, Qt::Key_Down);
    const QString next = library.currentEffect();
    check(!next.isEmpty() && next != best &&
              status->text().contains(EffectCatalog::instance().find(next)->name()),
          text("Down goes to the next node, the line follows."));
    for (qsizetype i = 1; i < shown().size(); ++i) {
        QTest::keyClick(field, Qt::Key_Down);
    }
    check(library.currentEffect() == best, text("After the last one it starts again."));
    QTest::keyClick(field, Qt::Key_Up);
    QTest::keyClick(field, Qt::Key_Down);
    check(library.currentEffect() == best, text("Up goes back."));

    field->setText(QStringLiteral("zz<b>qx"));
    check(shown().isEmpty() && library.currentEffect().isEmpty(), text("Nothing matches."));
    check(!field->styleSheet().isEmpty() && status->text().contains(QLatin1String("zz&lt;b&gt;qx")),
          text("Field and line say so."));
    QTest::keyClick(field, Qt::Key_Return);
    check(picks == 1, text("Enter adds nothing then."));
    QTest::keyClick(field, Qt::Key_Escape);
    check(field->text().isEmpty() && shown() == all && field->styleSheet().isEmpty() && !status->isVisible(),
          text("Esc brings everything back."));
    check(!tree->topLevelItem(0)->isExpanded() && tree->topLevelItem(1)->isExpanded(), text("Folded as before."));

    QElapsedTimer timer;
    timer.start();
    for (int i = 0; i < 100; ++i) {
        field->setText(i % 2 == 0 ? QStringLiteral("mas") : QStringLiteral("mask"));
        library.grab();
    }
    const double each = static_cast<double>(timer.nsecsElapsed()) * 1e-6 / 100.0;
    std::printf("library search: %.2f ms per keystroke with painting\n", each);
    check(each < 50.0, text("Typing stays fluent."));
}

void testWindow() {
    MainWindow window;
    window.resize(1500, 900);
    window.show();
    require(QTest::qWaitForWindowExposed(&window), text("The window is shown."));
    window.activateWindow();
    auto* timeline = descendant<TimelineWidget>(window);
    auto* panel = descendant<EffectsPanel>(window);
    require(timeline && panel, text("Timeline and Effects page exist."));
    require(timeline->addCompositionClip(fxtest::FirstVideoTrack, 0) >= 0, text("Add a composition clip."));
    timeline->seekToFrame(5);
    QApplication::processEvents();
    const auto popup = [&] { return panel->findChild<QWidget*>(QStringLiteral("nodeSearch")); };

    // Off the Effects page Tab stays Tab.
    window.setFocus();
    QTest::keyClick(&window, Qt::Key_Tab);
    check(!popup() || !popup()->isVisible(), text("No search without a graph on screen."));

    QTest::keyClick(&window, Qt::Key_E, Qt::ControlModifier);
    QApplication::processEvents();
    require(panel->graph()->isVisible(), text("The Effects page is shown."));
    // A number field keeps its Tab as well.
    QSpinBox* number = new QSpinBox(panel);
    number->show();
    number->setFocus();
    QTest::keyClick(number, Qt::Key_Tab);
    check(!popup() || !popup()->isVisible(), text("Tab in a number field moves the focus."));
    delete number;

    panel->graph()->setFocus();
    QTest::keyClick(panel->graph(), Qt::Key_Tab);
    QApplication::processEvents();
    require(popup() && popup()->isVisible(), text("Tab opens the search."));
    auto* search = static_cast<NodeSearchPopup*>(popup());
    QTest::keyClicks(search->field(), QStringLiteral("gau"));
    check(search->list()->currentRow() == 0 &&
              search->list()->currentItem()->data(Qt::UserRole).toString() == QLatin1String("blur.gaussian"),
          text("The first hit is selected."));
    QTest::keyClick(search->field(), Qt::Key_Return);
    QApplication::processEvents();
    check(!search->isVisible() && panel->stack().size() == 1, text("Enter creates the node and closes the search."));
    check(NodeUsage::load().value(QStringLiteral("blur.gaussian")) == 1, text("The use is counted."));
    require(panel->selectedIndex() == 0, text("The new node is selected."));

    // With a selected node: Merge takes it as its Background.
    const int blur = panel->stack().instances()[0].nodeId;
    const int merge = panel->createNode(QStringLiteral("composite.merge"), {300, 80});
    require(merge == 1, text("Merge is created."));
    const EffectInstance node = panel->stack().instances()[1];
    check(node.input == blur && node.second == EffectStack::Unconnected && node.x == 300.0F,
          text("The selected node feeds the Background at the given position."));
    // A mask goes into the mask port, a generator takes nothing.
    panel->selectNode(panel->createNode(QStringLiteral("mask.ellipse"), {0, 200}));
    const int mask = panel->stack().instances()[2].nodeId;
    check(panel->stack().instances()[2].input == EffectStack::Unconnected, text("A generator stays unwired."));
    panel->createNode(QStringLiteral("blur.sharpen"), {300, 200});
    check(panel->stack().instances()[3].mask == mask, text("A selected mask feeds the Mask port."));

    // Node and wire are one undo step.
    const EffectStack before = panel->stack();
    window.findChild<QAction*>(QStringLiteral("undoAction"))->trigger();
    check(panel->stack().size() == 3, text("One undo removes node and wire."));
    window.findChild<QAction*>(QStringLiteral("redoAction"))->trigger();
    check(panel->stack() == before, text("Redo brings both back."));

    // The library field of the page: Enter adds behind the selected node.
    auto* libraryField = panel->findChild<QLineEdit*>(QStringLiteral("librarySearch"));
    auto* add = panel->findChild<QPushButton*>(QStringLiteral("effectAdd"));
    require(libraryField && add, text("The library has a search field."));
    libraryField->setText(QStringLiteral("zzqx"));
    check(!add->isEnabled(), text("Nothing to add without a match."));
    libraryField->setText(QStringLiteral("clean plate"));
    check(add->isEnabled(), text("Add Node takes the match."));
    QTest::keyClick(libraryField, Qt::Key_Return);
    check(panel->stack().size() == before.size() + 1 &&
              panel->stack().instances()[static_cast<std::size_t>(panel->selectedIndex())].effectId ==
                  QLatin1String("key.plate"),
          text("Enter adds the node and selects it."));
    // Clean Plate says what to do about parts no frame shows.
    auto* note = panel->findChild<QLabel*>(QStringLiteral("effectNote"));
    check(note && note->isVisibleTo(panel) && note->text().contains(QLatin1String("reference picture")),
          text("The note of the node is shown."));
    const EffectDefinition* keyer = EffectCatalog::instance().find(QStringLiteral("key.ibk"));
    check(EffectCatalog::instance().portHint(*keyer->port(EffectPorts::Second)).contains(
              QLatin1String("reference picture")),
          text("So does the Clean Plate input of the keyer."));
    window.findChild<QAction*>(QStringLiteral("undoAction"))->trigger();
    libraryField->clear();
    panel->selectNode(1);
    check(note->isHidden(), text("Other nodes have no note."));
    require(panel->stack() == before, text("Undone"));

    // Escape and a search without a hit create nothing.
    panel->openNodeSearch();
    QTest::keyClicks(search->field(), QStringLiteral("zzqx"));
    QTest::keyClick(search->field(), Qt::Key_Return);
    check(search->isVisible() && panel->stack() == before, text("No hit: nothing happens."));
    QTest::keyClick(search->field(), Qt::Key_Escape);
    check(!search->isVisible() && panel->stack() == before, text("Escape closes the search."));

    // Premultiplied alpha into Media Out: a warning above the viewer.
    EffectStack wrong;
    wrong.append(QStringLiteral("composite.premultiply"));
    const int clip = timeline->clips().front().id;
    timeline->setClipEffects(clip, std::make_shared<const EffectStack>(wrong));
    QApplication::processEvents();
    auto* hint = window.findChild<QLabel*>(QStringLiteral("viewportModeHint"));
    check(hint && hint->text().contains(QLatin1String("remultiplied")), text("The viewer warns about the alpha state."));
}

} // namespace

int main(int argc, char* argv[]) {
    // Settings of the test never touch the user's.
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    QTemporaryDir settings;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    testRanking();
    testReasons();
    testLibrary();
    testWindow();
    return fxtest::finish("node_search_tests");
}
