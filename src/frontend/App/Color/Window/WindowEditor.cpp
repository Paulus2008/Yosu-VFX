#include "WindowEditor.h"

#include "App/Viewer/BezierOverlay.h"
#include "App/Viewer/MaskOverlay.h"

std::shared_ptr<ViewerOverlay> WindowEditor::overlayFor(const GradeWindow& window, const GradeFrame& frame) {
    if (!window.isActive()) {
        reset();
        return nullptr;
    }
    if (window.kind() != window_.kind()) {
        reset();
    }
    window_ = window;
    frame_ = frame;
    if (window.kind() == GradeWindow::Kind::Path) {
        const QSize& size = frame.context.pictureSize;
        const RotoMotion motion = RotoMotion::at(window.motion(frame), size.isEmpty() ? 16.0 / 9.0 : static_cast<double>(size.width()) / size.height());
        auto document = std::make_shared<RotoDocument>(*window.path());
        for (RotoLayer& layer : document->layers) {
            layer.follow = true;
        }
        BezierPath shown = document->shown(frame.context.sourceFrame, motion);
        if (path_) {
            path_->setPath(std::move(shown));
        } else {
            path_ = std::make_shared<BezierOverlay>(std::move(shown));
            path_->setEditHandler([this](const ShapeEdit& edit) {
                GradeWindow changed = window_;
                changed.edit(edit, frame_);
                changed_(changed);
            });
        }
        return path_;
    }
    std::vector<float> values = window.shownValues(frame);
    if (mask_) {
        mask_->setValues(std::move(values));
    } else {
        mask_ = std::make_shared<MaskOverlay>(*MaskOverlay::kindOf(window.node()->effectId), std::move(values));
        mask_->setEditHandler([this](const std::vector<MaskOverlay::Edit>& edits) {
            std::vector<std::pair<int, float>> changes;
            for (const MaskOverlay::Edit& edit : edits) {
                changes.emplace_back(edit.index, edit.value);
            }
            GradeWindow changed = window_;
            changed.edit(window_.ownValues(changes, frame_), frame_.context.sourceFrame);
            changed_(changed);
        });
    }
    return mask_;
}

void WindowEditor::reset() {
    mask_.reset();
    path_.reset();
    window_ = {};
    frame_ = {};
}
