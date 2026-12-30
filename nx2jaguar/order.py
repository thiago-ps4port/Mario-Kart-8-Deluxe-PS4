"""nx2j order: the order in which a game reads its files, for the package.

Every session notes it in romfs_order.bin beside its save folder, and the runtime reads ahead by it (runtime/fs_ahead.c,
[files] ahead_mib). This command puts the lists of sessions, of the PC and of the console, together into the one the
package brings: with it the first session on a console knows the way already.

Format, little endian: "NXRO", u32 version 1, u32 pieces of the RomFS (1 MiB of a file, or less at its end; numbered
through all files in the order of the index), u32 entries, u64 size of the RomFS image, u64 sum; then the entries, u32
each: a piece, or 0xFFFFFFFF where a session begins.
"""
import struct
from pathlib import Path

from .project import ProjectError

HELP = "put the reading orders of sessions together for the package"
HEAD, START, PIECE, MOST = struct.Struct("<4sIIIQQ"), 0xFFFFFFFF, 1 << 20, 1 << 18
NAME = "romfs_order.bin"


def arguments(parser):
    parser.add_argument("lists", nargs="*", type=Path, metavar="FILE",
                        help="lists of sessions, the oldest first (default: the list so far, the console's, that of nx2j run)")
    parser.add_argument("--fresh", action="store_true", help="without the list so far")


def belongs_to(index):
    """(pieces, image size) of the RomFS an index file describes."""
    d, at, pieces = index.read_bytes(), 20, 0
    for _ in range(struct.unpack_from("<I", d, 16)[0]):
        _, size, kind, length = struct.unpack_from("<QQII", d, at)
        at += 24 + length
        pieces += -(-size // PIECE) if kind == 1 else 0
    return pieces, struct.unpack_from("<Q", d, 8)[0]


def checksum(entries):
    h = 0xCBF29CE484222325
    for v in entries:
        h = (h ^ v) * 0x100000001B3 & 0xFFFFFFFFFFFFFFFF
    return h


def read(file, romfs):
    """The sessions in a list, each a tuple of pieces."""
    d = file.read_bytes()
    if len(d) < HEAD.size or d[:4] != b"NXRO":
        raise ProjectError(f"{file} is not a list of reads (romfs_order.bin)")
    _, version, pieces, n, image, total = HEAD.unpack_from(d)
    entries = struct.unpack_from(f"<{n}I", d, HEAD.size) if version == 1 and len(d) >= HEAD.size + 4 * n else ()
    if len(entries) != n or checksum(entries) != total:
        raise ProjectError(f"{file} is damaged")
    if (pieces, image) != romfs:
        raise ProjectError(f"{file} is of another RomFS than the project's (nx2j order --fresh starts a new list)")
    sessions, now = [], []
    for v in (*entries, START):
        if v != START:
            now.append(v)
        elif now:
            sessions.append(tuple(now))
            now = []
    return sessions


def merge(sessions):
    """Each session once, at its last place; none that another one begins with; the newest, up to MOST pieces."""
    kept, total = [], 0
    for s in reversed(sessions):
        if any(o[:len(s)] == s for o in (*kept, *(o for o in sessions if len(o) > len(s)))) or total + len(s) + 1 > MOST:
            continue
        kept.append(s)
        total += len(s) + 1
    return kept[::-1]


def write(out, sessions, romfs):
    entries = [v for s in sessions for v in (START, *s)]
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(HEAD.pack(b"NXRO", 1, romfs[0], len(entries), romfs[1], checksum(entries)) +
                    struct.pack(f"<{len(entries)}I", *entries))
    print(f"{out}: {len(sessions)} sessions, {len(set(entries) - {START})} of the RomFS's {romfs[0]} pieces in order")


def run(project, args):
    index, out = project.path("romfs_index"), project.output("romfs_order")
    if not index.is_file():
        raise ProjectError(f"no RomFS index at {index} (nx2j images)")
    romfs = belongs_to(index)
    lists = args.lists or [p for p in (project.path("shaders") / "misses" / NAME, project.path("host") / "user" / NAME)
                           if p.is_file()]
    if out.is_file() and not args.fresh:
        lists = [out, *lists]
    if not lists:
        raise ProjectError("no session has noted its reads yet: nx2j run, or fetch the console's (nx2j shaders misses --ps4 HOST)")
    sessions = merge([s for file in lists for s in read(file, romfs)])
    write(out, sessions, romfs)
