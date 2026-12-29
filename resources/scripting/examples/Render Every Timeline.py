# Renders every timeline of the project beside its file as ProRes 422 HQ.
import os
import yosu

project = yosu.project()
if not project.path:
    raise SystemExit("Save the project first.")
folder = os.path.dirname(project.path)

jobs = []
for timeline in project.timelines:
    name = "".join(c if c.isalnum() or c in " -_" else "_" for c in timeline.name)
    jobs.append(yosu.render(os.path.join(folder, name + ".mov"), codec="prores422hq", timeline=timeline))
for job in jobs:
    print(job.wait())
