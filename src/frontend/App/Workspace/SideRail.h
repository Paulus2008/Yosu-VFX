#pragma once

#include <QWidget>

#include <functional>

class QButtonGroup;
class QVBoxLayout;

// Vertical menu of icon buttons (vector icons, name under the icon), the
// side counterpart of the bottom PageBar: exactly one entry is current.
// Used by the left panel (Media / Effects) and inside the Effects panel
// (Transition / Image Effect / Title).
class SideRail final : public QWidget {
public:
    using Handler = std::function<void(int id)>;

    explicit SideRail(QWidget* parent = nullptr);

    // Adds an entry; the first one added becomes current. The button's
    // object name is `objectName`.
    void addEntry(int id, const QString& icon, const QString& name, const QString& objectName);
    void setHandler(Handler handler);
    // Selects an entry without calling the handler.
    void setCurrent(int id);
    int current() const noexcept { return current_; }

private:
    QButtonGroup* buttons_ = nullptr;
    QVBoxLayout* layout_ = nullptr;
    int current_ = -1;
    Handler handler_;
};
