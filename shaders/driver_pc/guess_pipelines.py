#!/usr/bin/env python3
"""Pipelines the game may yet ask for, for the packaged driver cache only (make_driver_cache.sh): the console never
makes them in advance, but finds them compiled if a guess was right.

  guess_pipelines.py <shader pack> <recipes.nxj> <out.nxj> [--vs 20] [--states 4]

A fragment shader of the pack that no recipe uses gets the vertex shaders whose outputs cover its inputs (fewest unused
outputs first, then the ones used most) and the render states most used with the same set of colour outputs. The vertex
layout is the one other vertex shaders with the same inputs have."""
import argparse
import collections
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from shaders import recipes, spirv  # noqa: E402
from shaders.pack import Pack  # noqa: E402


def guesses(shaders, known, nvs, nstates):
    """shaders: {key: spirv.interface}; known: graphics recipes"""
    used, layouts, own = collections.Counter(), collections.defaultdict(collections.Counter), {}
    states, seen = collections.defaultdict(collections.Counter), set()
    counts = slice(recipes.NATTR, recipes.POLYGON)
    inputs = slice(recipes.ATTRIBUTES, recipes.BLENDING)
    for r in known:
        (vs, fs), s = recipes.shaders(r), recipes.state(r)
        if vs not in shaders or any(recipes.u32(s, recipes.LAYERED, 2)):   # (vertex shaders rewritten by the runtime)
            continue
        layout = s[counts], s[inputs]
        used[vs] += 1
        layouts[shaders[vs][1]][layout] += 1
        own[vs] = layout
        if fs in shaders:
            seen.add(fs)
            states[shaders[fs][2]][s[:counts.start], s[counts.stop:inputs.start], s[inputs.stop:]] += 1
    for f in sorted(k for k, v in shaders.items() if v[0] == spirv.FRAGMENT and k not in seen):
        cover = [v for v, i in shaders.items() if i[0] == spirv.VERTEX and i[2] >= shaders[f][1] and layouts[i[1]]]
        cover.sort(key=lambda v: (len(shaders[v][2] - shaders[f][1]), -used[v], v))
        for v in cover[:nvs]:
            n, streams = own.get(v) or layouts[shaders[v][1]].most_common(1)[0][0]
            for (a, b, blend), _ in states[shaders[f][2]].most_common(nstates):
                yield recipes.graphics(v, f, a + n + b + streams + blend)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("pack"), p.add_argument("recipes"), p.add_argument("out")
    p.add_argument("--vs", type=int, default=20), p.add_argument("--states", type=int, default=4)
    a = p.parse_args()
    known = [r for r in recipes.read(a.recipes) if not recipes.is_compute(r)]
    g = list(guesses({k: spirv.interface(spv) for k, spv, _ in Pack(a.pack).entries()}, known, a.vs, a.states))
    with open(a.out, "wb") as f:
        f.write(b"".join(g))
    print(f"{len(g)} guesses for {len({r[48:80] for r in g})} fragment shaders without a recipe")


if __name__ == "__main__":
    main()
