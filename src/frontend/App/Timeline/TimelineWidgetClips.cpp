// TimelineWidget: what is done to all selected clips.

#include "TimelineWidget.h"

#include "ClipboardData.h"
#include "MarkerDialog.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QMenu>
#include <QSet>
#include <QVBoxLayout>

#include <algorithm>
#include <limits>

std::vector<int> TimelineWidget::linkedClips(const std::vector<int>& ids) const {
    return isLinkedEditing() ? model_.withLinked(ids) : ids;
}

void TimelineWidget::selectionEdited() {
    selectEdgeEffect({});
    refreshTimeline();
    if (clipSelectionHandler_) {
        clipSelectionHandler_();
    }
}

void TimelineWidget::selectClips(std::vector<int> ids) {
    model_.setSelection(std::move(ids));
    selectionEdited();
}

void TimelineWidget::selectAllClips() {
    std::vector<int> ids;
    ids.reserve(model_.clips().size());
    for (const TimelineClip& clip : model_.clips()) {
        const TimelineTrack* track = model_.trackById(clip.trackId);
        if (track && (!trackFilter_ || track->type == *trackFilter_)) {
            ids.push_back(clip.id);
        }
    }
    selectClips(std::move(ids));
    notifyStatus(tr("%n clip(s) selected.", nullptr, static_cast<int>(model_.selection().size())));
}

void TimelineWidget::selectForward() {
    const TimelineClip* clip = model_.selectedClip();
    const int playhead = model_.playheadFrame();
    const int from = clip && playhead >= clip->startFrame && playhead < clip->endFrame() ? clip->startFrame : playhead;
    std::vector<int> ids;
    for (const TimelineClip& each : model_.clips()) {
        if (each.startFrame >= from && !model_.isTrackLocked(each.trackId)) {
            ids.push_back(each.id);
        }
    }
    selectClips(std::move(ids));
    notifyStatus(tr("%n clip(s) selected.", nullptr, static_cast<int>(model_.selection().size())));
}

void TimelineWidget::packSelection() {
    const std::vector<int> ids = linkedClips(model_.selection());
    if (model_.selection().size() < 2) {
        notifyStatus(tr("Select several timeline clips first."));
        return;
    }
    stopPlayback();
    if (!model_.packClips(ids)) {
        notifyStatus(tr("Not moved: another clip lies where they would go, or a track is locked."));
        return;
    }
    tracksEdited(tr("Pack Clips"));
    notifyStatus(tr("%n clip(s) lie one after the other.", nullptr, static_cast<int>(model_.selection().size())));
}

void TimelineWidget::setSelectionColour(int colour) {
    bool changed = false;
    for (const int id : model_.selection()) {
        changed = model_.setClipColour(id, colour) || changed;
    }
    if (changed) {
        update();
        notifyProjectChanged(tr("Clip Color"));
        if (clipSelectionHandler_) {
            clipSelectionHandler_();
        }
    }
}

void TimelineWidget::removeSelection() {
    stopPlayback();
    if (edgeEffectState(selectedEdgeEffect_)) {
        if (!removeEdgeEffect(selectedEdgeEffect_.clipId, selectedEdgeEffect_.edge)) {
            notifyStatus(tr("The track is locked."));
        }
        return;
    }
    const std::size_t before = model_.clips().size();
    if (!model_.removeSelection()) {
        notifyStatus(model_.selection().empty() ? tr("Select a timeline clip first.") : tr("The track is locked."));
        return;
    }
    const int removed = static_cast<int>(before - model_.clips().size());
    refreshTimeline();
    notifyFrameChanged();
    notifyProjectChanged(removed > 1 ? tr("Delete Clips") : tr("Delete Clip"));
    notifyStatus(tr("%n clip(s) removed; the empty timeline space was preserved.", nullptr, removed));
}

void TimelineWidget::toggleSelectionDisabled() {
    const TimelineClip* clip = model_.selectedClip();
    if (!clip) {
        notifyStatus(tr("Select a timeline clip first."));
        return;
    }
    stopPlayback();
    const bool disabled = !clip->disabled;
    bool changed = false;
    for (const int id : linkedClips(model_.selection())) {
        changed = model_.setClipDisabled(id, disabled) || changed;
    }
    if (!changed) {
        notifyStatus(tr("The track is locked."));
        return;
    }
    tracksEdited(disabled ? tr("Disable Clip") : tr("Enable Clip"));
}

// --- Drag of several clips ----------------------------------------------------

TimelineWidget::Grabbed TimelineWidget::grabClips(int clipId) const {
    Grabbed grabbed;
    grabbed.several = model_.selection().size() > 1 && model_.isSelected(clipId);
    grabbed.ids = linkedClips(grabbed.several ? model_.selection() : std::vector<int>{clipId});
    const TimelineClip* held = model_.clipById(clipId);
    int first = held->startFrame;
    int last = held->endFrame();
    for (const int id : grabbed.ids) {
        const TimelineClip& clip = *model_.clipById(id);
        first = std::min(first, clip.startFrame);
        last = std::max(last, clip.endFrame());
    }
    grabbed.before = held->startFrame - first;
    grabbed.after = last - held->startFrame;
    return grabbed;
}

void TimelineWidget::moveGrabbed(const TimelineClip& held, const TimelineTrack& target, int startFrame, bool finished) {
    // The ends of the clip held and those of all of them snap.
    const auto edges = [&](int start) {
        return std::array<int, 4>{start, start + held.durationFrames, start - grabbed_.before, start + grabbed_.after};
    };
    const std::array<int, 4> wanted = edges(startFrame);
    startFrame = std::max(grabbed_.before, startFrame + snapOffset({wanted[0], wanted[1], wanted[2], wanted[3]}));
    const std::array<int, 4> reached = edges(startFrame);
    confirmSnap({reached[0], reached[1], reached[2], reached[3]});

    ClipsMove move;
    move.distance = startFrame - held.startFrame;
    move.type = target.type;
    if (model_.isVideoClip(held) == (target.type == TimelineTrackType::Video)) {
        move.trackSteps = model_.trackPosition(target.id) - model_.trackPosition(held.trackId);
    }
    const int previousTotalFrames = model_.totalFrames();
    bool moved = model_.moveClips(grabbed_.ids, move);
    if (!moved && move.trackSteps != 0) {
        move.trackSteps = 0; // no such tracks for all of them: along the timeline only
        moved = model_.moveClips(grabbed_.ids, move);
    }
    if (!moved) {
        if (finished) {
            notifyStatus(tr("Move canceled: something is in the way, or a track is locked."));
        }
        return;
    }
    if (model_.totalFrames() != previousTotalFrames) {
        refreshTimeline();
    } else {
        update();
        updateFrameDisplay();
        updateTransportControls();
    }
}

// --- Clipboard ----------------------------------------------------------------

void TimelineWidget::copySelection() {
    if (model_.selection().empty()) {
        notifyStatus(tr("Select a timeline clip first."));
        return;
    }
    ClipSet clips = copyClips(model_, linkedClips(model_.selection()));
    clips.project = projectKey_;
    const int count = static_cast<int>(clips.clips.size());
    QApplication::clipboard()->setMimeData(new ClipboardData(std::move(clips)));
    notifyStatus(tr("%n clip(s) copied.", nullptr, count));
}

void TimelineWidget::cutSelection() {
    if (model_.selection().empty()) {
        notifyStatus(tr("Select a timeline clip first."));
        return;
    }
    stopPlayback();
    copySelection();
    const std::vector<int> selected = model_.selection();
    model_.setSelection(linkedClips(selected));
    if (!model_.removeSelection()) {
        model_.setSelection(selected);
        notifyStatus(tr("The track is locked."));
        return;
    }
    refreshTimeline();
    notifyFrameChanged();
    notifyProjectChanged(tr("Cut Clips"));
}

void TimelineWidget::shiftMix(const TimeShift& shift) {
    if (shift.distance == 0) {
        return;
    }
    std::vector<TrackShift> shifts;
    for (const TimelineTrack& track : model_.tracks()) {
        if (!track.locked) {
            shifts.push_back({track.id, shift});
        }
    }
    replaceMix(std::make_shared<const AudioMix>(shiftedMix(shifts)));
}

bool TimelineWidget::placeClips(ClipSet clips, SourceEdit edit, int frame, const QString& name) {
    const int playheadBefore = model_.playheadFrame();
    // From another project: its groups are unknown here, its files may be new.
    QSet<QString> asked;
    for (TimelineClip& clip : clips.clips) {
        if (clips.project != projectKey_) {
            clip.multicam = {};
        }
        const QString path = QString::fromStdString(clip.sourcePath);
        if (!mediaAssets_.contains(path) && !isComposition(clip.sourcePath) && mediaImportHandler_ && !asked.contains(path)) {
            asked.insert(path);
            mediaImportHandler_(path);
        }
    }
    const EditResult result = model_.pasteClips(clips, edit, frame);
    if (result.problem != EditProblem::None) {
        notifyStatus(result.problem == EditProblem::TrackLocked ? tr("A track the clips belong to is locked.")
                                                                : tr("There are no clips to paste."));
        return false;
    }
    registerCompositionOfClips();
    shiftMix(result.shift);
    model_.setPlayheadFrame(std::min(result.endFrame, std::max(0, model_.totalFrames() - 1)));
    // The next paste goes on behind this one, also at the end of the timeline.
    appendFrame_ = result.endFrame == model_.totalFrames() ? result.endFrame : -1;
    selectionEdited();
    notifyFrameChanged();
    notifyProjectChanged(name, false, playheadBefore);
    notifyStatus(tr("%n clip(s) pasted.", nullptr, static_cast<int>(clips.clips.size())));
    return true;
}

bool TimelineWidget::pasteClips(SourceEdit edit) {
    ClipSet clips = ClipboardData::read(QApplication::clipboard()->mimeData());
    if (clips.empty()) {
        notifyStatus(tr("There are no clips to paste."));
        return false;
    }
    stopPlayback();
    const bool append = appendFrame_ >= 0 && appendFrame_ == model_.totalFrames() && model_.playheadFrame() == appendFrame_ - 1;
    return placeClips(std::move(clips), edit, append ? appendFrame_ : model_.playheadFrame(),
                      edit == SourceEdit::Insert ? tr("Paste Insert") : tr("Paste"));
}

void TimelineWidget::duplicateSelection() {
    const std::vector<int> ids = linkedClips(model_.selection());
    if (ids.empty()) {
        notifyStatus(tr("Select a timeline clip first."));
        return;
    }
    stopPlayback();
    int end = 0;
    for (const int id : ids) {
        end = std::max(end, model_.clipById(id)->endFrame());
    }
    ClipSet clips = copyClips(model_, ids);
    clips.project = projectKey_;
    const SourceEdit edit = model_.hasRoomFor(clips, end) ? SourceEdit::Overwrite : SourceEdit::Insert;
    placeClips(std::move(clips), edit, end, tr("Duplicate Clips"));
}

void TimelineWidget::pasteAttributes(const ClipAttributes& which) {
    const ClipSet clips = ClipboardData::read(QApplication::clipboard()->mimeData());
    if (clips.empty() || model_.selection().empty()) {
        notifyStatus(clips.empty() ? tr("Copy a clip first.") : tr("Select the clips that shall get the attributes."));
        return;
    }
    finishEdit();
    const int changed = model_.pasteAttributes(model_.selection(), clips, which);
    if (changed == 0) {
        notifyStatus(tr("No selected clip can take them: picture goes to pictures, sound to sounds, not on locked tracks."));
        return;
    }
    selectionEdited();
    notifyFrameChanged();
    notifyProjectChanged(tr("Paste Attributes"));
    notifyStatus(tr("Attributes given to %n clip(s).", nullptr, changed));
}

void TimelineWidget::askPasteAttributes() {
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("pasteAttributesDialog"));
    dialog.setWindowTitle(tr("Paste Attributes"));
    auto* layout = new QVBoxLayout(&dialog);
    const auto add = [&](const QString& name, const QString& text) {
        auto* box = new QCheckBox(text, &dialog);
        box->setObjectName(name);
        box->setChecked(true);
        layout->addWidget(box);
        return box;
    };
    const QCheckBox* look = add(QStringLiteral("attributesLook"), tr("Transform, cropping and blending; volume of a sound"));
    const QCheckBox* effects = add(QStringLiteral("attributesEffects"), tr("Effects"));
    const QCheckBox* grade = add(QStringLiteral("attributesGrade"), tr("Color grade"));
    const QCheckBox* fades = add(QStringLiteral("attributesFades"), tr("Fades"));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() == QDialog::Accepted) {
        pasteAttributes({look->isChecked(), effects->isChecked(), grade->isChecked(), fades->isChecked()});
    }
}

void TimelineWidget::fillClipMenu(QMenu& menu, bool onClip, int frame) {
    const bool holdsClips = ClipboardData::holdsClips(QApplication::clipboard()->mimeData());
    const auto pasteAt = [this, frame](SourceEdit edit) {
        setPlayheadFrame(frame);
        pasteClips(edit);
    };
    if (!onClip) {
        menu.addAction(tr("Paste Here"), this, [pasteAt] { pasteAt(SourceEdit::Overwrite); })->setEnabled(holdsClips);
        menu.addAction(tr("Paste Insert Here"), this, [pasteAt] { pasteAt(SourceEdit::Insert); })->setEnabled(holdsClips);
        menu.addAction(tr("Select All Clips"), this, [this] { selectAllClips(); });
        return;
    }
    menu.addAction(tr("Cut"), this, [this] { cutSelection(); });
    menu.addAction(tr("Copy"), this, [this] { copySelection(); });
    menu.addAction(tr("Paste Attributes…"), this, [this] { askPasteAttributes(); })->setEnabled(holdsClips);
    menu.addAction(tr("Duplicate"), this, [this] { duplicateSelection(); });
    menu.addAction(tr("Delete"), this, [this] { removeSelection(); });
    menu.addSeparator();
    menu.addAction(tr("Pack Selected Clips Sequentially"), this, [this] { packSelection(); })->setEnabled(model_.selection().size() > 1);
    QMenu* colours = menu.addMenu(tr("Clip Color"));
    colours->addAction(tr("By Kind"), this, [this] { setSelectionColour(0); });
    for (std::size_t index = 0; index < timelinePaints().size(); ++index) {
        const TimelinePaint& paint = timelinePaints()[index];
        colours->addAction(paint.icon(), QObject::tr(paint.name), this, [this, index] { setSelectionColour(static_cast<int>(index) + 1); });
    }
    menu.addAction(model_.selectedClip()->disabled ? tr("Enable Clip") : tr("Disable Clip"), this, [this] { toggleSelectionDisabled(); });
}
