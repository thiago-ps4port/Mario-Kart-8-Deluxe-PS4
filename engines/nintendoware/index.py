"""The index of a game's shaders (<build>/shaders/nintendoware/index.pkl): every program of the shader archives in the
RomFS and in the modules, the stages they share, and the options and materials that choose among them."""
import collections
import dataclasses
import os
import pickle
import struct
import time
import tomllib
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path
from typing import NamedTuple

from nx2jaguar import exefs
from shaders import ShaderError
from shaders.keys import CONTROL, write

from . import agl, files, g3d, gfx, maxwell, nvn, vfx

FORMAT = 2                                  # of index.pkl
MAGIC = struct.pack("<I", nvn.MAGIC)
BNSH = b"BNSH\0\0\0\0"
OLDER = {b"FRES": (4, 5), b"FSHA": (3,), b"VFXB": (0x15,)}     # versions of SDK 4, for Found.loose
MODEL, ZSTD = b"FRES", b"\x28\xb5\x2f\xfd"
PIECE = 1 << 24                             # of a file that is only searched
KINDS = {b"BAHS": "agl", b"FSHA": "g3d", b"VFXB": "vfx", b"BNSH": "gfx"}   # and "sead", nvn.drawer


@dataclasses.dataclass
class Game:
    romfs: Path
    exefs: Path
    work: Path                              # what the index keeps
    c2_layout: tuple
    skin_option: str = ""                   # nintendoware.toml, README.md
    effect_names: tuple = ("", "")
    scenes: str = ""
    passes: list = ()                       # draws.Pass
    effects: list = ()                      # draws.Effect
    handheld: list = ()                     # draws.Handheld
    changes: list = ()                      # draws.Change

    @classmethod
    def of(cls, project):
        from . import draws
        file = project.root / "nintendoware.toml"
        given = tomllib.loads(file.read_text(encoding="utf-8")) if file.is_file() else {}
        try:
            names = given.pop("effect_names", {})
            known = dict(skin_option=str(given.pop("skin_option", "")),
                         effect_names=(names.pop("objects", ""), names.pop("lists", "")),
                         scenes=str(given.pop("scenes", "")),
                         passes=[draws.Pass(**p) for p in given.pop("passes", ())],
                         effects=[draws.Effect(**e) for e in given.pop("effects", ())],
                         handheld=[draws.Handheld(**h) for h in given.pop("handheld", ())],
                         changes=[draws.Change(**c) for c in given.pop("changes", ())])
            if given or names:
                raise ShaderError(f"{file}: unknown key '{min({**given, **names})}'")
        except (TypeError, AttributeError) as e:
            raise ShaderError(f"{file}: {e}") from None
        if not project.path("romfs"):
            raise ShaderError("the project has no RomFS, and the shaders are in it")
        return cls(project.path("romfs"), project.path("exefs"), project.path("shaders") / "nintendoware",
                   tuple(project.cfg["gfx"]["c2_layout"]), **known)

    @property
    def made_for(self):
        """What the index depends on beside the game's files"""
        return FORMAT, self.c2_layout, self.skin_option, self.effect_names


class Program(NamedTuple):
    file: str                               # RomFS path, or a module of the ExeFS
    archive: str                            # the shader file in it
    kind: str                               # of KINDS
    name: str                               # shading model, or program of a .sharcb
    number: int                             # its place among those: what the options choose
    stages: tuple                           # code hashes (nvn.Stage.hash)


class Choice(NamedTuple):
    """How a number of a BFSHA's shading model is chosen"""
    archive: str                            # as materials call it
    static: list                            # gfx.Option
    dynamic: list
    keys: list
    attributes: dict                        # {name: location}
    reads: list                             # of each number: the attributes its vertex shader reads

    def choices(self, i):
        return {o.name: o.choices[(self.keys[i][o.word] & o.mask) >> o.shift] for o in self.static + self.dynamic}


class Effects(NamedTuple):
    """Which emitters draw with the numbers of a VFXB's graphics shaders, and what (vfx.Ptcl)"""
    emitters: list
    primitives: dict

    def choices(self, i):
        return {"emitter": ", ".join(f"{e.set}/{e.name}" for e in self.emitters if i in e.graphics)}


def shaders(b):
    """[(program name, number, [nvn.Stage])] and {program name: what tells its options, with .choices(number)}"""
    out, options = [], {}
    if b[:4] == b"BAHS":
        a = agl.Sharcb(b)
        for p in a.programs:
            options[p.name] = p
            out += [(p.name, v, a.stages(p, v)) for v in range(p.variations)]
    elif b[:4] == b"FSHA":
        a = gfx.Bfsha(b)
        for m in a.models:
            options[m.name] = Choice(a.name, m.static, m.dynamic, [m.key(i) for i in range(m.count)], m.attributes,
                                     [m.reads(i) for i in range(m.count)])
            out += [(m.name, i, m.bnsh.stages(m.variation(i))) for i in range(m.count)]
    elif b[:4] == b"VFXB":
        a = vfx.Ptcl(b)
        for what, x in (("graphics", a.graphics), ("compute", a.compute)):
            out += [(what, i, x.stages(i)) for i in range(len(x) if x else 0)]
        options["graphics"] = Effects(a.emitters, a.primitives)
    elif b[:4] == b"BNSH":
        a = gfx.Bnsh(b)
        out = [("", i, a.stages(i)) for i in range(len(a))]
    else:
        out = [("", 0, nvn.drawer(b))]
    return [(n, i, stages) for n, i, stages in out if stages], options


class Found:
    """What a worker found in one file"""

    def __init__(self, name):
        self.name, self.programs, self.stages, self.facts = name, [], {}, {}
        self.options, self.materials, self.passed, self.read = {}, [], [], set()
        self.words = {}                     # {BYML: its strings}, of those that name effects

    def add(self, archive, b, c2_layout, start=0, effect_names=("", "")):
        read = set()                        # the places of the control sections
        try:
            if b[:4] == MODEL:
                self.materials += g3d.materials(b)
            elif b[:4] in KINDS or nvn.is_drawer(b):
                programs, options = shaders(b)
                self.options.update({(self.name, archive, n): o for n, o in options.items()})
                for name, number, stages in programs:
                    for s in stages:
                        read.add(s.at)
                        if s.hash not in self.stages:
                            self.stages[s.hash], self.facts[s.hash] = s, maxwell.scan(s, c2_layout)
                    self.programs.append(Program(self.name, archive, KINDS.get(b[:4], "sead"), name, number,
                                                 tuple(s.hash for s in stages)))
            elif all(effect_names) and (archive.endswith(effect_names[0]) or self.name.startswith(effect_names[1])):
                self.words[archive.rsplit("/", 1)[-1]] = files.strings(b)
            elif b[:4] == ZSTD:
                raise ShaderError("compressed with zstd, which is not read")
        except Exception as e:              # (whatever a damaged file leads to: it is named)
            if int.from_bytes(b[10:12], "little") not in OLDER.get(b[:4], ()) or not self.loose(archive, b, c2_layout, read):
                self.failed(archive, e)
            else:
                self.check(archive, unread(b, read))
        else:
            self.check(archive, unread(b, read))
        self.read |= {start + at for at in read}

    def loose(self, archive, b, c2_layout, read):
        """Takes the programs out of a file of a version whose own layout is not known: older BFRES, BFSHA and VFXB have
        them in the same BNSH. What chooses among them stays unknown. Returns how many there are."""
        n, at = 0, b.find(BNSH)
        while at >= 0:
            size = int.from_bytes(b[at + 0x1c:at + 0x20], "little")
            a = gfx.Bnsh(b[at:at + size])
            for i in range(len(a)):
                stages = a.stages(i)
                for s in stages:
                    read.add(at + s.at)
                    if s.hash not in self.stages:
                        self.stages[s.hash], self.facts[s.hash] = s, maxwell.scan(s, c2_layout)
                if stages:
                    self.programs.append(Program(self.name, archive, "gfx", f"+{at:x}", i, tuple(s.hash for s in stages)))
                    n += 1
            at = b.find(BNSH, at + 8)
        return n

    def failed(self, archive, e):
        self.passed.append(f"{f'{self.name} {archive}'.strip()}: {e if isinstance(e, ShaderError) else repr(e)}")

    def check(self, archive, lost):
        """Notes the control sections no reader came to: shaders nobody would hear of"""
        if lost:
            self.failed(archive, ShaderError(f"{lost} control sections that belong to no known program"))


def unread(b, read=(), end=None):
    """How many control sections of b start before `end` at none of the places that were read"""
    at, n = b.find(MAGIC, 0, end), 0
    while at >= 0:
        n += at not in read and nvn.is_section(b[at:at + CONTROL])
        at = b.find(MAGIC, at + 4, end)
    return n


def search(f, b):
    """unread() for a file of no known kind, without having all of it in memory. b: its start"""
    n = 0
    while more := f.read(PIECE):
        b += more
        done = max(len(b) - CONTROL, 0)
        n += unread(b, end=done + 3)        # (a MAGIC that starts before `done`)
        b = b[done:]
    return n + unread(b)


def _file(job):
    path, name, lib, c2_layout, effect_names = job
    found = Found(name)
    with open(path, "rb") as f:
        head = f.read(0x20)
        if head[:4] not in (b"Yaz0", b"SARC", ZSTD, MODEL, *KINDS) and not nvn.is_drawer(head):
            found.check("", search(f, head))
            return found
        content = head + f.read()
    try:
        for archive, b in files.walk(content, lib):
            found.add(archive, b, c2_layout, 0, effect_names)
    except Exception as e:                  # (as in Found.add)
        found.failed("", e)
    return found


def _module(job):
    """The shader files within a module: BNSH, which says how long it is"""
    path, name, _, c2_layout, _ = job
    found, image = Found(name), bytes(exefs.load(exefs.read_header(path)).image)
    at = image.find(b"BNSH\0\0\0\0")
    while at >= 0:
        size = int.from_bytes(image[at + 0x1c:at + 0x20], "little")
        found.add(f"+{at:x}", image[at:at + size], c2_layout, at)
        at = image.find(b"BNSH\0\0\0\0", at + 8)
    found.check("", unread(image, found.read))
    return found


def reached(options, materials, skin_option=""):
    """The numbers of a shading model whose static options some material has, and the materials that have none there"""
    whole = [0] * (len(options.keys[0]) if options.keys else 0)
    for o in options.static:
        whole[o.word] |= o.mask
    programs, out, lost = collections.defaultdict(list), set(), set()
    for i, k in enumerate(options.keys):
        programs[tuple(w & m for w, m in zip(k, whole))].append(i)
    for i, m in enumerate(materials):
        for bones in {b for b, _ in m.shapes}:
            key, there = [0] * len(whole), True
            for o in options.static:
                choice = str(bones) if o.name == skin_option else m.options.get(o.name)
                n = o.default if choice is None else o.choices.index(choice) if choice in o.choices else -1
                there &= n >= 0
                key[o.word] |= max(n, 0) << o.shift
            found = programs.get(tuple(key), ()) if there else ()
            out.update(found)
            if not found:
                lost.add(i)
    return out, lost


def effects_of(words, objects, lists):
    """{file: the strings of the lists that its `objects` names}, the names of effects among them"""
    named = {n: s for file, inner in words.items() if file.startswith(lists) for n, s in inner.items()}
    return {file: sorted({s for name in inner[objects] for s in named.get(f"{name}.byml", ())})
            for file, inner in words.items() if objects in inner}


def build(game, jobs=4):
    started = time.time()
    os.makedirs(game.work, exist_ok=True)
    lib = files.library(game.work)
    how = lib, game.c2_layout, game.effect_names
    work = [(str(p), p.relative_to(game.romfs).as_posix(), *how) for p in sorted(game.romfs.rglob("*")) if p.is_file()]
    modules = [(h.path, h.name, *how) for h in exefs.scan(game.exefs)[0]] if game.exefs else []
    data = dict(made_for=game.made_for, programs=[], stages={}, facts={}, options={}, materials={}, sizes={})
    passed, words = [], {}
    with ProcessPoolExecutor(jobs) as pool:
        for f in [*pool.map(_file, work, chunksize=4), *pool.map(_module, modules)]:
            data["programs"] += f.programs
            for k in ("stages", "facts", "options"):
                data[k].update(getattr(f, k))
            if f.materials:
                data["materials"][f.name] = f.materials
            if f.words:
                words[f.name] = f.words
            passed += f.passed
    used = {p.file for p in data["programs"]}
    data["sizes"] = {name: os.path.getsize(path) for path, name, *_ in work if name in used}
    by, data["reached"], data["lost"] = collections.defaultdict(list), {}, {}
    for m in (m for ms in data["materials"].values() for m in ms):
        by[m.archive, m.model].append(m)
    for where, o in data["options"].items():
        if isinstance(o, Choice):
            of = o.archive, where[2]
            data["reached"][where], lost = reached(o, by[of], game.skin_option)
            data["lost"][of] = data["lost"].get(of, lost) & lost        # (an archive may be in more than one file)
    data["effects"] = effects_of(words, *game.effect_names)
    write(game.work / "index.pkl", pickle.dumps(data))
    write(game.work / "passed.txt", "".join(p + "\n" for p in passed).encode())
    for p in passed[:20]:
        print(f"passed over: {p}")
    if len(passed) > 20:
        print(f"passed over: {len(passed) - 20} more, all of them in {game.work / 'passed.txt'}")
    print(f"{len(data['programs'])} programs of {len(data['stages'])} distinct shaders in {len(used)} files, "
          f"{sum(map(len, data['materials'].values()))} materials ({time.time() - started:.0f} s)")
    return len(passed)


class Index:
    """programs [Program], stages {code hash: nvn.Stage}, facts {code hash: maxwell.Facts}, options {(file, archive,
    program name): agl.Program, Choice or Effects}, materials {file: [g3d.Material]}, reached {(file, archive, program
    name): the numbers its materials lead to}, lost {(archive, model): the materials that lead to none}, sizes {file:
    bytes}, effects {file: strings, the names of its object's effect sets among them}"""

    def __init__(self, game):
        p = game.work / "index.pkl"
        if not p.exists():
            raise ShaderError(f"no {p}: make the index first (nx2j shaders engine index)")
        with open(p, "rb") as f:
            self.__dict__.update({"made_for": None} | pickle.load(f))
        if self.made_for != game.made_for:
            raise ShaderError(f"{p} was made by another version, or with another gfx.c2_layout, skin_option or "
                              "effect_names: make it again (nx2j shaders engine index)")
        self.game = game
        self.used = collections.defaultdict(list)       # code hash: the programs that have it
        for p in self.programs:
            for h in p.stages:
                self.used[h].append(p)

    def reach(self, program):
        """Whether a material's options lead to a program; None where the files do not tell"""
        numbers = self.reached.get((program.file, program.archive, program.name))
        return program.number in numbers if numbers else None
