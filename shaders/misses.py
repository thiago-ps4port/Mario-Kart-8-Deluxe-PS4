"""Miss records (keys.py Record) into the shader cache: translated under the key the runtime will look for.

A record comes from a console run (<user folder>/shader-miss), from a Linux run that harvests, or from an engine
plug-in. It holds the code and the answers, so it does not matter which translator the run that wrote it knew of: a
record of another identity, or of none, is given this project's. Folders are never emptied by the runtime, so records
whose shader the cache has already are only counted.
"""
import collections
import json
import os
import subprocess
from concurrent.futures import ThreadPoolExecutor

from . import ShaderError, spirv
from .keys import C2_LAYOUT, NO_IDENTITY, read, record_files, records, use_name, with_layout, write
from .pack import Pack, cache_mask, damage, open_cache


def windows_path(p):
    """A path for a Windows program started from WSL: /mnt/c/x -> C:\\x."""
    p = os.path.abspath(p)
    if os.name == "nt":
        return p
    if not (p.startswith("/mnt/") and p[6:7] == "/"):
        raise ShaderError(f"a Windows program cannot open {p}: keep the project on a Windows drive (/mnt/c/...), or "
                          "build the translator with a .NET SDK installed in Linux")
    return p[5].upper() + ":\\" + p[7:].replace("/", "\\")


def mask_of(spv, res, stage):
    """The use mask a translation shows, as gfx_shader.c use_of has it."""
    slots = lambda k: sum(1 << i for i in set(json.loads(res).get(k, [])) if 0 <= i < 32)
    _, ins, outs = spirv.interface(spv)
    bits = lambda locations, n: sum(1 << i for i in locations if i < n)
    return (slots("tex_queried"), slots("img_queried"), bits(ins, 32) if stage == "vs" else 0,
            bits(outs, 8) if stage == "ps" else 0)


def in_cache(cache, key):
    """Whether the cache has a shader. One without the .host note, which is written last, may be half of one."""
    spv, res, host = (os.path.join(cache, key.hex() + e) for e in (".spv", ".res.json", ".host"))
    return os.path.exists(spv) and os.path.exists(res) and (os.path.exists(host) or not damage(read(spv), read(res)))


class Translator:
    """One translator process (shaders/xlate: a request per line, an answer per line)."""

    def __init__(self, exe):
        self.windows = str(exe).lower().endswith(".exe")
        self.p = subprocess.Popen([str(exe), "--serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True,
                                  encoding="utf-8", bufsize=1)

    def path(self, p):
        return windows_path(p) if self.windows else os.path.abspath(p)

    def __call__(self, job, code, out):
        """Writes <out>/<key>.spv and .res.json; None, or why not"""
        request = {"job": dict(job, code=self.path(code)), "out": self.path(out)}
        self.p.stdin.write(json.dumps(request, separators=(",", ":")) + "\n")
        self.p.stdin.flush()
        reply = self.p.stdout.readline().strip()
        if not reply:
            raise ShaderError(f"the translator has stopped (exit code {self.p.wait()})")
        return None if reply.startswith("ok ") else reply

    def close(self):
        self.p.stdin.close()
        self.p.wait(timeout=30)
        self.p.stdout.close()


def translate_one(rec, cache, identity, c2_layout, xlate, force=False):
    """(final key, None) of a record that was translated, or (None, why not)"""
    code = os.path.join(cache, "code", rec.code.hex() + ".bin")
    if not os.path.exists(code):
        if not os.path.exists(rec.code_file):
            return None, f"its code is missing ({rec.code_file})"
        write(code, read(rec.code_file))
    name = rec.name if rec.identity == identity else rec.provisional(identity).hex()
    why = xlate(with_layout(dict(rec.job, key=name), c2_layout), code, cache)
    if why:
        return None, why
    files = [os.path.join(cache, name + e) for e in (".spv", ".res.json")]
    mask = cache_mask(cache, identity, rec.code)
    seen = mask_of(*map(read, files), rec.stage)
    if mask is None:
        mask = seen
        use = os.path.join(cache, "use", use_name(identity, rec.code).hex() + ".use")
        write(use, ("%08x %08x %08x %08x\n" % mask).encode())
    elif any(a & ~b for a, b in zip(seen, mask)):
        print(f"{name}: with these answers the shader asks for more ({'%x %x %x %x' % seen}) than with the first ones "
              f"({'%x %x %x %x' % mask}), by which it is found")
    key = rec.key(identity, mask)
    if key.hex() != name:
        have = not force and in_cache(cache, key)
        for f in files:
            if have:
                os.remove(f)
            else:
                os.replace(f, os.path.join(cache, key.hex() + os.path.basename(f)[64:]))
    write(os.path.join(cache, key.hex() + ".host"), (rec.host + "\n").encode())
    return key, None


def translate(folders, cache, exe, identity, c2_layout=C2_LAYOUT, jobs=4, force=False):
    """Translates the records below some folders into a cache. Returns how many could not be."""
    open_cache(cache, identity)
    lists = [[] for _ in range(max(1, jobs))]   # each its own translator; the records of one code go to one of them
    have, foreign, finals, files = 0, collections.Counter(), set(), record_files(folders)
    whole = list(records(folders))
    for rec in whole:
        if rec.identity != identity:
            foreign[rec.identity] += 1
        key = rec.key(identity, cache_mask(cache, identity, rec.code))
        if key and not force and in_cache(cache, key):
            host = os.path.join(cache, key.hex() + ".host")
            if not os.path.exists(host):
                write(host, (rec.host + "\n").encode())
            finals.add(key)
            have += 1
        else:
            lists[rec.code[0] % len(lists)].append(rec)

    def work(rows):
        if not rows:
            return []
        xlate = Translator(exe)
        try:
            return [(rec, *translate_one(rec, cache, identity, c2_layout, xlate, force)) for rec in rows]
        finally:
            xlate.close()
    done, bad = 0, len(files) - len(whole)
    with ThreadPoolExecutor(len(lists)) as pool:
        for rows in pool.map(work, lists):
            for rec, key, why in rows:
                if why:
                    print(f"{rec.path}: {why}")
                    bad += 1
                else:
                    finals.add(key)
                    done += 1
    for x, n in foreign.most_common():
        by = "without an identity" if x == NO_IDENTITY else f"under identity {x.hex()[:16]}"
        print(f"{n} records were written {by} and have been given this project's")
    print(f"{cache}: {done} translated, {bad} failed, {have} already there; {len(finals)} distinct shaders. "
          "nx2j shaders pack puts them into the pack")
    return bad


def check(folders, pack_file, show=20):
    """Counts which records a pack answers: it must have the code's use mask and the shader under the key that follows.
    Returns how many it does not."""
    pack, n, finals, lost = Pack(pack_file), collections.Counter(), set(), []
    for rec in records(folders):
        n["foreign"] += rec.identity != pack.identity
        if rec.host != pack.host:
            n["other"] += 1
            continue
        key = rec.key(pack.identity, pack.mask(rec.code))
        if key in pack.keys:
            n["covered"] += 1
            finals.add(key)
        else:
            n["unknown" if key is None else "missing"] += 1
            lost.append(f"{rec.name} ({rec.stage}, use mask {'unknown' if key is None else 'known'})")
    print(f"{pack_file}: {len(pack.keys)} shaders; of the records in {', '.join(map(str, folders))}: {n['covered']} "
          f"covered ({len(finals)} distinct shaders), {n['missing']} not packed under a known use mask, {n['unknown']} "
          f"with an unknown use mask, {n['other']} for another host" +
          (f"; {n['foreign']} of another identity, looked up under the pack's" if n["foreign"] else ""))
    for name in lost[:show]:
        print("  missing", name)
    if len(lost) > show:
        print(f"  and {len(lost) - show} more")
    return len(lost)
