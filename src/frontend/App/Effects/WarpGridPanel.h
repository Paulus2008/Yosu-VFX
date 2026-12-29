#pragma once

#include <QWidget>

#include <functional>

class QComboBox;
class QPushButton;

// Under the parameters of a Grid Warp: which grid the viewer edits, the key of
// the destination at this frame, smooth handles, back to the regular grid. The
// points are moved in the viewer (WarpGridOverlay).
class WarpGridPanel final : public QWidget {
public:
    enum class Edited { Destination, Source };
    struct Handlers {
        std::function<void()> editedChanged;
        std::function<void()> toggleKey;
        std::function<void()> smooth;
        std::function<void()> reset;
    };

    explicit WarpGridPanel(QWidget* parent = nullptr);
    void setHandlers(Handlers handlers) { handlers_ = std::move(handlers); }

    Edited edited() const;
    // A key at the present frame; keys anywhere.
    void setKeys(bool here, bool any);

private:
    QComboBox* edited_ = nullptr;
    QPushButton* key_ = nullptr;
    Handlers handlers_;
};
