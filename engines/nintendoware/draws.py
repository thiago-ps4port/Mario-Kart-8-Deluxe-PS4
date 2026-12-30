"""Which pipelines a game asks for, as far as its files tell: every shape of every model with the program its material's
options choose, every emitter of the effects and what moves its particles. What the files do not say, which targets a
pass of the game's renderer draws to and how it blends, nintendoware.toml does (README.md); one session's recorded
pipelines show it.

A pipeline also depends on the vertex buffers. The attributes in it are those the shader reads, with the format and
offset of the shape's vertex buffer. The buffers are numbered anew, in their order, without those that hold nothing for
the program (BFSHA says what it asks for, which can be more than its shader reads); a program that a draw takes for once
(Pass.bound) finds them as the usual one has them. The streams of an effect's particles (sys...Attr) are buffers of
their own, one step per instance, behind the buffer of the primitive when the particles are one.
"""
import collections
import dataclasses
import fnmatch
import functools
import itertools

from shaders import ShaderError, recipes

from . import files
from .index import Choice
from .vfx import PRIMITIVE

OPAQUE = (0, 0, 0, 0, 0, 0, 0, 15)
LEFT = (0, 0, 0, 0, 0, 0, 0, 0)              # nothing is written
FLOAT, FLOAT4 = 100, 109                    # VkFormat
NOTHING = 16                                # the buffer of attributes that no buffer has (vk_backend.c: ZERO_BINDING)
RIBBON = "sysEmitterPluginAttr"             # + n: the vertices a program's own emitters write, 16 bytes each attribute
EACH = lambda x: x if isinstance(x, list) else [x]
MODES = ":docked", ":handheld"


@dataclasses.dataclass
class Target:
    colours: list = ()                      # VkFormat
    depth: int = 0
    clamp: list = 0                         # recipes.CLAMP; a list: each of them
    blend: list = ()                        # per colour target, or one for all: the 8 words of recipes.BLENDING
    guess: bool = False                     # few of these are ever drawn: worth compiling, not worth making ahead

    def states(self, attributes, bindings, blend=None, more=()):
        """more: targets behind these (Handheld)"""
        blend = [tuple(x) for x in (self.blend if blend is None else blend)] or [OPAQUE]
        alike = len(blend) == 1
        blend = (blend * len(self.colours) if alike else blend) + [blend[0] if alike and self.MOVES else LEFT] * len(more)
        return [recipes.graphics_state([*self.colours, *more], self.depth, attributes, bindings, blend, c)
                for c in EACH(self.clamp)]


@dataclasses.dataclass
class Handheld:
    """What the renderer adds in handheld mode to passes with these targets. Such a target tells where a pixel was in the
    last picture: a pass that treats its targets alike writes it too, particles and a pass with a blend per target do not"""
    colours: list
    more: list


@dataclasses.dataclass
class Pass(Target):
    MOVES = True                            # (no field)
    materials: str = ""                     # the shading model of the materials it draws
    when: dict = dataclasses.field(default_factory=dict)      # {option or render information: its value, or a list}
    model: str = ""                         # the shading model of its programs, when that is another
    choose: dict = dataclasses.field(default_factory=dict)    # {option of the program: its choice; a list: each of them}
    take: dict = dataclasses.field(default_factory=dict)      # {option of the program: the material's it goes by}
    bound: dict = dataclasses.field(default_factory=dict)     # what other choices the vertex buffers are bound for

    def draws(self, m):
        said = lambda name: m.options[name] if name in m.options else next(iter(m.render.get(name, ())), None)
        return m.model == self.materials and all(said(k) in EACH(v) for k, v in self.when.items())

    def choices(self):
        return [dict(zip(self.choose, c)) for c in itertools.product(*map(EACH, self.choose.values()))]


@dataclasses.dataclass
class Effect(Target):
    MOVES = False
    paths: list = ()                        # vfx.Emitter.path
    stage: int = 0                          # which of vfx.Emitter.graphics
    blends: list = ()                       # by vfx.Emitter.blend, for emitters that blend


@dataclasses.dataclass(eq=False)
class Change:
    """What the renderer changes on models that are on the screen already, alone or two of them at once"""
    choose: dict = dataclasses.field(default_factory=dict)    # {option of the program: its choice}
    handheld: bool = True                   # False: meanwhile it draws without what handheld mode adds
    file: bool = True                       # announced with the model; else only once the model was drawn without it
    scenes: list = ()                       # paths (*) of the only scenes it is for: they announce it for their models


class Finder:
    """The programs of a shading model"""

    def __init__(self, where, options, stages):
        self.options, self.at = options, {k: i for i, k in enumerate(options.keys)}
        self.bits, self.usual = {}, [0] * len(options.keys[0])
        for o in options.static + options.dynamic:
            self.bits[o.name] = o.word, o.mask, {c: i << o.shift for i, c in enumerate(o.choices)}
            self.usual[o.word] |= o.default << o.shift
        self.stages = lambda number: stages.get((*where, number), ())

    def key(self, choices, before=None):
        """The key of the program with these choices, of all others before had them (default: the defaults of the options);
        None: an option has no such choice"""
        key = list(before or self.usual)
        for name in choices.keys() & self.bits.keys():
            word, mask, bits = self.bits[name]
            if choices[name] is not None:
                if choices[name] not in bits:
                    return None
                key[word] = key[word] & ~mask | bits[choices[name]]
        return tuple(key)


def layout(attributes, bound=(), missing=()):
    """The recipe's (attributes, bindings) of [(location, format, offset, buffer, per instance)]. bound: buffers that are
    there although nothing is read from them; missing: locations that are read and in no buffer"""
    place = {b: i for i, b in enumerate(sorted({a[3] for a in attributes} | set(bound)))}
    return (sorted([(at, place[b], form, offset) for at, form, offset, b, _ in attributes] +
                   [(at, NOTHING, FLOAT, 0) for at in missing]),
            sorted({(place[b], 0, int(each)) for *_, b, each in attributes} | {(NOTHING, 0, 0) for _ in missing}))


def both(a, b):
    """The pairs of two lists: item by item, or each with each when one of them has more"""
    return zip(a, b) if len(a) == len(b) else itertools.product(a, b)


def likely(known, more, target=None):
    """Adds recipes to {recipe: whether it is likely}, from a pass or from another such table"""
    for r in more:
        known[r] = known.get(r, False) or (more[r] if target is None else not target.guess)


class Draws:
    """.files {RomFS path: {recipe: whether it is likely}}, what is drawn with what a file holds; .rest {recipe:
    likely}, effects no file names; .handheld {recipe: what is drawn in its place in handheld mode}; .next {mode: {recipe:
    {what may be drawn in its place a moment later}}} (Change); .lost, what no pipeline could be told for and why"""

    def __init__(self, ix, keys):
        """keys(code hash): the pack keys a shader can have"""
        self.ix, self.keys, self.lost = ix, keys, collections.Counter()
        self.stages = {(p.file, p.archive, p.name, p.number): p.stages for p in ix.programs}
        self.files, self.rest, self.handheld = collections.defaultdict(dict), {}, {}
        self.shapes, self.more, self.next = {}, {}, {mode: collections.defaultdict(dict) for mode in MODES}
        self.forms = [f for n in range(3) for f in itertools.combinations(ix.game.changes, n)]
        self.scenes = self._scenes()
        self._materials()
        self._effects()

    def _recipes(self, stages, target, why, buffers, blend=None, handheld=True):
        by = {self.ix.stages[h].stage: self.keys(h) for h in stages}
        if set(by) - {"vs", "ps"} or not all(by.values()) or "vs" not in by:
            self.lost[f"{why}: shaders the pack lacks"] += 1
            return []
        rows = lambda states: [recipes.graphics(v, f, s) for v in by["vs"] for f in by.get("ps", [None]) for s in states]
        out = rows(target.states(*buffers, blend))
        for h in self.ix.game.handheld:
            if handheld and list(h.colours) == list(target.colours):
                self.handheld.update(zip(out, rows(target.states(*buffers, blend, h.more))))
        return out

    def _materials(self):
        finders, seen, skin = {}, {}, self.ix.game.skin_option
        for where, o in self.ix.options.items():
            if isinstance(o, Choice):
                finders.setdefault(where[2], []).append(Finder(where, o, self.stages))
        for found in finders.values():      # (beside the archive with every variation may lie one that can do anything)
            found.sort(key=lambda f: -len(f.options.keys))
        there, stems = collections.defaultdict(list), {f.rsplit("/", 1)[-1].partition(".")[0]: f for f in self.ix.materials}
        for c, (path, words) in itertools.product(self.ix.game.changes, self.scenes.items()):
            if any(fnmatch.fnmatchcase(path, scene) for scene in c.scenes):
                for name in words & stems.keys():
                    there[c, stems[name]].append(path)
        for file, materials in self.ix.materials.items():
            for m in materials:
                passes, drawn = [(i, p) for i, p in enumerate(self.ix.game.passes) if p.draws(m)], False
                for (i, p), (bones, attributes) in itertools.product(passes, m.shapes):
                    known = i, bones, attributes, tuple(m.options.items())
                    if known not in seen:
                        own = {**m.options, skin: str(bones), **{k: m.options.get(v) for k, v in p.take.items()}}
                        found = finders.get(p.model or m.model, ())
                        found = [f for f in found if p.model or f.options.archive == m.archive]
                        seen[known] = self._forms(p, found, own, attributes)
                    for form, rows in seen[known].items():
                        places = [file] if all(c.file and not c.scenes for c in form) and len(form) < 2 else ()
                        if len(form) == 1 and form[0].scenes:
                            places = there[form[0], file]
                        for place in places:
                            likely(self.files[place], rows, p)
                        self.more.update(dict.fromkeys(rows))
                    drawn |= any(seen[known].values())
                if not drawn and m.shapes:
                    self.lost[f"a material of {m.model} that no pass has a program for"] += 1

    def _scenes(self):
        """{RomFS path of a scene: the strings in it}, the names of its models and effects among them"""
        lib, romfs = files.library(self.ix.game.work), self.ix.game.romfs
        return {path.relative_to(romfs).as_posix(): {s for _, b in files.walk(path.read_bytes(), lib) for s in files.strings(b)}
                for path in sorted(romfs.glob(self.ix.game.scenes))} if self.ix.game.scenes else {}

    def _forms(self, p, finders, own, attributes):
        """{the changes made: recipes}, and notes what follows on what"""
        out = collections.defaultdict(list)
        for choices in p.choices():
            keys, rows = [(f, f.key(own | choices)) for f in finders], {}
            for form in self.forms:
                plain = all(c.handheld for c in form)
                changed = [(f, functools.reduce(lambda k, c: k and f.key(c.choose, k), form, key)) for f, key in keys]
                f, key = next(((f, key) for f, key in changed if key in f.at), (None, None))
                rows[form] = self._shape(p, f, key, attributes, plain) if f else [], plain
            for form, (made, plain) in rows.items():
                out[form] += [r for r in made if not form or r not in rows[()][0]]
                for c in form:
                    before, usual = rows[tuple(x for x in form if x is not c)]
                    if not c.scenes and (made != before or plain != usual):
                        self._follow(before, usual, made, plain)
        return out

    def _follow(self, before, usual, made, plain):
        for a, b in both(before, made):
            for mode, other in self.next.items():
                if mode == MODES[1]:
                    a, b = (self.handheld.get(r, r) if h else r for r, h in ((a, usual), (b, plain)))
                if a != b:
                    other[a][b] = other[b][a] = None

    def _shape(self, p, finder, key, attributes, handheld):
        number, usual = finder.at[key], finder.at.get(finder.key(p.bound, key))
        known = id(p), id(finder), number, usual, attributes, handheld
        if known not in self.shapes:
            self.shapes[known] = self._program(p, finder, number, usual, attributes, handheld)
        return self.shapes[known]

    def _program(self, p, finder, number, usual, attributes, handheld):
        o, there = finder.options, {a.name: a for a in attributes}
        bound = [there[n].buffer for n in o.reads[number if usual is None else usual] if n in there]
        stages = finder.stages(number)
        read = {at for h in stages if self.ix.stages[h].stage == "vs" for at, _ in self.ix.stages[h].names[0]}
        used = [(o.attributes[n], *there[n][1:], 0) for n in o.reads[number] if n in there and o.attributes[n] in read]
        if not all(form for _, form, *_ in used):
            raise ShaderError("a vertex format that is not known (g3d.FORMATS)")
        missing = read - {at for at, *_ in used}
        return self._recipes(stages, p, "models", layout(used, bound, missing), handheld=handheld)

    def _effects(self):
        sets = collections.defaultdict(dict)
        for where, o in self.ix.options.items():
            for e in getattr(o, "emitters", ()):
                drawn = [t for t in self.ix.game.effects if e.path in t.paths and e.graphics[t.stage] >= 0]
                if not drawn:
                    self.lost[f"effects: an emitter of path {e.path} that nothing draws"] += 1
                for t in drawn:
                    likely(sets[e.set], self._emitter(t, e, where, o.primitives), t)
                moved = self.stages.get((*where[:2], "compute", e.compute), ()) if drawn else ()
                likely(sets[e.set], dict.fromkeys((recipes.compute(k) for h in moved for k in self.keys(h)), True))
        named = set()
        for file, names in self.ix.effects.items():
            for n in names:
                if n in sets:
                    named.add(n)
                    likely(self.files[file], sets[n])
        for path, words in self.scenes.items():         # those that no object has
            for n in sorted(words & (sets.keys() - named)):
                likely(self.files[path], sets[n])
        for n in sorted(sets.keys() - named.union(*self.scenes.values())):
            likely(self.rest, sets[n])

    def _emitter(self, t, e, where, primitives):
        stages, vertices = self.stages.get((*where, e.graphics[t.stage]), ()), primitives.get(e.primitive, {})
        names = next((sorted(self.ix.stages[h].names[0]) for h in stages if self.ix.stages[h].stage == "vs"), ())
        used, streams = [], itertools.count(int(any(n in PRIMITIVE for _, n in names)))
        for at, n in names:
            if n in PRIMITIVE:
                if n not in vertices:
                    self.lost["effects: a primitive without what the shader reads"] += 1
                    return []
                used.append((at, *vertices[n], 0))
            elif n.startswith(RIBBON):
                used.append((at, FLOAT4, 16 * int(n[len(RIBBON):]), 0, 0))
            else:
                used.append((at, FLOAT4, 0, next(streams), 1))
        blend = [t.blends[e.blend]] if e.blends and e.blend < len(t.blends) else None
        out = self._recipes(stages, t, "effects", layout(used), blend)
        if not all(c.handheld for c in self.ix.game.changes):
            self._follow(out, True, out, False)
        return out

    def all(self):
        return dict.fromkeys(r for f in (*self.files.values(), self.rest, self.more, self.handheld.values()) for r in f)

    def announced(self):
        """{RomFS path: likely recipes}, and those of only one mode under path:docked and path:handheld (shaders/ahead.py)"""
        out = {}
        for path, rows in self.files.items():
            rows = [r for r, likely in rows.items() if likely]
            out[path] = [r for r in rows if r not in self.handheld]
            out[path + MODES[0]] = [r for r in rows if r in self.handheld]
            out[path + MODES[1]] = [self.handheld[r] for r in out[path + MODES[0]]]
        return out


def siblings(ix, known, keys, limit=400):
    """What no material and no emitter chooses, such as a filter over the whole picture, is only known from play. Its
    other variations are drawn like those that were: {recipe: None} of every variation with every recorded state of its
    kind. limit: for kinds with more than that, only the variations next to a recorded one are taken."""
    kinds, of = collections.defaultdict(dict), collections.defaultdict(dict)    # (no sets: the same order every time)
    for p in ix.programs:
        if p.kind in ("agl", "gfx"):
            kinds[p.file, p.archive, p.name][p.number] = p.stages
    pairs = {}
    for kind, numbers in kinds.items():
        for i, stages in numbers.items():
            by = {ix.stages[h].stage: h for h in stages}
            if by.keys() == {"vs", "ps"}:
                pairs.setdefault((by["vs"], by["ps"]), []).append((kind, i))
    code = {k: h for h in {h for pair in pairs for h in pair} for k in keys(h)}
    for r in known:
        if not recipes.is_compute(r):
            for kind, i in pairs.get(tuple(code.get(k) for k in recipes.shaders(r)), ()):
                of[kind][i, recipes.state(r)] = None
    out = {}
    for kind, drawn in of.items():
        numbers, states = kinds[kind], dict.fromkeys(s for _, s in drawn)
        reads = {s: {recipes.u32(s, recipes.ATTRIBUTES + 16 * k) for k in range(recipes.u32(s, recipes.NATTR))}
                 for s in states}
        near = {n for i, _ in drawn for n in range(i - 2, i + 3)}
        for i, stages in numbers.items():
            by = {ix.stages[h].stage: h for h in stages}
            if by.keys() != {"vs", "ps"} or (len(numbers) * len(states) > limit and i not in near):
                continue
            at = {a for a, _ in ix.stages[by["vs"]].names[0]}
            out.update(dict.fromkeys(recipes.graphics(v, f, s) for s in states if reads[s] == at
                                     for v in keys(by["vs"]) for f in keys(by["ps"])))
    return out
