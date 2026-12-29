"""Scripts for Yosu VFX.

    import yosu

    project = yosu.project()
    clip = project.import_media(["C:/shots/plate.mov"])[0]
    timeline = project.timeline
    placed = timeline.add_clip(clip, track="V1", start=0)
    blur = placed.graph.add("blur.gaussian")
    yosu.render("C:/out/shot.mov", codec="prores422hq").wait()

Positions are frames of the timeline. Every call that changes something is one
step of Undo; Timeline.apply() and Graph.apply() put many changes into one.
What cannot be done raises yosu.Error and changes nothing.
"""

import ast as _ast
import io as _io
import json as _json
import os as _os
import sys as _sys
import threading as _threading
import time as _time
import traceback as _traceback

__all__ = ["Error", "Project", "Timeline", "Clip", "Graph", "Node", "RenderJob",
           "project", "effects", "codecs", "render"]


class Error(Exception):
    """The program refused a call; the text says why."""


class _Host:
    """One request, one answer, as lines of JSON over the pipes of the process."""

    def __init__(self):
        # What libraries write to the real standard output must not get between
        # the messages: it goes to the error output, which the console shows too.
        self._out = _os.fdopen(_os.dup(1), "wb", buffering=0)
        _os.dup2(2, 1)
        self._in = _os.fdopen(_os.dup(0), "rb")
        _os.dup2(_os.open(_os.devnull, _os.O_RDONLY), 0)
        self._lock = _threading.RLock()
        self._waiting = []  # to run, came while a thread waited for an answer

    def send(self, message):
        data = (_json.dumps(message) + "\n").encode("ascii")
        view = memoryview(data)
        while view:
            view = view[self._out.write(view):]

    def receive(self):
        line = self._in.readline()
        return _json.loads(line) if line else None

    def next(self):
        """The next script to run."""
        with self._lock:
            return self._waiting.pop(0) if self._waiting else self.receive()

    def call(self, question, /, **arguments):
        with self._lock:
            self.send({"call": question, "arguments": arguments})
            answer = self.receive()
            while answer is not None and "answer" not in answer:
                self._waiting.append(answer)
                answer = self.receive()
        if answer is None:
            _os._exit(0)  # the program is gone
        answer = answer["answer"]
        if "error" in answer:
            raise Error(answer["error"])
        return answer.get("result")


class _Console(_io.TextIOBase):
    """print(): collected for a moment. The program confirms every piece, so a
    script that prints without end waits for it instead of filling its memory."""

    def __init__(self, host, error):
        self._host, self._error = host, error
        self._text, self._size, self._last = [], 0, 0.0
        self._lock = _threading.RLock()

    encoding = "utf-8"

    def writable(self):
        return True

    def write(self, text):
        if not isinstance(text, str):
            raise TypeError("write() argument must be str")
        with self._lock:
            self._text.append(text)
            self._size += len(text)
            if self._size > 8192 or _time.monotonic() - self._last > 0.05:
                self.flush()
        return len(text)

    def flush(self):
        with self._lock:
            text = "".join(self._text)
            self._text, self._size = [], 0
            for at in range(0, len(text), 65536):
                self._host.call("console.print", text=text[at:at + 65536], error=self._error)
            self._last = _time.monotonic()


_host = None


def _call(question, /, **arguments):
    if _host is None:
        raise Error("This module works only inside Yosu VFX.")
    return _host.call(question, **arguments)


def _path(value):
    return _os.path.abspath(_os.fspath(value)).replace("\\", "/")


class Project:
    """The open project."""

    def _info(self):
        return _call("project.info")

    name = property(lambda self: self._info()["name"])
    path = property(lambda self: self._info()["path"], doc="Empty until it is saved.")
    changed = property(lambda self: self._info()["changed"], doc="Not saved yet.")
    media = property(lambda self: self._info()["media"], doc="A list of dicts: path, type, frames, rate.")

    def open(self, path, discard_changes=False):
        _call("project.open", path=_path(path), discard=discard_changes)

    def new(self, discard_changes=False):
        _call("project.new", discard=discard_changes)

    def save(self, path=None):
        _call("project.save", path=_path(path) if path is not None else "")

    def import_media(self, paths):
        """Files into the media bin; the names they have there. The files of a
        numbered sequence become one."""
        if isinstance(paths, (str, _os.PathLike)):
            paths = [paths]
        return _call("project.import", paths=[_path(path) for path in paths])

    @property
    def timelines(self):
        return [Timeline(index) for index in range(len(self._info()["timelines"]))]

    @property
    def timeline(self):
        """The one that is open."""
        return Timeline(self._info()["open"])

    def add_timeline(self, name, rate=None, size=None):
        """A new one, opened. rate: 24, 23.976 or (24000, 1001); size: (width, height)."""
        if rate is not None and not isinstance(rate, (tuple, list)):
            nearest = round(rate)
            rate = (nearest, 1) if abs(rate - nearest) < 1e-6 else (round(rate * 1.001) * 1000, 1001)
        return Timeline(_call("timeline.create", name=name, rate=rate, size=size))

    def undo(self):
        _call("project.undo")

    def redo(self):
        _call("project.redo")

    def __repr__(self):
        return "<Project %r>" % self.name


class Timeline:
    """A timeline by its place in the project. Reading or changing one opens it."""

    def __init__(self, index):
        self.index = index

    def _info(self):
        return _call("timeline.info", index=self.index)

    def _edit(self, name, *edits):
        return self.apply(edits, name)

    name = property(lambda self: _call("project.info")["timelines"][self.index])
    rate = property(lambda self: tuple(self._info()["rate"]), doc="Frames per second as a fraction.")
    size = property(lambda self: tuple(self._info()["size"]))
    frames = property(lambda self: self._info()["frames"], doc="Its length.")
    tracks = property(lambda self: self._info()["tracks"], doc="A list of dicts: id, name, type, locked, muted, solo.")
    markers = property(lambda self: self._info()["markers"])

    @property
    def playhead(self):
        return self._info()["playhead"]

    @playhead.setter
    def playhead(self, frame):
        _call("timeline.seek", index=self.index, frame=int(frame))

    @property
    def clips(self):
        return [Clip(self, clip["id"]) for clip in self._info()["clips"]]

    def open(self):
        _call("timeline.open", index=self.index)

    def rename(self, name):
        _call("timeline.rename", index=self.index, name=name)

    def remove(self):
        """With everything on it. This cannot be undone."""
        _call("timeline.remove", index=self.index)

    def apply(self, edits, name="Script"):
        """Many edits as one step of Undo, all of them or none. An edit is a dict
        with "do" and what the methods of Timeline and Clip take; "$0" stands for
        the result of the first one. Returns the results."""
        return _call("timeline.edit", index=self.index, name=name, edits=[dict(edit) for edit in edits])

    def add_clip(self, media, track=None, start=0, source_start=0, duration=None, video=True, audio=True):
        """Puts a file of the media bin there and replaces what was there. The
        sound goes to the audio track of the same number."""
        edit = {"do": "add", "media": _os.fspath(media).replace(_os.sep, "/"), "start": start, "source_start": source_start, "video": video, "audio": audio}
        if track is not None:
            edit["track"] = track
        if duration is not None:
            edit["duration"] = duration
        return Clip(self, self._edit("Add Clip", edit)[0])

    def remove_clips(self, clips):
        self._edit("Remove Clips", {"do": "remove", "clips": [getattr(clip, "id", clip) for clip in clips]})

    def add_marker(self, frame, label="", colour=0, frames=1):
        self._edit("Add Marker", {"do": "mark", "frame": frame, "label": label, "colour": colour, "frames": frames})

    def remove_marker(self, frame):
        self._edit("Delete Marker", {"do": "unmark", "frame": frame})

    def add_track(self, kind="video"):
        return _call("timeline.track", index=self.index, do="add", type=kind)

    def remove_track(self, track):
        _call("timeline.track", index=self.index, do="remove", track=track)

    def rename_track(self, track, name):
        _call("timeline.track", index=self.index, do="rename", track=track, name=name)

    def switch_track(self, track, locked=None, muted=None, solo=None):
        for switch, on in (("locked", locked), ("muted", muted), ("solo", solo)):
            if on is not None:
                _call("timeline.track", index=self.index, do="switch", track=track, switch=switch, on=bool(on))

    def __eq__(self, other):
        return isinstance(other, Timeline) and other.index == self.index

    def __hash__(self):
        return hash(self.index)

    def __repr__(self):
        return "<Timeline %d %r>" % (self.index, self.name)


class Clip:
    def __init__(self, timeline, id):
        self.timeline, self.id = timeline, id

    @property
    def info(self):
        """Everything about it as a dict."""
        for clip in self.timeline._info()["clips"]:
            if clip["id"] == self.id:
                return clip
        raise Error("This clip is gone.")

    def _set(self, **values):
        self.timeline._edit("Change Clip", dict(values, do="set", clip=self.id))

    name = property(lambda self: self.info["name"])
    media = property(lambda self: self.info["media"])
    track = property(lambda self: self.info["track"])
    start = property(lambda self: self.info["start"])
    duration = property(lambda self: self.info["duration"])
    end = property(lambda self: self.info["start"] + self.info["duration"], doc="The first frame behind it.")
    source_start = property(lambda self: self.info["source_start"])
    enabled = property(lambda self: self.info["enabled"], lambda self, on: self._set(enabled=bool(on)))
    colour = property(lambda self: self.info["colour"], lambda self, colour: self._set(colour=colour))
    speed = property(lambda self: self.info["speed"], lambda self, speed: self._set(speed=speed), doc="1 = normal, below 0 backwards.")
    fades = property(lambda self: tuple(self.info["fades"]), lambda self, fades: self._set(fades=list(fades)), doc="(in, out) in frames.")

    def move(self, start, track=None, linked=True):
        edit = {"do": "move", "clip": self.id, "start": start, "linked": linked}
        if track is not None:
            edit["track"] = track
        self.timeline._edit("Move Clip", edit)

    def trim(self, start=None, end=None, linked=True):
        edit = {"do": "trim", "clip": self.id, "linked": linked}
        if start is not None:
            edit["start"] = start
        if end is not None:
            edit["end"] = end
        self.timeline._edit("Trim Clip", edit)

    def split(self, frame):
        """Cuts it there. Returns the second half."""
        return Clip(self.timeline, self.timeline._edit("Split Clip", {"do": "split", "clip": self.id, "frame": frame})[0])

    def transition(self, frames, kind="crossDissolve"):
        """From the clip that ends where this one starts; 0 frames: a hard cut."""
        self._set(transition={"kind": kind, "frames": frames})

    def remove(self):
        self.timeline.remove_clips([self])

    @property
    def graph(self):
        """The nodes of the Effects page."""
        return Graph(self)

    def __eq__(self, other):
        return isinstance(other, Clip) and (other.timeline, other.id) == (self.timeline, self.id)

    def __hash__(self):
        return hash((self.timeline, self.id))

    def __repr__(self):
        return "<Clip %d %r>" % (self.id, self.name)


class Graph:
    """The node graph of a clip. "in" is Media In, "out" is Media Out."""

    def __init__(self, clip):
        self.clip = clip

    def _info(self):
        return _call("graph.info", index=self.clip.timeline.index, clip=self.clip.id)

    def apply(self, edits, name="Script"):
        """Many edits as one step of Undo, see Timeline.apply()."""
        return _call("graph.edit", index=self.clip.timeline.index, clip=self.clip.id, name=name, edits=[dict(edit) for edit in edits])

    @property
    def nodes(self):
        return [Node(self, node["id"]) for node in self._info()["nodes"]]

    connected = property(lambda self: self._info()["connected"], doc="A picture arrives at Media Out.")

    def add(self, effect, connect=True):
        """A new node, by default in front of Media Out."""
        return Node(self, self.apply([{"do": "add", "effect": effect, "connect": connect}], "Add Node")[0])

    def connect(self, source, target, port=0):
        """port: its number or name, such as "Mask"."""
        self.apply([{"do": "connect", "source": getattr(source, "id", source), "target": getattr(target, "id", target), "port": port}], "Connect Nodes")

    def disconnect(self, target, port=0):
        self.apply([{"do": "disconnect", "target": getattr(target, "id", target), "port": port}], "Disconnect Nodes")

    def find(self, effect):
        return [Node(self, node["id"]) for node in self._info()["nodes"] if node["effect"] == effect]


class Node:
    """node["radius"] reads a parameter, node["radius"] = 4 sets it."""

    def __init__(self, graph, id):
        self.graph, self.id = graph, id

    @property
    def info(self):
        for node in self.graph._info()["nodes"]:
            if node["id"] == self.id:
                return node
        raise Error("This node is gone.")

    def _edit(self, name, **edit):
        self.graph.apply([dict(edit, node=self.id)], name)

    effect = property(lambda self: self.info["effect"])
    inputs = property(lambda self: self.info["inputs"], doc="What feeds each port, by its name.")
    parameters = property(lambda self: self.info["parameters"])
    enabled = property(lambda self: self.info["enabled"], lambda self, on: self._edit("Bypass Node", do="enable", on=bool(on)))

    def __getitem__(self, parameter):
        try:
            return self.info["parameters"][parameter]
        except KeyError:
            raise KeyError("%s has no parameter %r" % (self.effect, parameter)) from None

    def __setitem__(self, parameter, value):
        self.set(parameter, value)

    def set(self, parameter, value, frame=None):
        """A number, the name of a choice, a colour (r, g, b) or a text. With a
        frame, counted from the start of the clip, it sets a keyframe."""
        edit = {"do": "set", "parameter": parameter, "value": list(value) if isinstance(value, tuple) else value}
        if frame is not None:
            edit["frame"] = frame
        self._edit("Change Node", **edit)

    def remove(self):
        self._edit("Delete Node", do="remove")

    def __eq__(self, other):
        return isinstance(other, Node) and (other.graph.clip, other.id) == (self.graph.clip, self.id)

    def __hash__(self):
        return hash((self.graph.clip, self.id))

    def __repr__(self):
        return "<Node %d %s>" % (self.id, self.effect)


class RenderJob:
    """An export in the background; several run one after the other."""

    def __init__(self, id):
        self.id = id

    def _info(self):
        return _call("render.info", job=self.id)

    state = property(lambda self: self._info()["state"], doc="waiting, running, done, failed or cancelled")
    progress = property(lambda self: self._info()["progress"], doc="0 to 1")
    message = property(lambda self: self._info()["message"])
    path = property(lambda self: self._info()["path"])

    def cancel(self):
        _call("render.cancel", job=self.id)

    def wait(self, progress=None):
        """Until it is done; progress(share) is called on the way. Raises Error if
        it failed or was cancelled."""
        while True:
            info = self._info()
            if progress is not None:
                progress(info["progress"])
            if info["state"] == "done":
                return info["path"]
            if info["state"] in ("failed", "cancelled"):
                raise Error(info["message"] or "The export was cancelled.")
            _time.sleep(0.1)

    def __repr__(self):
        return "<RenderJob %d %s>" % (self.id, self.state)


def project():
    return Project()


def effects():
    """Every node there is: a list of dicts with id, name, category, ports, parameters."""
    return _call("catalog.effects")


def codecs():
    """What render() takes as codec, with the containers and bit depths of each."""
    return _call("catalog.codecs")


def render(path, codec="h264", size=None, bit_depth=None, alpha=False, colour_space="", audio=None, timeline=None, in_parts=True, parts=0):
    """Exports the open timeline, or `timeline`, as it is now. What is changed
    later is not in the file. The suffix of the path chooses the container.
    `in_parts`: finished parts are kept beside the file until it is complete, and
    the same export started again after a stop goes on; `parts`: how many (2-99),
    0: a new one every few minutes (settings, Memory)."""
    arguments = {"path": _path(path), "codec": codec, "alpha": alpha, "colour_space": colour_space,
                 "in_parts": in_parts, "parts": parts}
    if size is not None:
        arguments["size"] = list(size)
    if bit_depth is not None:
        arguments["bit_depth"] = bit_depth
    if audio is not None:
        arguments["audio"] = audio
    if timeline is not None:
        arguments["index"] = timeline.index
    return RenderJob(_call("render.start", **arguments))


def _run(source, name, values):
    tree = _ast.parse(source, name)
    # As in every Python console: the value of a last expression is shown.
    last = tree.body.pop() if tree.body and isinstance(tree.body[-1], _ast.Expr) and name == "<console>" else None
    exec(compile(tree, name, "exec"), values)
    if last is not None:
        exec(compile(_ast.Interactive([last]), name, "single"), values)


def _serve():
    global _host
    _host = _Host()
    _sys.stdout, _sys.stderr = _Console(_host, False), _Console(_host, True)
    module = _sys.modules[__name__]
    console = {"__name__": "__main__", "yosu": module}
    folders = list(_sys.path)

    def flush():
        while True:
            _time.sleep(0.1)
            _sys.__dict__["stdout"].flush()

    _threading.Thread(target=flush, daemon=True).start()
    _host.send({"ready": "%d.%d.%d" % _sys.version_info[:3]})
    while True:
        message = _host.next()
        if message is None:
            return
        done = False
        try:
            if "file" in message:
                path = message["file"]
                _sys.path[:] = [_os.path.dirname(path)] + folders
                _sys.argv = [path]
                with open(path, "rb") as file:
                    _run(file.read(), path, {"__name__": "__main__", "__file__": path, "yosu": module})
            else:
                _run(message["code"], "<console>", console)
            done = True
        except SystemExit as end:
            done = not end.code
            if end.code and not isinstance(end.code, int):
                print(end.code, file=_sys.stderr)
        except BaseException:
            kind, error, trace = _sys.exc_info()
            shown = _traceback.TracebackException(kind, error, trace)
            # The lines of the script, not those of this module.
            shown.stack = _traceback.StackSummary.from_list([line for line in shown.stack if line.filename not in ("<yosu>", _ast.__file__)])
            _sys.stderr.write("".join(shown.format()))
        _sys.stdout.flush()
        _sys.stderr.flush()
        _host.send({"done": done})

