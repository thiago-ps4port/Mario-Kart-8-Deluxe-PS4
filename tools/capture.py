#!/usr/bin/env python3
"""Frame captures (runtime/diag/vk_diag.inc): reads them on any PC and fetches them from the PS4.

A capture is a folder <user folder>/diag/capture_NNN/ with README.txt, final.png, shown/ (the last pictures shown before
it), passes/ (each render pass's targets), passes.txt, draws.txt and capture.ffcap (the frame, which tools/replay.sh
draws again on Linux).

  info CAPTURE                       header, chunks, sizes; checks that the file is complete
  final CAPTURE [OUT.png]            the final image out of capture.ffcap
  shown CAPTURE [OUT.png]            the pictures of shown/ on one sheet, oldest first (CAPTURE/shown.png), and when they were
  images CAPTURE [--out DIR] [--min 64]
                                     level 0, layer 0 of every captured image as PNG (HDR clamped to 0..1; formats that
                                     are not converted are named)
  draws CAPTURE                      what draws.txt says is suspicious: skipped draws, dummy binds, view mismatches,
                                     formats without a Vulkan format, logic op or alpha test not applied, hidden draws
  pull NNN... [--to DIR]             fetches captures; also hang.log, live.log, crash.log and profile* files by name
  pull --list                        the captures and profiles on the PS4

The PS4 is --ps4 HOST[:PORT] or $PS4_FTP (GoldHEN's FTP server, port 2121), the project --game DIR (default: here).
"""
import argparse
import ftplib
import os
import struct
import sys
import zlib
from itertools import accumulate
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from shaders.pack import lz4_block  # noqa: E402

# ---------------------------------------------------------------------------------------------- the file

HDR = struct.Struct("<8sII" + "I" * 8 + "IIII" + "QQ" + "64s")
HDR_NAMES = ("magic", "hsize", "version", "sz_S", "sz_tex", "sz_view", "sz_samp", "sz_treg", "sz_desc", "sz_setrt",
             "op_count", "origin_upper_left", "astc_native", "d24_native", "placed", "frame", "time_ms", "build")


class Capture:
    def __init__(self, folder):
        self.folder = folder
        path = os.path.join(folder, "capture.ffcap") if os.path.isdir(folder) else folder
        self.path = path
        self.f = open(path, "rb")
        h = self.f.read(HDR.size)
        if len(h) < HDR.size or h[:8] != b"FFCAP001":
            raise SystemExit("%s: not a capture (no FFCAP001 header)" % path)
        self.h = dict(zip(HDR_NAMES, HDR.unpack(h)))
        self.h["build"] = self.h["build"].split(b"\0")[0].decode(errors="replace")
        self.f.seek(self.h["hsize"])

    def chunks(self, load=None):
        """(tag, flags, raw size, stored size, data or None) for each chunk; data for the tags in `load`."""
        self.f.seek(self.h["hsize"])
        while True:
            hd = self.f.read(24)
            if len(hd) < 24:
                return
            tag, flags, raw, stored = struct.unpack("<4sIQQ", hd)
            tag = tag.decode(errors="replace")
            at = self.f.tell()
            data = None
            if load is not None and tag in load:
                data = self._data(flags, raw, stored)
            self.f.seek(at + stored)
            yield tag, flags, raw, stored, data

    def _data(self, flags, raw, stored):
        if not flags & 1:
            return self.f.read(raw)
        out, end = [], self.f.tell() + stored
        while self.f.tell() < end:
            k, c = struct.unpack("<II", self.f.read(8))
            b = self.f.read(c)
            out.append(b if c == k else lz4_block(b, k))
        return b"".join(out)


# ---------------------------------------------------------------------------------------------- PNG


def png_write(path, w, h, rgba):
    rows = b"".join(b"\0" + rgba[y * w * 4:(y + 1) * w * 4] for y in range(h))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(rows, 6)) + chunk(b"IEND", b""))


def png_read(path):
    """(width, height, RGB bytes) of a PNG the runtime wrote (runtime/diag/diag_png.c)"""
    with open(path, "rb") as f:
        data = f.read()
    at, parts = 8, {}
    while at < len(data):
        size, tag = struct.unpack_from(">I4s", data, at)
        if struct.unpack_from(">I", data, at + 8 + size)[0] != zlib.crc32(data[at + 4:at + 8 + size]):
            raise SystemExit("%s: damaged" % path)
        parts[tag] = data[at + 8:at + 8 + size]
        at += 12 + size
    w, h, *kind = struct.unpack(">IIBBBBB", parts[b"IHDR"])
    if kind != [8, 2, 0, 0, 0]:
        raise SystemExit("%s: not one of the runtime's pictures" % path)
    raw, n, rows, above = zlib.decompress(parts[b"IDAT"]), 3 * w, [], bytes(3 * w)
    for y in range(h):
        kind, row = raw[y * (n + 1)], raw[y * (n + 1) + 1:(y + 1) * (n + 1)]
        if kind == 1:     # the difference to the pixel on the left
            out = bytearray(n)
            for c in range(3):
                out[c::3] = bytes(x & 255 for x in accumulate(row[c::3]))
            row = bytes(out)
        elif kind == 2:   # to the row above
            row = bytes((a + b) & 255 for a, b in zip(row, above))
        rows.append(row)
        above = row
    return w, h, b"".join(rows)


def half(u):
    s, e, m = u >> 15, (u >> 10) & 31, u & 1023
    v = (m / 1024.0) * 2.0 ** -14 if e == 0 else float("inf") if e == 31 else (1 + m / 1024.0) * 2.0 ** (e - 15)
    return -v if s else v


def u8(x):
    return 0 if x != x or x <= 0 else 255 if x >= 1 else int(x * 255 + 0.5)


def uf11(u, mb):   # unsigned float (R11G11B10F): 5-bit exponent, mb-bit mantissa
    e, m = u >> mb, u & ((1 << mb) - 1)
    if e == 0:
        return (m / float(1 << mb)) * 2.0 ** -14
    return (1 + m / float(1 << mb)) * 2.0 ** (e - 15)


# VkFormat values
VKF = {37: "R8G8B8A8_UNORM", 43: "R8G8B8A8_SRGB", 44: "B8G8R8A8_UNORM", 50: "B8G8R8A8_SRGB", 9: "R8_UNORM",
       16: "R8G8_UNORM", 97: "R16G16B16A16_SFLOAT", 122: "B10G11R11_UFLOAT", 64: "A2B10G10R10_UNORM",
       76: "R16_SFLOAT", 100: "R32_SFLOAT", 126: "D32_SFLOAT", 124: "D16_UNORM", 130: "D32_SFLOAT_S8_UINT",
       83: "R16G16_SFLOAT", 103: "R32G32_SFLOAT", 109: "R32G32B32A32_SFLOAT"}


def to_rgba8(fmt, w, h, b):
    n = w * h
    out = bytearray(n * 4)
    if fmt in (37, 43):
        out[:] = b[:n * 4]
    elif fmt in (44, 50):
        for i in range(n):
            out[4 * i:4 * i + 4] = bytes((b[4 * i + 2], b[4 * i + 1], b[4 * i], b[4 * i + 3]))
    elif fmt == 9:
        for i in range(n):
            out[4 * i:4 * i + 4] = bytes((b[i], b[i], b[i], 255))
    elif fmt == 16:
        for i in range(n):
            out[4 * i:4 * i + 4] = bytes((b[2 * i], b[2 * i + 1], 0, 255))
    elif fmt == 97:
        v = struct.unpack("<%dH" % (n * 4), b[:n * 8])
        for i in range(n):
            out[4 * i:4 * i + 4] = bytes(u8(half(v[4 * i + k])) for k in range(4))
    elif fmt == 83:
        v = struct.unpack("<%dH" % (n * 2), b[:n * 4])
        for i in range(n):
            out[4 * i:4 * i + 4] = bytes((u8(half(v[2 * i])), u8(half(v[2 * i + 1])), 0, 255))
    elif fmt == 109:
        v = struct.unpack("<%df" % (n * 4), b[:n * 16])
        for i in range(n):
            out[4 * i:4 * i + 4] = bytes(u8(v[4 * i + k]) for k in range(4))
    elif fmt == 103:
        v = struct.unpack("<%df" % (n * 2), b[:n * 8])
        for i in range(n):
            out[4 * i:4 * i + 4] = bytes((u8(v[2 * i]), u8(v[2 * i + 1]), 0, 255))
    elif fmt == 122:
        v = struct.unpack("<%dI" % n, b[:n * 4])
        for i in range(n):
            x = v[i]
            out[4 * i:4 * i + 4] = bytes((u8(uf11(x & 0x7ff, 6)), u8(uf11(x >> 11 & 0x7ff, 6)), u8(uf11(x >> 22, 5)), 255))
    elif fmt == 64:
        v = struct.unpack("<%dI" % n, b[:n * 4])
        for i in range(n):
            x = v[i]
            out[4 * i:4 * i + 4] = bytes(((x & 1023) >> 2, (x >> 10 & 1023) >> 2, (x >> 20 & 1023) >> 2, (x >> 30) * 85))
    elif fmt in (76,):
        v = struct.unpack("<%dH" % n, b[:n * 2])
        for i in range(n):
            g = u8(half(v[i]))
            out[4 * i:4 * i + 4] = bytes((g, g, g, 255))
    elif fmt in (100, 126, 130):
        v = struct.unpack("<%df" % n, b[:n * 4])
        lo, hi = min(v), max(v)
        span = (hi - lo) or 1.0
        for i in range(n):
            g = u8((v[i] - lo) / span)
            out[4 * i:4 * i + 4] = bytes((g, g, g, 255))
    elif fmt == 124:
        v = struct.unpack("<%dH" % n, b[:n * 2])
        for i in range(n):
            g = v[i] >> 8
            out[4 * i:4 * i + 4] = bytes((g, g, g, 255))
    else:
        return None
    return bytes(out)


# ---------------------------------------------------------------------------------------------- commands


def cmd_info(folder):
    c = Capture(folder)
    h = c.h
    print("%s\n  build %s, version %d, frame %d at %.1f s" % (c.path, h["build"], h["version"], h["frame"], h["time_ms"] / 1e3))
    print("  origin upper-left %d, ASTC native %d, D24 native %d, placed pools %d" %
          (h["origin_upper_left"], h["astc_native"], h["d24_native"], h["placed"]))
    print("  struct sizes: state %d, tex_t %d, view_t %d, sampler %d, registration %d, texdesc %d, set_rt %d; %d record ops" %
          (h["sz_S"], h["sz_tex"], h["sz_view"], h["sz_samp"], h["sz_treg"], h["sz_desc"], h["sz_setrt"], h["op_count"]))
    tags, order, end, final = {}, [], False, None
    for tag, flags, raw, stored, data in c.chunks(load={"FIMG", "PAGE"}):
        t = tags.setdefault(tag, [0, 0, 0, 0])
        t[0] += 1
        t[1] += raw
        t[2] += stored
        if tag == "PAGE" and data:
            t[3] += struct.unpack_from("<I", data, 4)[0]
        if tag == "FIMG" and data:
            final = struct.unpack_from("<II", data)
        if tag not in order:
            order.append(tag)
        end |= tag == "END "
    names = {"POOL": "GPU pools", "TREG": "texture registrations", "SREG": "sampler registrations", "STAT": "replay state",
             "TEXT": "texture table", "IMAG": "images at the frame start", "PAGE": "guest memory pages",
             "SUBM": "submissions (NVN records)", "RELS": "texture releases", "FIMG": "final image", "FRAM": "presented",
             "END ": "end"}
    print("  %-5s %6s %10s %10s  %s" % ("chunk", "count", "raw MiB", "file MiB", ""))
    for tag in order:
        n, raw, stored, pages = tags[tag]
        extra = " (%d pages of 4 KiB)" % pages if tag == "PAGE" else ""
        print("  %-5s %6d %10.1f %10.1f  %s%s" % (tag, n, raw / 1048576.0, stored / 1048576.0, names.get(tag, ""), extra))
    size = os.path.getsize(c.path)
    print("  %.1f MiB on disk%s%s" % (size / 1048576.0, ", final image %dx%d" % final if final else "",
                                       "" if end else "; NO END CHUNK: the capture was cut short"))


def cmd_final(folder, out=None):
    c = Capture(folder)
    for tag, flags, raw, stored, data in c.chunks(load={"FIMG"}):
        if tag == "FIMG":
            w, h = struct.unpack_from("<II", data)
            out = out or os.path.join(os.path.dirname(c.path), "final_from_ffcap.png")
            png_write(out, w, h, data[8:8 + w * h * 4])
            print("%s: %dx%d" % (out, w, h))
            return
    raise SystemExit("no final image in %s" % c.path)


def cmd_shown(folder, out=None, columns=10):
    shown = Path(folder) / "shown"
    pictures = sorted(shown.glob("*.png"))
    if not pictures:
        raise SystemExit("no pictures in %s (diag_shown was off, or the game had just started)" % shown)
    rows, line = [], []
    for i, p in enumerate(pictures):   # half their size: 10 beside each other are 3200 pixels wide
        w, h, rgb = png_read(p)
        px = [b"".join(rgb[(y * w + x) * 3:(y * w + x) * 3 + 3] for x in range(0, w, 2)) for y in range(0, h, 2)]
        line.append(px)
        if len(line) == columns or i + 1 == len(pictures):
            line += [[bytes(len(r)) for r in px]] * (columns - len(line))
            rows += [b"".join(r) for r in zip(*line)]
            line = []
    out, w = out or os.path.join(folder, "shown.png"), len(rows[0]) // 3
    png_write(out, w, len(rows), b"".join(r[i:i + 3] + b"\xff" for r in rows for i in range(0, 3 * w, 3)))
    print((shown / "shown.txt").read_text() + "%s: %d pictures, %d in a row" % (out, len(pictures), columns))


def cmd_images(folder, outdir=None, minsize=64):
    c = Capture(folder)
    sd = c.h["sz_desc"]
    outdir = outdir or os.path.join(os.path.dirname(c.path), "images")
    os.makedirs(outdir, exist_ok=True)
    n = skipped = compressed = 0
    for tag, flags, raw, stored, data in c.chunks(load={"IMAG"}):
        if tag != "IMAG":
            continue
        addr = struct.unpack_from("<Q", data)[0]
        p = 8 + sd
        vk, w, h, d3, lv, ly, asp, smp, td, ts, blk = struct.unpack_from("<i10I", data, p)
        p += 44
        p = (p + 7) & ~7
        nbytes = struct.unpack_from("<Q", data, p)[0]
        p += 8
        if w < minsize and h < minsize:
            skipped += 1
            continue
        if not td:
            continue
        if blk:   # block-compressed (BCn / ETC2 / ASTC blocks of blk & 0xff by blk >> 8 texels): kept for the replay only
            compressed += 1
            continue
        img = to_rgba8(vk, w, h, data[p:p + w * h * d3 * td])
        name = "img_%x_%dx%d_%s.png" % (addr, w, h, VKF.get(vk, "vk%d" % vk))
        if img is None:
            print("  %s: format %s not converted" % (name, VKF.get(vk, vk)))
            continue
        png_write(os.path.join(outdir, name), w, h, img)
        n += 1
    print("%d images written to %s (%d smaller than %d px left out, %d block-compressed not converted)"
          % (n, outdir, skipped, minsize, compressed))


def cmd_draws(folder):
    path = os.path.join(folder, "draws.txt")
    lines = open(path, encoding="utf-8", errors="replace").read().splitlines()
    draw, cur = 0, None
    issues = {}
    shaders = {}
    for ln in lines:
        if ln.startswith("p") and " d" in ln[:12]:
            cur = ln
            draw += 1
            parts = ln.split()
            fs = parts[parts.index("fs") + 1] if "fs" in parts else "-"
            shaders[fs] = shaders.get(fs, 0) + 1
            if "SKIPPED" in ln:
                issues.setdefault("skipped draws", []).append(ln)
            if "HIDDEN" in ln:
                issues.setdefault("hidden by the draw inspector", []).append(ln)
            if "not applied" in ln:
                issues.setdefault("state not applied (logic op / alpha test)", []).append(ln)
            continue
        for key, what in (("dummy", "dummy binds (texture reads 0)"), ("VIEW TYPE MISMATCH", "view type mismatches"),
                          ("NO VULKAN FORMAT", "formats without a Vulkan format"), ("ASTC", "ASTC textures"),
                          ("no image yet", "textures without an image at the draw (made at the bind)")):
            if key in ln:
                issues.setdefault(what, []).append((cur or "?")[:60] + "  <- " + ln.strip())
    print("%s: %d draws, %d fragment shaders" % (path, draw, len(shaders)))
    for what, l in issues.items():
        print("\n== %s: %d" % (what, len(l)))
        for x in l[:25]:
            print("  " + x)
        if len(l) > 25:
            print("  ... %d more" % (len(l) - 25))


# ---------------------------------------------------------------------------------------------- the PS4
LOGS = ("hang.log", "live.log", "crash.log")


def names(ftp, path):
    try:
        return sorted({p.rstrip("/").split("/")[-1] for p in ftp.nlst(path)} - {".", ".."})
    except ftplib.error_perm:
        return []


def get(ftp, src, dst):
    """A file or a folder with all that is in it; returns its size"""
    try:
        ftp.cwd(src)
    except ftplib.error_perm:
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        with open(dst, "wb") as f:
            ftp.retrbinary("RETR " + src, f.write)
        n = os.path.getsize(dst)
        print("  %s (%.1f MiB)" % (src, n / 1048576.0))
        return n
    ftp.cwd("/")
    return sum(get(ftp, src + "/" + n, os.path.join(dst, n)) for n in names(ftp, src))


def cmd_pull(a):
    from nx2jaguar.project import Project, ProjectError
    from nx2jaguar_sync import connect
    if not a.ps4:
        raise SystemExit("which PS4? --ps4 HOST or PS4_FTP=HOST:2121")
    try:
        project = Project.load(a.game)
    except ProjectError as e:
        raise SystemExit("capture.py: %s" % e)
    data, to = project.cfg["ps4"]["user_dir"], a.to or str(project.build / "captures")
    with connect(a.ps4) as ftp:
        if a.list:
            for d in ("diag", "profiles"):
                for n in names(ftp, data + "/" + d):
                    print(data + "/" + d + "/" + n)
            return
        if not a.what:
            raise SystemExit("which capture? (a number, or --list)")
        for w in a.what:
            src = w if w in LOGS else "profiles/" + w if w.startswith("profile") else "diag/capture_%03d" % int(w)
            out = os.path.join(to, src.split("/")[-1])
            print("%s: %.1f MiB" % (out, get(ftp, data + "/" + src, out) / 1048576.0))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = {c: sub.add_parser(c) for c in ("info", "final", "shown", "images", "draws", "pull")}
    for c in ("info", "final", "shown", "images", "draws"):
        p[c].add_argument("capture")
    p["final"].add_argument("out", nargs="?"), p["shown"].add_argument("out", nargs="?")
    p["images"].add_argument("--out"), p["images"].add_argument("--min", type=int, default=64)
    p["pull"].add_argument("what", nargs="*"), p["pull"].add_argument("--to")
    p["pull"].add_argument("--list", action="store_true")
    p["pull"].add_argument("--game", default="."), p["pull"].add_argument("--ps4", default=os.environ.get("PS4_FTP"))
    a = ap.parse_args()
    if a.cmd == "info":
        cmd_info(a.capture)
    elif a.cmd == "final":
        cmd_final(a.capture, a.out)
    elif a.cmd == "shown":
        cmd_shown(a.capture, a.out)
    elif a.cmd == "images":
        cmd_images(a.capture, a.out, a.min)
    elif a.cmd == "draws":
        cmd_draws(a.capture)
    else:
        cmd_pull(a)


if __name__ == "__main__":
    main()
