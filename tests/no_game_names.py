#!/usr/bin/env python3
"""Rule 1 of docs/DESIGN.md: the shared code names no game. Searches the shared folders for the names of every project
in games/, for program and title IDs, addresses in a game's code and shader keys. An exception needs a line with its
reason in game_names_allowed.txt. (TotK in comments and paths is no such name: TotK Recomp is where that code is from.)

usage: no_game_names.py [toolkit folder]
"""
import re
import sys
import tomllib
from fnmatch import fnmatchcase
from pathlib import Path

SHARED = ("nx2j", "nx2j.cmd", "nx2jaguar", "lifter", "runtime", "library", "ps4", "shaders", "tools", "engines")
SKIP_FOLDERS = {"__pycache__", "build", "obj", "exefs", "romfs", "control"}       # made files, git ignores them
ALLOWED = Path(__file__).with_name("game_names_allowed.txt")
DIGIT = "[0-9a-f]"
HEX = rf"(?<![0-9a-z_])(?:0x)?({DIGIT}{{16}})(?:ull|ul|u)?(?![0-9a-z_])"
MODULE_ALIGN = 1 << 21


def is_program_id(text):
    return text[:4] == "0100" and text[4:12] != "0" * 8


def is_key(text):
    """A 64-bit hash: its digits are too mixed for a mask, a pattern of bytes or a number a person chose."""
    return len(set(text)) >= 7 and "000" not in text and text not in ("0123456789abcdef", "fedcba9876543210")


def names(root):
    """A pattern for what the projects in games/ call themselves, and for older short names of the first one."""
    words = {"resonance", "ffrs", "ffrl"}
    for f in (root / "games").glob("*/game.toml"):
        cfg = tomllib.loads(f.read_text(encoding="utf-8"))
        words |= {cfg.get(s, {}).get(k, "") for s, k in (("game", "id"), ("game", "name"), ("game", "short"),
                                                         ("ps4", "title"), ("ps4", "package"))}
    words = sorted(re.escape(w) for w in words if w)
    return re.compile(rf"(?<![a-z0-9])(?:{'|'.join(words)})(?![a-z])", re.I)


# What it is, how it looks, and whether a match really is one.
KINDS = (
    ("a program ID", re.compile(HEX, re.I), lambda m: is_program_id(m[1].lower())),
    ("a title ID", re.compile(r"(?<![A-Za-z0-9])(?!NXJG|HELO)[A-Z]{4}[0-9]{5}(?![A-Za-z0-9])"), None),
    ("an address in a game's code", re.compile(rf"(?<![0-9a-z_])0x70{DIGIT}{{8}}(?![0-9a-f])", re.I),
     lambda m: int(m[0], 16) % MODULE_ALIGN),
    ("an address in a game's code", re.compile(rf"\b(?:main|sdk|subsdk[0-9])\+(?:0x)?{DIGIT}{{5,}}", re.I), None),
    ("a shader key", re.compile(HEX, re.I), lambda m: is_key(m[1].lower()) and not is_program_id(m[1].lower())),
)


def files(root):
    for name in SHARED:
        top = root / name
        for f in [top] if top.is_file() else sorted(top.rglob("*")):
            if f.is_file() and not SKIP_FOLDERS.intersection(f.relative_to(root).parts[:-1]) \
                    and f.name != "game.local.toml":
                yield f


def allowed():
    """[(line number, path pattern, text)] of the allow-list."""
    out = []
    for n, line in enumerate(ALLOWED.read_text(encoding="utf-8").splitlines(), 1):
        if line.strip() and not line.startswith("#"):
            parts = [p.strip() for p in line.split("|")]
            if len(parts) != 3 or not all(parts):
                raise SystemExit(f"{ALLOWED.name}:{n}: not '<path pattern> | <text> | <reason>'")
            out.append((n, *parts[:2]))
    return out


def main(root):
    exceptions, used, found, count = allowed(), set(), 0, 0
    kinds = (("a game's name", names(root), None), *KINDS)
    for f in files(root):
        name, count = f.relative_to(root).as_posix(), count + 1
        rules = [(n, text.lower()) for n, pattern, text in exceptions if fnmatchcase(name, pattern)]
        for n, line in ((0, name), *enumerate(f.read_bytes().decode("latin-1").split("\n"), 1)):
            low, hits = line.lower(), []
            for what, pattern, test in kinds:
                for m in pattern.finditer(line):
                    if test and not test(m):
                        continue
                    hit = m[0].lower()             # an exception covers the match itself, not the rest of the line
                    fits = {k for k, text in rules if text in low and (hit in text or text in hit)}
                    used |= fits
                    if not fits:
                        hits.append(f"{what} ({m[0]})")
            if hits:
                found += 1
                print(f"{name}:{n}: {', '.join(dict.fromkeys(hits))}: {line.strip()[:100]}")
    for n, pattern, text in exceptions:
        if n not in used:
            print(f"note: {ALLOWED.name}:{n} fits nothing any more: {pattern} | {text}")
    print(f"{count} files, {found} lines name a game")
    return found > 0


if __name__ == "__main__":
    sys.exit(main(Path(sys.argv[1] if len(sys.argv) > 1 else Path(__file__).parent.parent).resolve()))
