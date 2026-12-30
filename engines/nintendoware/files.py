"""The archives of a RomFS: Yaz0 (.szs) with SARC inside, archives within archives, and the program's modules.

  Yaz0   big endian: "Yaz0", u32 bytes of the result, 8 bytes, then groups of a byte of flags and 8 items: a literal, or
         a copy of 3 to 273 bytes from up to 4096 bytes back
  SARC   "SARC", u16 0x14, u16 byte order, u32 bytes, u32 start of the files, u32 version; "SFAT", u16 0xc, u16 files,
         u32 hash factor; per file {u32 hash of the name, u32 bit 24: named, bits 0-15: name / 4, u32 start, u32 end};
         "SFNT", u16 8, u16 0, the names
  BYML   "YB" (little endian) or "BY", u16 version, u32 table of its keys, u32 table of its strings (0: none): u8 0xc2,
         u24 how many, then u32 where each starts and where the last ends, from the start of the table
"""
import ctypes
import functools
import os
import struct
import subprocess
from pathlib import Path

from nx2jaguar import build
from nx2jaguar.project import ProjectError
from shaders import ShaderError

U = struct.unpack_from
SOURCE = Path(__file__).with_name("yaz0.c")


def library(folder):
    """yaz0.c compiled into a folder; None where there is no compiler: the Python below then does it, slowly."""
    out = Path(folder) / f"yaz0-{build.digest(SOURCE)[:16]}.so"
    if os.name != "posix" or out.is_file():
        return str(out) if out.is_file() else None
    tmp = out.with_name(f"{out.name}.{os.getpid()}.tmp")
    try:
        subprocess.run([build.tool("clang"), "-O2", "-shared", "-fPIC", "-o", str(tmp), str(SOURCE)], check=True,
                       capture_output=True)
    except (ProjectError, subprocess.CalledProcessError) as e:
        print(f"no compiled Yaz0 decoder ({e}): reading the archives will take hours, not a minute")
        return None
    os.replace(tmp, out)
    return str(out)


@functools.lru_cache(1)
def _decoder(path):
    f = ctypes.CDLL(path).yaz0_decode
    f.argtypes, f.restype = (ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t), ctypes.c_int64
    return f


def yaz0_change(b, now, lib):
    """The Yaz0 file b with the content now, of the same size, in pieces: (from, bytes) of b, or new bytes (yaz0.c)"""
    f = ctypes.CDLL(lib).yaz0_change
    text, size = ctypes.c_char_p, ctypes.c_size_t
    f.argtypes = (text, size, text, size, text, size, ctypes.POINTER(ctypes.c_uint64), size, text)
    f.restype = ctypes.c_int64
    room, most = 2 * len(now) + 64, len(b) // 8 + 4
    out, runs = ctypes.create_string_buffer(room), (ctypes.c_uint64 * (3 * most))()
    count = f(b[16:], len(b) - 16, bytes(now), len(now), out, room, runs, most,
              ctypes.create_string_buffer(8 * len(now) + 300000))
    if count < 0:
        raise ShaderError("a damaged Yaz0 file")
    pieces, at = [(0, 16)], 0
    for start, end, new in zip(*[iter(runs[:3 * count])] * 3):
        pieces += [(16 + start, end - start), ctypes.string_at(ctypes.addressof(out) + at, new)]
        at += new
    return pieces


def _decode(b, size):
    out, i = bytearray(), 16
    while len(out) < size:
        kinds = b[i]
        i += 1
        for bit in range(7, -1, -1):
            if len(out) >= size:
                break
            if kinds >> bit & 1:
                out.append(b[i])
                i += 1
                continue
            back, n = ((b[i] & 15) << 8 | b[i + 1]) + 1, b[i] >> 4
            i += 2
            if n:
                n += 2
            else:
                n = b[i] + 18
                i += 1
            if back > len(out):
                raise ShaderError("a damaged Yaz0 file")
            part = out[-back:]
            out += (part * (n // back + 1))[:n]
    return bytes(out[:size])


def yaz0(b, lib=None, limit=None):
    """A Yaz0 file's content, or its first `limit` bytes. lib: what library() returned"""
    if len(b) < 16:
        raise ShaderError("a damaged Yaz0 file")
    size, = U(">I", b, 4)
    size = min(size, size if limit is None else limit)
    decode = lib and _decoder(lib)
    try:
        if not decode:
            return _decode(b, size)
    except IndexError:
        raise ShaderError("a damaged Yaz0 file") from None
    out = ctypes.create_string_buffer(size)
    if decode(b[16:], len(b) - 16, out, size) != size:
        raise ShaderError("a damaged Yaz0 file")
    return out.raw


def sarc(b):
    """[(name, content)] of a SARC"""
    return [(name, b[a:z]) for name, a, z in inside(b)]


def inside(b):
    """[(name, start, end)] of the files in a SARC"""
    e = "<" if b[6:8] == b"\xff\xfe" else ">"
    try:
        head, _, size, data = U(e + "HHII", b, 4)
        magic, n16, n, _ = U(e + "4sHHI", b, head)
        if magic != b"SFAT" or size > len(b):
            raise ShaderError("a damaged SARC")
        nodes = [U(e + "4I", b, head + n16 + 16 * i) for i in range(n)]
        names, out = head + n16 + 16 * n, []
        if b[names:names + 4] != b"SFNT":
            raise ShaderError("a damaged SARC")
        names += U(e + "H", b, names + 4)[0]
        for h, at, start, end in nodes:
            p = names + (at & 0xffff) * 4
            name = bytes(b[p:b.index(b"\0", p)]).decode("utf-8", "replace") if at >> 24 else f"{h:08x}"
            if not start <= end <= len(b) - data:
                raise ShaderError("a damaged SARC")
            out.append((name, data + start, data + end))
    except (struct.error, ValueError):
        raise ShaderError("a damaged SARC") from None
    return out


def strings(b, which=8):
    """The strings of a BYML, sorted as it has them (which=4: its keys); none for another file"""
    e = {b"YB": "<", b"BY": ">"}.get(b[:2])
    table = U(e + "I", b, which)[0] if e and len(b) >= 12 else 0
    if not table:
        return []
    word, = U(e + "I", b, table)
    kind, n = (word & 0xff, word >> 8) if e == "<" else (word >> 24, word & 0xffffff)
    if kind != 0xc2:
        raise ShaderError("a damaged BYML")
    at = U(f"{e}{n + 1}I", b, table + 4)
    return [b[table + i:table + k - 1].decode("utf-8", "replace") for i, k in zip(at, at[1:])]


def tree(b):
    """What a BYML holds: dicts, lists, strings, numbers"""
    e, end = {b"YB": ("<", "little"), b"BY": (">", "big")}.get(b[:2], ("", ""))
    if not e:
        raise ShaderError("not a BYML")
    keys, words = strings(b, 4), strings(b)

    def value(kind, at):
        n, = U(e + "I", b, at)
        if kind == 0xa0:
            return words[n]
        if kind == 0xc0:                 # an array: its values' kinds, then from the next 4 bytes on they
            size = int.from_bytes(b[n + 1:n + 4], end)
            first = n + 4 + (size + 3 & ~3)
            return [value(b[n + 4 + i], first + 4 * i) for i in range(size)]
        if kind == 0xc1:
            rows = range(n + 4, n + 4 + 8 * int.from_bytes(b[n + 1:n + 4], end), 8)
            return {keys[int.from_bytes(b[p:p + 3], end)]: value(b[p + 3], p + 4) for p in rows}
        if kind in (0xd1, 0xd2):
            return U(e + ("i" if kind == 0xd1 else "f"), b, at)[0]
        if kind not in (0xd0, 0xd3, 0xff):
            raise ShaderError(f"a BYML with values of kind {kind:#x}")
        return {0xd0: bool(n), 0xd3: n}.get(kind)

    try:
        root, = U(e + "I", b, 12)
        return value(b[root], 12) if root else None
    except (IndexError, struct.error):
        raise ShaderError("a damaged BYML") from None


def walk(b, lib=None, name=""):
    """(name, content) of every file in b, which may be compressed or an archive: "a.szs", or "inner.arc//file.x" """
    if b[:4] == b"Yaz0":
        b = yaz0(b, lib)
    if b[:4] != b"SARC":
        yield name, b
        return
    for inner, content in sarc(b):
        yield from walk(content, lib, f"{name}//{inner}" if name else inner)
