"""The list of pipelines the PS4 makes at its start (pipelines.nxj), merged from what sessions recorded.

Sources: lists (.nxj) and histories (the console's <user folder>/pipeline-v1.history, or a Linux run's). The console
also keeps the pipelines it wanted with a fragment shader the pack lacked (pipeline-missed-v1.history): once that
shader's miss record is translated and packed, they become recipes too. A compute pipeline is its shader and nothing
else, so those of the pack can be listed without anyone having seen them.
"""
from . import ShaderError, recipes, spirv
from .keys import records, write
from .pack import Pack


def translated_since(path, folders, pack):
    """The recipes of a missed history whose shader the pack has by now; its rows name the shader's miss record."""
    by_name, out, rows = {r.name: r for r in records(folders)}, [], recipes.read(path)
    for row in rows:
        name = row[48:80]
        rec = by_name.get(name.hex())
        key = name if name in pack.keys else rec and rec.key(pack.identity, pack.mask(rec.code))
        if key in pack.keys:
            out.append(row[:48] + key + row[80:])
    print(f"{path}: {len(out)} pipelines of shaders translated since, {len(rows) - len(out)} still without theirs")
    return out


def merge(out, inputs, missed=(), folders=(), pack_file=None, guesses=False):
    """Writes the list. guesses: also one recipe for every compute shader of the pack, marked as nobody's yet."""
    unique = {}
    pack = Pack(pack_file) if pack_file else None
    for path in inputs:
        unique.update(dict.fromkeys(recipes.read(path)))
    for path in missed:
        unique.update(dict.fromkeys(translated_since(path, folders, pack)))
    # A guess of an earlier list that a session has used since is in the inputs without its mark
    listed = len(unique)
    unique = {r: None for r in unique if not (recipes.is_compute(r) and r[recipes.GUESS])}
    known = len(unique)
    if guesses:
        for key, spv, _ in pack.entries():
            if spirv.model(spv) == spirv.COMPUTE and recipes.compute(key) not in unique:
                unique[recipes.compute(key, guess=True)] = None
    if not unique:
        raise ShaderError("no pipelines in " + (", ".join(map(str, inputs)) or "nothing"))
    if len(unique) > recipes.LIMIT:
        raise ShaderError(f"{len(unique)} pipelines, and the runtime reads no list of more than {recipes.LIMIT}")
    compute = sum(map(recipes.is_compute, unique))
    lost = sum(any(k and k not in pack.keys for k in recipes.shaders(r)) for r in unique) if pack else 0
    write(out, b"".join(unique))
    if listed > known and not guesses:
        print(f"left out: {listed - known} compute pipelines of the earlier lists that no session has used "
              "(--compute-guesses adds them)")
    print(f"{out}: {len(unique) - compute} graphics and {compute} compute pipelines, {len(unique) - known} of them of "
          "compute shaders no session has used yet" +
          (f"; {lost} name a shader the pack lacks and will not be made" if lost else ""))
