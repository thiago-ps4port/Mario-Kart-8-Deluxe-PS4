"""nx2j pack: the RomFS as a few large files in the order in which the game reads it, for a package that has all of the
game's data in it ([ps4] data = "package"; nx2j package makes it when it is missing).

With thousands of files a hard disk spends most of its time on finding the next one. Here they lie one after another:
first what the sessions of the list read (romfs_order.bin, nx2j order), the newest session first, then the rest by folder.
A file of 64 KiB and more begins at a multiple of that, the block in which the console reads a package; smaller ones share
blocks, and none lies in two. Each file is there once and as it is. A pack stays good when the list gets better, or the
version of the package changes: making it again only puts it in the new order. nx2j package takes it as it is then, and
says how much of the list it does not follow.

The folder <build>/romfs/pack:
  romfs.000, romfs.001, ...  the files, cut into parts of 1 GiB
  romfs_pack.bin             where they lie; little endian: "NXRF", u32 version 1, u32 pieces of the index, u32 0, u64
                             bytes of a part, u64 bytes of all, u64 sum of the index file; then for every piece of the
                             index u64: where its file begins, counted through all parts (0 for bytes)
  pack.json                  what it was made from
"""
import hashlib
import json
import os
import shutil
import struct

from . import large, order, romfs
from .project import ProjectError

HELP = "the RomFS as a few large files, for a package with all data in it"
HEAD, BLOCK, PART, CHUNK = struct.Struct("<4s3I3Q"), 64 << 10, 1 << 30, 1 << 20
INDEX, RECORD = "romfs_pack.bin", "pack.json"


def arguments(parser):
    parser.add_argument("--check", action="store_true", help="compare every file in the pack with the RomFS instead")


def listed_files(index):
    """[(path, or None for bytes; size)] of every piece of a RomFS index."""
    d, at, found = index.read_bytes(), 20, []
    for _ in range(struct.unpack_from("<I", d, 16)[0]):
        _, size, kind, length = struct.unpack_from("<QQII", d, at)
        at += 24 + length
        found.append((d[at - length:at].decode() if kind == 1 else None, size))
    return found


def in_order(listed, sessions):
    """(the files' numbers in the index as they are to lie, how many of them the sessions read)."""
    files = [i for i, (path, _) in enumerate(listed) if path is not None]
    owner = [i for i in files for _ in range(-(-listed[i][1] // order.PIECE))]
    read = list(dict.fromkeys(owner[k] for s in reversed(sessions) for k in s))
    return list(dict.fromkeys(read + sorted(files, key=lambda i: listed[i][0].split("/")))), len(read)


def places(listed, sequence):
    """({number: where the file begins}, bytes of all)."""
    at, where = 0, {}
    for i in sequence:
        if at % BLOCK + listed[i][1] > BLOCK:
            at += -at % BLOCK
        where[i] = at
        at += listed[i][1]
        at += -at % 64
    return where, at


def parts(folder):
    return sorted(folder.glob("romfs.[0-9][0-9][0-9]"))


def _source(index, root):
    """What a pack belongs to: the index, and the files as they are now."""
    h = hashlib.sha256()
    for path, size in listed_files(index):
        if path is not None:
            h.update(f"{path}\0{size}\0{(root / path).stat().st_mtime_ns}\n".encode())
    return {"index": hashlib.sha256(index.read_bytes()).hexdigest(), "files": h.hexdigest()}


def problem(folder, index, root):
    """Why the pack in a folder cannot be used for this RomFS, or None."""
    try:
        made = json.loads((folder / RECORD).read_text())
        if made["source"] != _source(index, root):
            return "the RomFS changed after it was made"
        table = HEAD.size + 8 * len(listed_files(index))
        whole = {p.name: p.stat().st_size for p in parts(folder)} == made["parts"] and (folder / INDEX).stat().st_size == table
        return None if whole else "it is not complete"
    except FileNotFoundError:
        return "there is none"
    except (ValueError, KeyError, TypeError):
        return f"its {RECORD} is damaged"


def astray(folder, index, sessions):
    """(how many of the files that sessions read do not lie behind the one that is read before them, all such files)."""
    listed = listed_files(index)
    sequence, known = in_order(listed, sessions)
    table = struct.unpack_from(f"<{len(listed)}Q", (folder / INDEX).read_bytes(), HEAD.size)
    lie = sorted((i for i in sequence if listed[i][1]), key=table.__getitem__)      # (an empty file lies nowhere)
    behind = dict(zip(lie, lie[1:]))
    return sum(behind.get(a) != b for a, b in zip(sequence[:known], sequence[1:known])), known


def make(folder, index, root, sessions):
    listed, source = listed_files(index), _source(index, root)
    sequence, known = in_order(listed, sessions)
    where, total = places(listed, sequence)
    tmp = folder.with_name(folder.name + ".tmp")
    for old in folder, tmp:                        # (the disk may not have room for two)
        shutil.rmtree(old, ignore_errors=True)
    tmp.mkdir(parents=True)
    if (free := shutil.disk_usage(tmp).free) < total + (256 << 20):
        raise ProjectError(f"the pack of the RomFS needs {total >> 20} MiB in {folder.parent}, and {free >> 20} are free")
    out, at = None, 0

    def write(data):
        nonlocal out, at
        while data:
            if at % PART == 0:
                if out:
                    out.close()
                out = (tmp / f"romfs.{at // PART:03}").open("wb", buffering=0)
            now, data = data[:PART - at % PART], data[PART - at % PART:]
            large.write(out, now)
            at += len(now)
    for i in sequence:
        path, size = listed[i]
        write(bytes(where[i] - at))
        with (root / path).open("rb", buffering=0) as f:
            while data := large.read(f, CHUNK):
                write(data)
        if at != where[i] + size:
            raise ProjectError(f"{root / path} is not as long as the RomFS index says (nx2j images)")
    write(bytes(total - at))
    if out:
        out.close()
    table = [where.get(i, 0) for i in range(len(listed))]
    (tmp / INDEX).write_bytes(HEAD.pack(b"NXRF", 1, len(table), 0, PART, total, order.checksum(index.read_bytes())) +
                              struct.pack(f"<{len(table)}Q", *table))
    made = {p.name: p.stat().st_size for p in parts(tmp)}
    (tmp / RECORD).write_text(json.dumps({"source": source, "parts": made}, indent=1) + "\n")
    os.replace(tmp, folder)
    print(f"{folder}: {len(sequence)} files, {total >> 20} MiB in {len(made)} parts, {known} of them in the order in "
          "which sessions read them", flush=True)


def compare(folder, index, root):
    """Every file of the RomFS with its bytes in the pack."""
    if not (folder / INDEX).is_file():
        raise ProjectError(f"there is no pack in {folder} (nx2j pack)")
    listed, d = listed_files(index), (folder / INDEX).read_bytes()
    if HEAD.unpack_from(d)[-1] != order.checksum(index.read_bytes()):
        raise ProjectError(f"{folder} is of another RomFS (nx2j pack)")
    table, differ = struct.unpack_from(f"<{len(listed)}Q", d, HEAD.size), []
    held = [p.open("rb", buffering=0) for p in parts(folder)]
    try:
        for (path, size), at in zip(listed, table):
            if path is None:
                continue
            same, end = True, at + size
            with (root / path).open("rb", buffering=0) as f:
                while same and at < end:
                    n = min(CHUNK, end - at, PART - at % PART)
                    held[at // PART].seek(at % PART)
                    same, at = large.read(f, n) == large.read(held[at // PART], n), at + n
                if not same or f.read(1):
                    differ.append(path)
    finally:
        for f in held:
            f.close()
    if differ:
        raise ProjectError(f"{len(differ)} files are not the same in {folder}: {', '.join(differ[:5])}")
    print(f"{folder}: all {sum(path is not None for path, _ in listed)} files are the same as in {root}")


def _sessions(project):
    listed, index = project.path("romfs_order"), project.path("romfs_index")
    return order.read(listed, order.belongs_to(index)) if listed.is_file() else []


def _inputs(project):
    index, root = project.path("romfs_index"), project.path("romfs")
    if not index.is_file():
        raise ProjectError(f"no RomFS index at {index} (nx2j images)")
    if not root:
        raise ProjectError("without a RomFS there is nothing to pack")
    if changed := romfs.differences(index, root):
        raise ProjectError(f"the RomFS changed after its index was made (nx2j images): {', '.join(changed[:5])}")
    if not (sessions := _sessions(project)):
        print("no list of the order in which the program reads its files (nx2j order): they lie by folder")
    return index, root, sessions


def ensure(project):
    """The pack's folder, made if the one there is not of this RomFS. One in another order than the list's stays, with a line:
    it takes minutes to make, and every session that is played changes the list a little."""
    folder, index, root = project.path("romfs_pack"), project.path("romfs_index"), project.path("romfs")
    if why := problem(folder, index, root):
        print(f"the RomFS as a few large files: {why}; making it takes minutes", flush=True)
        make(project.output("romfs_pack"), *_inputs(project))
    else:
        away, known = astray(folder, index, _sessions(project))
        if away:
            print(f"the RomFS as a few large files was put together by another list of reads: {away} of the {known} files that "
                  "sessions read do not lie behind the one before them, so the console seeks more (nx2j pack puts them in "
                  "order, which takes minutes)", flush=True)
    return folder


def run(project, args):
    if args.check:
        compare(project.path("romfs_pack"), project.path("romfs_index"), project.path("romfs"))
    else:
        make(project.output("romfs_pack"), *_inputs(project))
