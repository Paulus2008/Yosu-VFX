#include "GradeTools.h"

#include "App/Viewer/FrameGrabber.h"
#include "App/Viewer/PickOverlay.h"
#include "ColorPanel.h"
#include "backend/Effects/Grading/ShotMatch.h"

#include <QCoreApplication>
#include <QFileInfo>

#include <algorithm>
#include <array>
#include <cmath>

namespace {

QString say(const char* text) { return QCoreApplication::translate("GradeTools", text); }

// The colours around a place, without what is transparent.
std::vector<std::array<float, 3>> coloursAt(const QImage& picture, const QPointF& at) {
    constexpr int Reach = 2;
    std::vector<std::array<float, 3>> colours;
    if (picture.format() != QImage::Format_RGBA32FPx4) {
        return colours;
    }
    const int cx = static_cast<int>(at.x() * picture.width());
    const int cy = static_cast<int>(at.y() * picture.height());
    for (int y = std::max(0, cy - Reach); y <= std::min(picture.height() - 1, cy + Reach); ++y) {
        const auto* row = reinterpret_cast<const float*>(picture.constScanLine(y));
        for (int x = std::max(0, cx - Reach); x <= std::min(picture.width() - 1, cx + Reach); ++x) {
            const float* p = row + 4 * x;
            if (p[3] > 0.0F && std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2])) {
                colours.push_back({p[0], p[1], p[2]});
            }
        }
    }
    return colours;
}

} // namespace

GradeTools::GradeTools(ColorPanel& panel, FrameGrabber& grabber, Host host)
    : panel_(panel), grabber_(grabber), host_(std::move(host)), windows_([this](const GradeWindow& window) {
          GradeStage stage = panel_.shownStage();
          stage.window = window;
          panel_.changeStage(stage);
      }) {
    panel_.setLutHandlers({[this](const QString& path, int points) { exportTable(path, points); }, [this] { takeReference(); }, [this] { match(); }});
}

std::shared_ptr<ViewerOverlay> GradeTools::overlay() {
    if (panel_.hasClip() && panel_.tool() == ColorPanel::Tool::Window) {
        return windows_.overlayFor(panel_.grade().stages[static_cast<std::size_t>(panel_.stage())].window, host_.frame());
    }
    windows_.reset();
    if (!panel_.hasClip() || panel_.qualifier()->pick() == QualifierPage::Pick::Off) {
        picker_.reset();
    } else if (!picker_) {
        picker_ = std::make_shared<PickOverlay>([this](const QPointF& at, Qt::KeyboardModifiers) { pick(at); });
    }
    return picker_;
}

void GradeTools::grab(const ColorGrade& grade, std::function<std::function<void()>(const QImage&)> evaluate) {
    grabber_.grab(
        [this, grade]() -> std::optional<FrameGrabber::Frame> {
            std::optional<ExportComposition> frame = host_.compose(grade);
            if (!frame) {
                return std::nullopt;
            }
            // Out of the pipeline as it is in the working space.
            ColorTransformRequest color = ColorManagement::instance().resolved(host_.color());
            color.outputColorSpace = color.workingColorSpace;
            color.limit = SignalLimit::Off;
            return FrameGrabber::Frame{std::move(*frame), color};
        },
        [this, clip = host_.clip(), evaluate = std::move(evaluate)](const QImage& picture) -> std::function<void()> {
            return [this, clip, finish = evaluate(picture)] {
                if (clip == host_.clip()) {
                    finish();
                }
            };
        },
        [this] { host_.message(say("The picture of this frame is not available.")); });
}

void GradeTools::pick(const QPointF& at) {
    const int stage = panel_.stage();
    grab(panel_.grade().before(stage), [this, at, stage](const QImage& picture) -> std::function<void()> {
        return [this, stage, colours = coloursAt(picture, at)] {
            if (colours.empty()) {
                host_.message(say("There is no color at this place."));
            } else if (stage == panel_.stage()) {
                panel_.qualifier()->addColours(colours);
            }
        };
    });
}

void GradeTools::takeReference() {
    grab(panel_.grade(), [this, name = host_.clipName()](const QImage& picture) -> std::function<void()> {
        // The spread of the colours is all that counts.
        constexpr int Side = 512;
        const QImage kept = std::max(picture.width(), picture.height()) > Side ? picture.scaled(Side, Side, Qt::KeepAspectRatio) : picture;
        return [this, name, kept] {
            if (kept.isNull()) {
                host_.message(say("The picture of this frame is not available."));
                return;
            }
            reference_ = kept;
            panel_.lut()->setReference(name);
        };
    });
}

void GradeTools::match() {
    if (reference_.isNull()) {
        return;
    }
    const ColorGrade before = panel_.grade();
    grab(before, [this, before, reference = reference_, linear = host_.linear()](const QImage& picture) -> std::function<void()> {
        return [this, before, stage = ShotMatch::match(picture, reference, linear)]() mutable {
            if (before != panel_.grade()) {
                return; // it was changed meanwhile: the measure does not hold any more
            }
            if (!stage) {
                host_.message(say("The picture is empty: nothing to match."));
                return;
            }
            stage->name = say("Shot Match");
            if (!panel_.addStage(std::move(*stage))) {
                host_.message(say("The grade has no room for another stage."));
            }
        };
    });
}

void GradeTools::exportTable(const QString& path, int points) {
    grabber_.run([this, path, points, grade = panel_.grade().at(host_.frame().context.sourceFrame), linear = host_.linear()]() -> std::function<void()> {
        const CubeLut::Handle table = grade.baked(QFileInfo(path).completeBaseName(), points, linear);
        QString error;
        const bool saved = table && table->save(path, &error);
        return [this, path, saved, error] {
            host_.message(saved ? say("Saved %1").arg(QFileInfo(path).fileName()) : say("The table was not saved: %1").arg(error));
        };
    });
}
