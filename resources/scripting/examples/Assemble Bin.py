# Puts every film and picture of the media bin on a new timeline, one after the
# other, with a dissolve of half a second between them. One step of Undo.
import yosu

project = yosu.project()
media = [item for item in project.media if item["type"] != "audio"]
if not media:
    raise SystemExit("The media bin has no films or pictures.")

timeline = project.add_timeline("Assembly")
numerator, denominator = timeline.rate
half = round(numerator / denominator / 2)

start = 0
edits = []
for item in media:
    edits.append({"do": "add", "media": item["path"], "track": "V1", "start": start})
    start += item["frames"] or round(5 * numerator / denominator)
placed = timeline.apply(edits, "Assemble Bin")
for clip in placed[1:]:
    try:
        yosu.Clip(timeline, clip).transition(half)
    except yosu.Error as reason:  # no frames beyond the cut
        print(reason)
print(len(placed), "clips,", timeline.frames, "frames")
