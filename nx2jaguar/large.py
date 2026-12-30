"""Files of gigabytes on any drive, for nx2j pack and ps4/build.sh.

On a drive of Windows (/mnt/...) Linux needs memory in one piece for every read and write. On a busy PC there is none at
times, and cp and mv give up then ("Cannot allocate memory"), which a copy of 6 GB meets often. Here they try again.

  python3 -m nx2jaguar.large move <from> <to>          moves a file and prints its SHA-256
  python3 -m nx2jaguar.large stage <list> <folder>     puts the files of a list (<name in the folder> TAB <file>) into a
                                                       folder: as links where that can be, for nothing changes them there
"""
import errno
import hashlib
import os
import sys
import time
from pathlib import Path

STEP, PAUSE, TRIES = 1 << 20, 0.25, 480


def patient(do, *args):
    """do(*args), a read or a write of a file opened with buffering=0, again when there is no memory for it now."""
    for left in reversed(range(TRIES)):
        try:
            return do(*args)
        except OSError as e:
            if e.errno != errno.ENOMEM or not left:
                raise
        time.sleep(PAUSE)


def read(file, size):
    """The next size bytes, fewer only at the end of the file."""
    out = bytearray()
    while len(out) < size and (data := patient(file.read, size - len(out))):
        out += data
    return out


def write(file, data):
    data = memoryview(data)
    while data:
        data = data[patient(file.write, data):]


def copy(source, to):
    """Copies a file; its SHA-256."""
    sha = hashlib.sha256()
    with open(source, "rb", buffering=0) as a, open(to, "wb", buffering=0) as b:
        while data := read(a, STEP):
            sha.update(data)
            write(b, data)
    return sha.hexdigest()


def move(source, to):
    try:
        os.replace(source, to)
    except OSError as e:
        if e.errno != errno.EXDEV:
            raise
        sha = copy(source, to)
        os.unlink(source)
        return sha
    with open(to, "rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def stage(listed, folder):
    for line in Path(listed).read_text(encoding="utf-8").splitlines():
        name, file = line.split("\t")
        to = Path(folder) / name
        to.parent.mkdir(parents=True, exist_ok=True)
        try:
            os.link(os.path.realpath(file), to)
        except OSError:                          # on another drive, or one without links
            copy(file, to)


if __name__ == "__main__":
    if said := {"move": move, "stage": stage}[sys.argv[1]](*sys.argv[2:]):
        print(said)
