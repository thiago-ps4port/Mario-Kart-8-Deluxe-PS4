"""Pipeline recipes (.nxj): what a Vulkan pipeline was made of, as runtime/gfx/vk_backend.c PipelineRecipe has it.

A recipe is 1136 bytes: magic "NXJ1", size, compute, has_fs, the pack key of the vertex (or compute) shader, the pack
key of the fragment shader, the state. A .history file, as the console writes one, has a checksum behind each recipe.
The state is GKey from its colour formats on; the places of its fields:
"""
import struct

from . import ShaderError

SIZE, MAGIC, STATE = 1136, 0x314A584E, 80
LIMIT = 4096                                # LIST_ROWS: the runtime reads no list with more
# In the state: colour formats 0..32, depth and stencil format, then ten u32 (COUNTS), the vertex input, the blending
DEPTH, COUNTS, ATTRIBUTES, BINDINGS, BLENDING, STATE_END = 32, 40, 80, 592, 796, 1052
NCOLOR, SAMPLES, TOPOLOGY, NATTR, NBIND, POLYGON, CLAMP, A2C, LAYERED, BATCHED = range(COUNTS, COUNTS + 40, 4)
GUESS = 48                                  # a byte only graphics recipes use: 1 marks a compute pipeline no session
                                            # has asked for (the boot makes it last, and does not wait for it)
NO_D24 = {125: 126, 129: 130}               # VkFormat: the PS4's driver has no depth of 24 bits and takes these for them
MASK = (1 << 64) - 1


def u32(row, at, n=1):
    v = struct.unpack_from(f"<{n}I", row, at)
    return v if n > 1 else v[0]


def graphics(vertex, fragment, state):
    return struct.pack("<4I", MAGIC, SIZE, 0, fragment is not None) + vertex + (fragment or bytes(32)) + state


def graphics_state(colours, depth, attributes, bindings, blends, clamp=0, topology=2, samples=1):
    """A state. colours and depth: VkFormat, 0 for none; attributes: (location, binding, VkFormat, offset) by location;
    bindings: (number, stride, 1 for a step per instance) by number; blends: per colour target {1: blending is on, source,
    destination, operation, the same of alpha, write mask}, as Vulkan has them."""
    s = bytearray(SIZE - STATE)
    struct.pack_into(f"<{len(colours)}I", s, 0, *colours)
    struct.pack_into("<I", s, DEPTH, depth)
    struct.pack_into("<10I", s, COUNTS, len(colours), samples, topology, len(attributes), len(bindings), 0, clamp, 0, 0, 0)
    for at, rows in ((ATTRIBUTES, attributes), (BINDINGS, bindings), (BLENDING, blends[:len(colours)])):
        words = [w for row in rows for w in row]
        struct.pack_into(f"<{len(words)}I", s, at, *words)
    return bytes(s)


def compute(shader, guess=False):
    return struct.pack("<4I", MAGIC, SIZE, 1, 0) + shader + bytes([guess]) + bytes(SIZE - GUESS - 1)


def is_compute(row):
    return bool(u32(row, 8))


def shaders(row):
    """(vertex or compute shader, fragment shader or None)"""
    return row[16:48], row[48:80] if u32(row, 12) and not is_compute(row) else None


def state(row):
    return None if is_compute(row) else row[STATE:]


def checksum(row):
    """vk_backend.c hash64 of a recipe."""
    h = 0x9E3779B97F4A7C15 ^ len(row)
    for w in struct.unpack(f"<{len(row) // 8}Q", row):
        h = ((h ^ w) * 0xff51afd7ed558ccd) & MASK
        h ^= h >> 32
    return h ^ h >> 29


def for_the_ps4(row):
    """The recipe with the depth format that the console has: a PC's has 24 bits, and the console would never find it."""
    formats = u32(row, STATE + DEPTH, 2)    # of depth and of stencil
    if is_compute(row) or not NO_D24.keys() & set(formats):
        return row
    return row[:STATE + DEPTH] + struct.pack("<2I", *(NO_D24.get(f, f) for f in formats)) + row[STATE + DEPTH + 8:]


def read(path):
    """The recipes of a list or a history, as the PS4 makes them. A history ends at its first torn row, as for the
    runtime."""
    path = str(path)
    with open(path, "rb") as f:
        d = f.read()
    history = path.endswith(".history")
    step, out = SIZE + 8 * history, []
    for o in range(0, len(d), step):
        row = d[o:o + SIZE]
        if history and (len(d) - o < step or struct.unpack_from("<Q", d, o + SIZE)[0] != checksum(row)):
            print(f"{path}: {len(d) - o} bytes after recipe {len(out)} are damaged and left out")
            break
        if len(row) != SIZE or u32(row, 0, 2) != (MAGIC, SIZE) or u32(row, 8) > 1 or u32(row, 12) > 1:
            raise ShaderError(f"{path}: no recipe at byte {o}")
        out.append(for_the_ps4(row))
    return out
