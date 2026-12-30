#!/usr/bin/env python3
"""Fetches from the PS4 what a session recorded for the next build: the complete shader miss records (also those the
console translated later), its pipeline histories, and the order in which it read files.

  nx2jaguar_sync.py HOST[:PORT] [OUT] [--game DIR]     (nx2j shaders misses --ps4 HOST does it before it translates)

HOST runs an FTP server (GoldHEN's, port 2121). OUT is by default <build>/shaders/misses of the project. Files that are
here already in the size the console has are not fetched again. Nothing on the console is changed.
"""
import argparse
import ftplib
import re
import sys
from pathlib import Path
from urllib.parse import urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from nx2jaguar.project import Project, ProjectError  # noqa: E402

HISTORIES = ("pipeline-v1.history", "pipeline-missed-v1.history", "romfs_order.bin")


def connect(address):
    """An FTP connection to "HOST", "HOST:PORT" or "ftp://HOST:PORT"."""
    u = urlsplit(address if "//" in address else "ftp://" + address)
    ftp = ftplib.FTP(timeout=40)
    ftp.connect(u.hostname, u.port or 2121)
    ftp.login(u.username or "anonymous", u.password or "")
    return ftp


def fetch(ftp, folder, name, size=None):
    """The local file of a remote one, which is fetched unless it is here in full."""
    path = folder / name
    if path.is_file() and path.stat().st_size and (size is None or path.stat().st_size == size):
        return path
    path.parent.mkdir(parents=True, exist_ok=True)
    part = path.with_name(path.name + ".part")
    with part.open("wb") as out:
        ftp.retrbinary("RETR " + name, out.write)
    if not part.stat().st_size or size is not None and part.stat().st_size != size:
        raise ProjectError(f"{name} arrived incomplete")
    part.replace(path)
    return path


def sync(ftp, user_dir, out):
    ftp.cwd(user_dir)
    for name in set(HISTORIES) & {n.rsplit("/", 1)[-1] for n in ftp.nlst()}:
        ftp.voidcmd("TYPE I")
        fetch(ftp, out, name, ftp.size(name))
    try:
        ftp.cwd(user_dir + "/shader-miss")
    except ftplib.error_perm:
        print(f"no {user_dir}/shader-miss: the pack had every shader the game has asked for")
        return
    listing, codes, count = [], set(), 0
    ftp.dir(listing.append)
    for fields in map(str.split, listing):
        if not fields or not re.fullmatch(r"[0-9a-f]{64}\.miss", fields[-1]):
            continue
        entry = fetch(ftp, out, fields[-1], int(fields[4]))
        m = re.search(r"^code_hash ([0-9a-f]{64})$", entry.read_text(), re.M)
        if not m:
            raise ProjectError(f"{entry} has no code hash")
        codes.add(m[1])
        count += 1
    for code in sorted(codes):
        fetch(ftp, out, f"code/{code}.bin")
    print(f"{out}: {count} records of {len(codes)} shaders")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host"), ap.add_argument("out", nargs="?", type=Path)
    ap.add_argument("--game", default=".", metavar="DIR")
    a = ap.parse_args()
    try:
        project = Project.load(a.game)
        with connect(a.host) as ftp:
            sync(ftp, project.cfg["ps4"]["user_dir"], a.out or project.path("shaders") / "misses")
    except (ProjectError, *ftplib.all_errors) as e:
        sys.exit(f"nx2jaguar_sync: {a.host}: {e}")


if __name__ == "__main__":
    main()
