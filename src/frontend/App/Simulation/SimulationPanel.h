#pragma once

#include <QWidget>

#include <functional>

class QLabel;
class QProgressBar;
class QPushButton;

// The bake of the selected container, a Simulation or VFX Subnet (or of the one that is entered), under its
// parameters on the Effects page: Bake Final Simulation, Freeze Cache, Export,
// Cancel, Delete Bake, a badge that says whether what is stored is what the graph
// simulates now, and the progress.
class SimulationPanel final : public QWidget {
public:
    enum class Badge { NotBaked, Ready, Stale, Baking, Frozen, FrozenMissing };
    struct Idle {
        Badge badge = Badge::NotBaked;
        bool canBake = false;
        bool canExport = false; // its bake has a volume or a liquid
        QString status;
    };
    struct Handlers {
        std::function<void()> bake;
        std::function<void()> cancel;
        std::function<void()> remove;
        std::function<void()> freeze; // or thaws
        std::function<void()> exportBake;
    };

    explicit SimulationPanel(QWidget* parent = nullptr);
    void setHandlers(Handlers handlers) { handlers_ = std::move(handlers); }

    static QString nameOf(Badge badge);
    enum class Kind { Simulation, Container };
    void setKind(Kind kind);
    void setIdle(const Idle& state);
    void setRunning(int done, int total, const QString& status);

private:
    void setBadge(Badge badge);

    Handlers handlers_;
    QLabel* title_ = nullptr;
    QLabel* badge_ = nullptr;
    QPushButton* bake_ = nullptr;
    QPushButton* cancel_ = nullptr;
    QPushButton* remove_ = nullptr;
    QPushButton* freeze_ = nullptr;
    QPushButton* export_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QLabel* status_ = nullptr;
};
