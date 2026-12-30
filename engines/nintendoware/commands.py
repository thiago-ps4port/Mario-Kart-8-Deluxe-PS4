"""The plug-in's own commands. In the order they are used:

  index                 reads the game's files into <build>/shaders/nintendoware (a minute)
  report                counts: archives, shaders, what they need of the renderer, what the pack has
  records [OUT]         miss records of the shaders the cache and the pack lack; then nx2j shaders misses, and pack
                        --add, or pack where the cache has them all
  validate              all of this against what sessions recorded
  list OUT.tsv          every program: file, archive, name, number, options and code hashes
  recipes [OUT]         the pipelines its models and effects are drawn with (nintendoware.toml), held against the
                        recorded ones, for nx2j shaders pack, driver-cache and ahead
"""
import argparse
import collections
import os
from concurrent.futures import ThreadPoolExecutor

from shaders import ShaderError, recipes
from shaders.keys import HOST, Record, final_key, job, plain_answers, records, write
from shaders.misses import in_cache
from shaders.pack import Pack, cache_mask

from . import draws, index
from .answers import answers


class Work:
    """What the commands share: the index, the project's files and its identity."""

    def __init__(self, project, a=None):
        from nx2jaguar import shaders as core
        self.ix, self.a = index.Index(index.Game.of(project)), a
        self.identity = core.identity(project)
        self.cache, self.pack_file = project.path("shaders") / "cache", project.path("shader_pack")
        self.records, self.predicted = (project.path("shaders") / n for n in ("records", "predicted.nxj"))
        self.folders = getattr(a, "misses", None) or [p for p in core.record_folders(project) if p != self.records]
        self.translated = {h: s for h, s in self.ix.stages.items() if s.translated}
        self.pipelines, self.known = project.path("pipelines"), {}

    def keys(self, code, mask, identity=None):
        """The keys of a shader's translations, None for each while its use mask is not known"""
        return [final_key(identity or self.identity, HOST, code, a, mask) if mask else None
                for a in answers(self.ix, code)[0]]

    def draws(self):
        """draws.Draws with the shaders the pack has; .known {code hash: its keys there}, of those it asked for"""
        if not self.ix.game.passes and not self.ix.game.effects:
            raise ShaderError("nintendoware.toml names no passes and no effects (engines/nintendoware/README.md)")
        pack = Pack(self.pack_file)

        def there(code):
            if code not in self.known:
                keys = self.keys(code, pack.mask(code), pack.identity) if self.ix.stages[code].translated else ()
                self.known[code] = [k for k in keys if k in pack.keys]
            return self.known[code]
        return draws.Draws(self.ix, there)


def stages(ix, codes):
    n = collections.Counter(ix.stages[h].stage for h in codes)
    return ", ".join(f"{n[s]} {name}" for s, name in (
        ("vs", "vertex"), ("ps", "pixel"), ("cs", "compute"), ("gs", "geometry"), ("tcs", "tessellation control"),
        ("tes", "tessellation evaluation")) if n[s]) or "none"


def cmd_report(w):
    ix = w.ix
    groups = collections.defaultdict(lambda: [0, set(), set()])
    for p in ix.programs:
        g = groups[p.kind, p.file, p.archive]
        g[0] += 1
        g[1].update(p.stages)
        g[2].update(h for h in p.stages if ix.reach(p))
    print(f"{len(ix.programs)} programs of {len(ix.stages)} distinct shaders: {stages(ix, ix.stages)}")
    for (kind, file, archive), (n, codes, reached) in sorted(groups.items()):
        print(f"  {kind}  {file} {archive}: {n} programs, {len(codes)} shaders" +
              (f" ({len(reached)} of the programs the materials choose)" if reached else ""))
    for (archive, model), lost in ix.lost.items():
        n = sum(m.archive == archive and m.model == model for ms in ix.materials.values() for m in ms)
        if n:
            print(f"{n} materials with {model} of {archive}: {n - len(lost)} have a program for their options")
    needs = collections.defaultdict(set)
    for h, f in ix.facts.items():
        for name in f.features:
            needs[name].add(h)
        if f.elsewhere:
            needs["texture handles outside gfx.c2_layout"].add(h)
    for name, codes in sorted(needs.items()):
        where = sorted({" ".join(filter(None, (p.archive.rsplit("/", 1)[-1] or p.file, p.name)))
                        for h in codes for p in ix.used[h]})
        print(f"{name}: {len(codes)} shaders ({stages(ix, codes)}) of {', '.join(where[:4])}"
              f"{f' and {len(where) - 4} more' if len(where) > 4 else ''}")
    unknown = collections.Counter(u for h in w.translated for u in answers(ix, h)[1])
    print(f"what the files do not tell: {', '.join(f'{u} ({n} shaders)' for u, n in unknown.items()) or 'nothing'}")
    if w.pack_file.is_file():
        pack = Pack(w.pack_file)
        there = [h for h in w.translated if (mask := pack.mask(h)) and
                 pack.keys.keys() >= {*w.keys(h, mask, pack.identity)}]
        print(f"the pack has {len(there)} of the {len(w.translated)} the translator does ({stages(ix, there)})")


def cmd_list(w):
    ix = w.ix
    with open(w.a.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# kind, file, archive, program, number, code hashes (stage:hash), options\n")
        for p in ix.programs:
            o = ix.options.get((p.file, p.archive, p.name))
            f.write("\t".join((p.kind, p.file, p.archive, p.name, str(p.number),
                               " ".join(f"{ix.stages[h].stage}:{h.hex()}" for h in p.stages),
                               " ".join(f"{k}={v}" for k, v in o.choices(p.number).items()) if o else "")) + "\n")
    print(f"{w.a.out}: {len(ix.programs)} programs")


def cmd_records(w):
    ix, out, pack = w.ix, w.a.out or w.records, Pack(w.pack_file) if w.pack_file.is_file() else None
    wanted = {h for p in ix.programs if (not w.a.kind or p.kind in w.a.kind) and
              not (w.a.chosen and ix.reach(p) is False) for h in p.stages if h in w.translated}
    os.makedirs(os.path.join(out, "code"), exist_ok=True)
    wanted = sorted(wanted)

    def record(h):
        """(how many records were written for a shader, what of its answers is not known)"""
        s, (ways, missing), n = ix.stages[h], answers(ix, h), 0
        mask = cache_mask(w.cache, w.identity, h) or (pack and pack.identity == w.identity and pack.mask(h))
        for given, key in zip(ways, w.keys(h, mask)):
            if key and (in_cache(w.cache, key) or pack and key in pack.keys):
                continue
            r = Record.new(s.stage, s.control, s.c1, h, given, w.identity, HOST, ix.game.c2_layout)
            write(os.path.join(out, "code", h.hex() + ".bin"), s.binary)
            write(os.path.join(out, r.name + ".miss"), r.text().encode())
            n += 1
        return n, missing if not ways else ()
    # (WSL waits milliseconds for each file on a Windows drive, but for many at a time)
    with ThreadPoolExecutor(16) as pool:
        made = dict(zip(wanted, pool.map(record, wanted)))
    written = [h for h, (n, _) in made.items() if n]
    unknown = collections.Counter(m for _, missing in made.values() for m in missing)
    print(f"{len(wanted)} shaders; records of {len(written)} that are not in {w.cache} or the pack ({stages(ix, written)}) "
          f"are in {out}")
    if unknown:
        print(f"{sum(bool(missing) for _, missing in made.values())} are left to a recording, as the files do not tell "
              f"{', '.join(f'{u} ({n})' for u, n in unknown.items())}")


def cmd_validate(w):
    """Returns how many recorded shaders are not in the files, or were drawn under other answers than the derived"""
    ix, recs, pack = w.ix, list(records(w.folders)), Pack(w.pack_file) if w.pack_file.is_file() else None
    n, bad, other = collections.Counter(), 0, 0
    for r in recs:
        s = ix.stages.get(r.code)
        if not s:
            bad += 1
            print(f"  not in the game's files: {r.stage} {r.code.hex()[:16]}")
            continue
        n["found"] += 1
        n["text"] += job(r.name, s.stage, s.control, s.c1, f"code/{r.code.hex()}.bin", r.answers,
                         ix.game.c2_layout) == r.job
        mask = (pack.mask(r.code) if pack else None) or cache_mask(w.cache, w.identity, r.code)
        if mask and r.host == HOST and r.key(w.identity, mask) in w.keys(r.code, mask):
            n["key"] += 1
        elif not mask or answers(ix, r.code)[1]:
            n["open"] += 1
        elif r.answers == plain_answers(shared=s.shared):      # (a harvest: loaded, not drawn, so these are nobody's)
            n["loaded"] += 1
        else:
            other += 1
            p = ix.used[r.code][0]
            print(f"  other answers: {r.stage} {r.code.hex()[:16]} {p.archive} {p.name} {p.number}")
    print(f"{len(recs)} recorded shaders: {n['found']} found in the game's files, {n['text']} with the same translator "
          f"job; {n['key']} have the derived key, {other} another, of {n['loaded']} + {n['open']} it cannot be told "
          "(recorded without a draw; not translated yet, or the files do not tell all of their answers)")
    return bad + other


def cmd_recipes(w):
    """Returns how many recorded pipelines of models and effects were not derived"""
    d, listed = w.draws(), dict.fromkeys(recipes.read(w.pipelines) if w.pipelines.is_file() else ())
    derived, recorded = d.all(), dict.fromkeys(r for r in listed if not recipes.is_compute(r))
    for r in (r for path in w.a.against for r in recipes.read(path)):
        if not recipes.is_compute(r):
            recorded[r] = None
    for why, n in d.lost.most_common():
        print(f"  {n} x {why}")
    print(f"{len(derived)} pipelines of the models and effects in {len(d.files)} files; {len(d.rest)} of effects that no "
          "file names")
    of, shaders = {}, {recipes.shaders(r) for r in derived}
    for p in w.ix.programs:
        for h in p.stages:
            for k in d.keys(h):
                of.setdefault(k, set()).add(p)
    groups, missed = collections.defaultdict(collections.Counter), 0
    for r in recorded:
        both = set.intersection(*(of.get(k, set()) for k in recipes.shaders(r) if k)) or {None}
        kind, archive, name = min((p.kind, p.archive.rsplit("/", 1)[-1], p.name) if p else ("", "", "") for p in both)
        how = "derived" if r in derived else "drawn in another way" if recipes.shaders(r) in shaders else "not derived"
        groups[kind, archive, name][how] += 1
        missed += r not in derived and kind in ("g3d", "vfx")
    for (kind, archive, name), n in sorted(groups.items()) if recorded else ():
        print(f"  {kind or 'of no program'}  {archive} {name}: " + ", ".join(f"{c} {how}" for how, c in n.items()))
    print(f"of {len(recorded)} recorded pipelines {sum(r in derived for r in recorded)} are derived")
    more = draws.siblings(w.ix, recorded, d.keys)
    compute = dict.fromkeys(recipes.compute(k) for h, s in w.ix.stages.items() if s.stage == "cs" for k in d.keys(h))
    out = [r for r in {**derived, **more, **compute} if r not in listed]
    write(w.a.out or w.predicted, b"".join(out))
    print(f"{w.a.out or w.predicted}: {len(out)} pipelines that are not in the list of the start, "
          f"{len(more.keys() - derived.keys() - recorded.keys())} of them other variations of what was recorded, "
          f"{len(compute.keys() - listed.keys())} of compute shaders")
    return missed


def main(project, arguments):
    ap = argparse.ArgumentParser(prog="nx2j shaders engine", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("index").add_argument("--jobs", type=int, default=4)
    sub.add_parser("report")
    sub.add_parser("list").add_argument("out")
    p = sub.add_parser("records")
    p.add_argument("out", nargs="?")
    p.add_argument("--kind", action="append", choices=sorted({*index.KINDS.values(), "sead"}),
                   help="only the shaders of these archives (may be given again)")
    p.add_argument("--chosen", action="store_true",
                   help="without the programs of a shading model that the options of none of its materials choose")
    p = sub.add_parser("validate")
    p.add_argument("--misses", action="append", metavar="DIR", help="miss records (default: the project's)")
    p = sub.add_parser("recipes")
    p.add_argument("out", nargs="?")
    p.add_argument("--against", action="append", default=[], metavar="FILE",
                   help="recorded pipelines besides the project's list, .nxj or .history (may be given again)")
    a = ap.parse_args(arguments)
    if a.cmd == "index":
        return index.build(index.Game.of(project), a.jobs)
    return {"report": cmd_report, "list": cmd_list, "records": cmd_records, "validate": cmd_validate,
            "recipes": cmd_recipes}[a.cmd](
        Work(project, a))
