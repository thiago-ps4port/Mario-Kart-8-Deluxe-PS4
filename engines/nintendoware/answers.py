"""The answers under which a shader is drawn (shaders/keys.py), as far as the game's files tell them.

  texture types      from the shader's own instructions (maxwell.py), which is what the bound texture has to be. A slot
                     that is only asked for its size has the type which another stage of the program reads it with, by
                     the name of its sampler; programs that share such a shader can give it several
  images             the type likewise. The format is the bound image's: nothing in the files says it, so the shader
                     gets an answer for each format that targets and volumes usually have (FORMATS)
  vertex attributes  integers where the shader computes with integers. That they are unsigned is what every material
                     with such an attribute says (blend indices are the only ones)
  colour outputs     floats: no archive known writes integers, and none could be told from it
  shared memory      from the control section
"""
import itertools
import struct

from shaders.keys import ANSWERS, FMT, TEX, TEX_2D, UINT

from .maxwell import CONVERTS

IMAGE, FORMAT, ATTRIBUTE, SHARED = 32, 64, 96, 136      # where they are in the answers
FORMATS = [FMT.index(f) for f in ("R8G8B8A8Unorm", "R11G11B10Float", "R16G16B16A16Float", "R8G8Unorm", "R8Unorm",
                                  "R16Float", "R32Float", "R32Uint")]
UNSURE = {None, "1d?"}                      # maxwell.py: asked for its size alone; one-dimensional or a buffer


def _elsewhere(ix, code, program, name):
    """The types with which the other stages of a program read a sampler"""
    return {t for h in program.stages if h != code for slot, n in ix.stages[h].names[2] if n == name
            for t in ix.facts[h].textures.get(slot, ())} - UNSURE


def answers(ix, code):
    """([the answers' 140 bytes, one for each way in which the programs of the files draw it], [what is not known])"""
    stage, facts = ix.stages[code], ix.facts[code]
    out, unknown, names, written = bytearray(ANSWERS), [], stage.named("samplers"), {}
    out[:32] = bytes([TEX_2D] * 32)         # as everybody answers for slots nobody asks about
    asked = []
    for slot, types in facts.textures.items():
        sure = types - UNSURE
        if len(sure) == 1:
            out[slot] = TEX.index(min(sure))
        elif sure:
            unknown.append(f"the type of texture {names.get(slot, slot)}")
        else:
            asked.append(slot)
    for slot, seen in facts.images.items():
        types = {t for t, _ in seen}
        if len(types) == 1 and types != {None}:
            out[IMAGE + slot] = TEX.index(min(types))
        if any(name in CONVERTS for _, name in seen):
            written[slot] = f"the format of image {stage.named('images').get(slot, slot)}"
    for at in facts.integers:
        out[ATTRIBUTE + at] = UINT
    struct.pack_into("<I", out, SHARED, stage.shared)
    if unknown or written and asked:
        return [], unknown + [*written.values()]
    if not asked:
        ways = []
        for given in itertools.product(FORMATS, repeat=len(written)):
            for slot, f in zip(written, given):
                out[FORMAT + slot] = f
            ways.append(bytes(out))
        return ways, [*written.values()]
    ways, silent = {}, False                # (in the programs' order)
    for p in ix.used[code]:
        way, types = bytearray(out), {slot: _elsewhere(ix, code, p, names.get(slot)) for slot in asked}
        if any(len(t) != 1 for t in types.values()):
            silent = True
            continue
        for slot, t in types.items():
            way[slot] = TEX.index(min(t))
        ways[bytes(way)] = None
    return list(ways), [f"the type of texture {names.get(slot, slot)}" for slot in asked if silent]
