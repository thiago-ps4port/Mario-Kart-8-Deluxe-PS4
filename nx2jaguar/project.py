"""A game's project: game.toml, checked and with every default filled in, and what is generated from it.

The only place that reads game.toml. Python code uses Project, C code the generated nx_profile.h (runtime/profile.h
has the names and defaults), shell scripts the generated nx_env.sh. The keys are described in docs/PROFILE.md.
"""
import copy
import difflib
import json
import os
import re
import shlex
import struct
import sys
import tomllib
from pathlib import Path

TOOLKIT = Path(__file__).resolve().parent.parent


class ProjectError(Exception):
    """A mistake in a project, in words for the person who wrote it."""


# Every section and key, with its default. A key that is not here is an error.
DEFAULTS = {
    "game": {"id": "", "name": "", "short": "", "about": "Switch version", "program_id": "", "display_version": "",
             "engine": "none", "device_id": ""},
    "paths": {"exefs": "exefs", "romfs": "romfs", "control": "control", "dlc": "dlc", "build": "build", "lifted": "", "images": "",
              "host_objects": "", "library_ps4": "", "library_host": "", "romfs_index": "", "romfs_order": "",
              "romfs_pack": "", "shader_pack": "", "pipelines": "", "ahead": "", "driver_cache": ""},
    "modules": None,          # free keys: module = build ID
    "lift": {"entries": {}, "words": {}, "callee_saved_trust": False, "by_convention": False, "nan": "exact", "fma": "exact", "allow_missing": [], "fpcr": "any", "native": "",
             "jobs": 8},
    "boot": {"mode": "auto", "entry": 0, "main_priority": 44, "main_core": 0, "main_stack": 0x100000,
             "cores": "free", "intro": "", "fixes": ""},
    "memory": {"pool": 0xCD500000, "system_resource": "npdm"},
    "save": {"size": "nacp", "journal": "nacp"},
    "video": {"default": "docked"},
    "sound": {"late_pause": {}},
    "files": {"stream": "", "ahead_mib": 256, "cache_mib": 64, "read_ahead": False},
    "services": {"absent": [], "preselected_user": True},
    "ue": {"handheld_profile": ""},
    "gfx": {"enabled": True, "fixes": "", "new_pipelines": "wait", "geometry": "report", "clear_volumes_mib": 0,
            "framegen_velocity": "none", "c2_layout": [0x20, 0x120, 0x168, 0x568], "nvn_version": "auto",
            "shaders_in_memory": False, "strict": False},
    "shaders": {"identity": "auto", "fixes": "", "env": {}},
    "ps4": {"title_id": "", "title": "", "label": "", "package": "", "version": "00.01", "icon": "", "data": "beside",
            "game_dir": "", "user_dir": "", "library_in_package": "auto", "neo": False, "require": ["shader_pack"], "env": {}},
    "menu": {"small": "", "title": "", "emblem": "none"},
    "settings": None,         # free keys: settings.c key = default
}
CHOICES = {
    ("game", "engine"): ("none", "nintendoware"),
    ("lift", "fpcr"): ("any", "default"),
    ("lift", "nan"): ("exact", "any"),
    ("lift", "fma"): ("exact", "double", "scalars", "split"),
    ("boot", "mode"): ("auto", "nnsdk", "entry"),
    ("boot", "cores"): ("free", "turns"),
    ("video", "default"): ("docked", "handheld"),
    ("gfx", "new_pipelines"): ("wait", "effects", "objects"),
    ("gfx", "geometry"): ("report", "layer"),
    ("gfx", "framegen_velocity"): ("none", "ue"),
    ("ps4", "data"): ("beside", "package"),
    ("menu", "emblem"): ("none", "crystal"),
}
ENGINE_FILES = {                            # what only games of an engine that engines/ knows have in their RomFS
    "nintendoware": (".szs", ".bfsha", ".bnsh", ".sharcb", ".ptcl")}
RANGES = {      # what the runtime can take, both ends included
    ("lift", "jobs"): (1, 1024), ("boot", "entry"): (0, 0xFFFFFFFC), ("boot", "main_priority"): (0, 63),
    ("boot", "main_core"): (0, 3), ("boot", "main_stack"): (0x1000, 0x80000000),
    ("memory", "pool"): (0x200000, 1 << 39), ("memory", "system_resource"): (0, 1 << 39),
    ("save", "size"): (0, (1 << 63) - 1), ("save", "journal"): (0, (1 << 63) - 1),
    ("files", "ahead_mib"): (0, 1024), ("files", "cache_mib"): (0, 4096), ("gfx", "clear_volumes_mib"): (0, 65536),
}
SIZE_OR = {("memory", "system_resource"): "npdm", ("save", "size"): "nacp", ("save", "journal"): "nacp"}
# Files and folders below the build folder, unless [paths] names another place.
BUILT = {
    "gen": "gen", "lifted": "lifted", "images": "images", "romfs_index": "romfs/romfs_index.bin",
    "romfs_order": "romfs/romfs_order.bin", "romfs_pack": "romfs/pack", "host": "host",
    "host_objects": "host/obj", "library_ps4": "library/ps4/game_full.so",
    "library_host": "library/host/game_full.so", "shaders": "shaders", "shader_pack": "shaders/shaders.pack",
    "pipelines": "shaders/pipelines.nxj", "ahead": "shaders/pipelines.nxa", "driver_cache": "shaders/driver-cache",
    "buttons": "buttons/buttons.bin", "ps4": "ps4",
}
MODULE_NAME = re.compile(r"main|subsdk[0-9]|sdk")
OWNER = "nx2j-project.json"    # in the build folder: whose it is
NVN_ASSUMED = 55, 15           # the NVN driver the runtime stands for when the program's own cannot be told
TITLE_MAX = 127                # bytes of param.sfo's TITLE


def engine_of(files):
    """The [game] engine a RomFS looks like, by the names of its files."""
    kinds = {p.suffix for p in files}
    return next((engine for engine, marks in ENGINE_FILES.items() if kinds & set(marks)), "none")


def native_path(text):
    """A Path; under WSL also a Windows one (E:\\dump, E:/dump, ..\\dump)."""
    text = str(text)
    if os.name == "posix" and not os.path.exists(text):
        drive = re.match(r"([A-Za-z]):[\\/]", text)
        if drive:
            return Path(f"/mnt/{drive[1].lower()}", text[3:].replace("\\", "/"))
        text = text.replace("\\", "/")
    return Path(text)


def _merge(base, over):
    for k, v in over.items():
        if isinstance(v, dict) and isinstance(base.get(k), dict):
            _merge(base[k], v)
        else:
            base[k] = v
    return base


def _put(file, data):
    if not file.is_file() or file.read_bytes() != data:
        tmp = file.with_name(f"{file.name}.{os.getpid()}.tmp")   # (two commands may run at once)
        tmp.write_bytes(data)
        os.replace(tmp, file)


def _nearest(word, words):
    near = difflib.get_close_matches(word, list(words), 1)
    return f" (did you mean '{near[0]}'?)" if near else ""


class Project:
    def __init__(self, root, cfg):
        self.root, self.cfg, self._nvn = Path(root), cfg, None

    @classmethod
    def load(cls, folder="."):
        root = native_path(folder).resolve()
        if root.name == "game.toml":
            root = root.parent
        file = root / "game.toml"
        if not file.is_file():
            raise ProjectError(f"no game.toml in {root} (name the project's folder: --game DIR)")
        given = {}
        for name in ("game.toml", "game.local.toml"):
            if (root / name).is_file():
                try:
                    _merge(given, tomllib.loads((root / name).read_text(encoding="utf-8")))
                except (tomllib.TOMLDecodeError, UnicodeDecodeError) as e:
                    raise ProjectError(f"{name}: {e}") from None
        return cls.checked(root, given)

    @classmethod
    def checked(cls, root, given):
        """The project of a game.toml's content."""
        project = cls(root, cls._complete(given))
        project._check_build()
        return project

    @staticmethod
    def _complete(given):
        cfg = {s: {} if d is None else copy.deepcopy(d) for s, d in DEFAULTS.items()}
        for section, keys in given.items():
            if section not in DEFAULTS:
                raise ProjectError(f"game.toml: unknown section [{section}]{_nearest(section, DEFAULTS)}")
            if not isinstance(keys, dict):
                raise ProjectError(f"game.toml: '{section}' must be a section")
            for k, v in keys.items():
                known = DEFAULTS[section]
                if known is not None:
                    if k not in known:
                        raise ProjectError(f"game.toml: unknown key '{k}' in [{section}]{_nearest(k, known)}")
                    want = known[k]
                    ok = isinstance(v, (int, str)) and not isinstance(v, bool) if (section, k) in SIZE_OR else \
                        isinstance(v, (bool, str)) if (section, k) == ("ps4", "library_in_package") else \
                        type(v) is type(want)
                    if not ok:
                        raise ProjectError(f"game.toml: {section}.{k} must be {type(want).__name__}, not {v!r}")
                cfg[section][k] = v
        for (s, k), allowed in CHOICES.items():
            if cfg[s][k] not in allowed:
                raise ProjectError(f"game.toml: {s}.{k} is '{cfg[s][k]}'; it can be {', '.join(allowed)}")
        for (s, k), word in SIZE_OR.items():
            if isinstance(cfg[s][k], str) and cfg[s][k] != word:
                raise ProjectError(f"game.toml: {s}.{k} must be a number or \"{word}\"")
        for (s, k), (low, high) in RANGES.items():
            if not isinstance(cfg[s][k], str) and not low <= cfg[s][k] <= high:
                low, high = (hex(v) if high > 65536 else v for v in (low, high))
                raise ProjectError(f"game.toml: {s}.{k} is {cfg[s][k]}; it can be {low} to {high}")
        g, p, m = cfg["game"], cfg["ps4"], cfg["menu"]

        def need(ok, what):
            if not ok:
                raise ProjectError(f"game.toml: {what}")
        need(re.fullmatch(r"[a-z0-9][a-z0-9-]*", g["id"]), f"game.id is '{g['id']}'; use a-z, 0-9 and -")
        g["name"] = g["name"] or g["id"]
        g["short"] = g["short"] or re.sub("[^A-Z0-9]", "", g["id"].upper())[:8]
        need(re.fullmatch(r"[A-Z0-9]{2,8}", g["short"]), f"game.short is '{g['short']}'; use 2-8 of A-Z and 0-9")
        need(re.fullmatch(r"([0-9A-Fa-f]{16})?", g["program_id"]), "game.program_id must be 16 hex digits or empty")
        need(re.fullmatch(r"([0-9A-Fa-f]{32})?", g["device_id"]), "game.device_id must be 32 hex digits or empty")
        need(re.fullmatch(r"[A-Z]{4}[0-9]{5}", p["title_id"]),
             f"ps4.title_id is '{p['title_id']}'; use 4 letters A-Z and 5 digits")
        need(re.fullmatch(r"[0-9]{2}\.[0-9]{2}", p["version"]), f"ps4.version is '{p['version']}'; use XX.YY")
        own, p["title"] = p["title"], p["title"] or g["name"]
        for key, text in ("game.name", g["name"]), ("ps4.title", p["title"]):
            need(not re.search(r"[\x00-\x1f\x7f]", text), f"{key} must be one line without control characters")
        need(len(p["title"].encode()) <= TITLE_MAX, f"{'ps4.title' if own else 'game.name'} has "
             f"{len(p['title'].encode())} bytes, the PS4 shows a title of up to {TITLE_MAX}: set a shorter ps4.title")
        p["label"] = p["label"] or g["short"] + "NX2J"
        need(re.fullmatch(r"[A-Z0-9]{1,16}", p["label"]), "ps4.label: up to 16 of A-Z and 0-9")
        p["package"] = p["package"] or g["short"]
        need(re.fullmatch(r"[A-Za-z0-9._-]+", p["package"]), "ps4.package: letters, digits, . _ and - only")
        p["user_dir"] = (p["user_dir"] or f"/data/{p['title_id']}").rstrip("/")
        p["game_dir"] = (p["game_dir"] or f"/data/{p['title_id']}/game").rstrip("/")
        need(p["user_dir"].startswith("/data/") and p["game_dir"].startswith("/data/"),
             "ps4.user_dir and ps4.game_dir must be below /data/")
        need(p["library_in_package"] in ("auto", True, False), "ps4.library_in_package can be \"auto\", true or false")
        for r in p["require"]:
            need(r in ("shader_pack", "pipelines", "ahead", "driver_cache"), f"ps4.require: unknown file '{r}'")
        m["title"] = m["title"] or g["name"].upper()
        for name in [*cfg["modules"], *cfg["lift"]["entries"], *cfg["lift"]["words"]]:
            need(MODULE_NAME.fullmatch(name), f"'{name}' is not a module name (main, subsdk0-9, sdk)")
        for name, words in cfg["lift"]["words"].items():
            need(isinstance(words, dict), f"lift.words.{name} must be a table of offset = [old word, new word]")
            for o, pair in words.items():
                need(re.fullmatch(r"0x[0-9a-fA-F]{1,8}", o) and int(o, 16) % 4 == 0,
                     f"lift.words.{name}: '{o}' is not an instruction's offset, such as \"0x1234\"")
                need(isinstance(pair, list) and len(pair) == 2 and
                     all(type(w) is int and 0 <= w < 1 << 32 for w in pair),
                     f"lift.words.{name}.{o} must be [old word, new word]")
            need(len({int(o, 16) for o in words}) == len(words), f"lift.words.{name} names an offset twice")
        late = cfg["sound"]["late_pause"]
        need(len(late) <= 1 and all(MODULE_NAME.fullmatch(name) and isinstance(at, list) and len(at) == 2 and
                                    all(type(o) is int and 0 < o < 1 << 32 for o in at) for name, at in late.items()),
             "sound.late_pause must be {module = [the function's offset, the reason's offset]}")
        c2 = cfg["gfx"]["c2_layout"]
        need(len(c2) == 4 and all(type(v) is int and v % 4 == 0 for v in c2) and
             0 <= c2[0] < c2[1] < c2[2] < c2[3] < 0x800, "gfx.c2_layout: four rising multiples of 4 below 0x800")
        need(re.fullmatch(r"auto|\d{1,4}\.\d{1,5}", cfg["gfx"]["nvn_version"]),
             "gfx.nvn_version must be \"auto\" or two numbers in quotes, such as \"55.15\"")
        for s in cfg["services"]["absent"]:
            need(isinstance(s, str) and re.fullmatch(r"[A-Za-z0-9:_-]{1,8}", s),
                 f"services.absent: {s!r} is not a service name")
        for s in cfg["lift"]["allow_missing"]:
            need(isinstance(s, str), f"lift.allow_missing: {s!r} is not a symbol's name")
        for s in "ps4", "shaders":
            for k, v in cfg[s]["env"].items():
                need(re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", k), f"{s}.env: '{k}' is not a variable's name")
                need(isinstance(v, (str, int, float)) and not re.search(r"[\x00-\x1f\x7f]", str(v)),
                     f"{s}.env: {k} must be a one-line string or a number")
                cfg[s]["env"][k] = str(int(v) if isinstance(v, bool) else v)       # the runtime's yes and no: 1 and 0
        for k, v in cfg["settings"].items():
            need(re.fullmatch(r"[a-z0-9_]+", k) and isinstance(v, str) and "\n" not in v,
                 f"settings.{k} must be a one-line string")
        return cfg

    def _check_build(self):
        """Commands replace what has the same name in the build folder, so nothing of the user's or of another project
        may lie there."""
        build, root = self.build.resolve(), self.root.resolve()

        def need(ok, why):
            if not ok:
                raise ProjectError(f"paths.build is {build}: {why}. Name a folder of its own for this project")
        need(not root.is_relative_to(build), "the project itself is in it")
        need(not TOOLKIT.is_relative_to(build), "NX2Jaguar itself is in it")
        for key in "exefs", "romfs", "control", "dlc":
            if self.cfg["paths"][key]:
                given = self._at(self.cfg["paths"][key]).resolve()
                need(not given.is_relative_to(build), f"paths.{key} is in it")
                need(key != "romfs" or not build.is_relative_to(given), "it would become a part of the RomFS")
        try:
            owner = json.loads((build / OWNER).read_text(encoding="utf-8"))
            other = (build / owner["project"]).resolve()
            need(other == root or owner["id"] == self.id and not (other / "game.toml").is_file(),
                 f"it belongs to the project '{owner['id']}' in {other} ({OWNER} in it says so)")
        except (OSError, ValueError, KeyError, TypeError):        # new, or from before there was this file
            early = OWNER, OWNER + ".tmp", "shaders", "library"      # records or an order file may be there first
            need(not build.is_dir() or (build / "gen/project.json").is_file() or
                 all(p.name in early for p in build.iterdir()), "it holds files that nx2j did not make")

    # ---- paths
    @property
    def id(self):
        return self.cfg["game"]["id"]

    def build_ids(self):
        """{module: build ID} of [modules]."""
        return {name: str(v).lower() for name, v in self.cfg["modules"].items()}

    @property
    def build(self):
        return self._at(self.cfg["paths"]["build"])

    def _at(self, p):
        return Path(os.path.normpath(self.root / native_path(p)))

    def path(self, key):
        """The absolute path for a key of [paths], of the build folder's table, or for an optional input (None when
        it is absent): romfs, control, dlc, icon, boot_fixes, gfx_fixes, shader_fixes, native, intro (the toolkit's
        assets have some)."""
        paths = self.cfg["paths"]
        optional = {"romfs": paths["romfs"], "control": paths["control"], "dlc": paths["dlc"], "icon": self.cfg["ps4"]["icon"],
                    "boot_fixes": self.cfg["boot"]["fixes"], "gfx_fixes": self.cfg["gfx"]["fixes"],
                    "shader_fixes": self.cfg["shaders"]["fixes"],
                    "native": self.cfg["lift"]["native"], "intro": self.cfg["boot"]["intro"]}
        if key in optional:
            if not optional[key]:
                return None
            p = self._at(optional[key])
            if key == "intro" and not p.exists():
                p = TOOLKIT / "assets" / native_path(optional[key])
            if key.endswith(("fixes", "native")) and not p.is_file():
                raise ProjectError(f"game.toml names {p}, which does not exist")
            if key in ("boot_fixes", "gfx_fixes") and any((TOOLKIT / d / p.name).exists()
                                                          for d in ("runtime", "runtime/gfx")):
                raise ProjectError(f"{p}: the runtime has a file of this name itself, and the compiler would take that "
                                   "one; give yours another")
            return p if p.exists() else None
        if key == "build":
            return self.build
        if paths.get(key):
            return self._at(paths[key])
        if key in BUILT:
            return self.build / BUILT[key]
        raise KeyError(key)

    def replaced(self, key):
        """Whether [paths] names an existing tree for this built thing."""
        return bool(self.cfg["paths"].get(key))

    def output(self, key):
        """The path for writing a built thing. What [paths] names is somebody's finished tree: only ever read."""
        if self.replaced(key):
            raise ProjectError(f"[paths] names a finished '{key}' ({self.path(key)}), which nx2j only reads; "
                               "take that line out of the project to make its own")
        return self.path(key)

    def modules(self):
        """[{name, base, size}] of the lift, in layout order; [] before one."""
        f = self.path("lifted") / "layout.json"
        if not f.is_file():
            return []
        return [{"name": m["name"], "base": int(m["base"], 16), "size": int(m["size"], 16)}
                for m in json.loads(f.read_text())]

    def program_id(self):
        """The program ID: game.toml's, else main.npdm's (ACI0 +0x10), else 0."""
        if self.cfg["game"]["program_id"]:
            return int(self.cfg["game"]["program_id"], 16)
        f = self.path("exefs") / "main.npdm"
        if f.is_file():
            d = f.read_bytes()
            if len(d) >= 0x80 and d[:4] == b"META":
                aci = struct.unpack_from("<I", d, 0x70)[0]
                if aci and d[aci:aci + 4] == b"ACI0" and len(d) >= aci + 0x18:
                    return struct.unpack_from("<Q", d, aci + 0x10)[0]
        return 0

    def nvn_version(self):
        """((major, minor), why) of the NVN driver the runtime stands for: gfx.nvn_version, else what the driver in the
        program's own sdk says of itself, else NVN_ASSUMED. why is not "" when a driver is there that cannot be told."""
        given = self.cfg["gfx"]["nvn_version"]
        if given != "auto":
            return tuple(map(int, given.split("."))), ""
        if self._nvn is None:
            self._nvn = self._read_nvn_version()
        return self._nvn

    def _read_nvn_version(self):
        from . import exefs, nvn_driver          # (they import this module)
        file, record = self.path("exefs") / "sdk", self.path("gen") / "nvn_driver.json"
        try:
            header = exefs.read_header(file) if file.is_file() else None
            if not header:
                return NVN_ASSUMED, ""
            try:
                known = json.loads(record.read_text(encoding="utf-8"))
                if known["build_id"] == header.build_id:
                    major, minor = map(int, known["version"].split("."))
                    return (major, minor), ""
            except (OSError, ValueError, KeyError, TypeError, AttributeError):
                pass
            module = exefs.load(header)
        except ProjectError as e:
            return NVN_ASSUMED, str(e)
        version = nvn_driver.version(module)
        if not version:
            return NVN_ASSUMED, nvn_driver.why_not(module)
        if record.parent.is_dir():               # only read anew for another sdk
            _put(record, (json.dumps({"build_id": header.build_id, "version": "%d.%d" % version}) + "\n").encode())
        return version, ""

    # ---- generated files
    def macros(self):
        """The generated profile header's macros, in order: (name, C text)."""
        c = self.cfg
        g, b, p, x = c["game"], c["boot"], c["ps4"], c["gfx"]
        out = []

        def text(name, s):
            esc = "".join(ch if 32 <= ord(ch) < 127 and ch not in '"\\?' else
                          "".join(f"\\{b:03o}" for b in ch.encode()) for ch in s)
            out.append((name, f'"{esc}"'))

        def num(name, v):
            out.append((name, f"{v}" if -10 < v < 10 else f"{v:#x}ull" if v > 0x7FFFFFFF else f"{v:#x}"))
        size = lambda s, k: -1 if isinstance(c[s][k], str) else c[s][k]
        for name, v in (("ID", g["id"]), ("NAME", g["name"]), ("SHORT", g["short"]), ("ABOUT", g["about"])):
            text("NX_" + name, v)
        out.append(("NX_PROGRAM_ID", f"0x{int(g['program_id'] or '0', 16):016x}ull"))
        text("NX_DISPLAY_VERSION", g["display_version"])
        dev = g["device_id"] or "0" * 32
        out.append(("NX_DEVICE_ID0", f"0x{dev[:16]}ull"))
        out.append(("NX_DEVICE_ID1", f"0x{dev[16:]}ull"))
        text("NX_TITLE_ID", p["title_id"])
        text("NX_VERSION", p["version"])
        inside = p["data"] == "package"
        text("NX_GAME_DIR", "/app0" if inside else p["game_dir"])
        if inside:
            text("NX_OLD_GAME_DIR", p["game_dir"])     # where a version without them in it had the files
        text("NX_USER_DIR", p["user_dir"])
        text("NX_HOST_IMAGES", str(self.path("images")))
        text("NX_HOST_EXEFS", str(self.path("exefs")))
        text("NX_HOST_ROMFS_INDEX", str(self.path("romfs_index").parent))
        text("NX_HOST_ROMFS", str(self.path("romfs") or ""))
        text("NX_HOST_USER_DIR", str(self.path("host") / "user"))
        text("NX_HOST_INTRO", str(self.path("intro") or b["intro"]))
        num("NX_BOOT_MODE", ("auto", "nnsdk", "entry").index(b["mode"]))
        num("NX_BOOT_ENTRY_OFFSET", b["entry"])
        num("NX_MAIN_PRIORITY", b["main_priority"])
        num("NX_MAIN_CORE", b["main_core"])
        num("NX_MAIN_STACK", b["main_stack"])
        num("NX_CORES", ("free", "turns").index(b["cores"]))
        num("NX_INTRO", int(bool(b["intro"])))
        num("NX_POOL_SIZE", c["memory"]["pool"])
        num("NX_SYSTEM_RESOURCE", size("memory", "system_resource"))
        num("NX_SAVE_SIZE", size("save", "size"))
        num("NX_SAVE_JOURNAL", size("save", "journal"))
        num("NX_VIDEO_DOCKED", int(c["video"]["default"] == "docked"))
        for name, at in c["sound"]["late_pause"].items():
            text("NX_SOUND_LATE_PAUSE_MODULE", name)
            out.append(("NX_SOUND_LATE_PAUSE", ", ".join(map(hex, at))))
        num("NX_ENGINE_UE", int(g["engine"].startswith("ue")))
        text("NX_UE_HANDHELD_PROFILE", c["ue"]["handheld_profile"])
        text("NX_STREAM_FILE", c["files"]["stream"])
        num("NX_ROMFS_AHEAD_MIB", c["files"]["ahead_mib"])
        num("NX_ROMFS_CACHE_MIB", c["files"]["cache_mib"])
        num("NX_ROMFS_READ_AHEAD", int(c["files"]["read_ahead"]))
        text("NX_ABSENT_SERVICES", "," + "".join(s + "," for s in c["services"]["absent"]))
        num("NX_PRESELECTED_USER", int(c["services"]["preselected_user"]))
        text("NX_SETTING_DEFAULTS", "".join(f"{k}={v}\n" for k, v in c["settings"].items()))
        num("NX_GFX_NEW_PIPELINES", ("wait", "effects", "objects").index(x["new_pipelines"]))
        num("NX_GFX_GEOMETRY_LAYER", int(x["geometry"] == "layer"))
        num("NX_GFX_CLEAR_VOLUMES_MIB", x["clear_volumes_mib"])
        num("NX_GFX_VELOCITY_UE", int(x["framegen_velocity"] == "ue"))
        num("NX_GFX_SHADERS_IN_MEMORY", int(x["shaders_in_memory"]))
        num("NX_GFX_STRICT", int(x["strict"]))
        for key in ("boot_fixes", "gfx_fixes"):
            if self.path(key):
                text("NX_" + key.upper(), self.path(key).name)
        for name, v in zip(("COMB", "IMG", "TEX", "SAMP"), x["c2_layout"]):
            num("NX_C2_" + name, v)
        for name, v in zip(("MAJOR", "MINOR"), self.nvn_version()[0]):
            num("NX_NVN_" + name, v)
        text("NX_MENU_SMALL", c["menu"]["small"])
        text("NX_MENU_TITLE", c["menu"]["title"])
        num("NX_MENU_EMBLEM", ("none", "crystal").index(c["menu"]["emblem"]))
        return out

    def env(self):
        """The generated shell environment, as {name: text}."""
        c, p = self.cfg, self.cfg["ps4"]
        lib = {"auto": "auto", True: "1", False: "0"}[p["library_in_package"]]
        out = {"ROOT": self.root, "TOOLKIT": TOOLKIT, "BUILD": self.build, "ID": self.id, "SHORT": c["game"]["short"],
               "NAME": c["game"]["name"], "TITLE_ID": p["title_id"], "TITLE": p["title"], "LABEL": p["label"],
               "PACKAGE": p["package"], "VERSION": p["version"], "ICON": self.path("icon"), "NEO": int(p["neo"]),
               "DATA": p["data"], "GAME_DIR": p["game_dir"], "USER_DIR": p["user_dir"], "PROGRAM_ID": f"{self.program_id():016X}",
               "ROMFS": self.path("romfs"), "LIBRARY_IN_PACKAGE": lib, "REQUIRE": " ".join(p["require"]),
               "PS4_ENV": "".join(f"{k}={v}\n" for k, v in p["env"].items()),
               "MODULES": " ".join(m["name"] for m in self.modules()), "GFX": int(c["gfx"]["enabled"]),
               "JOBS": c["lift"]["jobs"], "BOOT_FIXES": self.path("boot_fixes"),
               "GFX_FIXES": self.path("gfx_fixes")}
        for key in ("exefs", "lifted", "images", "romfs_index", "library_ps4", "library_host", "host_objects",
                    "romfs_pack", "shader_pack", "pipelines", "ahead", "driver_cache"):
            out[key.upper()] = self.path(key)
        return {"NX_" + k: "" if v is None else str(v) for k, v in out.items()}

    def _claim_build(self):
        """Makes the build folder and says in it whose it is, and to git that nothing in it is to be shared."""
        self.build.mkdir(parents=True, exist_ok=True)
        whose = {"id": self.id, "project": os.path.relpath(self.root.resolve(), self.build.resolve())}
        _put(self.build / OWNER, (json.dumps(whose) + "\n").encode())
        _put(self.build / ".gitignore", b"*\n")

    def write_generated(self):
        """Writes gen/nx_profile.h, gen/nx_env.sh and gen/project.json; a file that would not change is left alone, so
        nothing is compiled again for it. Returns the folder."""
        self._claim_build()
        gen = self.path("gen")
        gen.mkdir(exist_ok=True)
        nvn, why = self.nvn_version()
        if why and self.cfg["gfx"]["enabled"]:
            print(f"nx2j: the version of the program's NVN driver is not known ({why}); {nvn[0]}.{nvn[1]} is assumed, "
                  "gfx.nvn_version sets it", file=sys.stderr)
        head = f"Made from {self.root / 'game.toml'} by nx2j; edit that instead."
        width = max(len(n) for n, _ in self.macros())
        files = {
            "nx_profile.h": f"// {head}\n#pragma once\n" +
                            "".join(f"#ifndef {n}\n#define {n} {v}\n#endif\n" if n == "NX_VERSION" else   # the package sets its own
                                    f"#define {n:<{width}} {v}\n" for n, v in self.macros()),
            "nx_env.sh": f"# {head}\n" + "".join(f"{k}={shlex.quote(v)}\n" for k, v in self.env().items()),
            "project.json": json.dumps(self.cfg, indent=1, sort_keys=True) + "\n",
        }
        for name, content in files.items():
            _put(gen / name, content.encode())
        return gen
