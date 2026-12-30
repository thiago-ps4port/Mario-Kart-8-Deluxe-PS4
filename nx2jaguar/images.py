"""nx2j images: the modules as they lie in memory before the first of their instructions runs, and the RomFS index.

An image is the NSO's segments with bss and every relocation applied, imports bound across the modules by name: a
module's own definition first, then a strong one of any module, then a weak one, in layout order. No code runs.
images.json holds what the images were made from and where things are in them.
"""
import collections
import hashlib
import json
import os
import struct

from . import build
from .exefs import (DT_INIT, DT_INIT_ARRAY, DT_INIT_ARRAYSZ, R_ABS64, R_GLOB_DAT, R_JUMP_SLOT, R_RELATIVE, SHN_ABS,
                    STB_WEAK, checked_modules, exports, init_start, load, place)
from .project import ProjectError
from .romfs import write_index

HELP = "make the module images and the RomFS index"
MASK = (1 << 64) - 1


def arguments(parser):
    pass


def relocate(name, base, n, symbols, allow):
    """Applies the module's relocations to its image. Returns (weak imports left 0, {type: count}, problems)."""
    image, zero, kinds, problems = n.image, set(), collections.Counter(), []
    for off, kind, sym, add in n.relocs:
        if off + 8 > len(image):
            problems.append(f"{name}: a relocation at +{off:#x} is outside the image ({len(image):#x} bytes)")
            continue
        if kind == R_RELATIVE:
            v = base + add
        elif kind in (R_ABS64, R_GLOB_DAT, R_JUMP_SLOT):
            s, info, shndx, value, _ = n.syms[sym]
            if shndx:
                v = value if shndx == SHN_ABS else base + value
            elif s in symbols:
                v = symbols[s]
            elif info >> 4 == STB_WEAK or s in allow:
                v = 0
                zero.add(s)
            else:
                problems.append(f"{name}: no module defines its import {s}")
                continue
            v += add
        else:
            problems.append(f"{name}: relocation type {kind} at +{off:#x} is not supported")
            continue
        struct.pack_into("<Q", image, off, v & MASK)
        kinds[kind] += 1
    return zero, kinds, list(dict.fromkeys(problems))


def facts(name, base, n, zero, kinds):
    """The module's entry in images.json. Numbers are hex strings; init and init_array are absolute addresses."""
    dyn = n.dyn
    return {"name": name, "base": hex(base), "size": hex(n.size), "build_id": n.build_id, "nso": n.sha256,
            "sha256": hashlib.sha256(n.image).hexdigest(), "text": [hex(v) for v in n.text],
            "rodata": [hex(v) for v in n.rodata], "data": [hex(v) for v in n.data], "bss": hex(n.bss_size),
            "init": hex(base + dyn[DT_INIT]) if dyn.get(DT_INIT) else None,
            "init_array": [hex(base + dyn[DT_INIT_ARRAY]), dyn.get(DT_INIT_ARRAYSZ, 0) // 8]
            if dyn.get(DT_INIT_ARRAY) else None,
            "relocations": {str(k): v for k, v in sorted(kinds.items())}, "unresolved": sorted(zero)}


def make(project):
    """Writes the images; every problem is found before the first file is touched."""
    placed = place([(h.name, load(h)) for h in checked_modules(project)])
    lifted = project.modules()
    made = build.lift_record(project) if lifted else None
    if lifted and [(m["name"], m["base"], m["size"]) for m in lifted] != [(m, b, n.size) for m, b, n in placed] or \
            made and {m: f["nso"] for m, f in made["modules"].items()} != {m: n.sha256 for m, _, n in placed}:
        raise ProjectError(f"{project.path('lifted')} is the lift of another program or build (run: nx2j lift)")
    symbols, allow = exports(placed), set(project.cfg["lift"]["allow_missing"])
    modules, problems = [], []
    for name, base, n in placed:
        zero, kinds, bad = relocate(name, base, n, symbols, allow)
        problems += bad
        modules.append(facts(name, base, n, zero, kinds))
    if problems:
        more = f"\n  and {len(problems) - 20} more" if len(problems) > 20 else ""
        raise ProjectError("the images cannot be made:\n  " + "\n  ".join(problems[:20]) + more +
                           "\nAn import the program can do without goes into [lift] allow_missing.")
    out = project.output("images")
    out.mkdir(parents=True, exist_ok=True)
    for (name, _, n), m in zip(placed, modules):
        _replace(out / name, n.image)
        weak = len(m["unresolved"])
        print(f"{out / name}: {n.size / 2**20:.1f} MiB, {sum(m['relocations'].values())} relocations" +
              (f", {weak} weak imports stay 0" if weak else ""))
    entry = {k: hex(symbols[s]) if s in symbols else None for k, s in
             (("nn_init_start", init_start(symbols)), ("nnMain", "nnMain"), ("nvn_loader", "nvnBootstrapLoader"))}
    _replace(out / "images.json", (json.dumps({"modules": modules, "entry": entry}, indent=1) + "\n").encode())


def _replace(path, data):
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_bytes(data)
    os.replace(tmp, path)


def run(project, args):
    make(project)
    root, out = project.path("romfs"), project.output("romfs_index")
    files, size = write_index(root, out)
    print(f"{out}: {files} files, {size / 2**20:.1f} MiB image" + ("" if root else " (no RomFS: an empty one)"))
