"""The RomFS as the runtime serves it: Horizon's RomFS image of a folder, described rather than written.

The index file names every piece of the image: the header and the four tables as bytes, each file as (offset, size,
relative path). The runtime (runtime/fs.c) reads the files from the folder; gaps read as zero.

Format, little endian: "FFRI", u32 version 1, u64 image size, u32 pieces, then per piece u64 offset, u64 size,
u32 kind (0 bytes, 1 file), u32 length and that many bytes (the data, or the file's UTF-8 path).
"""
import os
import struct
from pathlib import Path

from .project import ProjectError

NONE = 0xFFFFFFFF
DATA = 512              # where the first file lies


def _buckets(entries, least):
    """Size of a hash table: at least one bucket an entry, and no small prime factor, as Nintendo's tool picks it."""
    n = max(entries | 1, least)
    while any(n % p == 0 and n != p for p in (2, 3, 5, 7, 11, 13, 17)):
        n += 1
    return n


def _slot(parent, name, count):
    key = parent ^ 123456789
    for byte in name:
        key = ((key >> 5 | key << 27) & NONE) ^ byte
    return key % count


def _pad(table):
    table.extend(bytes(-len(table) % 4))


def layout(root):
    """(pieces, image size, files) of the RomFS image of a folder; None makes an empty RomFS. Pieces are
    (offset, size, bytes or Path), by offset."""
    folders, files = 1, 0
    for _, sub, names in os.walk(root) if root else ():
        folders, files = folders + len(sub), files + len(names)
    dir_heads, file_heads = [NONE] * _buckets(folders, 17), [NONE] * _buckets(files, 31)
    dirs, entries, pieces = bytearray(), bytearray(), []
    end = DATA

    def add(folder, parent, sibling):
        nonlocal end
        name, pos = b"" if folder == root else os.path.basename(folder).encode(), len(dirs)
        slot = _slot(parent, name, len(dir_heads))
        dirs.extend(struct.pack("<6I", parent, sibling, NONE, NONE, dir_heads[slot], len(name)) + name)
        _pad(dirs)
        dir_heads[slot] = pos
        child = first = NONE
        # (scandir knows what each one is: asking for every file takes minutes on a drive of Windows)
        for item in sorted(os.scandir(folder), reverse=True, key=lambda e: e.name) if folder else ():
            if item.is_symlink() or not (item.is_dir() or item.is_file()):
                raise ProjectError(f"{item.path}: a RomFS holds only files and folders")
            if item.is_dir():
                child = add(item.path, pos, child)
                continue
            name, size = item.name.encode(), item.stat().st_size
            end += -end % 16
            slot = _slot(pos, name, len(file_heads))
            after, first = first, len(entries)
            entries.extend(struct.pack("<IIQQII", pos, after, end - DATA, size, file_heads[slot], len(name)) + name)
            _pad(entries)
            file_heads[slot] = first
            pieces.append((end, size, Path(item.path)))
            end += size
        struct.pack_into("<II", dirs, pos + 8, child, first)
        return pos

    add(root, 0, NONE)
    end += -end % 16
    header = [80]
    for table in (struct.pack(f"<{len(dir_heads)}I", *dir_heads), bytes(dirs),
                  struct.pack(f"<{len(file_heads)}I", *file_heads), bytes(entries)):
        header += [end, len(table)]
        pieces.append((end, len(table), table))
        end += len(table)
    pieces.append((0, 80, struct.pack("<10Q", *header, DATA)))
    return sorted(pieces, key=lambda p: p[0]), end, files


def write_index(root, out):
    """Writes the index of a folder (None: an empty RomFS); returns (files, image size)."""
    pieces, end, files = layout(root)
    parts = [b"FFRI" + struct.pack("<IQI", 1, end, len(pieces))]
    for off, size, what in pieces:
        data = what.relative_to(root).as_posix().encode() if isinstance(what, Path) else what
        parts += [struct.pack("<QQII", off, size, int(isinstance(what, Path)), len(data)), data]
    out.parent.mkdir(parents=True, exist_ok=True)
    tmp = out.with_name(out.name + ".tmp")
    tmp.write_bytes(b"".join(parts))
    os.replace(tmp, out)
    return files, end


def write_image(root, out):
    """Writes the RomFS image of a small folder as one file."""
    pieces, end, _ = layout(root)
    out.parent.mkdir(parents=True, exist_ok=True)
    tmp = out.with_name(out.name + ".tmp")
    with tmp.open("wb") as f:
        for off, _, what in pieces:
            f.seek(off)
            f.write(what.read_bytes() if isinstance(what, Path) else what)
        f.truncate(end)
    os.replace(tmp, out)


def add_ons(folder, out):
    """Writes the add-on content the user's copy has (paths.dlc: a folder <content ID>/romfs for each) as images, which
    the runtime hands to the program (runtime/fs.c); returns {name: file}. The program checks them itself."""
    made = {}
    for item in sorted(folder.iterdir()) if folder else ():
        root = item / "romfs"
        if len(item.name) == 16 and all(c in "0123456789abcdefABCDEF" for c in item.name) and root.is_dir():
            made[item.name.lower() + ".romfs"] = out / (item.name.lower() + ".romfs")
            write_image(root, made[item.name.lower() + ".romfs"])
    for old in out.glob("*.romfs") if out.is_dir() else ():       # (of content that is gone)
        if old.name not in made:
            old.unlink()
    return made


def differences(index, root):
    """What an index file and the folder (None: no RomFS) do not agree on, in words."""
    d, listed = index.read_bytes(), {}
    if d[:4] != b"FFRI" or len(d) < 20:
        raise ProjectError(f"{index} is not a RomFS index")
    at = 20
    for _ in range(struct.unpack_from("<I", d, 16)[0]):
        at += 24
        if at <= len(d):
            _, size, kind, length = struct.unpack_from("<QQII", d, at - 24)
            at += length
        if at > len(d):
            raise ProjectError(f"{index} is cut off (nx2j images)")
        if kind == 1:
            listed[d[at - length:at].decode()] = size
    there = {what.relative_to(root).as_posix(): size for _, size, what in layout(root)[0] if isinstance(what, Path)}
    return [f"{f} is {'new' if f not in listed else 'gone' if f not in there else 'of another size'}"
            for f in sorted(listed.keys() | there.keys()) if listed.get(f) != there.get(f)]
