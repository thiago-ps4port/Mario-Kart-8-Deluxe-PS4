"""The shader pack: one read-only file of translated shaders, which the PS4 reads instead of running a translator.

Layout (little endian, runtime/gfx/gfx_shader.c): "FFSPACK1", u32 version, u32 use masks, u32 shaders, u32 0,
identity[32], host answers[16] (NUL padded); use masks by name {name[32], u32 textures, images, attributes, colour
outputs}; shaders by key {key[32], ...}; then the blobs.
  version 2  {u64 offset, u32 stored bytes, u32 SPIR-V bytes, u32 res.json start, u32 res.json bytes}: the SPIR-V with
             its res.json behind it, one LZ4 block when fewer bytes are stored than both have
  version 1  {u64 SPIR-V offset, u64 res.json offset, u32 SPIR-V bytes, u32 res.json bytes}: stored as they are

The cache it is made from (nx2j shaders misses, or a Linux run with the translator, fills it): <key>.spv,
<key>.res.json, <key>.host (the host answers it is for), use/<name>.use, code/<code hash>.bin and xlate.id, the identity
of its keys.
"""
import collections
import itertools
import json
import os
import re
import struct
from concurrent.futures import ThreadPoolExecutor

from . import ShaderError, recipes, spirv
from .fixes import Fixes
from .keys import HOST, NO_IDENTITY, read, use_name, write

MAGIC, HEAD, USE, ROW = b"FFSPACK1", 72, 48, 56


def cache_identity(cache):
    """The identity of a cache's keys; None: it has none, and nothing in it."""
    p = os.path.join(cache, "xlate.id")
    if os.path.exists(p):
        text = read(p, "r").strip()
        if not re.fullmatch("[0-9a-f]{64}", text):
            raise ShaderError(f"{p} is not 64 hex digits")
        return bytes.fromhex(text)
    if os.path.isdir(cache) and any(n.endswith(".spv") for n in os.listdir(cache)):
        raise ShaderError(f"{cache} has shaders but no xlate.id, the identity of the translator that made them")
    return None


def open_cache(cache, identity):
    """Makes a cache ready for shaders translated under an identity, and notes that in it."""
    if identity == NO_IDENTITY:
        raise ShaderError("no translator identity: build the translator first (nx2j shaders translator)")
    have = cache_identity(cache)
    if have and have != identity:
        raise ShaderError(f"{cache} was filled under identity {have.hex()[:16]}, this project's is now "
                          f"{identity.hex()[:16]}. Rename that folder; the records are then translated into a new one")
    for d in ("code", "use"):
        os.makedirs(os.path.join(cache, d), exist_ok=True)
    if not have:
        write(os.path.join(cache, "xlate.id"), (identity.hex() + "\n").encode())


def read_mask(path):
    """A .use file: (tex, img, attributes, colour outputs), None for a damaged or missing one"""
    try:
        m = tuple(int(x, 16) for x in read(path, "r").split())
    except (OSError, ValueError):
        return None
    return m if len(m) == 4 else None


def damage(spv, res):
    """What is wrong with a shader's two files, or None. A stopped translator or a full disk leaves half of one."""
    try:
        json.loads(res)
    except ValueError:
        return "with a damaged res.json"
    return None if spirv.valid(spv) else "that are not SPIR-V"


def cache_mask(cache, identity, code):
    return read_mask(os.path.join(cache, "use", use_name(identity, code).hex() + ".use"))


def collect(cache, host, fixes, uses, shaders, left):
    """Adds a cache's use masks {name: mask} and entries {key: (spv, res.json)}, those that are not there yet."""
    folder = os.path.join(cache, "use")
    names = lambda d, ending: sorted(n[:64] for n in (os.listdir(d) if os.path.isdir(d) else ())
                                     if n.endswith(ending) and len(n) == 68)

    def entry(k):
        """(what is wrong with it, or None, spv, res.json)"""
        spv, res, note = (os.path.join(cache, k + e) for e in (".spv", ".res.json", ".host"))
        if not os.path.exists(res):
            return "without a res.json", None, None
        if not os.path.exists(note):
            return "without a .host note", None, None
        if read(note, "r").strip() != host:
            return "for other hosts", None, None
        spv, res = read(spv), read(res)
        return damage(spv, res), spv, res
    # (WSL waits milliseconds for each file on a Windows drive, but for many at a time)
    with ThreadPoolExecutor(16) as pool:
        found = names(folder, ".use")
        for n, m in zip(found, pool.map(lambda n: read_mask(os.path.join(folder, n + ".use")), found)):
            if m:
                uses.setdefault(bytes.fromhex(n), m)
            else:
                left["use masks that cannot be read"] += 1
        found = [k for k in names(cache, ".spv") if bytes.fromhex(k) not in shaders]
        for k, (wrong, spv, res) in zip(found, pool.map(entry, found)):
            if wrong:
                left[wrong] += 1
            else:
                shaders[bytes.fromhex(k)] = fixes.apply(k, spv, res)


def build(identity, host, uses, shaders, order=(), compress=True):
    """The bytes of a pack. order: keys whose entries come first in the file, the rest by key."""
    place = {k: i for i, k in enumerate(dict.fromkeys(order))}
    head = MAGIC + struct.pack("<4I", 2 if compress else 1, len(uses), len(shaders), 0)
    head += identity + host.encode().ljust(16, b"\0")
    if len(head) != HEAD:
        raise ShaderError(f"the host answers \"{host}\" do not fit a pack")
    start = HEAD + USE * len(uses) + ROW * len(shaders)
    blobs, rows = bytearray(), {}
    keys = sorted(shaders, key=lambda k: (place.get(k, len(place)), k))
    if compress and shaders:
        try:
            from lz4.block import compress as lz4
        except ImportError:
            raise ShaderError("a compressed pack needs python-lz4 (--no-compress makes one without)") from None
        distinct = list(dict.fromkeys(shaders[k] for k in keys))
        with ThreadPoolExecutor(4) as pool:           # (python-lz4 lets the others run)
            pressed = lambda e: lz4(e[0] + e[1], mode="high_compression", compression=12, store_size=False)
            at = {}
            for (spv, res), b in zip(distinct, pool.map(pressed, distinct)):
                if len(b) >= len(spv) + len(res):
                    b = spv + res
                at[spv, res] = struct.pack("<QIIII", start + len(blobs), len(b), len(spv), len(spv), len(res))
                blobs += b
        rows = {k: at[shaders[k]] for k in keys}
    else:
        for k in keys:
            spv, res = shaders[k]
            a = start + len(blobs)
            blobs += spv + bytes(-len(spv) % 8)
            b = start + len(blobs)
            blobs += res + bytes(-len(res) % 8)
            rows[k] = struct.pack("<QQII", a, b, len(spv), len(res))
    table = [n + struct.pack("<4I", *m) for n, m in sorted(uses.items())] + [k + rows[k] for k in sorted(shaders)]
    return b"".join((head, *table, blobs))


def order_of(lists, shaders):
    return [k for p in lists for r in recipes.read(p) for k in recipes.shaders(r) if k in shaders]


def seeks(pack, lists):
    """(how many shaders of the recipe lists do not start where the one before them ends, how many there are)"""
    keys, end, n = dict.fromkeys(order_of(lists, pack.keys)), 0, 0
    for off, size in dict.fromkeys(struct.unpack_from("<QI", pack.data, pack.keys[k] + 32) for k in keys):
        n += not 0 <= off - end < 4096      # (as gfx_shader.c, warm_run)
        end = off + size
    return n, len(keys)


def reorder(path, first):
    """Moves the shaders of recipe lists to the front of a pack, in their order. A pack is older than the lists, whose
    recipes sessions record with it: the PS4 would look for every shader of its start somewhere else on the disk, 10 to
    20 ms each. True when the file was written anew."""
    p = Pack(path)
    if p.version == 1:                      # (not compressed: for a look at what is in it)
        return False
    at = {k: struct.unpack_from("<QI", p.data, o + 32) for k, o in p.keys.items()}
    there = sorted(set(at.values()))        # (equal shaders share an entry)
    order = list(dict.fromkeys([at[k] for k in order_of(first, at)] + there))
    if order == there:
        return False
    table, blobs, to = bytearray(p.data[:p.rows + ROW * len(p.keys)]), [], {}
    end = len(table)
    for off, stored in order:
        to[off, stored] = end
        blobs.append(memoryview(p.data)[off:off + stored])
        end += stored
    for k, o in p.keys.items():
        struct.pack_into("<Q", table, o + 32, to[at[k]])
    write(path, b"".join((table, *blobs)))
    return True


def add(path, caches, fixes_file=None):
    """Adds to a pack what these caches have and it lacks; its own shaders are not read, and stay where they are"""
    p, uses, shaders, left = Pack(path), {}, {}, collections.Counter()
    if p.version == 1:
        raise ShaderError(f"{path} is not compressed: make it from its cache")
    for cache in caches:
        if (x := cache_identity(cache)) and x != p.identity:
            raise ShaderError(f"{cache} was filled under identity {x.hex()[:16]}, {path} is of {p.identity.hex()[:16]}")
        collect(cache, p.host, Fixes(fixes_file), uses, shaders, left)
    new = Pack.of(build(p.identity, p.host, {n: m for n, m in uses.items() if n not in p.uses},
                        {k: s for k, s in shaders.items() if k not in p.keys}))
    names = sorted([(n, p, o) for n, o in zip(p.uses, itertools.count(HEAD, USE))] +
                   [(n, new, o) for n, o in zip(new.uses, itertools.count(HEAD, USE))], key=lambda x: x[0])
    keys = sorted([(k, p, o) for k, o in p.keys.items()] + [(k, new, o) for k, o in new.keys.items()], key=lambda x: x[0])
    table = bytearray(p.data[:HEAD])
    struct.pack_into("<2I", table, 12, len(names), len(keys))
    start = HEAD + USE * len(names) + ROW * len(keys)
    blobs = {p: p.rows + ROW * len(p.keys), new: new.rows + ROW * len(new.keys)}
    first = {p: start, new: start + len(p.data) - blobs[p]}
    table += b"".join(x.data[o:o + USE] for _, x, o in names)
    for k, x, o in keys:
        at, = struct.unpack_from("<Q", x.data, o + 32)
        table += k + struct.pack("<Q", at - blobs[x] + first[x]) + x.data[o + 40:o + ROW]
    write(path, bytes(table) + p.data[blobs[p]:] + new.data[blobs[new]:])
    print(f"{path}: {len(new.keys)} shaders and {len(new.uses)} use masks added to {len(p.keys)}" +
          "".join(f"; left out: {n} {what}" for what, n in left.items() if n))
    return len(new.keys)


def make(out, caches, identity, host=HOST, fixes_file=None, first=(), compress=True, partial=False):
    """Packs shader caches; the first one that has an entry gives it. With nothing in them the pack is empty but valid:
    it still tells the runtime the identity its keys and miss records must carry."""
    fixes, uses, shaders = Fixes(fixes_file), {}, {}
    left = dict.fromkeys(("for other hosts", "without a .host note", "without a res.json", "with a damaged res.json",
                          "that are not SPIR-V", "use masks that cannot be read"), 0)
    for cache in caches:
        x = cache_identity(cache)
        if x and x != identity:
            raise ShaderError(f"{cache} was filled under identity {x.hex()[:16]}, this project's is "
                              f"{identity.hex()[:16]}: translate its records into a new cache (nx2j shaders misses)")
        collect(cache, host, fixes, uses, shaders, left)
    lines, unmatched = fixes.report()
    if shaders:
        print(*lines, sep="\n", end="\n" if lines else "")
        if unmatched and not partial:
            raise ShaderError(f"{fixes_file}: no shader for: {'; '.join(unmatched)}. Either they are not recorded yet "
                              "(--partial packs without them) or the translator's output has changed and the fix "
                              "must follow")
    data = build(identity, host, uses, shaders, order_of(first, shaders), compress)
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    write(out, data)
    raw = sum(len(s) + len(r) for s, r in shaders.values())
    print(f"{out}: {len(shaders)} shaders for \"{host}\", {len(uses)} use masks, {len(data) / 1048576:.1f} MiB "
          f"({raw / 1048576:.1f} MiB of shaders), identity {identity.hex()[:16]}" +
          "".join(f"; left out: {n} {what}" for what, n in left.items() if n))
    if identity == NO_IDENTITY:
        print("no translator yet, so the pack has no identity; nx2j shaders misses gives the records made with it one")
    return len(shaders)


def lz4_block(src, raw):
    """Decodes an LZ4 block of `raw` bytes, also without python-lz4."""
    try:
        import lz4.block
        return lz4.block.decompress(src, uncompressed_size=raw)
    except ImportError:
        pass
    out, i, n = bytearray(), 0, len(src)

    def length(k, i):
        if k == 15:
            b = 255
            while b == 255:
                b = src[i]
                i += 1
                k += b
        return k, i
    while i < n:
        token = src[i]
        k, i = length(token >> 4, i + 1)
        out += src[i:i + k]
        i += k
        if i >= n:
            break
        d = src[i] | src[i + 1] << 8
        k, i = length(token & 15, i + 2)
        k += 4
        if not 0 < d <= len(out):
            raise ValueError("damaged LZ4 block")
        p = bytes(out[-d:]) if d <= k else bytes(out[-d:len(out) - d + k])
        out += (p * (k // len(p) + 1))[:k]
    if len(out) != raw:
        raise ValueError("damaged LZ4 block")
    return bytes(out)


class Pack:
    """A pack that was written."""

    def __init__(self, path):
        if not os.path.isfile(path):
            raise ShaderError(f"no shader pack at {path} (nx2j shaders pack)")
        self._read(path, read(path))

    @classmethod
    def of(cls, data):
        """The pack that build() returned"""
        self = cls.__new__(cls)
        self._read("a new pack", data)
        return self

    def _read(self, path, b):
        self.path, self.data = str(path), b
        if len(b) < HEAD or b[:8] != MAGIC or b[8:12] not in (b"\1\0\0\0", b"\2\0\0\0"):
            raise ShaderError(f"{path} is not a shader pack this version reads")
        self.version, nu, ns = struct.unpack_from("<3I", b, 8)
        self.identity, self.host = b[24:56], b[56:72].rstrip(b"\0").decode()
        self.rows = HEAD + USE * nu
        self.uses = {b[o:o + 32]: struct.unpack_from("<4I", b, o + 32) for o in range(HEAD, self.rows, USE)}
        self.keys = {b[o:o + 32]: o for o in range(self.rows, self.rows + ROW * ns, ROW)}

    def mask(self, code):
        return self.uses.get(use_name(self.identity, code))

    def entry(self, key):
        """(SPIR-V, res.json) of a shader"""
        b, o = self.data, self.keys[key] + 32
        if self.version == 1:
            so, ro, sn, rn = struct.unpack_from("<QQII", b, o)
            return b[so:so + sn], b[ro:ro + rn]
        at, stored, sn, ra, rn = struct.unpack_from("<QIIII", b, o)
        d = b[at:at + stored]
        d = lz4_block(d, ra + rn) if stored < ra + rn else d
        return d[:sn], d[ra:]

    def entries(self):
        for k in self.keys:
            yield (k, *self.entry(k))
