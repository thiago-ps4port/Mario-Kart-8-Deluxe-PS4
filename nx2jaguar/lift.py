"""nx2j lift: ARM64 to C, for every module of the ExeFS, with the lifter's gen.py.

Everything that can be wrong with the input is checked before the first file is written, so bad input never costs a
good lift. Chunks whose code did not change are kept (gen.py's own cache).
"""
import re
import subprocess
import sys

from . import build
from .exefs import DT_FINI, DT_INIT, checked_modules, code_words, exports, init_start, lifter, load, place
from .project import TOOLKIT, ProjectError

HELP = "translate the program's ARM64 code to C"
UNKNOWN = "unknown.txt"        # in lifted/: every instruction the lifter does not know
READ_FPSR = 0xD53B4420         # mrs xN, fpsr, without N


def arguments(parser):
    pass


def boot_mode(project, symbols):
    """The way in: "nnsdk" or "entry" ([boot] mode, "auto" by the program's exports)."""
    mode = project.cfg["boot"]["mode"]
    return mode if mode != "auto" else "nnsdk" if init_start(symbols) else "entry"


def entries(project, mods, symbols):
    """{module: {offset: what it is}}: the addresses the runtime calls and those [lift] entries names, checked."""
    out = {name: {} for name, _, _ in mods}
    for name, _, n in mods:
        for tag, what in ((DT_INIT, "DT_INIT"), (DT_FINI, "DT_FINI")):
            if n.dyn.get(tag):
                out[name][n.dyn[tag]] = what
    if boot_mode(project, symbols) == "entry":
        out[mods[0][0]][project.cfg["boot"]["entry"]] = "boot.entry"
    elif start := init_start(symbols):
        for name, base, n in mods:
            if base <= symbols[start] < base + n.size:
                out[name][symbols[start] - base] = "nn::init::Start"
    for name, offsets in project.cfg["lift"]["entries"].items():
        if name not in out:
            raise ProjectError(f"lift.entries: there is no module {name}")
        if not isinstance(offsets, list) or not all(type(o) is int for o in offsets):
            raise ProjectError(f"lift.entries.{name} must be a list of offsets")
        out[name].update({o: out[name].get(o, "lift.entries") for o in offsets})
    for name, _, n in mods:
        for o, what in out[name].items():
            if o % 4 or not n.text[0] <= o < n.text[0] + n.text[1]:
                raise ProjectError(f"{what}: {name}+{o:#x} is not in the module's code "
                                   f"({n.text[0]:#x} to {n.text[0] + n.text[1]:#x})")
    return out


def replaced(project, mods):
    """{module: {offset: (old, new)}} of [lift] words."""
    out = {name: {int(o, 16): tuple(pair) for o, pair in words.items()}
           for name, words in project.cfg["lift"]["words"].items()}
    for name in out:
        if name not in [m for m, _, _ in mods]:
            raise ProjectError(f"lift.words: there is no module {name}")
    return out


def as_lifted(name, n, base, words):
    """A lifter/module.py Module with the module's [lift] words in it."""
    try:
        return lifter("patches").replace_words(lifter("module").Module(name, n.path, base), words.get(name, {}))
    except lifter("patches").PatchError as e:
        raise ProjectError(f"lift.words: {e}") from None


def unknown_starts(mods, wanted, words):
    """The wanted entries the lifter would not find by itself, {module: [offsets]}."""
    gen, out = lifter("gen"), {}
    for name, base, n in mods:
        m = as_lifted(name, n, base, words)
        starts = set((gen.discover(m)[0] * 4 + n.text[0]).tolist())
        missing = sorted(o for o in wanted[name] if o not in starts)
        if missing:
            out[name] = missing
    return out


def workers(project):
    """As many as [lift] jobs says and the free memory allows."""
    gen, free = lifter("gen"), lifter("hostmem").available_ram()
    jobs = project.cfg["lift"]["jobs"]
    return jobs if free is None else max(1, min(jobs, int(free * gen.MEM_SHARE) // gen.WORKER_MEM))


def table(source, module):
    """The function starts of a <module>_table.c, as a set."""
    text = source.read_text()
    at = text.index(f"{module}_fn_addrs[] = {{")
    return {int(a, 16) for a in re.findall(r"0x([0-9a-f]+)", text[at:text.index("};", at)])}


def unknown_instructions(folder, man, m):
    """[(place, instruction word, what the lifter says)] of those it does not know in a lifter/module.py Module: the
    stops in the module's C, lifted once more for the reason."""
    stops, out = set(), []
    for chunk in man["chunks"]:
        stops.update(re.findall(rb"\brt_udf\(c, 0x([0-9a-f]+)ull\)", (folder / chunk).read_bytes()))
    for a in sorted(int(s, 16) for s in stops):
        reason = re.search(r"/\* (.*) \*/", m.lift(a).code or "") if m.in_text(a) else None
        if reason:
            out.append((f"{m.name}+{a - m.base:#x}", f"{m.word(a):08x}", re.sub(r" ?\b[0-9a-f]{8}\b", "", reason[1])))
    return out


def check(project, mods, wanted, words):
    """Compares what gen.py wrote with what was asked for, and says what is missing from it."""
    folder, manifests, bad, unknown, fpsr = project.path("lifted"), dict(build.manifests(project)), [], [], []
    if [(m["name"], m["base"], m["size"]) for m in project.modules()] != [(m, b, n.size) for m, b, n in mods]:
        raise ProjectError(f"{folder}/layout.json is not the layout of this ExeFS")
    for name, base, n in mods:
        man = manifests[name]
        stats = man["stats"]
        starts = table(folder / name / man["table"], name)
        bad += [f"{what} ({name}+{o:#x}) is no function of the lift" for o, what in wanted[name].items()
                if base + o not in starts]
        end = min(starts) - base if starts else n.text[1]
        lost = next((o for o in range(8, end & ~3, 4) if any(n.image[o:o + 4])), None)    # 4: the MOD0 offset
        if lost is not None:
            print(f"note: the code from {name}+{lost:#x} to +{end:#x}, where the first function starts, is not "
                  "lifted; name its function starts in [lift] entries")
        if stats["unsupported"]:
            places = unknown_instructions(folder / name, man, as_lifted(name, n, base, words))
            unknown += places
            print(f"note: {name}: {stats['unsupported']} instructions the lifter does not know stop the program when "
                  "they run: " + ", ".join(f"{k} ({v})" for k, v in man["unsupported_census"].items()) + "; at " +
                  ", ".join(f"{at} ({word})" for at, word, _ in places[:4]) + (", ..." if len(places) > 4 else ""))
        reads = (code_words(n) & 0xFFFFFFE0 == READ_FPSR).nonzero()[0]
        if len(reads):
            fpsr.append(f"{name} {len(reads)}, the first at +{n.text[0] + 4 * int(reads[0]):#x}")
    (folder / UNKNOWN).unlink(missing_ok=True)
    if unknown:
        (folder / UNKNOWN).write_text("".join(f"{at}\t{word}\t{what}\n" for at, word, what in unknown))
        print(f"      all with their places: {folder / UNKNOWN}")
    if fpsr:
        print("note: the program reads the floating-point status (FPSR) and gets 0: its exception and saturation flags "
              f"are not kept ({'; '.join(fpsr)})")
    if bad:
        raise ProjectError("the lift is incomplete:\n  " + "\n  ".join(bad))


def run(project, args):
    headers = checked_modules(project)
    mods = place([(h.name, load(h)) for h in headers])
    limit = lifter("layout").ADDRESS_LIMIT
    if mods[-1][1] + mods[-1][2].size > limit:
        raise ProjectError(f"the modules end above {limit:#x}")
    symbols = exports(mods)
    wanted = entries(project, mods, symbols)
    words = replaced(project, mods)
    extra = unknown_starts(mods, wanted, words)
    out, names = project.output("lifted"), [name for name, _, _ in mods]
    out.mkdir(parents=True, exist_ok=True)
    command = [sys.executable, str(TOOLKIT / "lifter" / "gen.py"), "--exefs", str(project.path("exefs")),
               "--out", str(out), "--modules", ",".join(names), "--jobs", str(workers(project))]
    if not project.cfg["lift"]["callee_saved_trust"]:
        command.append("--no-callee-saved-trust")
    if project.cfg["lift"]["by_convention"]:
        command.append("--by-convention")
    if extra or words:
        given = out / "entries.txt"
        given.write_text("".join([*(f"entry {name} {' '.join(hex(o) for o in offs)}\n" for name, offs in extra.items()),
                                  *(f"word {name} {o:#x} {old:#x} {new:#x}\n" for name, of in words.items()
                                    for o, (old, new) in sorted(of.items()))]))
        command += ["--patches", str(given)]
        for name, of in words.items():
            print(f"{name}: instructions replaced: " + ", ".join(f"+{o:#x} ({old:08x} by {new:08x})"
                                                                 for o, (old, new) in sorted(of.items())))
        for name, offs in extra.items():
            print(f"{name}: function starts given to the lifter: " +
                  ", ".join(f"+{o:#x} ({wanted[name][o]})" for o in offs))
    unfinished = out / build.UNFINISHED
    unfinished.write_text("nx2j lift was writing here\n")
    subprocess.run(command, check=True)
    check(project, mods, wanted, words)
    build.record_lift(project, {name: {"build_id": n.build_id, "nso": n.sha256} for name, _, n in mods})
    unfinished.unlink()
    project.write_generated()            # the module list is known now
    count = sum(m["function_count"] for _, m in build.lifted(project))
    print(f"{out}: {len(names)} modules, {count} functions")
