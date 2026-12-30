"""The program's own files, read and checked: the NSO modules of the ExeFS, main.npdm and control.nacp."""
import hashlib
import re
import struct
import sys
from dataclasses import dataclass, field

from .project import TOOLKIT, ProjectError

ORDER = ["main", *(f"subsdk{i}" for i in range(10)), "sdk"]   # the layout's order (lifter/layout.py)
SEGMENTS = ("text", "rodata", "data")
R_ABS64, R_GLOB_DAT, R_JUMP_SLOT, R_RELATIVE = 257, 1025, 1026, 1027
SHN_ABS, STB_WEAK = 0xFFF1, 2
DT_INIT, DT_FINI, DT_INIT_ARRAY, DT_INIT_ARRAYSZ = 12, 13, 25, 27
# nn::init::Start with three loader callbacks and with two: the program has the SDK's start code. The runtime calls the
# first of them that is there (runtime/boot.c).
INIT_STARTS = "_ZN2nn4init5StartEmmPFvvES2_S2_", "_ZN2nn4init5StartEmmPFvvES2_"


def lifter(name):
    """A module of lifter/ (they import each other by bare name)."""
    folder = str(TOOLKIT / "lifter")
    if folder not in sys.path:
        sys.path.insert(0, folder)
    try:
        return __import__(name)
    except ModuleNotFoundError as e:
        if e.name.split(".")[0] in ("lz4", "numpy"):
            raise ProjectError(f"Python's {e.name.split('.')[0]} is missing (Ubuntu: apt install "
                               f"python3-{e.name.split('.')[0]})") from None
        raise


@dataclass
class Header:
    """An NSO's header: what can be told without decompressing it."""
    name: str
    path: object
    build_id: str
    segments: list            # (file offset, module offset, size, stored size, compressed), text, rodata, data
    hashes: list              # the segments' SHA-256, None for one the header says not to check
    bss: int


def read_header(path):
    """The file's Header, or None when it is no NSO."""
    with open(path, "rb") as f:
        h = f.read(0x100)
    if h[:4] != b"NSO0":
        return None
    size = path.stat().st_size
    if len(h) < 0x100:
        raise ProjectError(f"{path}: the NSO header is cut off")
    flags = struct.unpack_from("<I", h, 0xC)[0]
    segments, end = [], 0
    for i, name in enumerate(SEGMENTS):
        off, mem, length = struct.unpack_from("<III", h, 0x10 + 16 * i)
        stored = struct.unpack_from("<I", h, 0x60 + 4 * i)[0]
        packed = bool(flags >> i & 1)
        if not packed and stored != length:
            raise ProjectError(f"{path}: {name} is not compressed, but its stored size is {stored:#x}, not {length:#x}")
        if off < 0x100 and stored or off + stored > size:
            raise ProjectError(f"{path}: {name} lies outside the file; the dump is cut off or damaged")
        if mem % 0x1000 or mem < end:
            raise ProjectError(f"{path}: {name} at +{mem:#x} overlaps the segment before it or is not page-aligned")
        end = mem + length
        segments.append((off, mem, length, stored, packed))
    if segments[0][1]:
        raise ProjectError(f"{path}: the code starts at +{segments[0][1]:#x}, not at 0")
    return Header(path.name, path, h[0x40:0x60].rstrip(b"\0").hex(), segments,
                  [h[0xA0 + 32 * i:0xC0 + 32 * i] if flags >> 3 + i & 1 else None for i in range(3)],
                  struct.unpack_from("<I", h, 0x3C)[0])


def scan(folder):
    """([Header] of the modules in layout order, [names of other NSO files]) of an ExeFS folder. rtld is known and
    left out: linking the modules is NX2Jaguar's own work (nx2j images)."""
    if not folder.is_dir():
        raise ProjectError(f"no ExeFS folder at {folder}")
    found, other = {}, []
    for p in sorted(folder.iterdir()):
        if not p.is_file():
            continue
        if p.name in ORDER:
            found[p.name] = read_header(p)
            if not found[p.name]:
                raise ProjectError(f"{p} is not an NSO file (an ExeFS holds them decrypted, starting with NSO0)")
        elif p.name != "rtld" and p.stat().st_size >= 0x100 and read_header(p):
            other.append(p.name)
    if "main" not in found:
        raise ProjectError(f"no module 'main' in {folder}")
    return [found[n] for n in ORDER if n in found], other


def checked_modules(project):
    """The ExeFS's module headers, after comparing them with [modules]: recompiled code and image belong to one build."""
    headers, _ = scan(project.path("exefs"))
    want, have = project.build_ids(), {h.name: h.build_id for h in headers}
    lines = "\n".join(f'{n} = "{b}"' for n, b in have.items())
    if not want:
        raise ProjectError(f"game.toml lists no [modules]. {project.path('exefs')} has:\n{lines}")
    wrong = [f"{n}: not in the ExeFS" for n in want if n not in have]
    wrong += [f"{n}: not in game.toml" for n in have if n not in want]
    wrong += [f"{n}: build ID {have[n]}, game.toml has {want[n]}" for n in have if n in want and want[n] != have[n]]
    if wrong:
        raise ProjectError(f"{project.path('exefs')} is not the build this project is for:\n  " + "\n  ".join(wrong) +
                           f"\nFor a project of this build, [modules] is:\n{lines}")
    return headers


def intact(header):
    """The file's SHA-256, after comparing every segment with the size and the hash that the header has for it."""
    block, raw = lifter("nso").lz4.block, header.path.read_bytes()
    for name, (off, _, size, stored, packed), want in zip(SEGMENTS, header.segments, header.hashes):
        data = raw[off:off + stored]
        try:
            data = block.decompress(data, uncompressed_size=size) if packed else data
            fault = f"unpacks to {len(data):#x} bytes, not {size:#x}" if len(data) != size else \
                want and hashlib.sha256(data).digest() != want and "does not have the SHA-256 its header names"
        except (block.LZ4BlockError, MemoryError, OverflowError, ValueError) as e:
            fault = f"cannot be decompressed ({e})"
        if fault:
            raise ProjectError(f"{header.path}: {name} {fault}; the dump is damaged")
    return hashlib.sha256(raw).hexdigest()


def load(header):
    """The module decompressed and parsed (lifter/nso.py's Nso), with the file's SHA-256."""
    sha256, nso = intact(header), lifter("nso")
    try:
        n = nso.Nso(str(header.path))
        n.path, n.sha256 = header.path, sha256
        return n
    except (AssertionError, IndexError, KeyError, ValueError, struct.error, RuntimeError) as e:
        raise ProjectError(f"{header.path}: cannot be read as a module with a MOD0 header "
                           f"({type(e).__name__}: {e})") from None


def place(nsos):
    """[(name, base, Nso)] for [(name, Nso)] in layout order, as lifter/layout.py places them."""
    lay = lifter("layout")
    out, base = [], lay.FIRST_BASE
    for name, n in nsos:
        out.append((name, base, n))
        base = lay.align_up(base + n.size)
    return out


def exports(mods):
    """{symbol: address} over [(name, base, Nso)]: a strong definition before a weak one, then layout order."""
    out = {}
    for weak in (False, True):
        for _, base, n in mods:
            for sym, info, shndx, value, _ in n.syms:
                if sym and shndx and (info >> 4 == STB_WEAK) == weak:
                    out.setdefault(sym, value if shndx == SHN_ABS else base + value)
    return out


def init_start(symbols):
    """The name of the nn::init::Start that the runtime calls, or None when none it knows is exported."""
    return next((s for s in INIT_STARTS if s in symbols), None)


def code_words(n):
    """The module's code as an array of instruction words."""
    import numpy                   # here, so that the doctor can say it is missing
    return numpy.frombuffer(n.image, dtype="<u4", count=n.text[1] // 4, offset=n.text[0])


@dataclass
class Npdm:
    """main.npdm: META, and ACI0 with its lists when the file has one (a bare 0x80-byte header has not)."""
    name: str
    is64: bool
    address_space: int        # 0, 2: 32 bits; 1: 36 bits; 3: 39 bits
    priority: int
    core: int
    stack: int
    system_resource: int
    complete: bool = False
    program_id: int = 0
    services: list = field(default_factory=list)
    svcs: set = field(default_factory=set)     # the system calls the program may use


def read_npdm(path):
    """The Npdm, or None without a file."""
    if not path.is_file():
        return None
    d = path.read_bytes()
    if len(d) < 0x80 or d[:4] != b"META":
        raise ProjectError(f"{path} is not a main.npdm (no META header)")
    n = Npdm(d[0x20:0x30].split(b"\0")[0].decode("utf-8", "replace"), bool(d[0xC] & 1), d[0xC] >> 1 & 7, d[0xE], d[0xF],
             struct.unpack_from("<I", d, 0x1C)[0], struct.unpack_from("<I", d, 0x14)[0])
    aci, aci_size = struct.unpack_from("<II", d, 0x70)
    if not aci:
        return n
    a = d[aci:aci + aci_size]
    if a[:4] != b"ACI0" or len(a) < 0x40:
        raise ProjectError(f"{path}: damaged (no ACI0 at {aci:#x})")
    n.complete = True
    n.program_id = struct.unpack_from("<Q", a, 0x10)[0]
    at, size, caps, caps_size = struct.unpack_from("<4I", a, 0x28)
    end = at + size
    if max(end, caps + caps_size) > len(a):
        raise ProjectError(f"{path}: damaged (its list of services or system calls is cut off)")
    while at < end:                  # service names: a length byte (bit 7: the program offers it), then the name
        k = (a[at] & 7) + 1
        if not a[at] & 0x80:
            n.services.append(a[at + 1:at + 1 + k].decode("ascii", "replace"))
        at += 1 + k
    for (w,) in struct.iter_unpack("<I", a[caps:caps + (caps_size & ~3)]):
        if w & 0x1F == 0x0F:         # an SVC mask: 24 calls from 24 * index
            n.svcs.update((w >> 29) * 24 + b for b in range(24) if w >> (5 + b) & 1)
    return n


@dataclass
class Nacp:
    name: str
    version: str
    save_size: int
    save_journal: int


def read_nacp(folder):
    """control.nacp of a control folder, or None. The name is the English one, else the first there is."""
    f = folder / "control.nacp" if folder else None
    if not f or not f.is_file():
        return None
    d = f.read_bytes()
    if len(d) < 0x4000:
        raise ProjectError(f"{f}: {len(d)} bytes, a control.nacp has 0x4000")

    def text(off, size):
        try:
            s = d[off:off + size].split(b"\0")[0].decode("utf-8")
        except UnicodeDecodeError:
            return ""
        return re.sub(r"\s+", " ", s).strip() if s.isprintable() or "\n" in s else ""
    names = [text(0x300 * i, 0x200) for i in range(16)]
    return Nacp(next(filter(None, names), ""), text(0x3060, 0x10), *struct.unpack_from("<QQ", d, 0x3080))


def icon(folder):
    """The program's icon file in a control folder, English first, or None."""
    found = sorted(folder.glob("icon_*.dat")) + sorted(folder.glob("icon.*")) if folder else []
    found.sort(key=lambda p: p.name != "icon_AmericanEnglish.dat")
    return found[0] if found else None

