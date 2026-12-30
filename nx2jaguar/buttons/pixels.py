"""Pictures as the Switch's GPU keeps them: the block formats (written plainly, for drawings: few colours, hard edges),
and the block-linear order of their bytes (runtime/gfx/nvn_tex.c has the same the other way round).

A picture is an array of rows of RGBA bytes. What a format cannot hold is an error, never a guess.
"""
import re

import numpy as np

# format: (bytes of a block, its width, its height)
FORMATS = {"R8": (1, 1, 1), "RG8": (2, 1, 1), "RGBA8": (4, 1, 1), "BGRA8": (4, 1, 1), "BC1": (8, 4, 4), "BC3": (16, 4, 4),
           "BC4": (8, 4, 4), "BC5": (16, 4, 4), "BC7": (16, 4, 4), "ASTC4x4": (16, 4, 4), "ASTC5x4": (16, 5, 4)}


def block(fmt):
    if fmt not in FORMATS:
        raise ValueError(f"textures of the format {fmt} cannot be written yet (nx2jaguar/buttons/pixels.py)")
    return FORMATS[fmt]


# ---------------------------------------------------------------- the order of the bytes
def places(w, h, size, high):
    """Where each block of a level lies in it: w x h blocks of `size` bytes, in GOBs of 64 x 8 bytes that stand `high`
    on top of each other"""
    x, y = np.arange(w)[None, :] * size, np.arange(h)[:, None]
    gobs = -(-w * size // 64)
    at = y // (8 * high) * (gobs * 512 * high) + x // 64 * 512 * high + y % (8 * high) // 8 * 512
    return at + x % 64 // 32 * 256 + y % 8 // 2 * 64 + x % 32 // 16 * 32 + y % 2 * 16 + x % 16


def level(fmt, width, height, high, mip):
    """(blocks across, blocks down, where each lies) of a mip level of a texture whose first level has GOBs `high`"""
    size, bw, bh = block(fmt)
    w, h = -(-max(1, width >> mip) // bw), -(-max(1, height >> mip) // bh)
    while high > 1 and h <= high // 2 * 8:
        high //= 2
    return w, h, places(w, h, size, high)


# ---------------------------------------------------------------- the formats
def cut(im, bw, bh):
    """The picture as blocks of bw x bh pixels, row by row: (blocks, pixels, 4); the edge goes on past the end"""
    h, w = im.shape[:2]
    im = np.pad(im, ((0, -h % bh), (0, -w % bw), (0, 0)), "edge")
    return im.reshape(im.shape[0] // bh, bh, im.shape[1] // bw, bw, 4).swapaxes(1, 2).reshape(-1, bw * bh, 4)


def packed(fields):
    """Bits to 128-bit blocks: [(first bit, bits, values)] -> (blocks, 16) bytes"""
    words = np.zeros((len(fields[0][2]), 2), np.uint64)
    for at, bits, v in fields:
        v = np.asarray(v).astype(np.uint64)
        if at < 64:
            words[:, 0] |= v << np.uint64(at)
        if at + bits > 64:
            words[:, 1] |= v << np.uint64(at - 64) if at >= 64 else v >> np.uint64(64 - at)
    return words.astype("<u8").view(np.uint8).reshape(-1, 16)


def one_channel(v):
    """BC4: (blocks, 16) values -> (blocks, 8) bytes, the better of its two modes (8 steps, or 6 and exact 0 and 255)"""
    v = v.astype(np.float32)
    between = (v > 0) & (v < 255)
    low = np.where(between, v, 255).min(1)
    modes = ((v.max(1), v.min(1), 6), (np.where(between.any(1), low, 0), np.where(between, v, 0).max(1), 4))
    best = None
    for a, b, steps in modes:                               # (a > b: 8 steps; the other way round 6)
        table = np.stack([a, b, *(((steps + 1 - i) * a + i * b) / (steps + 1) for i in range(1, steps + 1)),
                          *([a * 0, a * 0 + 255] if steps == 4 else [])], 1)
        if steps == 6:                                      # equal ends mean the other mode: only the first two count
            table[a == b] = a[a == b, None]
        off = np.abs(v[:, :, None] - table[:, None, :])
        index, wrong = off.argmin(2), (off.min(2) ** 2).sum(1)
        out = np.zeros((len(v), 8), np.uint8)
        out[:, 0], out[:, 1] = a, b
        bits = sum(index[:, i].astype(np.uint64) << np.uint64(3 * i) for i in range(16))
        out[:, 2:] = bits.astype("<u8").view(np.uint8).reshape(-1, 8)[:, :6]
        if best is None:
            best, least = out, wrong
        else:
            best[wrong < least] = out[wrong < least]
    return best


def ends(px, weight):
    """The two colours furthest apart along the line that fits each block best; the pixels count by their weight"""
    w = weight[:, :, None] + 1e-3
    mid = (px * w).sum(1) / w.sum(1)
    d = px - mid[:, None]
    spread = np.einsum("bpi,bpj,bp->bij", d, d, w[:, :, 0])
    axis = spread[np.arange(len(px)), :, spread.diagonal(axis1=1, axis2=2).argmax(1)] + 1e-6
    for _ in range(12):
        axis = np.einsum("bij,bj->bi", spread, axis)
        axis /= np.linalg.norm(axis, axis=1, keepdims=True) + 1e-9
    along = np.where(weight > 0, np.einsum("bpi,bi->bp", d, axis), 0)
    return [np.clip(mid + axis * t[:, None], 0, 255) for t in (along.min(1), along.max(1))]


def nearest(px, table):
    return ((px[:, :, None] - table[:, None]) ** 2).sum(3).argmin(2)


def mixed(a, b, weights, whole):
    """The colours between a and b: weights of b out of `whole`"""
    k = np.asarray(weights, np.float32)[None, :, None]
    return (a[:, None] * (whole - k) + b[:, None] * k) / whole


def colours(px, alpha, holes):
    """BC1: (blocks, 8) bytes. holes: pixels below half opacity are left open (else BC3 keeps the opacity)"""
    a, b = ends(px, alpha)
    pack = lambda c: (np.rint(c[:, 0] * 31 / 255).astype(int) << 11 | np.rint(c[:, 1] * 63 / 255).astype(int) << 5 |
                      np.rint(c[:, 2] * 31 / 255).astype(int))
    wide = lambda v: np.stack([(v >> 11) * 33 // 4, (v >> 5 & 63) * 65 // 16, (v & 31) * 33 // 4], 1).astype(np.float32)
    a, b = pack(a), pack(b)
    hi, lo = np.maximum(a, b), np.minimum(a, b)
    index = nearest(px, mixed(wide(hi), wide(lo), (0, 3, 1, 2), 3)) * (hi != lo)[:, None]
    gaps = (alpha < 128) & holes
    three = gaps.any(1)                                     # the first end not above the other: three colours and a hole
    index[three] = np.where(gaps, 3, nearest(px, mixed(wide(lo), wide(hi), (0, 2, 1), 2)))[three]
    out = np.zeros(len(px), [("a", "<u2"), ("b", "<u2"), ("i", "<u4")])
    out["a"], out["b"] = np.where(three, lo, hi), np.where(three, hi, lo)
    out["i"] = sum(index[:, i].astype(np.uint32) << np.uint32(2 * i) for i in range(16))
    return out.view(np.uint8).reshape(-1, 8)


def bc7(px):
    """Mode 6: one pair of ends, 7 bits a channel and one more for all four, and 16 steps"""
    found = []
    for c in ends(px, np.maximum(px[:, :, 3], 1)):
        tries = [np.clip(np.rint((c - p) / 2), 0, 127).astype(int) for p in (0, 1)]
        p = (((c - tries[1] * 2 - 1) ** 2).sum(1) < ((c - tries[0] * 2) ** 2).sum(1)) | (c[:, 3] > 254.5)
        p = p.astype(int)                                   # (what is opaque stays it)
        found.append(np.where(p[:, None], tries[1], tries[0]) * 2 + p[:, None])
    a, b = found
    steps = (0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64)
    index = nearest(px, mixed(a.astype(np.float32), b.astype(np.float32), steps, 64))
    turn = index[:, 0] > 7                                  # the first pixel's step has only three bits
    index[turn] = 15 - index[turn]
    a[turn], b[turn] = b[turn], a[turn].copy()
    fields = [(0, 7, np.full(len(px), 64)), (63, 1, a[:, 0] & 1), (64, 1, b[:, 0] & 1), (65, 3, index[:, 0])]
    fields += [(7 + 14 * c + 7 * e, 7, v[:, c] >> 1) for c in range(4) for e, v in enumerate((a, b))]
    return packed(fields + [(64 + 4 * i, 4, index[:, i]) for i in range(1, 16)])


def astc(px, across):
    """One pair of ends of 8 bits a channel and a weight for every pixel: 8 steps, or 4 in a block with opacity"""
    clear = (px[:, :, 3] < 255).any(1)
    out = np.zeros((len(px), 16), np.uint8)
    for which, channels, kind, steps, bits, mode in ((~clear, 3, 8, (0, 9, 18, 27, 37, 46, 55, 64), 3, 0x53),
                                                     (clear, 4, 12, (0, 21, 43, 64), 2, 0x42)):
        p = px[which]
        if not len(p):
            continue
        a, b = (np.rint(c).astype(int) for c in ends(p, np.maximum(p[:, :, 3], 1)))
        turn = a[:, :3].sum(1) > b[:, :3].sum(1)            # the brighter end is the second; the other way has a meaning
        a[turn], b[turn] = b[turn], a[turn].copy()
        index = nearest(p, mixed(a.astype(np.float32), b.astype(np.float32), steps, 64))
        fields = [(0, 11, np.full(len(p), mode | (across - 4) << 7)), (13, 4, np.full(len(p), kind))]
        fields += [(17 + 16 * c + 8 * e, 8, v[:, c]) for c in range(channels) for e, v in enumerate((a, b))]
        fields += [(127 - bits * i - k, 1, index[:, i] >> k & 1) for i in range(p.shape[1]) for k in range(bits)]
        out[which] = packed(fields)                         # (the weights stand at the other end, mirrored)
    return out


def encode(im, fmt):
    """The blocks of a picture, (blocks, bytes), row by row"""
    size, bw, bh = block(fmt)
    px = cut(np.asarray(im, np.uint8), bw, bh)
    if size < 8:
        return px[:, 0, {"R8": [0], "RG8": [0, 1], "RGBA8": [0, 1, 2, 3], "BGRA8": [2, 1, 0, 3]}[fmt]]
    if fmt in ("BC4", "BC5"):
        return np.concatenate([one_channel(px[:, :, c]) for c in range(size // 8)], 1)
    f = px.astype(np.float32)
    if fmt in ("BC1", "BC3"):
        rgb = colours(f[:, :, :3], f[:, :, 3], fmt == "BC1")
        return rgb if fmt == "BC1" else np.concatenate([one_channel(px[:, :, 3]), rgb], 1)
    return bc7(f) if fmt == "BC7" else astc(f, int(re.match(r"ASTC(\d+)", fmt)[1]))


def decode(blocks, shape, fmt):
    """The picture of blocks (blocks, bytes) that are `shape` = (down, across); of the formats that fonts come in"""
    down, across = shape
    _, bw, bh = block(fmt)
    out = np.full((down * across, bw * bh, 4), 255, np.uint8)
    if fmt in ("R8", "RG8", "RGBA8", "BGRA8"):
        out[:, 0, {"R8": [0], "RG8": [0, 1], "RGBA8": [0, 1, 2, 3], "BGRA8": [2, 1, 0, 3]}[fmt]] = blocks
    elif fmt in ("BC4", "BC5"):
        for c in range(blocks.shape[1] // 8):
            part = blocks[:, 8 * c:8 * c + 8].astype(np.uint64)
            a, b = part[:, 0].astype(int), part[:, 1].astype(int)
            bits = sum(part[:, 2 + i] << np.uint64(8 * i) for i in range(6))
            table = np.where((a > b)[:, None], np.stack([a, b, *(((7 - i) * a + i * b) // 7 for i in range(1, 7))], 1),
                             np.stack([a, b, *(((5 - i) * a + i * b) // 5 for i in range(1, 5)), a * 0, a * 0 + 255], 1))
            index = np.stack([bits >> np.uint64(3 * i) & np.uint64(7) for i in range(16)], 1).astype(int)
            out[:, :, c] = np.take_along_axis(table, index, 1)
    else:
        raise ValueError(f"fonts of the format {fmt} cannot be read yet (nx2jaguar/buttons/pixels.py)")
    return out.reshape(down, across, bh, bw, 4).swapaxes(1, 2).reshape(down * bh, across * bw, 4)
