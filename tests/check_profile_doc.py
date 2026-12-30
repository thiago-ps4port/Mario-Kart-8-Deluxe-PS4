#!/usr/bin/env python3
"""docs/PROFILE.md names every section and key of game.toml with its real default and every value a key can have, and no
other. nx2jaguar/project.py is what it is compared with.
"""
import re
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))
from nx2jaguar.project import CHOICES, DEFAULTS, SIZE_OR  # noqa: E402

ROW = re.compile(r"\| `(\w+)` \| `(.+?)` \| (.+) \|")


def documented(text):
    """{section: {key: (default, meaning)}} of the page's tables."""
    out, section = {}, None
    for line in text.splitlines():
        if m := re.match(r"## \[(\w+)\]", line):
            section = out.setdefault(m[1], {})
        elif m := ROW.fullmatch(line):
            section[m[1]] = tomllib.loads(f"v = {m[2]}")["v"], m[3]
    return out


def main():
    page, wrong = documented((ROOT / "docs" / "PROFILE.md").read_text(encoding="utf-8")), []
    for section in DEFAULTS.keys() | page.keys():
        real, said = DEFAULTS.get(section, "?"), page.get(section)
        if real == "?" or said is None:
            wrong.append(f"[{section}] is {'not on the page' if said is None else 'no section of game.toml'}")
            continue
        for key in (real or {}).keys() | said.keys():
            if key not in (real or {}) or key not in said:
                wrong.append(f"{section}.{key} is {'not on the page' if key not in said else 'no key of game.toml'}")
            elif said[key][0] != real[key] or type(said[key][0]) is not type(real[key]):
                wrong.append(f"{section}.{key}: the page says {said[key][0]!r}, the default is {real[key]!r}")
            else:
                values = CHOICES.get((section, key), ()) or [v for v in (SIZE_OR.get((section, key)),) if v]
                wrong += [f"{section}.{key}: the page doesn't name the value {v}" for v in values
                          if v not in re.findall(r"\w+", said[key][1])]
    print("\n".join(sorted(wrong)) or f"docs/PROFILE.md: {sum(map(len, page.values()))} keys, all right")
    return bool(wrong)


if __name__ == "__main__":
    sys.exit(main())
