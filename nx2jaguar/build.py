"""Compiling and linking with reuse by content.

Beside every output lies <output>.key: a hash of the command, the compiler and the content of every file that went in
(for a compile, the source and each header clang names in its dependency file). An output is kept only while that hash
still holds; the time of a file never counts, so another project's, version's or branch's objects are never taken.
"""
import functools
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

from .project import ProjectError

LLVM = "21"


@functools.lru_cache(None)
def tool(name):
    """The path of an LLVM tool: <name>-21, else <name>."""
    found = shutil.which(f"{name}-{LLVM}") or shutil.which(name)
    if not found:
        raise ProjectError(f"{name}-{LLVM} is missing (Ubuntu: apt install clang-{LLVM} lld-{LLVM} llvm-{LLVM})")
    return found


@functools.lru_cache(None)
def _version(program):
    return subprocess.run([program, "--version"], capture_output=True, text=True, check=True).stdout


_hashes = {}


def digest(path):
    """SHA-256 of a file, read once per run while it stays the same; "" when it is gone."""
    try:
        st = os.stat(path)
        key = str(path), st.st_size, st.st_mtime_ns
        if key not in _hashes:
            with open(path, "rb") as f:
                _hashes[key] = hashlib.file_digest(f, "sha256").hexdigest()
        return _hashes[key]
    except OSError:
        return ""


def _key(command, files):
    return hashlib.sha256(json.dumps([_version(command[0]), command, [[f, digest(f)] for f in files]]).encode()
                          ).hexdigest()


def _recorded(out):
    try:
        return json.loads(out.with_name(out.name + ".key").read_text())
    except (OSError, ValueError):
        return None


def _fresh(out, command):
    r = _recorded(out)
    return bool(r) and out.is_file() and out.stat().st_size == r["size"] and _key(command, r["files"]) == r["key"]


def _compiled(source, out, command):
    """(The source is not in the command, and another one may have the same object: native_game.o, native_engine.o.)"""
    return _fresh(out, command) and str(source) in _recorded(out)["files"]


def _linked(out, command, files):
    return _fresh(out, command) and _recorded(out)["files"] == files


def _record(out, command, files):
    files = [str(f) for f in files]
    out.with_name(out.name + ".key").write_text(
        json.dumps({"key": _key(command, files), "size": out.stat().st_size, "files": files}))


def _dependencies(text):
    """The files of a make dependency rule ("x: a.c b.h \\"), whose spaces are escaped."""
    words = re.findall(r"(?:\\.|\$\$|[^\s\\])+", text.replace("\\\n", " ").split(":", 1)[1])
    return [re.sub(r"\\(.)", r"\1", w).replace("$$", "$") for w in words]


def _compile(source, out, command, quiet):
    """Returns (compiled, warnings); raises CalledProcessError with the compiler's words."""
    if _compiled(source, out, command):
        return False, ""
    out.parent.mkdir(parents=True, exist_ok=True)
    out.with_name(out.name + ".key").unlink(missing_ok=True)      # nothing vouches for the object until it is written
    tmp, dep = out.with_name(out.name + ".tmp"), out.with_name(out.name + ".d")
    try:
        r = subprocess.run([*command, "-MD", "-MF", str(dep), "-MT", "x", "-c", str(source), "-o", str(tmp)],
                           stderr=subprocess.PIPE, text=True, errors="replace")
        if r.returncode:
            raise subprocess.CalledProcessError(r.returncode, command, stderr=r.stderr)
        files = _dependencies(dep.read_text())
        os.replace(tmp, out)
        _record(out, command, files)
    finally:
        tmp.unlink(missing_ok=True)
        dep.unlink(missing_ok=True)
    return True, "" if quiet else r.stderr


def compile_all(what, jobs, workers, quiet=False):
    """Compiles [(source, object, command)] on `workers` threads, biggest source first; the command is the compiler
    and its flags. Prints progress and the warnings (quiet: only errors). Stops at the first unit that fails."""
    for src, _, _ in jobs:
        if not Path(src).is_file():
            raise ProjectError(f"{src} is missing")
    jobs = sorted(jobs, key=lambda j: -Path(j[0]).stat().st_size)
    start = shown = time.monotonic()
    compiled = done = 0
    with ThreadPoolExecutor(max(1, workers)) as pool:
        running = {pool.submit(_compile, Path(s), Path(o), [str(c) for c in cmd], quiet): s for s, o, cmd in jobs}
        try:
            for f in as_completed(running):
                new, warnings = f.result()
                done, compiled = done + 1, compiled + new
                if warnings:
                    print(warnings, end="", file=sys.stderr)
                if time.monotonic() - shown > 15:
                    shown = time.monotonic()
                    print(f"  {what}: {done} of {len(jobs)}, {shown - start:.0f} s", flush=True)
        except subprocess.CalledProcessError as e:
            pool.shutdown(wait=True, cancel_futures=True)
            errors = "\n".join(e.stderr.splitlines()[:40])
            raise ProjectError(f"{running[f]} does not compile:\n{errors}") from None
        except BaseException:
            pool.shutdown(wait=True, cancel_futures=True)
            raise
    print(f"{what}: {len(jobs)} units, {compiled} compiled, {len(jobs) - compiled} unchanged, "
          f"{time.monotonic() - start:.1f} s", flush=True)


def link(out, before, objects, after=(), inputs=()):
    """Links objects into out with the command `before` @objects `after`, unless nothing changed. inputs: the other
    files the command names (libraries, an order file)."""
    out = Path(out)
    objects = [str(o) for o in objects]
    files = [*objects, *map(str, inputs)]
    whole = [str(c) for c in [*before, *after]]
    with ThreadPoolExecutor(8) as pool:       # hundreds of MiB of objects: hash them side by side
        list(pool.map(digest, files))
    if _linked(out, whole, files):
        print(f"{out}: unchanged")
        return
    out.parent.mkdir(parents=True, exist_ok=True)
    out.with_name(out.name + ".key").unlink(missing_ok=True)
    tmp, rsp = out.with_name(out.name + ".tmp"), out.with_name(out.name + ".rsp")
    rsp.write_text("".join(f'"{o}"\n' for o in objects))
    start = time.monotonic()
    try:
        r = subprocess.run([str(c) for c in before] + [f"@{rsp}"] + [str(c) for c in after] + ["-o", str(tmp)],
                           stderr=subprocess.PIPE, text=True, errors="replace")
        if r.returncode:
            raise ProjectError(f"{out.name} does not link:\n" + "\n".join(r.stderr.splitlines()[:40]))
        if r.stderr:
            print(r.stderr, end="", file=sys.stderr)
        os.replace(tmp, out)
    finally:
        tmp.unlink(missing_ok=True)
        rsp.unlink(missing_ok=True)
    _record(out, whole, files)
    print(f"{out}: {out.stat().st_size / 2**20:.1f} MiB, linked in {time.monotonic() - start:.1f} s")


def up_to_date(jobs, out, before, inputs=()):
    """Whether compile_all(jobs) and link(out, before, their objects) would find nothing to do."""
    with ThreadPoolExecutor(8) as pool:
        return all(pool.map(lambda j: _compiled(j[0], Path(j[1]), [str(c) for c in j[2]]), jobs)) and \
            _linked(Path(out), [str(c) for c in before], [*(str(o) for _, o, _ in jobs), *map(str, inputs)])


UNFINISHED = "unfinished"      # in lifted/ while nx2j lift writes there
LIFT = "lift.json"             # in lifted/: which lift this is


def manifests(project):
    """[(module, manifest)] of the lift, in layout order."""
    folder = project.path("lifted")
    mods = project.modules()
    if not mods:
        raise ProjectError(f"nothing is lifted in {folder} (run: nx2j lift)")
    out = []
    for m in mods:
        f = folder / m["name"] / "manifest.json"
        if not f.is_file():
            raise ProjectError(f"{f} is missing (run: nx2j lift)")
        out.append((m["name"], json.loads(f.read_text())))
    return out


def record_lift(project, modules):
    """Writes lift.json: the modules the lift was made from, {name: {"build_id", "nso": SHA-256 of the file}}, and an
    ID of them and of every lifted file. The library and the images name what they belong to by these."""
    folder = project.path("lifted")
    files = sorted(folder.glob("*.h")) + [f for _, f, _ in _units(project, manifests(project))]
    with ThreadPoolExecutor(8) as pool:
        sums = list(pool.map(digest, files))
    what = [modules, [[f.relative_to(folder).as_posix(), s] for f, s in zip(files, sums)]]
    text = json.dumps({"id": hashlib.sha256(json.dumps(what).encode()).hexdigest(), "modules": modules}, indent=1)
    (folder / LIFT).write_text(text + "\n")


def lift_record(project):
    """lift.json, or None: a finished tree that [paths] names may have none."""
    f = project.path("lifted") / LIFT
    if f.is_file():
        return json.loads(f.read_text())
    if not project.replaced("lifted"):
        raise ProjectError(f"{f} is missing: which program was lifted is not known (run: nx2j lift)")
    return None


def lifted(project):
    """The lift this project builds from, as manifests(): finished, and of the build that game.toml names."""
    folder, found = project.path("lifted"), manifests(project)
    if (folder / UNFINISHED).exists():
        raise ProjectError(f"the last lift in {folder} did not finish (run: nx2j lift)")
    made = lift_record(project)
    if made and {n: m["build_id"] for n, m in made["modules"].items()} != project.build_ids():
        raise ProjectError(f"{folder} is the lift of another build than [modules] in game.toml names (run: nx2j lift)")
    return found


def images(project):
    """{module: its facts} of images.json, after checking that the images were made from what was lifted. {} without
    the file: a finished tree that [paths] names may have none."""
    folder, made = project.path("images"), lift_record(project)
    f = folder / "images.json"
    if not f.is_file():
        if not project.replaced("images"):
            raise ProjectError(f"no images in {folder} (run: nx2j images)")
        return {}
    facts = {m["name"]: m for m in json.loads(f.read_text())["modules"]}
    files = {n: m.get("nso") for n, m in facts.items()}
    told = made and (all(files.values()) or not project.replaced("images"))
    if {n: m["build_id"] for n, m in facts.items()} != project.build_ids() or \
            told and files != {n: m["nso"] for n, m in made["modules"].items()}:
        raise ProjectError(f"{folder} has the images of another program or build than the lift (run: nx2j images)")
    return facts


def _units(project, found):
    folder = project.path("lifted")
    return [(name, folder / name / f, f == man["table"]) for name, man in found for f in [*man["chunks"], man["table"]]]


def units(project):
    """[(module, source, is the function table)] of every lifted C file, from the manifests: files an older lift left
    behind are not among them."""
    return _units(project, lifted(project))
