"""Which pipelines the shader code a game loads is for (pipelines.nxa, runtime/gfx/pipe_ahead.c).

A game reads the code of a material's shaders from its files when the material is loaded, seconds before the first draw
with it. The runtime sees which bytes of a file are read; this table says which shaders those are and which pipelines
they make up, and the runtime makes those in the background. An engine plug-in (engines/) knows where the shaders lie.
Where a game has all its shaders from the start, the plug-in says instead which pipelines the contents of each file are
drawn with (its models, its effects), and the runtime sees which files are read: version 2. What is drawn in only one of
the two modes, docked and handheld, stands under the path with ":docked" or ":handheld" behind it. What may take the
place of a pipeline a moment after it was drawn (the material with another option) stands under that pipeline's recipe.

The file (little endian): "FFAHEAD1", u32 version, groups, shaders, links, states, records, state size, 0; groups {u64
offset, u32 bytes, u32 first link} by offset; links u32 (padded to 8); shaders {pack key[32], code hash[32]} by code
hash; records {u32 vertex or compute shader, u32 fragment shader or ~0, u32 state or ~0, u32 class}; states. In version
2 the groups are files {u64 path_hash, u32 0, u32 first link} by hash, and the links are records; a recipe's hash is its
checksum, and goes on with the mode as a path's does.

Class, the order in which announced pipelines are made: 1 opaque, depth and compute (a draw waits for them), 2 effects
(a draw goes without them for a moment). What a drawn pipeline announces comes after all of these.
"""
import collections
import struct

from . import ShaderError, recipes
from .keys import BUFFER, TEX_2D, final_key, plain_answers, read, records, write
from .pack import Pack

NONE = 0xffffffff
SRC_ALPHA_KEEPS = (0, 7)                    # alpha blending ZERO, ONE_MINUS_SRC_ALPHA: something see-through


def codes_of(pack, programs, folders):
    """{pack key: code hash}. A key is a hash, so the keys of every code are worked out, under plain answers and under
    those of the miss records, and looked up."""
    out = {}

    def add(code, answers):
        mask = pack.mask(code)
        key = mask and final_key(pack.identity, pack.host, code, answers, mask)
        if key in pack.keys:
            out[key] = code
    for code, shared in sorted({(p.code, p.shared) for p in programs}):
        for texture in (TEX_2D, BUFFER):
            add(code, plain_answers(texture, shared))
    for rec in records(folders):
        add(rec.code, rec.answers)
    return out


def class_of(state, blends=False):
    """blends: everything that blends with one target is an effect, whatever it does with alpha"""
    if state is None:
        return 1
    on, alpha = recipes.u32(state, recipes.BLENDING), recipes.u32(state, recipes.BLENDING + 16, 2)
    with_depth = recipes.u32(state, recipes.NCOLOR) == 1 and recipes.u32(state, recipes.DEPTH)
    return 2 if with_depth and on and (blends or alpha == SRC_ALPHA_KEEPS) else 1


def path_hash(path, h=0xcbf29ce484222325):
    """FNV-1a of a file's path in the RomFS, as pipe_ahead.c has it"""
    for c in path.encode():
        h = (h ^ c) * 0x100000001b3 & recipes.MASK
    return h


def parts(row):
    return (*recipes.shaders(row), recipes.state(row))


def pipelines_of(*files):
    """What parts() says of every pipeline of these tables (.nxa) and recipe lists"""
    out = set()
    for path in files:
        b = read(path)
        if b[:8] != b"FFAHEAD1":
            out.update(map(parts, recipes.read(path)))
            continue
        _, groups, shaders, links, states, count, size, _ = struct.unpack_from("<8I", b, 8)
        at = 40 + 16 * groups + 4 * links
        at += -at % 8
        keys = [b[i:i + 32] for i in range(at, at + 64 * shaders, 64)]
        rows = at + 64 * shaders
        first = rows + 16 * count
        of = [b[i:i + size] for i in range(first, first + size * states, size)]
        for v, f, s, _ in struct.iter_unpack("<4I", b[rows:first]):
            out.add((keys[v], keys[f] if f != NONE else None, of[s] if s != NONE else None))
    return out


def store(out, version, groups, keys, codes, want):
    """Writes the table and returns its description. groups: [(offset, bytes, [links])] by offset; keys: the shaders in
    the order the links have; want: [(vertex or compute shader, fragment shader, state)]"""
    at = {k: i for i, k in enumerate(keys)}
    states = {s: i for i, s in enumerate(dict.fromkeys(s for _, _, s in want if s))}
    table, links = b"", []
    for offset, size, of in groups:
        table += struct.pack("<QII", offset, size, len(links))
        links += of
    body = table + struct.pack(f"<{len(links)}I", *links)
    body += bytes(-len(body) % 8) + b"".join(k + codes[k] for k in keys)
    classes = collections.Counter()
    for v, f, s in want:
        c = class_of(s, version == 2)
        classes[c] += 1
        body += struct.pack("<4I", at[v], at[f] if f else NONE, states[s] if s else NONE, c)
    body += b"".join(states)
    write(out, b"FFAHEAD1" + struct.pack("<8I", version, len(groups), len(keys), len(links), len(states), len(want),
                                         recipes.SIZE - recipes.STATE, 0) + body)
    kinds = ", ".join(f"class {c}: {n}" for c, n in sorted(classes.items()))
    return (f"{out}: {len(want)} pipelines ({kinds}) of {len(keys)} shaders in {len(groups)} groups, "
            f"{len(states)} states, {(len(body) + 40) / 1024:.0f} KiB")


def by_files(out, files, codes, known, pack_file, after=None):
    """files: {RomFS path[:mode]: recipes its contents are drawn with}; codes: {pack key: code hash}. Those of the known lists
    are left out, as the console makes them at its start. after: {:mode: {recipe: recipes that may take its place}}"""
    pack, boot = Pack(pack_file), pipelines_of(*known)
    want, groups, lost = {}, [], collections.Counter()

    def group(h, rows):
        links = []
        for pipe in map(parts, rows):
            if pipe in boot or any(k not in pack.keys for k in pipe[:2] if k):
                lost["known" if pipe in boot else "not in the pack"] += 1
            else:
                links.append(want.setdefault(pipe, len(want)))
        if links:
            groups.append((h, 0, links))
    for path, rows in files.items():
        group(path_hash(path), rows)
    named, (docked, handheld) = len(groups), (after or {":docked": {}, ":handheld": {}}).values()
    for r in {**docked, **handheld}:
        h, a, b = recipes.checksum(r), docked.get(r, {}), handheld.get(r, {})
        group(h, {x: None for x in a if x in b})
        group(path_hash(":docked", h), {x: None for x in a if x not in b})
        group(path_hash(":handheld", h), {x: None for x in b if x not in a})
    groups.sort()
    if len({h for h, *_ in groups}) != len(groups):
        raise ShaderError("two files or recipes have the same hash")
    keys = sorted({k for p in want for k in p[:2] if k}, key=lambda k: (codes[k], k))
    print(store(out, 2, groups, keys, codes, want) + f"; {named} groups are of files, the others of pipelines; left out, "
          "group by group: " +
          (", ".join(f"{n} {why}" for why, n in lost.items()) or "none"))


def build(out, programs, lists, known, pack_file, folders=(), stream=""):
    """programs: every shader the game's files hold (engines.Program). lists: recipe files; those of the known files are
    left out, as the console makes them at its start. stream: the end of the path of the file the runtime watches."""
    programs, pack = list(programs), Pack(pack_file)
    places = collections.defaultdict(set)
    for p in programs:
        for file, offset, size in p.places:
            if stream and ("/" + file).endswith(stream):
                places[p.code].add((offset, size))
    if not places:
        raise ShaderError(f"none of the shaders lie in the file the runtime watches (files.stream is '{stream}')")
    codes = codes_of(pack, programs, folders)
    want, lost, boot = {}, collections.Counter(), pipelines_of(*known)
    for pipe in (parts(r) for path in lists for r in recipes.read(path)):
        names = [k for k in pipe[:2] if k]
        if pipe in boot:
            lost["known"] += 1
        elif any(k not in codes for k in names):
            lost["not in the pack"] += 1
        elif any(codes[k] not in places for k in names):
            lost["not in the watched file"] += 1
        else:
            want[pipe] = None
    keys = sorted({k for p in want for k in p[:2] if k}, key=lambda k: (codes[k], k))
    at = {k: i for i, k in enumerate(keys)}
    groups = collections.defaultdict(list)
    for k in keys:
        for place in places[codes[k]]:
            groups[place].append(at[k])
    print(store(out, 1, [(*place, groups[place]) for place in sorted(groups)], keys, codes, want) +
          f"; {len(codes)} of {len(pack.keys)} pack shaders traced to the game's files; left out: " +
          (", ".join(f"{n} {why}" for why, n in lost.items()) or "none"))
