#pragma once

#include "ScopeView.h"
#include "backend/Color/Signal/SignalLimit.h"
#include "backend/RenderCore/Display/VulkanScopeMeter.h"

#include <QImage>
#include <QString>
#include <QWidget>

#include <functional>
#include <optional>
#include <vector>

class QComboBox;
class QLabel;
class QPushButton;
class QTimer;

// Scopes dock: waveform, RGB parade, histogram, vectorscope and chromaticity of the
// picture the viewer shows - its output signal or the unclamped values of the working
// space, in per cent, nits (PQ, HLG) or on the ACEScct curve -, the broadcast
// legalizer and reference stills to match clips against. A still is a
// snapshot of the viewer picture (session only, not in the project);
// choosing it as the reference shows it beside its scope under the live
// scope, so levels and balance of two clips can be compared directly.
//
// The panel knows nothing of the viewer (Host). While visible it asks every
// RefreshMs for a new measurement; nobody waits for one.
class ScopesPanel final : public QWidget {
public:
    static constexpr int RefreshMs = 150;
    // Width a still is kept at.
    static constexpr int StillWidth = 960;

    struct Host {
        // The shown picture, for stills.
        std::function<QImage(int maxWidth)> picture;
        // A measurement that is new, one that is empty without a picture, or nothing.
        std::function<std::optional<VideoScopes>(const ScopeRequest&)> measure;
        // What the output (or the working space) is.
        std::function<VideoSignal(bool working)> signal;
        std::function<QString()> stillLabel; // clip and frame
        std::function<void(SignalLimit)> setLimit;
    };

    explicit ScopesPanel(QWidget* parent = nullptr);

    void setHost(Host host);
    void setLimit(SignalLimit limit);

    // Shows what has been measured and asks for the current picture.
    void refresh();
    // Keeps the current picture as a still and makes it the reference.
    bool grabStill();
    int stillCount() const { return static_cast<int>(stills_.size()); }

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    struct Still {
        QString label;
        QImage picture;
        VideoScopes scopes;
    };

    ScopeRequest request() const;
    void showReference();
    void removeReference();

    Host host_;
    QComboBox* kind_ = nullptr;
    QComboBox* scale_ = nullptr;
    QComboBox* signal_ = nullptr;
    QComboBox* limit_ = nullptr;
    QComboBox* reference_ = nullptr;
    QPushButton* removeStill_ = nullptr;
    ScopeView* live_ = nullptr;
    ScopeView* referenceScope_ = nullptr;
    QWidget* referenceArea_ = nullptr;
    QWidget* referencePicture_ = nullptr;
    QLabel* referenceTitle_ = nullptr;
    QTimer* timer_ = nullptr;
    std::vector<Still> stills_;
};
