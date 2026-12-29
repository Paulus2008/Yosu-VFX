#include "App/Timeline/TimelineModel.h"

#include <cassert>

int main() {
    TimelineModel timeline;
    const int clipId = timeline.addClip("plate.exr", 1, 0);
    const int nextClipId = timeline.addClip("matte.exr", 1, 120, 48);
    const int upperTrackClipId = timeline.addClip("overlay.exr", 2, 0, 48);
    const int audioClipId = timeline.addClip("music.wav", 5, 0, 24);
    const TimelineClip* clip = timeline.clipById(clipId);
    assert(clip);
    assert(timeline.tracks().size() == 8);
    assert(audioClipId != -1);
    assert(timeline.clipById(audioClipId)->trackId == 5);
    assert(clip->startFrame == 0);
    assert(clip->durationFrames == timeline.defaultClipDuration());
    assert(timeline.clipById(nextClipId)->startFrame == clip->endFrame());
    assert(upperTrackClipId != -1);
    assert(timeline.addClip("blocked.exr", 1, 20, 10) == -1);
    assert(timeline.moveClip(upperTrackClipId, 3, 60));
    assert(timeline.clipById(upperTrackClipId)->trackId == 3);

    assert(timeline.trimRight(clipId, 96));
    assert(timeline.trimLeft(clipId, 24));
    clip = timeline.clipById(clipId);
    assert(clip->startFrame == 24);
    assert(clip->endFrame() == 96);
    assert(clip->durationFrames == 72);
    assert(clip->sourceStartFrame == 24);
    assert(timeline.trimRight(clipId, 150));
    assert(timeline.clipById(clipId)->endFrame() ==
           timeline.clipById(nextClipId)->startFrame);
    assert(timeline.trimRight(clipId, 96));

    assert(timeline.selectClip(clipId));
    const int splitClipId = timeline.splitSelectedAt(60);
    assert(splitClipId != -1);
    const TimelineClip* leftHalf = timeline.clipById(clipId);
    const TimelineClip* rightHalf = timeline.clipById(splitClipId);
    assert(leftHalf->startFrame == 24);
    assert(leftHalf->endFrame() == 60);
    assert(leftHalf->sourceStartFrame == 24);
    assert(rightHalf->startFrame == 60);
    assert(rightHalf->endFrame() == 96);
    assert(rightHalf->sourceStartFrame == 60);
    assert(timeline.clipById(nextClipId)->startFrame == 120);
    assert(timeline.selectedClip()->id == splitClipId);
    assert(timeline.splitSelectedAt(60) == -1);
    assert(timeline.splitSelectedAt(96) == -1);

    timeline.setPlayheadFrame(60);
    assert(timeline.playheadFrame() == 60);
    assert(timeline.stepFrames(1) == 61);
    assert(timeline.stepFrames(-1) == 60);
    assert(timeline.stepFrames(-1000) == 0);
    assert(timeline.stepFrames(1000) == timeline.totalFrames() - 1);
    timeline.stop();
    assert(timeline.playheadFrame() == 0);

    assert(timeline.trimRight(splitClipId, 60));
    rightHalf = timeline.clipById(splitClipId);
    assert(rightHalf->durationFrames == 1);
    assert(!timeline.trimRight(splitClipId, 60));
    assert(timeline.trimLeft(splitClipId, 0) == false);

    TimelineModel linkedTimeline;
    const int linkedVideo = linkedTimeline.addClip("movie.mp4", 1, 0, 72);
    const int linkedAudio = linkedTimeline.addClip("movie.mp4", 5, 0, 72);
    assert(linkedTimeline.linkClips(linkedVideo, linkedAudio));
    const int linkedGroup = linkedTimeline.clipById(linkedVideo)->linkGroupId;
    assert(linkedGroup > 0);
    assert(linkedTimeline.selectClip(linkedVideo));
    const int linkedRightVideo = linkedTimeline.splitSelectedAt(30);
    assert(linkedRightVideo > 0);
    assert(linkedTimeline.clipById(linkedRightVideo)->linkGroupId == linkedGroup);
    assert(linkedTimeline.linkedClipsAt(linkedRightVideo, 50) == std::vector<int>{linkedAudio});
    assert(linkedTimeline.setClipLinkGroupId(linkedAudio, linkedGroup));

    TimelineModel linkedMoveTimeline;
    const int movingVideo = linkedMoveTimeline.addClip("linked.mov", 1, 0, 72);
    const int movingAudio = linkedMoveTimeline.addClip("linked.mov", 5, 0, 72);
    const int audioBlocker = linkedMoveTimeline.addClip("music.wav", 5, 96, 24);
    assert(audioBlocker > 0);
    assert(linkedMoveTimeline.linkClips(movingVideo, movingAudio));
    assert(linkedMoveTimeline.moveLinkedClip(movingVideo, 2, 24));
    assert(linkedMoveTimeline.clipById(movingVideo)->trackId == 2);
    assert(linkedMoveTimeline.clipById(movingVideo)->startFrame == 24);
    assert(linkedMoveTimeline.clipById(movingAudio)->startFrame == 24);
    assert(!linkedMoveTimeline.moveLinkedClip(movingVideo, 2, 96));
    assert(linkedMoveTimeline.clipById(movingVideo)->startFrame == 24);
    assert(linkedMoveTimeline.clipById(movingAudio)->startFrame == 24);

    TimelineModel linkedTrimTimeline;
    const int trimmingVideo = linkedTrimTimeline.addClip("trim.mov", 1, 0, 72);
    const int trimmingAudio = linkedTrimTimeline.addClip("trim.mov", 5, 0, 72);
    assert(linkedTrimTimeline.linkClips(trimmingVideo, trimmingAudio));
    assert(linkedTrimTimeline.trimLinkedLeft(trimmingVideo, 12));
    assert(linkedTrimTimeline.clipById(trimmingVideo)->startFrame == 12);
    assert(linkedTrimTimeline.clipById(trimmingAudio)->startFrame == 12);
    assert(linkedTrimTimeline.clipById(trimmingVideo)->sourceStartFrame == 12);
    assert(linkedTrimTimeline.clipById(trimmingAudio)->sourceStartFrame == 12);
    assert(linkedTrimTimeline.trimLinkedRight(trimmingVideo, 60));
    assert(linkedTrimTimeline.clipById(trimmingVideo)->durationFrames == 48);
    assert(linkedTrimTimeline.clipById(trimmingAudio)->durationFrames == 48);
    assert(linkedTrimTimeline.clips().size() == 2);

    TimelineModel mediaRemovalTimeline;
    const int removedImage = mediaRemovalTimeline.addClip("remove.png", 1, 0, 24);
    mediaRemovalTimeline.addClip("keep.png", 1, 24, 24);
    assert(mediaRemovalTimeline.removeClipsFromSourcePath("remove.png"));
    assert(mediaRemovalTimeline.clipById(removedImage) == nullptr);
    assert(mediaRemovalTimeline.clips().size() == 1);

    TimelineModel unalignedLinkedMoveTimeline;
    const int unalignedVideo =
        unalignedLinkedMoveTimeline.addClip("unaligned.mov", 1, 0, 72);
    const int unalignedAudio =
        unalignedLinkedMoveTimeline.addClip("unaligned.mov", 5, 0, 72);
    assert(unalignedLinkedMoveTimeline.linkClips(unalignedVideo, unalignedAudio));
    assert(unalignedLinkedMoveTimeline.selectClip(unalignedVideo));
    const int unalignedVideoRight =
        unalignedLinkedMoveTimeline.splitSelectedAt(30);
    assert(unalignedLinkedMoveTimeline.moveLinkedClip(unalignedVideoRight, 1, 40));
    assert(unalignedLinkedMoveTimeline.clips().size() == 4);
    assert(unalignedLinkedMoveTimeline.clipById(unalignedAudio)->durationFrames == 30);
    assert(unalignedLinkedMoveTimeline.clipById(unalignedAudio)->startFrame == 0);
    const TimelineClip* alignedAudioRight = nullptr;
    for (const TimelineClip& candidate : unalignedLinkedMoveTimeline.clips()) {
        if (candidate.trackId == 5 && candidate.sourceStartFrame == 30) {
            alignedAudioRight = &candidate;
        }
    }
    assert(alignedAudioRight && alignedAudioRight->startFrame == 40 &&
           alignedAudioRight->durationFrames == 42);

    TimelineModel segmentedLinkedMoveTimeline;
    const int segmentedVideo =
        segmentedLinkedMoveTimeline.addClip("segmented.mov", 1, 0, 72);
    const int segmentedAudio =
        segmentedLinkedMoveTimeline.addClip("segmented.mov", 5, 0, 72);
    assert(segmentedLinkedMoveTimeline.linkClips(segmentedVideo, segmentedAudio));
    assert(segmentedLinkedMoveTimeline.selectClip(segmentedAudio));
    const int segmentedAudioMiddle =
        segmentedLinkedMoveTimeline.splitSelectedAt(30);
    assert(segmentedLinkedMoveTimeline.selectClip(segmentedAudioMiddle));
    assert(segmentedLinkedMoveTimeline.splitSelectedAt(50) > 0);
    assert(segmentedLinkedMoveTimeline.moveLinkedClip(segmentedVideo, 2, 20));
    assert(segmentedLinkedMoveTimeline.clipById(segmentedVideo)->startFrame == 20);
    assert(segmentedLinkedMoveTimeline.clipById(segmentedAudio)->startFrame == 20);
    assert(segmentedLinkedMoveTimeline.clipById(segmentedAudioMiddle)->startFrame == 50);
    for (const TimelineClip& candidate : segmentedLinkedMoveTimeline.clips()) {
        if (candidate.trackId == 5 && candidate.sourceStartFrame == 50) {
            assert(candidate.startFrame == 70);
        }
    }

    TimelineModel rejectedUnalignedMoveTimeline;
    const int rejectedVideo =
        rejectedUnalignedMoveTimeline.addClip("rejected.mov", 1, 0, 72);
    const int rejectedAudio =
        rejectedUnalignedMoveTimeline.addClip("rejected.mov", 5, 0, 72);
    assert(rejectedUnalignedMoveTimeline.addClip("blocker.mov", 2, 40, 20) > 0);
    assert(rejectedUnalignedMoveTimeline.linkClips(rejectedVideo, rejectedAudio));
    assert(rejectedUnalignedMoveTimeline.selectClip(rejectedVideo));
    const int rejectedVideoRight =
        rejectedUnalignedMoveTimeline.splitSelectedAt(30);
    assert(!rejectedUnalignedMoveTimeline.moveLinkedClip(rejectedVideoRight, 2, 40));
    assert(rejectedUnalignedMoveTimeline.clips().size() == 4);
    assert(rejectedUnalignedMoveTimeline.clipById(rejectedAudio)->durationFrames == 72);

    TimelineModel linkedSplitTimeline;
    const int splitVideo = linkedSplitTimeline.addClip("split.mov", 1, 0, 72);
    const int splitAudio = linkedSplitTimeline.addClip("split.mov", 5, 0, 72);
    assert(linkedSplitTimeline.linkClips(splitVideo, splitAudio));
    assert(linkedSplitTimeline.selectClip(splitVideo));
    const int splitVideoRight = linkedSplitTimeline.splitSelectedAt(30);
    assert(linkedSplitTimeline.selectClip(splitAudio));
    const int splitAudioRight = linkedSplitTimeline.splitSelectedAt(30);
    assert(linkedSplitTimeline.linkedClipsAt(splitVideoRight, 30) ==
           std::vector<int>{splitAudioRight});

    TimelineModel migratedSegmentsTimeline;
    const int firstVideoSegment =
        migratedSegmentsTimeline.addClip("legacy.mov", 1, 0, 30);
    const int firstAudioSegment =
        migratedSegmentsTimeline.addClip("legacy.mov", 5, 0, 30);
    assert(migratedSegmentsTimeline.linkClips(
        firstVideoSegment, firstAudioSegment));
    const int secondVideoSegment =
        migratedSegmentsTimeline.addClip("legacy.mov", 1, 30, 42);
    const int secondAudioSegment =
        migratedSegmentsTimeline.addClip("legacy.mov", 5, 30, 42);
    assert(migratedSegmentsTimeline.setClipSourceStartFrame(secondVideoSegment, 30));
    assert(migratedSegmentsTimeline.setClipSourceStartFrame(secondAudioSegment, 30));
    assert(migratedSegmentsTimeline.linkClips(
        secondVideoSegment, secondAudioSegment));
    assert(migratedSegmentsTimeline.clipById(secondVideoSegment)->linkGroupId ==
           migratedSegmentsTimeline.clipById(firstVideoSegment)->linkGroupId);

    assert(timeline.selectClip(splitClipId));
    assert(timeline.removeSelection());
    assert(timeline.clipById(splitClipId) == nullptr);
    assert(timeline.clipById(nextClipId)->startFrame == 120);
    assert(timeline.totalFrames() == 168);
    assert(timeline.inPointFrame() == 0);
    timeline.setInPointFrame(30);
    timeline.setOutPointFrame(80);
    assert(timeline.inPointFrame() == 30);
    assert(timeline.outPointFrame() == 80);

    // Hit test at the playhead: video clips in stacking order from the top
    // (Video 1 is what the viewer shows), audio is never a target.
    TimelineModel stacked;
    const int bottom = stacked.addClip("bottom.mov", 3, 0, 100);
    const int top = stacked.addClip("top.mov", 1, 20, 30);
    const int middle = stacked.addClip("middle.mov", 2, 10, 60);
    assert(stacked.addClip("music.wav", 5, 0, 100) > 0);
    const std::vector<const TimelineClip*> atTwentyFive =
        stacked.videoStackAt(25);
    assert(atTwentyFive.size() == 3);
    assert(atTwentyFive[0]->id == top && atTwentyFive[1]->id == middle &&
           atTwentyFive[2]->id == bottom);
    assert(stacked.topVideoClipAt(25)->id == top);
    assert(stacked.layersAt(25).primary->id == top);
    // Past the top clip the next one down is the visible one.
    assert(stacked.topVideoClipAt(60)->id == middle);
    assert(stacked.videoStackAt(60).size() == 2);
    assert(stacked.topVideoClipAt(5)->id == bottom);
    assert(stacked.topVideoClipAt(100) == nullptr);
    assert(stacked.videoStackAt(100).empty());

    // Markers: both halves of a split keep them, the timebase rescales them.
    TimelineModel marked;
    const int markedClip = marked.addClip("a.mov", 1, 0, 100);
    ClipMarker note;
    note.sourceFrame = 60;
    note.colour = 3;
    assert(marked.setClipMarkers(markedClip, {note}));
    note.frames = 24;
    marked.setMarkers({note});
    marked.selectClip(markedClip);
    const int markedRight = marked.splitSelectedAt(50);
    assert(TimelineModel::visibleMarkerRanges(*marked.clipById(markedClip)).empty());
    assert(TimelineModel::visibleMarkerRanges(*marked.clipById(markedRight)).front().first == 60);
    marked.setFrameRate(FrameRate(48, 1));
    assert(marked.markers().front().sourceFrame == 120 && marked.markers().front().frames == 48);

    // A locked track takes no edit.
    assert(marked.setTrackSwitch(1, TrackSwitch::Locked, true) && marked.isTrackLocked(1));
    assert(!marked.trimRight(markedRight, 110) && !marked.trimLeft(markedClip, 5));
    assert(!marked.moveClip(markedRight, 2, 0) && marked.addClip("b.mov", 1, 500, 10) < 0);
    marked.selectClip(markedClip);
    assert(marked.splitSelectedAt(10) < 0 && !marked.removeSelection());
    marked.setTrackSwitch(1, TrackSwitch::Locked, false);
    assert(marked.moveClip(markedRight, 2, 0));

    return 0;
}
