"""The NVN driver in a program's own SDK: which version it is, read from its code.

The driver keeps the names of its procs (without "nvn") in one sorted block of strings, and tables of their functions in
the same order. What it answers for its major and minor version comes from following nvnDeviceGetInteger's few
instructions with the symbolic values of the lifter (lifter/jumptables.py). Known drivers: 53.311 and 55.15.
"""
import re
from types import SimpleNamespace

from . import exefs

NAME = rb"[A-Z][A-Za-z0-9]{3,80}\0"
ANCHOR = b"\0DeviceGetInteger\0DeviceGetProcAddress\0"
MIN_PROCS = 200
MAX_STEPS = 400


def procs(nso):
    """[{name: offset of its function}] for the driver's proc tables, [] when the module has none of a known form."""
    image = bytes(nso.image)
    first = image.find(ANCHOR) + 1
    if not first:
        return []
    while m := re.search(NAME + rb"\Z", image[max(0, first - 82):first]):       # back to the first name
        first -= len(m[0])
    names = [m[:-1].decode() for m in re.findall(NAME, re.match(rb"(?:%b)+" % NAME, image[first:first + 0x10000])[0])]
    if len(names) < MIN_PROCS or names != sorted(names):
        return []
    start, size = nso.text
    code = {at: to for at, kind, _, to in nso.relocs if kind == exefs.R_RELATIVE and start <= to < start + size}
    return [{n: code[at + 8 * i] for i, n in enumerate(names)}
            for at in code if at - 8 not in code and all(at + 8 * i in code for i in range(len(names)))]


def answer(nso, function, what):
    """What nvnDeviceGetInteger stores for the constant `what`, None when that cannot be told."""
    jt = exefs.lifter("jumptables")
    image = bytes(nso.image)

    def read(at, n, signed=False):
        return int.from_bytes(image[at:at + n], "little", signed=signed)
    mod = SimpleNamespace(base=0, nso=nso, read=read)
    st, pc, back = jt._State(), function, None   # back: where to go on after the inner function, its caller's x19-sp
    out = st.regs[2]
    st.set(1, 32, jt.C(what, 32))
    for _ in range(MAX_STEPS):
        w = read(pc, 4)
        to = jt._branch_target(w, pc)
        if jt._is_call(w):
            if back or (w & 0xFC000000) != 0x94000000:
                st.call()
                pc += 4
            else:
                back = pc + 4, st.regs[19:]
                pc += jt.sext(w & 0x3FFFFFF, 26) * 4
        elif to is not None and (w & 0xFC000000) == 0x14000000:
            pc = to
        elif to is not None:
            can = []
            for taken in True, False:
                st.conds = []
                jt._edge(st, w, taken)
                if st.conds and not jt._violated(mod, st.conds[0], []):
                    can.append(taken)
            if len(can) != 1:
                return None
            pc = to if can[0] else pc + 4
        elif jt._is_br(w):
            pc = jt._eval(mod, st.get(jt.bits(w, 5, 5), 64), [])
        elif w == 0xD65F03C0 and back:
            pc, st.regs[19:] = back
            back = None
        elif w == 0xD65F03C0:
            v = st.load(4, False, 32, out)
            return v[1] if v[0] == "c" else None
        else:
            jt._step(st, w, pc)
            pc += 4
    return None


def version(nso):
    """(major, minor) of the driver in the module, None when there is none or it is not recognised."""
    unknown, said = exefs.lifter("jumptables")._Unknown, set()
    for table in procs(nso):               # (a second one belongs to the driver's checking layer, which asks a device)
        try:
            said.add(tuple(answer(nso, table["DeviceGetInteger"], what) for what in (0, 1)))
        except (IndexError, unknown):
            pass
    said = {v for v in said if None not in v}
    return said.pop() if len(said) == 1 else None


def why_not(nso):
    """Why version() has nothing to say of the module's driver, "" when it has none."""
    if ANCHOR not in nso.image:
        return ""
    return "its version is not where it is known to be" if procs(nso) else "its table of procs has another form"
