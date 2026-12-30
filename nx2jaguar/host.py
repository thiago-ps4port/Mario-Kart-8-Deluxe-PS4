"""nx2j host: the program as a Linux executable, the runtime linked with the lifted code.

host/nx_live runs up to the graphics boundary; host/nx_live_gfx (--gfx) has the renderer too and loads libvulkan.so.1
when it starts. NX2J_FFMPEG names a folder with a static libavcodec and libavutil (include/, lib/) with the decoders
h264, vp8 and vp9; without it, or without the decoder a program's movies need, they have no picture. (FFmpeg 7.1.1
made with --disable-everything needs --enable-parser=hevc beside --enable-decoder=h264,vp8,vp9, or libavcodec does
not link.)
"""
import json
import os
from pathlib import Path

from . import build
from .project import TOOLKIT, ProjectError

HELP = "build the Linux executable"
RUNTIME = TOOLKIT / "runtime"
CPU = ["-march=x86-64-v2", "-fno-strict-aliasing"]
LIFTED = ["-O1", "-Wno-return-type", "-Wno-unused-label", "-fvisibility=hidden", *CPU]
NATIVE = ["-O2", "-g", "-std=gnu11", *CPU, "-Wall", "-Wno-unused-function", "-Wno-unused-parameter"]
GFX = ["-Wno-unused-variable", "-Wno-unused-but-set-variable", "-Wno-missing-braces", "-Wno-psabi", "-DVK_NO_PROTOTYPES"]
# Of these Linux only shows the version.
PS4_ONLY = {"NX_VERSION", "NX_TITLE_ID", "NX_GAME_DIR", "NX_OLD_GAME_DIR", "NX_USER_DIR"}


def arguments(parser):
    parser.add_argument("--gfx", action="store_true", help="with the renderer (nx_live_gfx)")


def lifted_objects(project, workers):
    """The lifted code's objects: [paths] host_objects as they are, else compiled into host/obj."""
    folder, given = project.path("host_objects"), project.replaced("host_objects")
    units = build.units(project)
    objects = [folder / module / (source.stem + ".o") for module, source, _ in units]
    if given:
        missing = [o for o in objects if not o.is_file()]
        if missing:
            raise ProjectError(f"{len(missing)} of {len(objects)} objects are missing, the first is {missing[0]} "
                               "(paths.host_objects names a finished set)")
        print(f"lifted code: {len(objects)} objects of {folder}")
    else:
        command = [build.tool("clang"), *LIFTED, "-I", RUNTIME, "-I", project.path("lifted")]
        build.compile_all("lifted code", [(s, o, command) for (_, s, _), o in zip(units, objects)], workers, quiet=True)
    return objects


def movie_library():
    """(flags for what decodes, libraries to link) of the libavcodec build at NX2J_FFMPEG."""
    folder = os.environ.get("NX2J_FFMPEG")
    if not folder:
        print("movies: no picture (NX2J_FFMPEG is not set)")
        return [], []
    libraries = [Path(folder).resolve() / "lib" / f"lib{n}.a" for n in ("avcodec", "avutil")]
    for f in libraries:
        if not f.is_file():
            raise ProjectError(f"NX2J_FFMPEG: {f} is missing")
    return ["-DFF_MOVIE_AVCODEC=1", "-isystem", libraries[0].parent.parent / "include"], libraries


def origin(project):
    """What an executable is made from besides the toolkit: the settings compiled in, the folder it writes to, and the
    code. host/<executable>.json keeps it, for nx2j run. (Where the files are, run says itself.)"""
    made = build.lift_record(project)
    return {"settings": {k: v for k, v in project.macros() if k not in PS4_ONLY and not k.startswith("NX_HOST_")},
            "folder": str(project.path("host")), "code": [project.build_ids(), made and made["id"]]}


def outdated(project, program):
    """Why an executable is not what nx2j host would make now, or None."""
    try:
        made, now = json.loads(program.with_suffix(".json").read_text()), origin(project)
    except (OSError, ValueError):
        return f"what {program.name} was made from is not known"
    return next((why for key, why in (("settings", "game.toml changed"), ("folder", "the build folder was moved"),
                                      ("code", f"{program.name} was made from another lift"))
                 if made.get(key) != now[key]), None)


def run(project, args):
    workers, out = project.cfg["lift"]["jobs"], project.path("host")
    program = out / ("nx_live_gfx" if args.gfx else "nx_live")
    lifted, made = lifted_objects(project, workers), origin(project)
    include = ["-I", project.path("gen"), "-I", project.path("lifted"), "-I", RUNTIME]
    movie, libraries = movie_library()
    base = [build.tool("clang"), *NATIVE, *include]
    sources = sorted(p for d in ("", "diag") for p in (RUNTIME / d).glob("*.c") if not p.stem.endswith("_ps4"))
    boot_fixes = project.path("boot_fixes")
    more = {"movie": movie, "intro": movie, "boot_fixes": ["-I", boot_fixes.parent] if boot_fixes else []}
    jobs = [(s, out / "rt" / (s.stem + ".o"), base + more.get(s.stem, [])) for s in sources]
    if args.gfx:
        fixes = project.path("gfx_fixes")
        gfx = [*base, *GFX, "-I", RUNTIME / "gfx", "-I", RUNTIME / "gfx" / "third_party",
               *(["-I", fixes.parent] if fixes else [])]
        sources = sorted(p for d in ("gfx", "gfx/framegen") for p in (RUNTIME / d).glob("*.c")
                         if not p.stem.endswith("_ps4"))
        jobs = [j for j in jobs if j[0].stem != "boot"]
        jobs += [(s, out / "gfx" / (s.stem + ".o"), gfx) for s in sources]
        jobs.append((RUNTIME / "boot.c", out / "gfx" / "boot.o", [*gfx, "-DFF_GFX=1"]))
    build.compile_all("runtime", jobs, workers)
    program.with_suffix(".json").unlink(missing_ok=True)       # it tells of the executable that is replaced now
    build.link(program, [build.tool("clang"), f"-fuse-ld={build.tool('ld.lld')}"], [*(o for _, o, _ in jobs), *lifted],
               [*libraries, "-lm", "-lpthread", "-ldl", "-Wl,--no-undefined"], libraries)
    program.with_suffix(".json").write_text(json.dumps(made, indent=1) + "\n")
