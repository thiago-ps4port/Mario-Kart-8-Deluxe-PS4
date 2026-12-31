"""nx2j package: the PS4 package, and the list of files to copy to the console.

This chooses and checks everything that goes in; ps4/build.sh compiles the eboot and makes the package. With ps4.data =
"beside" the game's own files are copied to ps4.game_dir on the console once, and the package stays small; with "package"
they are in it: the RomFS as nx2j pack puts it together, the library and the images compressed. <build>/ps4/upload/ lists
what the console needs.
"""
import functools
import hashlib
import mmap
import os
import re
import shlex
import shutil
import struct
import subprocess
import time
from pathlib import Path
from urllib.parse import quote

from . import build, buttons, order, pack, romfs
from .exefs import checked_modules
from .library import up_to_date
from .project import TOOLKIT, ProjectError

HELP = "the PS4 package and the list of files to copy"
IN_PACKAGE_MAX = 64 << 20      # library_in_package = "auto": a library below this goes into the package
SAMPLE_ICON = "samples/dialogs/sce_sys/icon0.png"
say = functools.partial(print, flush=True)   # (in order with what build.sh prints)


def arguments(parser):
    parser.add_argument("--variant", choices=("gfx", "nogfx"), help="with or without graphics (default: gfx.enabled)")
    parser.add_argument("--version", metavar="XX.YY", help="the package's version (default: ps4.version)")
    parser.add_argument("--stage-only", action="store_true", help="stop before the package itself is made")


def run(project, args):
    version = args.version or project.cfg["ps4"]["version"]
    if not re.fullmatch(r"[0-9]{2}\.[0-9]{2}", version):
        raise ProjectError(f"--version is '{version}'; use XX.YY")
    gfx = args.variant == "gfx" if args.variant else project.cfg["gfx"]["enabled"]
    project.write_generated()
    data = game_data(project)
    out = project.path("ps4")
    files = {"nx2j.id": _write(out / "app0/nx2j.id", data_id(project, data)),
             "sce_sys/icon0.png": icon(project, out / "app0/icon0.png"),
             "env.txt": _write(out / "app0/env.txt", env_txt(project, gfx))}
    files |= program_files(project, out / "app0/exefs")
    if pictures := buttons.ensure(project):
        files["buttons.bin"] = pictures
    if film := project.path("intro"):
        files["intro.film"] = film
    elif film := project.cfg["boot"]["intro"]:
        say(f"without intro.film: no {film} in the project or in {TOOLKIT / 'assets'}")
    env = dict(os.environ)
    if gfx:
        env["PS4_MESA_BUILD"] = str(driver := driver_build())
        files |= shader_files(project, driver)
    whole = project.cfg["ps4"]["data"] == "package"
    inside = whole or library_inside(project, data)
    if whole:
        files |= whole_game(project, data, out / "app0")
    elif inside:
        files["game_full.so"] = data["game_full.so"][0]
    listed = _write(out / "app0/files.txt", "".join(f"{to}\t{file}\n" for to, file in files.items()))
    subprocess.run(["bash", str(TOOLKIT / "ps4/build.sh"), str(project.path("gen") / "nx_env.sh"),
                    "gfx" if gfx else "nogfx", version, str(listed), "stage" if args.stage_only else "package"],
                   check=True, env=env)
    if args.stage_only:
        return
    if whole:
        name = f"{project.cfg['ps4']['package']}-{'gfx' if gfx else 'nogfx'}-v{version}.pkg"
        upload_list(project, {}, version, True, out / f"v{version}" / name)
    else:
        upload_list(project, data, version, inside)


def _write(path, content):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(content if isinstance(content, bytes) else content.encode())
    return path


# ---- the game's data: the library and the module images
def game_data(project):
    """{name: (file, size, SHA-256)} of the library and the images. All are of the lift, and the lift is of the build in
    the ExeFS: the console compares only with what is written here."""
    build.lifted(project)
    checked_modules(project)
    modules, made, facts = project.modules(), build.lift_record(project), build.images(project)
    if not (project.path("lifted") / "layout.h").is_file():
        raise ProjectError(f"no layout.h in {project.path('lifted')} (nx2j lift)")
    library = project.path("library_ps4")
    if not library.is_file():
        raise ProjectError(f"no game library at {library} (nx2j library ps4)")
    window = int(re.search(r"#define LIB_WINDOW \((\d+)ull << 20\)", (TOOLKIT / "ps4/full_library.c").read_text())[1])
    span, game, lift = library_facts(library)
    if span > window << 20:
        raise ProjectError(f"{library} needs {span >> 20} MiB of address space, the runtime has {window} MiB for it "
                           "(ps4/full_library.c LIB_WINDOW)")
    if game not in (None, project.id):
        raise ProjectError(f"{library} is the library of '{game}', this project is '{project.id}' (nx2j library ps4)")
    if made and lift != made["id"] and (lift or not project.replaced("library_ps4")):
        raise ProjectError(f"{library} was not made from the code in {project.path('lifted')} (nx2j library ps4)")
    if not project.replaced("library_ps4") and not up_to_date(project, "ps4"):
        raise ProjectError(f"{library} is older than a native routine, a header or the link order it is made from "
                           "(nx2j library ps4)")
    if not (made and lift and facts and all(f.get("nso") for f in facts.values())):
        say("not checked: a finished tree that [paths] names does not tell which lift the library or the images are of")
    found = {"game_full.so": library}
    for m in modules:
        image = project.path("images") / m["name"]
        if not image.is_file():
            raise ProjectError(f"no image of {m['name']} at {image} (nx2j images)")
        if image.stat().st_size > m["size"]:
            raise ProjectError(f"{image} is larger than the lift's layout gives {m['name']}: make both again")
        found["images/" + m["name"]] = image
    data = {}
    for name, file in found.items():
        with file.open("rb") as f:
            data[name] = (file, file.stat().st_size, hashlib.file_digest(f, "sha256").hexdigest())
        if facts and name.startswith("images/") and data[name][2] != facts.get(name[7:], {}).get("sha256"):
            raise ProjectError(f"{file} is not the image that images.json beside it tells of (nx2j images)")
    return data


def library_facts(file):
    """(bytes of address space it spans, the project ID and the lift it was made for, None where it does not tell) of
    game_full.so."""
    with file.open("rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        if d[:6] != b"\x7fELF\x02\x01" or struct.unpack_from("<HH", d, 16) != (3, 62):
            raise ProjectError(f"{file} is not an x86-64 shared object")
        table, count = struct.unpack_from("<Q", d, 32)[0], struct.unpack_from("<H", d, 56)[0]
        heads = [struct.unpack_from("<IIQQQQQQ", d, table + 56 * i) for i in range(count)]
        loads = [(va, off, filesz, memsz) for kind, _, off, va, _, filesz, memsz, _ in heads if kind == 1]

        def at(va):
            return next(off + va - v for v, off, filesz, _ in loads if v <= va < v + filesz)
        dyn, where = {}, next(off for kind, _, off, *_ in heads if kind == 2)
        while (entry := struct.unpack_from("<qQ", d, where))[0]:
            dyn[entry[0]], where = entry[1], where + 16
        names, symbols, said = at(dyn[5]), at(dyn[6]), {}
        for i in range(struct.unpack_from("<I", d, at(dyn[4]) + 4)[0]):
            name, value = struct.unpack_from("<I4xQ", d, symbols + 24 * i)
            if d[names + name:names + name + 11] in (b"nx_game_id\0", b"nx_lift_id\0"):
                said[d[names + name:names + name + 10]] = d[at(value):d.find(b"\0", at(value))].decode()
        return max(va + memsz for va, _, _, memsz in loads), said.get(b"nx_game_id"), said.get(b"nx_lift_id") or None


def library_inside(project, data):
    want = project.cfg["ps4"]["library_in_package"]
    return data["game_full.so"][1] < IN_PACKAGE_MAX if want == "auto" else want


def whole_game(project, data, made):
    """ps4.data = "package": the library and the images compressed, and the RomFS as a few large files."""
    files = {name + ".ffz": compressed(project, made, name, *facts) for name, facts in data.items()}
    if project.path("romfs"):
        folder = pack.ensure(project)
        files |= {"romfs/" + file.name: file for file in (folder / pack.INDEX, *pack.parts(folder))}
    return files


def data_id(project, data):
    """nx2j.id: what the console compares the uploaded files with (ps4/data_id.c)."""
    return f"game {project.id} {project.program_id():016X}\n" + \
        "".join(f"file {sha} {size} {name}\n" for name, (_, size, sha) in data.items())


# ---- small files of the package
def program_files(project, made):
    """The program's own small files: NSO headers, main.npdm, control.nacp, the RomFS index, self-test data."""
    exefs, files = project.path("exefs"), {}
    for m in project.modules():
        nso = exefs / m["name"]
        if not nso.is_file():
            raise ProjectError(f"no {m['name']} in {exefs}")
        with nso.open("rb") as f:
            files["exefs/" + m["name"]] = _write(made / m["name"], f.read(4096))   # only the header is read
    control, root, index = project.path("control"), project.path("romfs"), project.path("romfs_index")
    selftest = project.path("host") / "ipc_ref/conformance.bin"
    if not index.is_file():
        raise ProjectError(f"no RomFS index at {index} (nx2j images)")
    if changed := romfs.differences(index, root):   # without a RomFS too: the index may be of one that is gone
        raise ProjectError(f"the RomFS changed after its index was made (nx2j images): {', '.join(changed[:5])}" +
                           (f" and {len(changed) - 5} more" if len(changed) > 5 else ""))
    files["romfs/romfs_index.bin"] = index
    if (known := project.path("romfs_order")).is_file():
        order.read(known, order.belongs_to(index))
        files["romfs/romfs_order.bin"] = known
    elif root and project.cfg["files"]["ahead_mib"]:
        say("no list of the order in which the program reads its files (nx2j order): the console learns it as it plays")
    if not root:
        say("no RomFS: the program gets an empty one")
    add_ons = romfs.add_ons(project.path("dlc"), made.parent / "dlc-images")
    files |= {"dlc/" + name: file for name, file in add_ons.items()}
    if add_ons:
        say(f"add-on content: {', '.join(name.removesuffix('.romfs') for name in add_ons)}")
    for to, file, without in (
            ("exefs/main.npdm", exefs / "main.npdm", "[boot] in game.toml gives the main thread"),
            ("exefs/control.nacp", control and control / "control.nacp", "version and save sizes are the defaults"),
            ("ipc/conformance.bin", selftest, None)):
        if file and file.is_file():
            files[to] = file
        elif without:
            say(f"without {to}: {without}")
    return files


def env_txt(project, gfx):
    c = project.cfg
    text = (TOOLKIT / "ps4/env.txt.example").read_text(encoding="utf-8")
    for mark, value in (("NAME", c["game"]["name"]), ("USER_DIR", c["ps4"]["user_dir"]),
                        ("GAME_DIR", "/app0" if c["ps4"]["data"] == "package" else c["ps4"]["game_dir"])):
        text = text.replace(f"@{mark}@", value)
    if c["ps4"]["env"]:   # before the defaults: the first line for a key counts
        text += "\n# from game.toml\n" + "".join(f"{k}={v}\n" for k, v in c["ps4"]["env"].items())
    if gfx:
        # NX2J_GFX_PLACED=0 is the copying path: placed maps over the runtime's direct memory are not proven on a console.
        text += "\n# gfx package defaults\nNX2J_NVN=vulkan\nNX2J_GFX_PLACED=0\n"
    return text


def given_icon(project):
    """The file ps4.icon names, checked, or None."""
    given, file = project.cfg["ps4"]["icon"], project.path("icon")
    if not given:
        return None
    if not file:
        raise ProjectError(f"ps4.icon names {project.root / given}, which does not exist")
    with file.open("rb") as f:
        head = f.read(26)
    if head[:8] != b"\x89PNG\r\n\x1a\n" or len(head) < 26 or struct.unpack(">II2B", head[16:]) != (512, 512, 8, 2):
        raise ProjectError(f"{file} must be a 512x512 PNG with 24 bits a pixel and no alpha")
    return file


def icon(project, made):
    """A 512x512 PNG without alpha (the console shows nothing else): the project's, the program's own, or the sample."""
    if file := given_icon(project):
        return file
    control = project.path("control")
    own = sorted(control.glob("icon_*.dat"), key=lambda p: ("AmericanEnglish" not in p.name, p.name)) if control else []
    why = "the program has none"
    if own:
        try:
            from PIL import Image
            made.parent.mkdir(parents=True, exist_ok=True)
            with Image.open(own[0]) as im:
                im.convert("RGB").resize((512, 512), Image.LANCZOS).save(made, "PNG")
            return made
        except ImportError:
            why = f"converting {own[0].name} needs Pillow (python3-pil)"
    say(f"icon: the toolchain's sample ({why}; ps4.icon names another)")
    return Path(os.environ.get("OPENORBIS", "/opt/pacbrew/ps4/openorbis")) / SAMPLE_ICON


# ---- graphics
def driver_build():
    """The Mesa build folder the eboot links: $NX2J_MESA_BUILD, ~/nx2j-mesa/build, or the kit's own."""
    if os.environ.get("NX2J_MESA_BUILD"):
        return Path(os.environ["NX2J_MESA_BUILD"]).resolve()
    ours = Path.home() / "nx2j-mesa/build"
    if ours.is_dir():
        return ours
    say("driver: the kit's own, without ps4/driver.patch (no ~/nx2j-mesa/build)")
    return Path(os.environ.get("PSB", Path.home() / "ps4kit-build")) / "build/mesa"


def shader_files(project, driver):
    """The shader pack and what is made from it. A file that ps4.require names must be there and fit the others; any
    other one is left out with a line."""
    need, files = project.cfg["ps4"]["require"], {}

    def without(key, why, how):
        if key in need:
            raise ProjectError(f"{why} ({how}; ps4.require in game.toml asks for it)")
        say(f"without {key}: {why} ({how})")
    for key, to, how in (("shader_pack", "shaders.pack", "nx2j shaders pack"),
                         ("pipelines", "pipelines.nxj", "nx2j shaders pipelines"),
                         ("ahead", "pipelines.nxa", "nx2j shaders ahead")):
        if project.path(key).is_file():
            files[to] = project.path(key)
        else:
            without(key, f"no {project.path(key)}", how)
    cache = str(project.path("driver_cache"))
    if why := cache_problem(cache, files, driver):
        without("driver_cache", why, "nx2j shaders driver-cache")
    else:
        for end in (".foz", "_idx.foz", "-more.foz", "-more_idx.foz", "-own.db", "-own.idx"):
            if os.path.isfile(cache + end):
                files["driver-cache" + end] = Path(cache + end)
    return files


def cache_problem(cache, files, driver):
    """Why the driver cache cannot go into the package, or None. <cache>.txt says what it was made from."""
    if not all(os.path.isfile(cache + end) for end in (".foz", "_idx.foz", ".txt")):
        return f"no driver cache at {cache}.foz"
    if "shaders.pack" not in files or "pipelines.nxj" not in files:
        return "a driver cache needs its shader pack and pipelines beside it"
    made = dict(line.split(" ", 1) for line in Path(cache + ".txt").read_text().splitlines() if " " in line)

    def sha(*names):
        h = hashlib.sha256()
        for name in names:
            h.update(Path(name).read_bytes())
        return h.hexdigest()
    code = subprocess.run(["bash", str(TOOLKIT / "shaders/driver_pc/build.sh"), str(driver), "sum"], check=True,
                          stdout=subprocess.PIPE, text=True).stdout.strip()
    if made.get("driver") != code:
        return f"{cache}.foz was made by other driver code than {driver}"
    if made.get("shaders") != sha(files["shaders.pack"]) or made.get("recipes") != sha(files["pipelines.nxj"]):
        return f"{cache}.foz was made from other shaders or pipelines than the package's"
    more = [cache + "-more.foz", cache + "-more_idx.foz"] if os.path.isfile(cache + "-more.foz") else []
    own = [cache + "-own.db", cache + "-own.idx"] if os.path.isfile(cache + "-own.db") else []
    if made.get("files") != sha(cache + ".foz", cache + "_idx.foz", *more, *own):
        return f"{cache}.foz and the files beside it are not those that were made together"
    if "pipelines.nxa" in files:
        if not more:
            return f"{cache} has no -more file: the console would compile the pipelines of pipelines.nxa"
        if made.get("ahead", sha(files["pipelines.nxa"])) != sha(files["pipelines.nxa"]):   # (older ones do not say)
            return f"{cache}-more.foz was made for another pipelines.nxa"
    return None


# ---- what the console needs beside the package
def compressed(project, folder, name, file, size, sha):
    """The library or an image compressed (FFZ1) in a folder, made when the one there is not of this file."""
    packed = folder / (name + ".ffz")
    if not packed.is_file() or packed.open("rb").read(56)[24:].hex() != sha:   # the raw file's sum, in the header
        packed.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(["python3", str(TOOLKIT / "tools/ffz_pack.py"), str(file), str(packed), "--jobs",
                        os.environ.get("JOBS", str(project.cfg["lift"]["jobs"]))], check=True)
    return packed


def upload_list(project, data, version, inside, whole=None):
    """<build>/ps4/upload/: manifest.txt with every file to copy, and the same as curl uploads. The library and the images,
    compressed into this folder, and the RomFS tree; or only the package (whole) that has it all. Nothing is sent."""
    root, folder, game_dir = project.root, project.path("ps4") / "upload", project.cfg["ps4"]["game_dir"]
    lines, sends, total = [], [], 0

    def add(file, to, sha="-"):
        nonlocal total
        size, source = file.stat().st_size, os.path.relpath(file, root)
        lines.append(f"{to}\t{size}\t{sha}\t{source}")
        url = shlex.quote(quote(to))
        sends.append(f'curl --globoff --ftp-create-dirs -T {shlex.quote(source)} "$PS4_FTP"{url}')
        total += size
    for name, (file, size, sha) in data.items():
        if name == "game_full.so" and inside:
            (folder / (name + ".ffz")).unlink(missing_ok=True)
            continue
        packed = compressed(project, folder, name, file, size, sha)
        lines.append(f"# {name}.ffz: FFZ1 of {os.path.relpath(file, root)} ({size} bytes, sha256 {sha})")
        add(packed, f"{game_dir}/{name}.ffz", hashlib.sha256(packed.read_bytes()).hexdigest())
    if whole:
        shutil.rmtree(folder, ignore_errors=True)      # (compressed files of a version that had them beside it)
        add(whole, f"/data/pkg/{whole.name}", Path(f"{whole}.sha256").read_text().split()[0])
    elif tree := project.path("romfs"):
        for file in sorted(p for p in tree.rglob("*") if p.is_file()):
            add(file, f"{game_dir}/romfs/{file.relative_to(tree).as_posix()}")
    what = f"the package v{version}, which has all of the game" if whole else f"files for the PS4 beside the package v{version}"
    _write(folder / "manifest.txt",
           f"# {project.cfg['game']['name']} ({project.cfg['ps4']['title_id']}): {what}, "
           f"{time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())}. A file whose line did not change is "
           "still good.\n# destination\tbytes\tsha256\tsource (from the project's folder)\n" +
           "".join(f"{line}\n" for line in lines) + f"# total {total} bytes ({total >> 20} MiB)\n")
    script = _write(folder / "ftp_upload.sh",
                    "#!/usr/bin/env bash\n# Made by nx2j package. Not run by any build: "
                    "PS4_FTP=ftp://<console>:2121 bash ftp_upload.sh\nset -euo pipefail\n"
                    ': "${PS4_FTP:?set PS4_FTP=ftp://<console>:2121}"\n'
                    f"cd \"$(dirname \"$0\")\"/{shlex.quote(os.path.relpath(root, folder))}\n" +
                    "".join(f"{line}\n" for line in sends))
    script.chmod(0o755)
    say(f"to copy to the console: {folder / 'manifest.txt'} ({len(sends)} files, {total >> 20} MiB); as FTP uploads "
          f"(not run): {script}")
