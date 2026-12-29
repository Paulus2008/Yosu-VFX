#pragma once

#include <QHash>
#include <QWidget>

#include <functional>

class QLabel;
class QLineEdit;
class QTreeWidget;
class QTreeWidgetItem;

// The library of the Effects page: a search field above the tree of all
// nodes by category (transitions belong to the Edit page). Entries are
// dragged into the graph or picked (double-click, Enter in the field).
//
// Typing filters the tree with the search of the Tab popup (NodeSearch):
// what matched is marked in the name, a match by a search word shows that
// word beside it, the line below the field counts the nodes and names the
// best one, which Enter picks. No match turns field and line amber. Up /
// Down walk through the matches, Esc or the x brings the whole tree back,
// folded as it was.
class NodeLibraryPanel final : public QWidget {
public:
    using Handler = std::function<void()>;

    explicit NodeLibraryPanel(QWidget* parent = nullptr);

    // The node picked or selected; empty for none.
    QString currentEffect() const;
    // Double-click or Enter: currentEffect() is to be added.
    void setPickHandler(Handler handler) { picked_ = std::move(handler); }
    // After the catalog has changed.
    void reload();
    // currentEffect() changed.
    void setCurrentHandler(Handler handler) { currentChanged_ = std::move(handler); }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void fill();
    void filter(const QString& query);
    void showStatus(const QString& query);
    void step(int direction); // -1, 1: the node before / after the current one

    QLineEdit* field_ = nullptr;
    QLabel* status_ = nullptr;
    QTreeWidget* tree_ = nullptr;
    Handler picked_;
    Handler currentChanged_;
    bool searching_ = false;
    int matches_ = 0;
    QHash<QString, int> usage_;      // NodeUsage at the start of a search
    QList<QTreeWidgetItem*> folded_; // before the search
};
