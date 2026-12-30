"""nx2j library: the lifted code as one shared object, game_full.so, for the PS4 or for Linux.

One library rather than one a module: the runtime's dispatch table holds 32-bit offsets from one anchor, so all lifted
code must lie within 4 GiB. Guest functions whose code matches a signature of tools/hle/hle_db.json run natively, and
PLT stubs call their targets directly (tools/hle/hle_scan.py writes a header for every unit). library/README.md has the
flags and why.
"""
import collections
import json
import os
import re
import subprocess
import sys
from pathlib import Path

from . import build
from .project import TOOLKIT, ProjectError

HELP = "build game_full.so"
RUNTIME, LIBRARY, PS4 = TOOLKIT / "runtime", TOOLKIT / "library", TOOLKIT / "ps4"
FLAGS = ["-march=btver2", "-O1", "-fno-strict-aliasing", "-fPIC", "-fno-plt", "-ffunction-sections",
         "-DFF_FULL_NO_FNPROF", "-fomit-frame-pointer", "-fno-asynchronous-unwind-tables", "-fno-unwind-tables",
         "-Wno-return-type", "-Wno-unused-label"]
LINK = ["-shared", "-z", "separate-code", "-z", "max-page-size=0x200000", "-z", "now", "--hash-style=sysv"]
RELOCATIONS = {"R_X86_64_RELATIVE", "R_X86_64_64", "R_X86_64_GLOB_DAT", "R_X86_64_JUMP_SLOT", "R_X86_64_NONE"}


def arguments(parser):
    parser.add_argument("target", nargs="?", choices=("ps4", "host"), default="ps4")
    parser.add_argument("--check", action="store_true",
                        help="also load the library on Linux, and test the native routines against the lifted ones (host)")


def sdk():
    folder = Path(os.environ.get("OPENORBIS", "/opt/pacbrew/ps4/openorbis"))
    if not (folder / "include").is_dir():
        raise ProjectError(f"no OpenOrbis SDK at {folder} (OPENORBIS names its folder)")
    return folder


def flags(project, target):
    """The compiler and the flags every unit of the library gets."""
    include = ["-I", RUNTIME, "-I", project.path("lifted"), "-I", LIBRARY / "hle",
               *(["-DRT_FPCR_DEFAULT"] if project.cfg["lift"]["fpcr"] == "default" else []),
               *(["-DRT_NAN_ANY"] if project.cfg["lift"]["nan"] == "any" else []),
               *{"exact": [], "double": ["-DRT_FMA_FAST=1"], "scalars": ["-DRT_FMA_FAST=3"],
                 "split": ["-DRT_FMA_FAST=2"]}[project.cfg["lift"]["fma"]]]
    if target == "ps4":
        return [build.tool("clang"), "-target", "x86_64-pc-freebsd12-elf", f"--sysroot={sdk()}", "-isystem",
                sdk() / "include", *FLAGS, *include]
    return [build.tool("clang"), "-target", "x86_64-pc-linux-gnu", *FLAGS, *include, "-mno-sse4a"]   # Intel has no SSE4a


def folder(project):
    return project.build / "library"


def jobs(project, target):
    """[(source, object, command)] in link order: the library's own entry and fma, the lifted units by name, then the
    native routines and their table."""
    base, out, hle = flags(project, target), folder(project) / target / "obj", folder(project) / "hle"
    lifted = [*base, "-include", LIBRARY / "full_prelude.h"]
    listed = [(s, out / f"{s.stem}.o", [*lifted, "-fvisibility=default"] if table else
               [*lifted, f'-DFF_HLE_UNIT_H="{s.stem}.h"', "-I", hle, "-fvisibility=hidden"])
              for _, s, table in sorted(build.units(project), key=lambda u: u[1].stem)]
    hidden, native = [*base, "-fvisibility=hidden"], ["-O2", "-ffreestanding", "-fno-builtin"]
    made = build.lift_record(project)
    entry = [*hidden, f'-DNX_GAME_ID="{project.id}"', f'-DNX_LIFT_ID="{made["id"] if made else ""}"']
    return [(LIBRARY / "full_entry.c", out / "full_entry.o", entry),
            (LIBRARY / "ff_fma.c", out / "ff_fma.o", [*hidden, "-O2"]), *listed,
            (LIBRARY / "hle" / "hle_native.c", out / "hle_native.o", [*hidden, *native]),   # must import no memcpy
            *((f, out / f"native_{who}.o", [*hidden, *native]) for who, f in natives(project)),
            (hle / "table.c", out / "hle_table.o", hidden)]


def natives(project):
    """[(whose, file)]: the native routines of the SDK, the engine and the project (library/hle/hle_file.h)."""
    files = [("sdk", LIBRARY / "hle" / "sdk_native.c"),
             ("engine", TOOLKIT / "engines" / project.cfg["game"]["engine"] / "native.c"), ("game", project.path("native"))]
    return [(who, f) for who, f in files if f and (who == "game" or f.is_file())]


def scan(project):
    """Writes the header of native and direct-PLT sites of every unit into library/hle."""
    images = project.path("images")
    build.images(project)
    for m in project.modules():
        f = images / m["name"]
        if not f.is_file() or f.stat().st_size != m["size"]:
            raise ProjectError(f"{f} is missing or not the image of this lift (run: nx2j images)")
    subprocess.run([sys.executable, str(TOOLKIT / "tools" / "hle" / "hle_scan.py"), "--lift",
                    str(project.path("lifted")), "--images", str(images), "--out", str(folder(project) / "hle"),
                    *(a for _, f in natives(project) for a in ("--native", str(f)))], check=True)


def constant(file, pattern, what):
    m = re.search(pattern, file.read_text())
    if not m:
        raise ProjectError(f"{file} no longer tells {what}")
    return m


def imports_provided():
    """What the PS4 app gives the library: the table in ps4/full_library.c."""
    names = re.findall(r'\{"(\w+)",\s*\(void \*\)', (PS4 / "full_library.c").read_text())
    if not names:
        raise ProjectError("ps4/full_library.c has no table of imports")
    return set(names)


def window():
    """Bytes the PS4 app reserves for the library."""
    return int(constant(PS4 / "full_library.c", r"#define LIB_WINDOW \((\d+)ull << 20\)", "the library's window")[1]) << 20


def _run(*command):
    return subprocess.run([str(c) for c in command], check=True, capture_output=True, text=True).stdout


def linker(project):
    """(the command that links the library, the files it names). Hot code first, when tools/hle/hot_order.py has written an
    order: the code a frame runs then shares pages."""
    order = folder(project) / "order.txt"
    if not order.is_file():
        return [build.tool("ld.lld"), *LINK], []
    return [build.tool("ld.lld"), *LINK, f"--symbol-ordering-file={order}", "--no-warn-symbol-ordering"], [order]


def up_to_date(project, target):
    """Whether nx2j library would leave the library as it is. Its scan does not run here, so only a change to that itself
    (tools/hle) goes unseen."""
    return build.up_to_date(jobs(project, target), project.path("library_" + target), *linker(project))


def report(project, library):
    """Text about the library and the rules of ps4/elf_loader.c and the runtime it breaks."""
    out, problems = [f"library: {library}"], []
    readelf, nm = build.tool("llvm-readelf"), build.tool("llvm-nm")
    headers = _run(readelf, "-lSd", "--wide", library)
    loads = []
    for f in map(str.split, headers.splitlines()):
        if f and f[0] == "LOAD":
            loads.append((int(f[2], 16), int(f[4], 16), int(f[5], 16), " ".join(f[6:-1])))
        elif f and f[0] == "TLS":
            problems.append("it has thread-local data; the loader has none")
    out += [f"  LOAD {at:#012x} file {size / 2**20:9.2f} MiB memory {mem / 2**20:9.2f} MiB  {rights}"
            for at, size, mem, rights in loads]
    span = max(at + mem for at, _, mem, _ in loads)
    out.append(f"  span {span / 2**20:.2f} MiB of the {window() >> 20} MiB the PS4 app reserves")
    if span > window():
        problems.append("it is larger than the PS4 app's window (LIB_WINDOW in ps4/full_library.c)")
    if "TEXTREL" in headers:
        problems.append("it has text relocations")
    problems += [f"it has {t.strip('()')}; the loader runs no initializers" for t in ("INIT_ARRAY", "(INIT)", "PREINIT_ARRAY")
                 if t in headers]
    relocs = collections.Counter(f[2] for f in map(str.split, _run(readelf, "-r", "--wide", library).splitlines())
                                 if len(f) > 2 and f[2].startswith("R_X86_64"))
    out.append(f"relocations: {sum(relocs.values())} (" + ", ".join(f"{k} {v}" for k, v in relocs.most_common()) + ")")
    problems += [f"the loader does not apply {k}" for k in relocs if k not in RELOCATIONS]

    modules, count, code = project.modules(), collections.Counter(), collections.Counter()
    for f in map(str.split, _run(nm, "--defined-only", "-S", library).splitlines()):
        if len(f) == 4 and f[2] in "tT" and f[3].startswith("f_"):
            a = int(f[3][2:], 16)
            name = next((m["name"] for m in modules if m["base"] <= a < m["base"] + m["size"]), "no module")
            count[name] += 1
            code[name] += int(f[1], 16)
    for name, man in build.lifted(project):
        out.append(f"  {name}: {count[name]} functions, {code[name] / 2**20:.1f} MiB of code")
        if count[name] != man["function_count"]:
            problems.append(f"{name} has {count[name]} functions, its lift {man['function_count']}")
    if count["no module"]:
        problems.append(f"{count['no module']} functions belong to no module of the layout")

    dynamic = [line.split() for line in _run(nm, "-D", library).splitlines()]
    exported = {f[2] for f in dynamic if len(f) == 3}
    imported = {f[1] for f in dynamic if len(f) == 2 and f[0] in "Uw"}
    needed = {"ff_full_modules", "ff_full_abi", "nx_game_id", "nx_lift_id",
              *(f"{m['name']}_fn_{k}" for m in modules for k in ("addrs", "ptrs", "count"))}
    out += [f"exports ({len(exported)}): {' '.join(sorted(exported))}",
            f"imports ({len(imported)}): {' '.join(sorted(imported))}"]
    problems += [f"it does not export {n}" for n in sorted(needed - exported)]
    problems += [f"it needs {n}, which the runtime does not provide" for n in sorted(imported - imports_provided())]
    return "\n".join([*out, *(f"PROBLEM: {p}" for p in problems)]) + "\n", problems


def check(project, target, library):
    """Loads the library through the PS4 app's loader with stand-ins for its memory calls; no guest code runs. The host
    library is also searched for SSE4a, and its native routines are compared with the lifted ones."""
    out = folder(project) / "check"
    out.mkdir(parents=True, exist_ok=True)
    clang = build.tool("clang")
    subprocess.run([clang, "-O2", "-Wall", "-I", PS4, LIBRARY / "test_full_load.c", PS4 / "elf_loader.c", "-o",
                    out / "test_full_load"], check=True)
    subprocess.run([out / "test_full_load", library, *(f"{m}={man['function_count']}"
                                                       for m, man in build.lifted(project))], check=True)
    if target == "ps4":
        return
    code = subprocess.Popen([build.tool("llvm-objdump"), "-d", "--no-show-raw-insn", library], stdout=subprocess.PIPE, text=True)
    sse4a = sum(1 for line in code.stdout if re.search(r"\s(insertq|extrq|movnts[sd])\s", line))
    if code.wait() or sse4a:
        raise ProjectError(f"{library} has {sse4a} SSE4a instructions, which Intel hosts lack")
    sites = json.loads((folder(project) / "hle" / "sites.json").read_text())["sites"]
    if not any(s["type"] == "native" for s in sites):
        print("no native routine to test")
        return
    objects = [o for _, o, _ in jobs(project, target) if o.stem != "full_entry"]
    rsp = out / "objects.rsp"
    rsp.write_text("".join(f'"{o}"\n' for o in objects))
    subprocess.run([clang, "-O2", "-march=btver2", "-mno-sse4a", "-fno-strict-aliasing", "-I", RUNTIME, "-I",
                    project.path("lifted"), "-I", LIBRARY / "hle", LIBRARY / "hle" / "test_hle.c",
                    "-DHLE_TEST", *(["-DHLE_BY_CONVENTION"] if project.cfg["lift"]["by_convention"] else []),
                    *(f for _, f in natives(project)),
                    f"-fuse-ld={build.tool('ld.lld')}", "-no-pie", "-o", out / "test_hle", f"@{rsp}", "-lm"], check=True)
    subprocess.run([out / "test_hle", project.path("images")], check=True)


def run(project, args):
    library = project.output("library_" + args.target)
    build.lifted(project)                       # says what is missing before the scan does
    scan(project)
    units = jobs(project, args.target)
    build.compile_all(f"library ({args.target})", units, project.cfg["lift"]["jobs"], quiet=True)
    command, inputs = linker(project)
    if inputs:
        print(f"link order: {inputs[0]}")
    build.link(library, command, [o for _, o, _ in units], inputs=inputs)
    text, problems = report(project, library)
    (folder(project) / args.target / "report.txt").write_text(text)
    print(text, end="")
    if problems:
        return 1
    if args.check:
        check(project, args.target, library)
