"""nx2j shaders: the shaders and pipelines the PS4 reads instead of making them itself (shaders/README.md)."""
import argparse
import hashlib
import os
import re
import subprocess
import sys

from .package import driver_build
from .project import TOOLKIT, ProjectError

if str(TOOLKIT) not in sys.path:
    sys.path.insert(0, str(TOOLKIT))        # (the packages shaders and engines)

import engines  # noqa: E402
from shaders import ahead, build_xlate, guard_check, misses, pack, pipelines  # noqa: E402
from shaders.keys import NO_IDENTITY, effective_identity  # noqa: E402

HELP = "translate the game's shaders, pack them, and prepare its pipelines"


# ---------------------------------------------------------------- what other commands use too
def translator():
    """The shader translator: $NX2J_XLATE or $FF_XLATE, else the one nx2j shaders translator built; None without one."""
    given = os.environ.get("NX2J_XLATE") or os.environ.get("FF_XLATE")
    if given and given != "0":
        if not os.path.isfile(given):
            raise ProjectError(f"NX2J_XLATE names {given}, which does not exist")
        return os.path.abspath(given)
    return None if given else build_xlate.built()


def identity(project):
    """The 32 bytes every shader key of this project holds: [shaders] identity, or the translator's, with the c[2]
    layout mixed in when it is not the default. Without either the one the cache was filled under; all zeros when
    nothing is known yet."""
    given, layout = project.cfg["shaders"]["identity"], project.cfg["gfx"]["c2_layout"]
    if given != "auto":
        if not re.fullmatch("[0-9a-fA-F]{64}", given):
            raise ProjectError("game.toml: shaders.identity must be 64 hex digits or \"auto\"")
        return effective_identity(bytes.fromhex(given), layout)
    exe = translator()
    if exe:
        file = os.path.join(os.path.dirname(exe), "totk_xlate.id")
        try:
            with open(file, encoding="ascii") as f:
                return effective_identity(bytes.fromhex(f.read().strip()), layout)
        except (OSError, ValueError):
            raise ProjectError(f"{file} is missing or damaged: build the translator again") from None
    return pack.cache_identity(cache(project)) or NO_IDENTITY


def cache(project):
    return project.path("shaders") / "cache"


def record_folders(project):
    """Where miss records lie: those of the console, those a Linux run harvested, those an engine plug-in derived."""
    return [project.path("shaders") / n for n in ("misses", "harvest", "records")]


def run_env(project):
    """The environment that gives a Linux run this project's shaders, answered as the PS4's driver would, so that what
    it translates and records is what the PS4 will ask for. Also readies the cache: a runtime that is told its identity
    does not note it there."""
    folder, ident, exe = project.path("shaders"), identity(project), translator()
    there = lambda key, none="0": str(project.path(key)) if project.path(key).is_file() else none
    env = {"FF_SHADER_CACHE": str(cache(project)), "FF_SHADER_PACK": there("shader_pack"), "FF_XLATE": str(exe or "0"),
           "FF_XLATE_SUBGROUP": "64", "FF_SHADER_MISS_DIR": str(folder / "misses"),
           "FF_PIPELINE_WARM": there("pipelines", ""),   # ("0" would stop the history too)
           "FF_PIPELINE_AHEAD": there("ahead"), "FF_PIPELINE_HISTORY": str(folder / "pipelines.history"),
           "FF_PIPELINE_MISSED": str(folder / "pipelines-missed.history")}
    if exe:
        pack.open_cache(str(cache(project)), ident)
    if ident != NO_IDENTITY:
        env["FF_XLATE_ID"] = ident.hex()
    return env | {k: str(v) for k, v in project.cfg["shaders"]["env"].items()}


def ensure_pack(project):
    """The project's shader pack; made when there is none (an empty one when nothing is recorded)."""
    out = project.path("shader_pack")
    if not out.is_file():
        if project.replaced("shader_pack"):
            raise ProjectError(f"paths.shader_pack names {out}, which does not exist")
        make_pack(project)
    return out


def boot_order(project):
    """The lists whose shaders come first in the pack: the boot's, so that they are read in one go"""
    return [p for p in (project.path("pipelines"), project.path("shaders") / "predicted.nxj") if p.is_file()]


def order_pack(project):
    """Puts the pack in the order of these lists. The pack of another tree, which [paths] names, stays as it is."""
    file, lists = project.path("shader_pack"), boot_order(project)
    if not file.is_file():
        return
    if not project.replaced("shader_pack"):
        if pack.reorder(file, lists):
            print(f"{file}: the shaders of {', '.join(p.name for p in lists)} come first now")
        return
    apart, n = pack.seeks(pack.Pack(file), lists[:1])
    if apart > 10 + n // 20:
        print(f"{apart} of the {n} shaders of the console's start lie apart in {file}, which costs it a seek of the disk "
              "each: a pack in this project's own build folder is put in order")


def make_pack(project, out=None, caches=(), first=(), compress=True, partial=False):
    pack.make(str(out or project.output("shader_pack")), [str(c) for c in (cache(project), *caches)], identity(project),
              fixes_file=project.path("shader_fixes"), first=first or boot_order(project), compress=compress,
              partial=partial)


# ---------------------------------------------------------------- the commands
def cmd_translator(project, a):
    build_xlate.build(a.totk, a.aot)


def cmd_misses(project, a):
    if a.ps4:
        subprocess.run([sys.executable, str(TOOLKIT / "tools" / "nx2jaguar_sync.py"), a.ps4,
                        str(record_folders(project)[0]), "--game", str(project.root)], check=True)
    folders = a.folders or [d for d in record_folders(project) if d.is_dir()]
    if not folders:
        raise ProjectError(f"no miss records: {record_folders(project)[0]} does not exist. Copy the console's "
                           f"{project.cfg['ps4']['user_dir']}/shader-miss there, or fetch it with --ps4 HOST")
    exe = translator()
    if not exe:
        raise ProjectError("no shader translator yet: nx2j shaders translator")
    return misses.translate(folders, str(a.cache or cache(project)), exe, identity(project),
                            project.cfg["gfx"]["c2_layout"], a.jobs, a.force)


def cmd_pack(project, a):
    if a.add:
        return pack.add(str(project.output("shader_pack")), [str(c) for c in (cache(project), *a.cache)],
                        project.path("shader_fixes")) and None
    make_pack(project, a.out, a.cache, a.first, not a.no_compress, a.partial)


def cmd_ahead(project, a):
    engine, folder = engines.load(project.cfg["game"]["engine"]), project.path("shaders")
    if not engine:
        raise ProjectError("game.engine is \"none\": only an engine plug-in knows where a game keeps its shaders")
    known = [p for p in (project.path("pipelines"),) if p.is_file()]
    if hasattr(engine, "drawn_with"):
        files, codes, after = engine.drawn_with(project)
        return ahead.by_files(str(a.out or project.output("ahead")), files, codes, known, project.path("shader_pack"), after)
    lists = a.recipes or [p for p in (folder / "predicted.nxj",) if p.is_file()]
    if not lists:
        raise ProjectError(f"which pipelines? No {folder / 'predicted.nxj'} (nx2j shaders engine recipes makes it)")
    ahead.build(str(a.out or project.output("ahead")), engine.programs(project), lists, known,
                project.path("shader_pack"), a.misses or record_folders(project), project.cfg["files"]["stream"])


def cmd_pipelines(project, a):
    folder, out = project.path("shaders"), a.out or project.output("pipelines")
    console = record_folders(project)[0]
    there = lambda *files: [p for p in files if p.is_file()]
    inputs = a.inputs or there(project.path("pipelines"), console / "pipeline-v1.history", folder / "pipelines.history")
    lost = a.missed or there(console / "pipeline-missed-v1.history", folder / "pipelines-missed.history")
    if not inputs and not lost:
        raise ProjectError("no recorded pipelines: play first, then fetch the console's (nx2j shaders misses --ps4 "
                           "HOST), or run the game on Linux (nx2j run --gfx)")
    pipelines.merge(str(out), inputs, lost, a.misses or record_folders(project), project.path("shader_pack"),
                    a.compute_guesses)
    if not a.out:
        order_pack(project)


def cmd_driver_cache(project, a):
    folder = project.path("shaders")
    more = a.more or [p for p in (folder / "predicted.nxj",) if p.is_file()]
    order_pack(project)                     # (what this makes notes the pack's sum)
    env = dict(os.environ, GUESS=a.guess, JOBS=str(a.jobs))
    files = [a.runtime or project.path("host") / "nx_live_gfx", project.path("shader_pack"), project.path("pipelines"),
             a.out or project.output("driver_cache"), *more]
    table, lists = project.path("ahead"), [project.path("pipelines"), *more]
    if table.is_file() and (n := len(ahead.pipelines_of(table) - ahead.pipelines_of(*lists))):
        raise ProjectError(f"{n} of the pipelines of {table} are not in {', '.join(map(str, lists))}: make it again "
                           "first (nx2j shaders ahead)")
    subprocess.run(["bash", str(TOOLKIT / "shaders" / "driver_pc" / "make_driver_cache.sh"),
                    os.path.expanduser(a.mesa) if a.mesa else str(driver_build()), *map(str, files)], env=env,
                   check=True)
    if table.is_file():
        with open(f"{files[3]}.txt", "a", encoding="ascii") as f:
            f.write(f"ahead {hashlib.sha256(table.read_bytes()).hexdigest()}\n")


def cmd_check(project, a):
    folders = a.folders or [d for d in record_folders(project) if d.is_dir()]
    bad = misses.check(folders, project.path("shader_pack"), a.list) if folders else 0
    if not folders:
        print("no miss records to look up")
    return bad + (guard_check.check(project.path("shader_pack")) if a.guard else 0)


def cmd_engine(project, a):
    engine = engines.load(project.cfg["game"]["engine"])
    if not engine:
        raise ProjectError("game.engine is \"none\"")
    return engine.main(project, a.arguments or ["-h"])


def arguments(parser):
    sub = parser.add_subparsers(dest="work", metavar="work", required=True)

    def add(name, do, text, *options):
        p = sub.add_parser(name, help=text, description=text)
        for names, kw in options:
            p.add_argument(*names, **kw)
        p.set_defaults(do=do)

    def opt(*names, **kw):
        return names, kw
    out = lambda what: opt("--out", metavar="FILE", help=f"another place for {what}")
    records = opt("--misses", action="append", metavar="DIR", help="miss records (default: the project's)")
    folders = opt("folders", nargs="*", metavar="DIR", help="miss records (default: all below <build>/shaders)")
    add("translator", cmd_translator, "build the shader translator (needs a TotK Recomp checkout and the .NET 10 SDK)",
        opt("--totk", metavar="DIR", help="the checkout (default: $NX2J_TOTK, else references/totk of the toolkit)"),
        opt("--aot", action="store_true", help="NativeAOT: starts faster, needs a C++ linker"))
    add("misses", cmd_misses, "translate recorded shaders into the project's cache", folders,
        opt("--ps4", metavar="HOST[:PORT]", help="fetch the console's records and pipeline histories first (FTP)"),
        opt("--cache", metavar="DIR", help="another cache"),
        opt("--jobs", type=int, default=4, metavar="N", help="translators side by side (default 4)"),
        opt("--force", action="store_true", help="also those the cache has already"))
    add("pack", cmd_pack, "make the shader pack from the cache; without shaders an empty, valid one",
        opt("--cache", action="append", default=[], metavar="DIR", help="one more cache (may be given again)"),
        opt("--first", action="append", default=[], metavar="NXJ",
            help="recipes whose shaders come first in the file (default: the project's pipelines and predicted.nxj)"),
        opt("--partial", action="store_true", help="also when a fix of shader_fixes.json finds none of its shaders"),
        opt("--add", action="store_true", help="keep the pack there is, and add what it lacks of the cache"),
        opt("--no-compress", action="store_true", help="store the shaders as they are"), out("the pack"))
    add("pipelines", cmd_pipelines, "merge the pipelines sessions recorded into the list the PS4 makes at its start",
        opt("inputs", nargs="*", metavar="FILE",
            help=".nxj or .history (default: the list so far and the histories of the console and of Linux runs)"),
        opt("--missed", action="append", metavar="FILE",
            help="histories of pipelines whose shader was missing (default: the console's and the Linux runs')"),
        opt("--compute-guesses", action="store_true", help="also every compute shader of the pack no session has used"),
        records, out("the list"))
    add("ahead", cmd_ahead, "make the table of pipelines to prepare while the game loads their shaders",
        opt("recipes", nargs="*", metavar="NXJ", help="the pipelines (default: predicted.nxj)"), records,
        out("the table"))
    add("driver-cache", cmd_driver_cache, "compile the pipelines on this PC with the PS4's driver",
        opt("--mesa", metavar="DIR", help="the driver's build folder (default: the one nx2j package links)"),
        opt("--runtime", metavar="FILE", help="the runtime (default: nx2j host --gfx's)"),
        opt("--more", action="append", metavar="NXJ", help="pipelines not made at the start (default: predicted.nxj)"),
        opt("--guess", default="", metavar="OPTIONS", help="also guess_pipelines.py's, e.g. \"--vs 10 --states 3\""),
        opt("--jobs", type=int, default=4, metavar="N"), out("the files"))
    add("check", cmd_check, "count which recorded shaders the pack has", folders,
        opt("--list", type=int, default=20, metavar="N", help="how many missing ones to name"),
        opt("--guard", action="store_true", help="also run the NaN guard over the pack and validate it (spirv-val)"))
    add("engine", cmd_engine, "the engine plug-in's commands (without one it lists them)",
        opt("arguments", nargs=argparse.REMAINDER, metavar="..."))


def run(project, args):
    try:
        return 1 if args.do(project, args) else 0
    except FileNotFoundError as e:
        raise ProjectError(f"{e.filename} does not exist") from None
