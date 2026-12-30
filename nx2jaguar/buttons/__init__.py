"""nx2j buttons: PlayStation 4 buttons where the game shows those of the Switch.

buttons.toml beside game.toml names the fonts, textures and texts of the game that show buttons; the engine's plug-in
(engines/) reads and changes them, draw.py and icons.py draw, pixels.py has the formats. Out of the player's own files comes
<build>/buttons/buttons.bin: for each changed file of the RomFS which parts of it stay and what stands between them.
The package carries it, and runtime/buttons.c gives the game the changed files while it reads its RomFS. So nothing on
the console's disk changes, the setting button_icons = switch brings the old ones back, and with any other game data
they stay.

buttons.bin, little endian: "NXRB", u32 version 1, u32 files, u32 pieces, u32 bytes of names, u32 0; then
  file    u64 bytes, u64 FNV-1a of its first and its last SEEN bytes, u64 bytes with the pieces, not fewer, u32 when (0
          always, 1 Cross confirms, 2 Circle confirms; and 4: only together with the last file without this mark), u32
          its path in the names, u32 first piece, u32 pieces
  piece   u64 where, u32 bytes, u32 0: of buttons.bin, 1: of the file
then the names, each with a 0 behind it, and the data.
"""
import json
import os
import struct
import tomllib
from typing import NamedTuple

from .. import build
from ..project import TOOLKIT, ProjectError

HELP = "PlayStation 4 buttons in place of the Switch's in the game's pictures"
TABLE = "buttons.toml"
SEEN = 4096                 # (runtime/fs.c ROM_SEEN)
MOST = 1 << 30              # of one piece: its size has 32 bits, and a file may be larger
KEEP = 8192                 # a shorter part of the old file is written with the new: every piece is a read of its own


class Mistake(Exception):
    """The table and the game's files do not go together."""


class Change(NamedTuple):
    path: str               # in the RomFS
    when: int               # 0 always, 1 when Cross confirms, 2 when Circle does
    old: bytes              # or, for a file too large to load, what gives its parts and its len()
    pieces: list            # what it becomes: (from, bytes) of the old file, or new bytes
    shown: list             # for a look: (name, (before, after)), or (name, (after,))
    tied: bool = False      # only right together with the last change before it that is not tied

    def new(self):
        return b"".join(p if isinstance(p, bytes) else self.old[p[0]:p[0] + p[1]] for p in self.pieces)


def arguments(parser):
    parser.add_argument("--preview", metavar="FILE.png", help="also a picture of the new buttons beside the old ones")


def run(project, args):
    if not (project.root / TABLE).is_file():
        raise ProjectError(f"no {TABLE} in {project.root}: which pictures show buttons is written there "
                           "(engines/*/pictures.py)")
    changes = make(project)
    if args.preview:
        preview(changes, args.preview)
        print(f"{args.preview}: the new buttons beside the old ones")


def ensure(project):
    """buttons.bin, made when it is missing or old; None for a game without a table."""
    out = project.path("buttons")
    if not (project.root / TABLE).is_file() or not project.path("romfs"):
        return None
    try:
        made_from = json.loads(out.with_suffix(".key").read_text())
    except (OSError, ValueError):
        made_from = None
    if not out.is_file() or not made_from or made_from != {name: build.digest(name) for name in made_from} or \
            not set(sources(project)) <= made_from.keys():
        make(project)
    return out


def sources(project):
    """The files of the toolkit and of the project that buttons.bin depends on, beside the game's own"""
    import engines
    name = project.cfg["game"]["engine"]
    of_engine = (TOOLKIT / "engines" / name / f for f in getattr(engines.load(name), "BUTTONS", ()))
    return [str(f) for f in (*sorted(TOOLKIT.glob("nx2jaguar/buttons/*.*")), project.root / TABLE,
                             project.path("romfs_index"), project.root / f"{name}.toml", *of_engine)]


def make(project):
    import engines
    from shaders import ShaderError
    engine, out = engines.load(project.cfg["game"]["engine"]), project.path("buttons")
    if not hasattr(engine, "buttons"):
        raise ProjectError(f"{TABLE}: the engine '{project.cfg['game']['engine']}' has no plug-in that finds buttons")
    if not project.path("romfs"):
        raise ProjectError("the program has no RomFS to look for buttons in")
    try:
        table = tomllib.loads((project.root / TABLE).read_text(encoding="utf-8"))
        out.parent.mkdir(parents=True, exist_ok=True)
        changes = [c._replace(pieces=tidy(c.pieces, c.old)) for c in engine.buttons(project, table)]
    except (Mistake, tomllib.TOMLDecodeError, UnicodeDecodeError) as e:
        raise ProjectError(f"{TABLE}: {e}") from None
    except ShaderError as e:                                # (an engine's readers of files are those of its shaders)
        raise ProjectError(str(e)) from None
    except ImportError as e:
        raise ProjectError(f"drawing buttons needs {e.name} (python3-pil, python3-numpy)") from None
    data = packed(changes)
    tmp = out.with_suffix(".tmp")
    tmp.write_bytes(data)
    os.replace(tmp, out)
    # (a file too large to load goes unread here too: the one that is tied to it says what is in it)
    used = [*sources(project), *sorted({str(project.path("romfs") / c.path) for c in changes if isinstance(c.old, bytes)})]
    out.with_suffix(".key").write_text(json.dumps({name: build.digest(name) for name in used}, indent=1))
    print(f"{out}: {len({c.path for c in changes})} files with PlayStation 4 buttons, {len(data) / 1024:.0f} KiB")
    return changes


def differences(old, new):
    """The pieces of a file that has another content of the same size"""
    import numpy as np
    other = np.flatnonzero(np.frombuffer(old, np.uint8) != np.frombuffer(new, np.uint8))
    cuts = np.flatnonzero(np.diff(other) > KEEP)
    pieces, at = [], 0
    for first, last in zip(other[[0, *(cuts + 1)]], other[[*cuts, -1]]) if len(other) else ():
        pieces += [(at, int(first) - at), new[first:last + 1]]
        at = int(last) + 1
    return [*pieces, (at, len(old) - at)]


def size(piece):
    return piece[1] if isinstance(piece, tuple) else len(piece)


def tidy(pieces, old):
    """The same with neighbours joined, short parts of the old file among the new, and not shorter than that"""
    out, short = [], len(old) - sum(map(size, pieces))
    for p in (*pieces, bytes(max(0, short))):               # (packed files may end in zeros)
        p = old[p[0]:p[0] + p[1]] if isinstance(p, tuple) and p[1] < KEEP else p
        last = out[-1] if out else None
        if isinstance(p, bytes):
            if isinstance(last, bytes):
                out[-1] = last + p
            elif p:
                out.append(p)
        elif isinstance(last, tuple) and sum(last) == p[0]:
            out[-1] = last[0], last[1] + p[1]
        else:
            out.append(p)
    return out


def seen(data):
    """What tells the file from another of its size: FNV-1a of its two ends"""
    h = 0xcbf29ce484222325
    for byte in data[:SEEN] + data[-SEEN:]:
        h = (h ^ byte) * 0x100000001b3 & (1 << 64) - 1
    return h


def packed(changes):
    names, pieces, data, where, files = b"", [], b"", {}, []
    parts = lambda p: [(p[0] + at, min(MOST, p[1] - at)) for at in range(0, p[1], MOST)] if isinstance(p, tuple) else [p]
    changes = [c._replace(pieces=[q for p in c.pieces for q in parts(p)]) for c in changes]
    start = 24 + 40 * len(changes) + 16 * sum(len(c.pieces) for c in changes) + \
        sum(len(c.path.encode()) + 1 for c in changes)
    for c in changes:
        files.append(struct.pack("<3Q4I", len(c.old), seen(c.old), sum(map(size, c.pieces)), c.when | 4 * c.tied, len(names),
                                 len(pieces), len(c.pieces)))
        names += c.path.encode() + b"\0"
        for p in c.pieces:
            if isinstance(p, bytes):
                if p not in where:                          # (languages share much)
                    where[p], data = start + len(data), data + p
                pieces.append(struct.pack("<Q2I", where[p], len(p), 0))
            else:
                pieces.append(struct.pack("<Q2I", *p, 1))
    head = struct.pack("<4s5I", b"NXRB", 1, len(files), len(pieces), len(names), 0)
    return b"".join((head, *files, *pieces, names, data))


def preview(changes, file):
    """A PNG of what the first file of each kind shows, before and after"""
    from PIL import Image, ImageDraw
    seen_, cells = set(), []
    for c in changes:
        for name, images in c.shown:
            if name not in seen_ and all(i is not None for i in images or (None,)):
                seen_.add(name)
                cells.append((name, [Image.fromarray(i) for i in images]))
    small, large = [c for c in cells if len(c[1]) == 2], [c for c in cells if len(c[1]) == 1]
    w, h = 8 * 200, (len(small) + 7) // 8 * 110
    im = Image.new("RGB", (w, h + sum(c[1][0].height + 24 for c in large)), (64, 72, 92))
    d = ImageDraw.Draw(im)
    for i, (name, pair) in enumerate(small):
        for k, one in enumerate(pair):
            one = one.resize((max(1, one.width * 90 // max(one.size)), max(1, one.height * 90 // max(one.size))))
            im.paste(one.convert("RGB"), (i % 8 * 200 + 4 + 94 * k, i // 8 * 110 + 16),
                     one.getchannel("A") if one.mode == "RGBA" else None)
        d.text((i % 8 * 200 + 4, i // 8 * 110 + 2), name, fill="white")
    for name, (one,) in large:
        d.text((4, h + 4), name, fill="white")
        im.paste(one, (4, h + 18), one)
        h += one.height + 24
    im.save(file)
