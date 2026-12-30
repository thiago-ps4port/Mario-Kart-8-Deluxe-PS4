#!/usr/bin/env python3
"""Makes a film for [boot] intro from numbered pictures and a WAV file.

    python tools/make_film.py PICTURES_FOLDER SOUND.wav OUT.film [--fps 60] [--crf 6] [--preset veryslow]
                              [--x264 LIBRARY] [--set key=value ...]

The pictures (PNG, 8 bits a channel, all of one size up to 1920x1080, in the order of their names) become H.264 High 10:
10 bits a sample keep a soft, dark gradient free of bands, and the runtime (runtime/intro.c) dithers them down to the
screen's 8. The stream is made to be cheap to decode: CAVLC, no loop filter, no weighted prediction, one reference. The
values are BT.709 without headroom, luma = 4 * (0..255), chroma = 512 + 4 * (-127.5..127.5).

The encoder is a libx264 this PC has, for Linux or for Windows, named with --x264 or found: the system's, or the one
that comes with OBS Studio. Needs numpy and Pillow, nothing else. The sound (16 bits, mono or stereo, any rate) becomes
48 kHz stereo.

The file, little endian: "NXFILM1\\0", u32 width, height, pictures a second, pictures, sound frames (48 kHz, 16 bits
stereo), the bytes of the index; then the index, for each picture its bytes and its sound frames (u32 each), which are
the sound to its end (the last one's: to the end of all sound); then for each picture its H.264 access unit (Annex B,
padded to 4 bytes) and its sound.
"""
import argparse
import ctypes
import ctypes.util
import os
import struct
import sys
import wave
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np
from PIL import Image

RATE = 48000
OBS = Path("C:/Program Files/obs-studio/bin/64bit")


class Plane(ctypes.Structure):
    _fields_ = [("csp", ctypes.c_int), ("planes", ctypes.c_int), ("stride", ctypes.c_int * 4),
                ("plane", ctypes.c_void_p * 4)]


class Picture(ctypes.Structure):   # the start of x264_picture_t; the rest is x264's own matter
    _fields_ = [("type", ctypes.c_int), ("qpplus1", ctypes.c_int), ("pic_struct", ctypes.c_int),
                ("keyframe", ctypes.c_int), ("pts", ctypes.c_int64), ("dts", ctypes.c_int64), ("param", ctypes.c_void_p),
                ("img", Plane), ("rest", ctypes.c_uint8 * 1024)]


class Nal(ctypes.Structure):
    _fields_ = [("ref_idc", ctypes.c_int), ("type", ctypes.c_int), ("long_startcode", ctypes.c_int),
                ("first_mb", ctypes.c_int), ("last_mb", ctypes.c_int), ("size", ctypes.c_int),
                ("payload", ctypes.c_void_p), ("padding", ctypes.c_int)]


CSP_I420, HIGH_DEPTH = 2, 0x2000


class X264:
    """libx264 through its own functions. Of x264_param_t only the fields before the video's size are taken as they lie
    in every build since 2017 (155); all else goes through x264_param_parse."""

    def __init__(self, library, width, height, preset, options):
        if not library:
            found = [ctypes.util.find_library("x264"), *(OBS.glob("libx264-*.dll") if os.name == "nt" else [])]
            library = next((p for p in found if p), None)
        if not library:
            sys.exit("no libx264 here: name one with --x264 (OBS Studio has one)")
        self.lib = lib = ctypes.CDLL(str(library))
        opener = next((getattr(lib, f"x264_encoder_open_{b}") for b in range(155, 200)
                       if hasattr(lib, f"x264_encoder_open_{b}")), None)
        if not opener:
            sys.exit(f"{library}: no x264 between builds 155 and 199")
        param = ctypes.create_string_buffer(8192)
        if lib.x264_param_default_preset(param, preset.encode(), None) < 0:
            sys.exit(f"x264 has no preset {preset}")
        struct.pack_into("<iiii", param, 28, width, height, CSP_I420, 10)
        for key, value in options:
            if lib.x264_param_parse(param, key.encode(), str(value).encode()) < 0:
                sys.exit(f"x264 does not take {key}={value}")
        if lib.x264_param_apply_profile(param, b"high10") < 0:
            sys.exit(f"{library}: no High 10")
        opener.restype = ctypes.c_void_p
        self.handle = ctypes.c_void_p(opener(param))
        if not self.handle:
            sys.exit("x264 does not start")
        self.width, self.height, self.count = width, height, 0
        lib.x264_encoder_encode.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.POINTER(Nal)),
                                            ctypes.POINTER(ctypes.c_int), ctypes.c_void_p, ctypes.c_void_p]
        lib.x264_encoder_delayed_frames.argtypes = lib.x264_encoder_close.argtypes = [ctypes.c_void_p]

    def _encode(self, picture):
        nal, n, out = ctypes.POINTER(Nal)(), ctypes.c_int(), Picture()
        size = self.lib.x264_encoder_encode(self.handle, ctypes.byref(nal), ctypes.byref(n), picture, ctypes.byref(out))
        if size < 0:
            sys.exit("x264 failed")
        return ctypes.string_at(nal[0].payload, size) if size else None

    def encode(self, planes):
        pic = Picture()
        self.lib.x264_picture_init(ctypes.byref(pic))
        pic.pts, pic.img.csp, pic.img.planes = self.count, CSP_I420 | HIGH_DEPTH, 3
        for i, p in enumerate(planes):
            pic.img.plane[i], pic.img.stride[i] = p.ctypes.data, p.strides[0]
        self.count += 1
        return self._encode(ctypes.byref(pic))

    def rest(self):
        while self.lib.x264_encoder_delayed_frames(self.handle):
            yield self._encode(None)
        self.lib.x264_encoder_close(self.handle)


def planes_of(path):
    """A picture's Y, Cb and Cr in 10 bits, the colours at half the size (the mean of four)."""
    rgb = np.asarray(Image.open(path).convert("RGB"), dtype=np.float32) * 4
    y = rgb @ np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)
    small = rgb.reshape(rgb.shape[0] // 2, 2, rgb.shape[1] // 2, 2, 3).mean(axis=(1, 3))
    ys = small @ np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)
    cb, cr = (small[..., 2] - ys) / 1.8556 + 512, (small[..., 0] - ys) / 1.5748 + 512
    return [np.ascontiguousarray(np.clip(np.rint(p), 0, 1023).astype(np.uint16)) for p in (y, cb, cr)]


def sound_of(path):
    """The WAV file as 48 kHz stereo, without the silence at its end."""
    with wave.open(str(path)) as w:
        rate, channels = w.getframerate(), w.getnchannels()
        if w.getsampwidth() != 2 or channels > 2:
            sys.exit(f"{path}: 16 bits, mono or stereo, please")
        pcm = np.frombuffer(w.readframes(w.getnframes()), dtype="<i2").reshape(-1, channels).astype(np.float64)
    pcm = np.repeat(pcm, 2, axis=1) if channels == 1 else pcm
    if rate != RATE:   # a windowed sinc at each new sample's place, 32 samples to each side
        half, cut = 32, min(1.0, RATE / rate)
        at = np.arange(int(len(pcm) * RATE / rate)) * (rate / RATE)
        first = np.floor(at).astype(np.int64) - half + 1
        padded, out = np.pad(pcm, ((half, half + 1), (0, 0))), np.zeros((len(at), 2))
        total = np.zeros(len(at))
        for k in range(2 * half):
            d = at - (first + k)
            weight = np.sinc(d * cut) * np.cos(np.clip(d / half, -1, 1) * np.pi / 2) ** 2
            out += padded[first + k + half] * weight[:, None]
            total += weight
        pcm = out / total[:, None]
    pcm = np.clip(np.rint(pcm), -32768, 32767).astype("<i2")
    heard = np.flatnonzero(np.abs(pcm).max(axis=1) > 1)
    return pcm[:heard[-1] + 1 if len(heard) else 0]


def film(width, height, fps, units, pcm):
    """The file of an access unit a picture and the sound's frames (4 bytes each)."""
    index, body, at, frames = [], [], 0, len(pcm) // 4
    for i, unit in enumerate(units):
        end = frames if i + 1 == len(units) else min(frames, (i + 1) * RATE // fps)
        unit += b"\0" * (-len(unit) % 4)   # (zeros after an access unit belong to the format)
        index.append(struct.pack("<II", len(unit), end - at))
        body += [unit, pcm[4 * at:4 * end]]
        at = end
    index = b"".join(index)
    return b"".join([b"NXFILM1\0", struct.pack("<6I", width, height, fps, len(units), frames, len(index)), index, *body])


def main():
    a = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    a.add_argument("pictures", type=Path)
    a.add_argument("sound", type=Path)
    a.add_argument("out", type=Path)
    a.add_argument("--fps", type=int, default=60)
    a.add_argument("--crf", type=float, default=6)
    a.add_argument("--preset", default="veryslow")
    a.add_argument("--x264", help="the libx264 to load")
    a.add_argument("--set", action="append", default=[], metavar="KEY=VALUE", help="another option of x264's")
    a = a.parse_args()
    files = sorted(a.pictures.glob("*.png"))
    if not files:
        sys.exit(f"{a.pictures}: no PNG files")
    width, height = Image.open(files[0]).size
    if width % 16 or height % 2 or width > 1920 or height > 1080:
        sys.exit(f"{width}x{height}: want a multiple of 16 by an even height, at most 1920x1080")
    options = [("fps", a.fps), ("crf", a.crf), ("keyint", a.fps), ("bframes", 0), ("ref", 1), ("cabac", 0),
               ("no-deblock", 1), ("weightp", 0), ("psy", 0), ("aq-mode", 3), ("fullrange", "on"),
               ("colorprim", "bt709"), ("transfer", "bt709"), ("colormatrix", "bt709"),
               *(s.partition("=")[::2] for s in a.set)]
    x264, units = X264(a.x264, width, height, a.preset, options), []
    with ThreadPoolExecutor(8) as pool:
        for first in range(0, len(files), 16):   # (not all of them in memory at once)
            for planes in pool.map(planes_of, files[first:first + 16]):
                if planes[0].shape != (height, width):
                    sys.exit(f"{files[len(units)]}: not {width}x{height}")
                units += filter(None, [x264.encode(planes)])
    units += x264.rest()
    if len(units) != len(files):
        sys.exit(f"{len(units)} access units for {len(files)} pictures")
    pcm = sound_of(a.sound)
    a.out.write_bytes(film(width, height, a.fps, units, pcm.tobytes()))
    video = sum(map(len, units))
    print(f"{a.out}: {len(units)} pictures of {width}x{height}, {a.fps} a second, {video / 1e6:.1f} MB "
          f"({video * 8 * a.fps / len(units) / 1e6:.0f} Mbit/s, the largest {max(map(len, units)) / 1e3:.0f} KB); "
          f"{len(pcm) / RATE:.2f} s of sound; {a.out.stat().st_size} bytes")


if __name__ == "__main__":
    main()
