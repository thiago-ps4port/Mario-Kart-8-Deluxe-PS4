"""nx2j doctor: what can be told about a project from its files, without building anything.

A line starts with ok, note (worth knowing: something will be missing or is untested) or problem (it cannot work as it
is). The exit code is 1 when there is a problem. What the runtime can do is read from its sources, not listed here.
"""
import re
import shutil
from collections import Counter

from . import build, library
from .exefs import (INIT_STARTS, checked_modules, code_words, exports, icon, init_start, lifter, load, place, read_nacp,
                    read_npdm, scan)
from .images import relocate
from .lift import as_lifted, boot_mode, entries, replaced
from .package import given_icon
from .project import TOOLKIT, ProjectError, engine_of

HELP = "check the project without building it"
RUNTIME = TOOLKIT / "runtime"
MOVIE = "_ZTVN5movie7DecoderE"
SPACES = {0: "32 bits", 1: "36 bits", 2: "32 bits, no alias region", 3: "39 bits"}
RETAIL = re.compile("CUSA|NPXS|PC[ACJK]S|PLAS|PLJ[MS]")     # how the title IDs of the PS4's own apps start
HOST_PER_WORD = 16.4            # bytes of game_full.so for one ARM instruction, from one of 27 million instructions


def arguments(parser):
    pass


class Report:
    def __init__(self):
        self.problems = 0

    def ok(self, text):
        print(f"ok       {text}")

    def note(self, text):
        print(f"note     {text}")

    def problem(self, text):
        self.problems += 1
        print("problem  " + text.replace("\n", "\n         "))


def functions(source, pattern):
    """The bodies of the C functions whose definition line matches."""
    for m in re.finditer(pattern, source, re.M):
        start = source.index("{", m.end() - 1)
        depth, at = 0, start
        while True:
            depth += {"{": 1, "}": -1}.get(source[at], 0)
            at += 1
            if not depth:
                break
        yield source[start:at]


def known_svcs():
    """The numbers the runtime's SVC entries (…_svc(Cpu *c, uint32_t imm…)) have a case for."""
    out = set()
    for f in sorted(RUNTIME.glob("*.c")):
        for body in functions(f.read_text(encoding="utf-8"), r"^\w[\w ]*\b\w+_svc\(Cpu \*c, uint32_t imm[^)]*\)\s*\{"):
            out.update(int(n, 16) for n in re.findall(r"\bcase (0x[0-9A-Fa-f]{1,2}):", body))
    return out


def known_services():
    """(names, prefixes) the runtime opens: strcmp and strncmp on a service name, and rows of its service tables."""
    names, prefixes = set(), set()
    for f in sorted(RUNTIME.glob("*.c")):
        for body in functions(f.read_text(encoding="utf-8"), r"^IpcObject \*\w+\(const char \*name\)\s*\{"):
            names.update(re.findall(r'\bstrcmp\(name, "([^"]+)"\)|\{"([^"]+)", \w+\}', body))
            prefixes.update(re.findall(r'!strncmp\(name, "([^"]+)"', body))
    return {a or b for a, b in names}, tuple(prefixes)


def called_svcs(n):
    """{number: sites} of the SVC instructions in a module's code. A number above 0xFF is data between functions."""
    words = code_words(n)
    return Counter((words[(words & 0xFFFFE01F) == 0xD4000001] >> 5 & 0xFF).tolist())


def readable(symbol):
    """nn::os::SwitchToFiber for _ZN2nn2os13SwitchToFiberE...; any other name as it is."""
    parts, at = [], 3 if symbol.startswith("_ZN") else len(symbol)
    while m := re.compile(r"\d+").match(symbol, at):
        at = m.end() + int(m[0])
        parts.append(symbol[m.end():at])
    return "::".join(parts) or symbol


def stack_switches(n):
    """(imported, exported): the sorted names of setjmp, longjmp and the SDK's fibre functions a module has."""
    out = set(), set()
    for symbol, _, shndx, _, _ in n.syms:
        name = readable(symbol)
        if re.fullmatch(r"_?(sig)?(set|long)jmp|nn::os::\w*Fiber\w*", name):
            out[bool(shndx)].add(name)
    return tuple(map(sorted, out))


def boot(r, project, mods, symbols):
    """Checks the way into the program."""
    given, mode, start = project.cfg["boot"]["mode"], boot_mode(project, symbols), init_start(symbols)
    entry, before = f"{mods[0][0]}+{project.cfg['boot']['entry']:#x}", r.problems
    sdk = sorted(s for s in symbols if s == "nnMain" or s.startswith("_ZN2nn4init5StartE"))
    if not start and (given == "nnsdk" or given == "auto" and sdk):
        text = f"boot: no nn::init::Start that the runtime can call is exported ({' or '.join(INIT_STARTS)})"
        if sdk:
            text += f", but the SDK's start code is there: {', '.join(sdk)}"
        if given == "auto":
            text += f'\nOnly if the program really starts at {entry}, say so: [boot] mode = "entry"'
        r.problem(text)
    try:
        entries(project, mods, symbols)
        words = replaced(project, mods)
        for name, base, n in mods:
            if name in words:
                as_lifted(name, n, base, words)
    except ProjectError as e:
        r.problem(str(e))
    if r.problems == before:
        two = " (with two callbacks)" if start == INIT_STARTS[1] else ""
        r.ok(f"boot: {mode} mode, at {entry if mode == 'entry' else 'nn::init::Start' + two}")
    if "nnMain" not in symbols and mode == "nnsdk":
        r.note("nnMain is not exported: the log will not say when it starts")


def tools(r):
    """Reports what is installed; returns whether the modules can be read."""
    missing = []
    for name in ("clang", "ld.lld", "llvm-nm", "llvm-readelf"):
        try:
            build.tool(name)
        except ProjectError:
            missing.append(f"{name}-{build.LLVM}")
    for name in ("lz4.block", "numpy"):
        try:
            __import__(name)
        except ModuleNotFoundError:
            missing.append(f"python3-{name.split('.')[0]}")
    if missing:
        r.problem("missing tools: " + ", ".join(missing))
    else:
        r.ok(f"tools: clang {build.LLVM}, lld, lz4, numpy")
    try:
        library.sdk()
    except ProjectError as e:
        r.note(f"{e}: needed for the PS4 library and package, not for Linux")
    absent = [t for t in ("cmake", "ninja") if not shutil.which(t)]
    if absent:
        r.note(f"{' and '.join(absent)} missing: needed for the PS4 package")
    return not any(m.startswith("python3") for m in missing)


def npdm(r, project):
    """Checks main.npdm and returns it."""
    n = read_npdm(project.path("exefs") / "main.npdm")
    if not n:
        r.note("no main.npdm: the main thread's values come from [boot]")
        return None
    if n.complete and (not n.is64 or n.address_space in (0, 2)):
        r.problem(f"main.npdm: a 32-bit program ({SPACES.get(n.address_space, n.address_space)}); the lifter knows "
                  "AArch64 only")
    elif n.complete and n.address_space != 3:
        r.note(f"main.npdm: made for a {SPACES.get(n.address_space, n.address_space)} address space, the runtime gives "
               "it 39 bits: untested")
    if n.priority > 63 or n.core > 3:
        r.problem(f"main.npdm: main thread priority {n.priority} and core {n.core}; there are 0 to 63 and 0 to 3")
    r.ok(f"main.npdm: {n.name or 'no name'}, program {n.program_id:016X}, priority {n.priority}, core {n.core}, "
         f"stack {n.stack:#x}, system resource {n.system_resource:#x}")
    if not n.complete:
        r.note("main.npdm is only a header: no program ID, services or system calls to check")
    given = project.cfg["game"]["program_id"]
    if given and n.program_id and int(given, 16) != n.program_id:
        r.problem(f"game.program_id is {given}, main.npdm has {n.program_id:016X}")
    if not project.program_id():
        r.note("no program ID (game.program_id is empty and main.npdm has none): the program is told 0")
    return n


def services(r, project, listed, mods):
    """Checks the services main.npdm lists; mods as place() gives them, empty when the modules can't be read."""
    names, prefixes = known_services()
    absent = project.cfg["services"]["absent"]
    if not names:
        r.problem("no service names found in runtime/services*.c")
    lacking = [s for s in listed if s not in names and not s.startswith(prefixes) and s not in absent]
    unnamed = [s for s in lacking if mods and not any(b"\0" + s.encode() + b"\0" in n.image for _, _, n in mods)]
    named = [s for s in lacking if s not in unnamed]
    if named:
        r.note("services the program may use and the runtime does not have (it stops when one is opened, unless "
               f"services.absent names it): {' '.join(named)}")
    if unnamed:
        r.note("services main.npdm lists and the runtime does not have, but no module holds their names, so they are "
               f"hardly used: {' '.join(unnamed)}")
    if listed and not lacking:
        r.ok(f"services: all {len(listed)} are there or named in services.absent")


def modules(r, project, info):
    """Checks the modules' content and returns them as place() does."""
    headers = checked_modules(project)
    r.ok(f"modules: {', '.join(h.name for h in headers)}; the build IDs match game.toml")
    mods = place([(h.name, load(h)) for h in headers])
    kernel = int(library.constant(RUNTIME / "rt.h", r"#define\s+RT_KERNEL_BASE\s+(0x[0-9a-fA-F]+)",
                                  "where the kernel region starts")[1], 16)
    end = mods[-1][1] + mods[-1][2].size
    (r.ok if end <= kernel else r.problem)(f"layout: the modules end at {end:#x}, the runtime's own memory starts at "
                                           f"{kernel:#x}")
    symbols = exports(mods)
    boot(r, project, mods, symbols)
    if "nvnBootstrapLoader" not in symbols:
        r.note("nvnBootstrapLoader is not exported: no NVN graphics from a library, so nothing to draw")
    else:
        version, why = project.nvn_version()
        version = "{}.{}".format(*version)
        if why:
            r.note(f"NVN driver: its version is not known ({why}); the runtime says {version}, gfx.nvn_version sets it")
        else:
            r.ok(f"NVN driver: version {version}")
    if MOVIE in symbols:
        r.note("uses the SDK's movie library: pictures need a libavcodec with H.264, VP8 and VP9 (NX2J_FFMPEG)")
    switches = [(name, *stack_switches(n)) for name, _, n in mods]
    if any(i or e for _, i, e in switches):
        r.note("longjmp and fibres do not work, a program that uses them stops or crashes (signal 11): " +
               "; ".join(f"{name} {how} {', '.join(names)}" for name, i, e in switches
                         for how, names in (("imports", i), ("exports", e)) if names) +
               ("" if any(i for _, i, _ in switches) else "; no module imports any"))
    bad = [p for name, base, n in mods for p in relocate(name, base, n, symbols, set(project.cfg["lift"]["allow_missing"]))[2]]
    if bad:
        r.problem("images: " + "\n".join(bad[:20]))
    else:
        r.ok(f"relocations: {sum(len(n.relocs) for _, _, n in mods)}, all supported, every strong import is defined")
    calls = Counter()
    for _, _, n in mods:
        calls += called_svcs(n)
    known = known_svcs()
    if not known:
        r.problem("no SVC numbers found in runtime/*.c")
    lacking = sorted(s for s in calls if s not in known and (not info or not info.svcs or s in info.svcs))
    if lacking:
        r.note("system calls in the code that the runtime does not have (it stops when one is made): " +
               ", ".join(f"{s:#04x}" for s in lacking))
    else:
        r.ok(f"system calls: the runtime has all {len(calls)} the program may make")
    words = sum(n.text[1] for _, _, n in mods) // 4
    size, window = words * HOST_PER_WORD, library.window()
    (r.ok if size < window else r.note)(f"code: {words / 1e6:.1f} million instructions, about {size / 2**20:.0f} MiB on "
                                        f"the PS4, which reserves {window >> 20} MiB")
    return mods


def files(r, project):
    root = project.path("romfs")
    if root:
        all_files = [p for p in root.rglob("*") if p.is_file()]
        r.ok(f"RomFS: {len(all_files)} files, {sum(p.stat().st_size for p in all_files) / 2**30:.2f} GiB")
        engine = engine_of(all_files)
        if engine != "none" and project.cfg["game"]["engine"] == "none":
            r.note(f"the RomFS holds files of an engine NX2Jaguar knows: game.engine should be \"{engine}\"")
    else:
        r.note(f"no RomFS at {project.cfg['paths']['romfs'] or '(paths.romfs is empty)'}: the program gets an empty one")
    control = project.path("control")
    nacp = read_nacp(control)
    if nacp:
        r.ok(f"control.nacp: {nacp.name or 'no name'} {nacp.version}, save {nacp.save_size:#x}, journal {nacp.save_journal:#x}")
    else:
        r.note("no control.nacp: name, version and save sizes come from game.toml")
    title_id = project.cfg["ps4"]["title_id"]
    if RETAIL.match(title_id):
        r.note(f"ps4.title_id is {title_id}, as the PS4's own apps have it: one with this ID would be replaced")
    if not given_icon(project) and not icon(control):
        r.note("no icon: the package gets the sample's")
    if project.cfg["boot"]["intro"] and not project.path("intro"):
        r.note(f"no intro: {project.cfg['boot']['intro']} is neither in the project nor in the toolkit's assets")


def run(project, args):
    r = Report()
    print(f"{project.cfg['game']['name']} ({project.root})")
    readable = tools(r)
    try:
        _, other = scan(project.path("exefs"))
        if other:
            r.note(f"NSO files that are not loaded (only main, subsdk0-9 and sdk are): {', '.join(other)}")
        info = npdm(r, project)
        mods = []
        try:
            if readable:
                mods = modules(r, project, info)
        finally:
            services(r, project, info.services if info else [], mods)
    except ProjectError as e:
        r.problem(str(e))
    try:
        files(r, project)
    except ProjectError as e:
        r.problem(str(e))
    print(f"{r.problems} problem{'s' if r.problems != 1 else ''}")
    return 1 if r.problems else 0
