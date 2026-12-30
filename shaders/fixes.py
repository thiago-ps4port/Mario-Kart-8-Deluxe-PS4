"""Shader fixes a project asks for (shader_fixes.json, README.md "Fixes"), and the repairs every shader gets.

The cache keeps the translator's output as it is: fixes go into the pack only.
"""
import hashlib
import json
import re

from . import ShaderError, spirv
from .keys import read

# Image formats that need StorageImageExtendedFormats: Rg32f to R8Snorm, Rg32i to R8i, Rgb10a2ui to R8ui
EXTENDED_FORMATS = {*range(6, 21), *range(25, 30), *range(34, 40)}
EXTENDED_CAPABILITY = 49
SAMPLER_BUFFER, SAMPLER_2D, SAMPLER_3D = 2, 3, 4      # texture types in a res.json
SAMPLER_ARRAY = 32                                    # the length the translator gives an array over the sampler pool


def need(ok, what):
    if not ok:
        raise ShaderError(what)


def declare_formats(spv):
    """Adds the capability the module's image formats need. The translator leaves it out for some of them."""
    formats = capable = False
    for op, a in spirv.declarations(spirv.words(spv)):
        capable |= op == spirv.CAPABILITY and a[0] == EXTENDED_CAPABILITY
        formats |= op == spirv.TYPE_IMAGE and a[7] in EXTENDED_FORMATS
    if not formats or capable:
        return spv
    return spv[:20] + spirv.pack([2 << 16 | spirv.CAPABILITY, EXTENDED_CAPABILITY]) + spv[20:]


def bound_texel_buffers(spv, res):
    """Every fetch from a texel buffer with an index outside it gives zeros instead of what lies behind the buffer. The
    sampler arrays the translator binds beside such buffers go away: a fetch has no filtering."""
    w = spirv.words(spv)
    ops, buffers, images = [], set(), set()
    int32 = boolean = bool4 = float4 = scalar = 0
    for op, a in spirv.instructions(w):
        ops.append((op, a))
        if op == 20:                                  # OpTypeBool
            boolean = a[0]
        elif op == 21 and a[1:] == (32, 1):           # OpTypeInt
            int32 = a[0]
        elif op == 22 and a[1] == 32:                 # OpTypeFloat
            scalar = a[0]
        elif op == 23 and a[2] == 4:                  # OpTypeVector
            if a[1] == boolean:
                bool4 = a[0]
            if a[1] == scalar:
                float4 = a[0]
        elif op == spirv.TYPE_IMAGE and a[2] == 5:    # Dim Buffer
            buffers.add(a[0])
        elif op == 100 and a[0] in buffers:           # OpImage
            images.add(a[1])
    need(boolean and int32 and float4 and images, "it reads no texel buffer")
    # The translator builds an OpSampledImage only to take the image out of it again with OpImage: the loaded image is
    # used as it is, which avoids an array of 32 samplers for every draw
    meta = json.loads(res)
    slots = {t["binding"] for t in meta["textures"] if t["type"] == 0 and t["array"] == SAMPLER_ARRAY}
    removed = {a[0] for op, a in ops if op == spirv.DECORATE and a[1] == 33 and a[2] in slots}
    if slots:
        need(len(removed) == len(slots), "a sampler array without a variable of its own")
        sampled, cleaned = {}, []
        for op, a in ops:
            if op in (5, spirv.DECORATE) and a[0] in removed or op == spirv.VARIABLE and a[1] in removed:
                continue
            if op in (65, 61) and a[2] in removed:    # OpAccessChain, OpLoad
                removed.add(a[1])
                continue
            if op == 86 and a[3] in removed:          # OpSampledImage
                sampled[a[1]] = a[2]
                continue
            if op == 100 and a[2] in sampled:
                need(a[0] in buffers, "a sampler array used for more than texel buffers")
                op, a = 83, (a[0], a[1], sampled.pop(a[2]))   # OpCopyObject
            cleaned.append((op, a))
        need(not sampled, "a sampler array used for more than texel buffers")
        ops = cleaned
        meta["textures"] = [t for t in meta["textures"] if t["binding"] not in slots]
        res = json.dumps(meta).encode()
    out = list(w[:5])

    def emit(op, *args):
        out.append(len(args) + 1 << 16 | op)
        out.extend(args)

    def fresh():
        out[3] += 1
        return out[3] - 1

    declared = False
    for op, a in ops:
        if op == spirv.FUNCTION and not declared:
            if not bool4:
                bool4 = fresh()
                emit(23, bool4, boolean, 4)
            zero, blank = fresh(), fresh()
            emit(46, int32, zero)                     # OpConstantNull
            emit(46, float4, blank)
            declared = True
        if op != 95 or a[2] not in images:            # OpImageFetch
            emit(op, *a)
            continue
        kind, dest, image, coord, *rest = a
        need(kind == float4, "a texel buffer that is not of floats")
        limit, valid, safe, result, mask = (fresh() for _ in range(5))
        emit(104, int32, limit, image)                # OpImageQuerySize, in texels
        emit(176, boolean, valid, coord, limit)       # OpULessThan: a negative index is too large as well
        emit(169, int32, safe, valid, coord, zero)    # OpSelect
        emit(95, kind, result, image, safe, *rest)
        emit(80, bool4, mask, valid, valid, valid, valid)
        emit(169, kind, dest, mask, result, blank)
    return spirv.pack(out), res


def texture_as_3d(spv, res, binding):
    """A texture that was translated as 2D because nobody told the translator its type, and of which the shader reads
    only the size: made 3D, with the types the module already has for another 3D texture."""
    meta = json.loads(res)
    texture = next((t for t in meta["textures"] if t["binding"] == binding), None)
    need(texture and texture["type"] == SAMPLER_2D, f"binding {binding} is not a 2D texture")
    texture["type"] = SAMPLER_3D
    w = spirv.words(spv)
    ops = list(spirv.instructions(w))
    types = {a[0]: (op, a[1:]) for op, a in ops if op in (23, spirv.TYPE_IMAGE, 27, 32)}
    same = lambda op, operands: next((i for i, t in types.items() if t == (op, operands)), 0)
    name = next((a[0] for op, a in ops if op == spirv.DECORATE and a[1] == 33 and a[2] == binding), 0)
    variable = next((a for op, a in ops if op == spirv.VARIABLE and a[1] == name), None)
    need(variable, f"binding {binding} has no variable")
    storage, sampled2 = types[variable[0]][1]
    image2, = types.get(sampled2, (0, (0,)))[1][:1]
    need(types.get(image2, (0,))[0] == spirv.TYPE_IMAGE, f"binding {binding} is an array")
    shape = types[image2][1]
    image3 = same(spirv.TYPE_IMAGE, (shape[0], 2) + shape[2:])
    sampled3 = same(27, (image3,))
    pointer3 = same(32, (storage, sampled3))
    need(image3 and sampled3 and pointer3, "the module has no 3D texture of the same kind")
    out, loaded = list(w[:5]), set()                  # loaded: values made from the variable
    for op, a in ops:
        if op == spirv.VARIABLE and a[1] == name:
            continue                                  # (it goes behind its new type)
        if op == 61 and a[2] == name:                 # OpLoad
            a = (sampled3,) + a[1:]
            loaded.add(a[1])
        elif op == 100 and a[2] in loaded:            # OpImage
            a = (image3,) + a[1:]
            loaded.add(a[1])
        elif op == 103 and a[2] in loaded:            # OpImageQuerySizeLod
            vector = types[a[0]][1]
            a = (same(23, (vector[0], 3)),) + a[1:]
            need(a[0], "the module has no vector of three integers")
        elif 86 <= op <= 98 and a[2] in loaded:       # OpSampledImage, the sampling, fetching and reading ones
            raise ShaderError(f"binding {binding} is read, not only asked for its size")
        out += [len(a) + 1 << 16 | op, *a]
        if op == 32 and a[0] == pointer3:
            out += [4 << 16 | spirv.VARIABLE, pointer3, *variable[1:]]
    return spirv.pack(out), json.dumps(meta).encode()


APPLY = {"bound_texel_buffers": (bound_texel_buffers, ()), "texture_as_3d": (texture_as_3d, ("binding",))}


class Fixes:
    """The fixes of a project's shader_fixes.json; None: no such file."""

    def __init__(self, path=None):
        self.path, self.list = path, []
        if not path:
            return
        try:
            rows = json.loads(read(path, "r"))["fixes"]
        except (KeyError, TypeError, ValueError) as e:
            raise ShaderError(f"{path}: not a list of fixes ({e})") from None
        for f in rows:
            name = f.get("name") or "a fix without a name"
            need(f.get("apply") in APPLY, f"{path}: {name}: 'apply' can be {', '.join(APPLY)}")
            extra = APPLY[f["apply"]][1]
            unknown = f.keys() - {"name", "why", "apply", "keys", "spirv_sha256", *extra}
            need(not unknown, f"{path}: {name}: unknown key '{min(unknown, default='')}'")
            need(all(k in f for k in extra), f"{path}: {name}: {f['apply']} needs {', '.join(extra)}")
            keys, sums = f.get("keys", []), f.get("spirv_sha256", [])
            need(keys or sums, f"{path}: {name}: which shaders? 'keys' or 'spirv_sha256'")
            fits = all(re.fullmatch("[0-9a-f]{16,64}", k) for k in keys)
            need(fits and all(re.fullmatch("[0-9a-f]{64}", k) for k in sums),
                 f"{path}: {name}: keys are 16 or more hex digits, sums 64")
            self.list.append({"name": name, "do": APPLY[f["apply"]][0], "with": {k: f[k] for k in extra}, "keys": keys,
                              "sums": sums, "hits": set()})

    def apply(self, key, spv, res):
        """A shader (key in hex) as it goes into the pack."""
        digest = hashlib.sha256(spv).hexdigest() if any(f["sums"] for f in self.list) else ""
        for f in self.list:
            hits = [k for k in f["keys"] if key.startswith(k)] + [k for k in f["sums"] if k == digest]
            if hits:
                f["hits"].update(hits)
                try:
                    spv, res = f["do"](spv, res, **f["with"])
                except ShaderError as e:
                    raise ShaderError(f"{self.path}: {f['name']}: does not fit shader {key[:16]}: {e}") from None
        return declare_formats(spv), res

    def report(self):
        """(one line per fix, the names of those that matched no shader)"""
        lines = []
        for f in self.list:
            lost = [k[:16] for k in f["keys"] + f["sums"] if k not in f["hits"]]
            lines.append(f"fix {f['name']}: {len(f['hits'])} of {len(f['hits']) + len(lost)} shaders" +
                         (f" (not here: {', '.join(lost)})" if lost else ""))
        return lines, [f["name"] for f in self.list if not f["hits"]]
