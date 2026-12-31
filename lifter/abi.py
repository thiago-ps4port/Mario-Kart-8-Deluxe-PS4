"""Registers by the calling convention (gen.py --by-convention): what a function has to read from and write to the Cpu.

regs.py and vlocals.py know nothing about the convention: every register a function wrote goes to the Cpu before each
call and at each return, and most come back after a call. A program made by a compiler keeps to AAPCS64, so of all that
only the arguments (x0-x8, v0-v7), the results (x0, x1, v0-v3), SP and X29 have to be in the Cpu, and only those that
the callee reads. Here a function keeps every register it uses in a C local (clang then allocates host registers
for them), and

- gen.py's survey (graph(), never_return(), summary(), solve()) reads the whole program first: what each function reads of its caller (needs), which functions never return,
  and which do not keep to the convention (outside: context switches, setjmp and the like). Those are lifted as
  before, with the whole Cpu current at every sync;
- frame() drops the saves and restores of X19-X28 and D8-D15: the caller has them in host locals, nobody reads
  the Cpu's copy;
- plan() is the liveness of the rest over the function's flow, with the convention at calls and exits.

What a convention cannot promise is what the old scheme could not promise either: longjmp and the C++ unwinder.
Register sets are integers: bit n is Xn (31: SP), bit 32+n is Vn.
"""
import re

import numpy as np

import regs
import vlocals
from lifter import Insn
from regs import SP

V0 = 32
ALL = (1 << 64) - 1


def _m(*rs):
    m = 0
    for r in rs:
        m |= 1 << r
    return m


FP_, LR = 29, 30
ARGS = _m(*range(9), *range(V0, V0 + 8))            # x8: the address of a large result
RESULTS = _m(0, 1, *range(V0, V0 + 4))
SAVED = _m(*range(19, 29), *range(V0 + 8, V0 + 16))
FRAME = _m(FP_, SP)
SCRATCH = ALL & ~SAVED & ~FRAME
CTRL = re.compile(r'\b(?:if|for|while|do|switch|goto)\b')
VUSE = re.compile(r'\bv\[|\bV[A-Z0-9]+\(|\bsv_|\bsl_|\bfp_|\bFP_|\bSV_')
# sl_gen operations (runtime/simd.h lop) that read the old lanes of Vd
ACCUMULATE = re.compile(r'LOP_(?:SUQADD|USQADD|SRAI|RSRAI|SRI|SLI|ABA|ABAL|MLAL|MLSL|SQDMLAL|SQDMLSL)\b')


def bits(m):
    while m:
        b = m & -m
        yield b.bit_length() - 1
        m ^= b


def _v_use(code):
    """(read, wholly written, written) V registers of one instruction's C, as bits from V0"""
    b = vlocals.accessors(code)
    rd = kill = wr = 0
    bit = lambda n: 1 << (V0 + (n & 31))
    for m in vlocals.USES.finditer(b):
        n, a = m.group(1), vlocals._args(b, m.end() - 1)
        if n in vlocals.HELPERS:
            p = dict(zip(vlocals.HELPERS[n], a[1:]))
            for q in 'nma':
                if q in p:
                    v = vlocals._lit(p[q])
                    if v is None:
                        raise vlocals.Unsupported(p[q])
                    if v >= 0:
                        for k in range(vlocals._lit(p['len']) + 1 if n == 'sv_tbl' and q == 'n' else 1):
                            rd |= bit(v + k)
            if 't' in p:
                t, many = vlocals._lit(p['t']), vlocals._lit(p['selem']) + (vlocals._lit(p['rpt']) - 1 if 'rpt' in p else 0)
                rs = 0
                for k in range(many):
                    rs |= bit(t + k)
                if n in ('sl_ldm', 'sl_ldr'):
                    kill, wr = kill | rs, wr | rs
                else:
                    rd, wr = rd | rs, wr | (rs if n == 'sl_lds' else 0)
                continue
            d = vlocals._lit(p['d'])
            wr |= bit(d)
            if n in ('fp_op_s', 'fp_op_d', 'fp_fma_s', 'fp_fma_d', 'sv_fcvtl', 'sv_fred_s', 'sl_across') or (
                    n == 'sl_gen' and p['keep'].strip() == '0' and not ACCUMULATE.search(p['op'])
                    and (p['offd'].strip() == '0' or 'LOP_XTN' not in p['op'])) or (
                    n == 'sv_fcvtn' and p['part'].strip() == '0') or (n == 'sv_tbl' and p['tbx'].strip() == '0'):
                kill |= bit(d)
            else:
                rd |= bit(d)
            continue
        pos, w, r = {'VREG': (1, 0, 1), 'VQ': (2, 0, 1), 'VW': (2, 1, 0), 'SV_FOP_S': (2, 1, 0), 'SV_FOP_D': (2, 1, 0),
                     'VSET': (0, 1, 0), 'VLSET': (0, 1, 1), 'FP_SETS': (0, 1, 0), 'FP_SETD': (0, 1, 0)}.get(n, (0, 0, 1))
        v = vlocals._lit(a[pos])
        if v is None or v < 0:
            raise vlocals.Unsupported(a[pos])
        if w:
            wr |= bit(v)
            if not r:
                kill |= bit(v)
        if r:
            rd |= bit(v)
    return rd, kill, wr


_memo = {}


def use(code):
    """(read, wholly written, written) registers of one instruction's C"""
    r = _memo.get(code)
    if r is None:
        rd = wr = 0
        at = set()
        for m in regs.WRITE.finditer(code):
            at.add(m.start())
            wr |= 1 << (SP if m.group(2) else int(m.group(1)))
        for m in regs.REG.finditer(code):
            if m.start() not in at:
                rd |= 1 << (SP if m.group(0) == 'c->sp' else int(m.group(1)))
        kill = wr
        if VUSE.search(code):
            a, b, w = _v_use(code)
            rd, kill, wr = rd | a, kill | b, wr | w
        if CTRL.search(code):
            rd, kill = rd | wr, 0
        r = _memo[code] = (rd, kill, wr)
        if len(_memo) > 400000:
            _memo.clear()
    return r


def _sx(v, n):
    return v - (1 << n) if v >> (n - 1) & 1 else v


def memory(w):
    """(load, registers as bits' numbers, base, offset, mode, size) of an LDP / STP / LDR / STR with an immediate, else
    None"""
    if w & 0x3a000000 == 0x28000000:
        opc, v, load, m = w >> 30, w >> 26 & 1, w >> 22 & 1, w >> 23 & 3
        size = ({0: 4, 1: 8, 2: 16} if v else {0: 4, 2: 8}).get(opc)
        if not m or not size:
            return None
        rr = [w & 31, w >> 10 & 31]
        off, mode = _sx(w >> 15 & 127, 7) * size, {1: 'post', 2: 'off', 3: 'pre'}[m]
    elif w & 0x3b000000 == 0x39000000 or (w & 0x3b200000 == 0x38000000 and w >> 10 & 3 != 2):
        s, v, opc = w >> 30, w >> 26 & 1, w >> 22 & 3
        size = 16 if v and s == 0 and opc >= 2 else 1 << s
        load = opc & 1 if v else opc != 0
        if not v and s == 3 and opc == 2:
            return None     # PRFM
        rr = [w & 31]
        if w & 0x3b000000 == 0x39000000:
            off, mode = (w >> 10 & 0xfff) * size, 'off'
        else:
            off, mode = _sx(w >> 12 & 0x1ff, 9), {0: 'off', 1: 'post', 3: 'pre'}[w >> 10 & 3]
    else:
        return None
    return bool(load), [r + V0 if v else (None if r == SP else r) for r in rr], w >> 5 & 31, off, mode, size


KEEP = list(range(19, 31)) + list(range(V0 + 8, V0 + 16))      # registers whose value from the entry is followed
SAVED_LIST = list(bits(SAVED))


def frame(word, insns, uses, succ, exits):
    """Follows the values X19-X30, SP and D8-D15 had at the entry. (breaks, dropped): exits where one of X19-X29, SP,
    D8-D15 is not what it was (the function does not keep to the convention), and {instruction: the C that
    is left of it} for the saves and restores that go away."""
    n = len(insns)
    start = ({r: ('E', r) for r in KEEP}, {})
    start[0][SP] = ('S', 0)
    state = [None] * n
    state[0] = start
    work = [0]
    found = {}

    def step(i, record):
        R, S = dict(state[i][0]), dict(state[i][1])
        ins, w = insns[i], word(i)
        if ins.kind in ('bl', 'blr'):
            R[LR] = None
            return R, S
        if ins.kind != 'op':
            return R, S
        m = memory(w)
        rd, _, wr = uses[i]
        if m:
            load, rr, rn, off, mode, size = m
            b = R.get(SP if rn == SP else rn) if rn in R else None
            nb = ('S', b[1] + off) if b and b[0] == 'S' else None
            if b and b[0] == 'S':
                ea = b[1] + (0 if mode == 'post' else off)
                for j, r in enumerate(rr):
                    at = ea + j * size
                    if load:
                        for q in range(at - 7, at + size):
                            v = S.get(q)
                            if v and v[0] == 'E' and record is not None:
                                if q == at and r == v[1] and size == 8 and r in R:
                                    record('restore', v[1], i, j)
                                else:
                                    record('bad', v[1], i, j)
                        if r in R:
                            R[r] = S.get(at) if size == 8 else None
                    else:
                        for q in range(at - 7, at + size):
                            S.pop(q, None)
                        v = R.get(r) if r is not None else None
                        if v is not None:
                            if v[0] == 'E' and record is not None:
                                record('save' if r == v[1] and size == 8 else 'bad', v[1], i, j)
                            if size >= 8:
                                S[at] = v
            else:
                for r in rr:
                    if r in R:
                        if load:
                            R[r] = None
                        elif R[r] and R[r][0] == 'E' and record is not None:
                            record('bad', R[r][1], i, 0)
            if rn in R:
                if record is not None and b and b[0] == 'E':
                    record('bad', b[1], i, 0)
                if mode != 'off':
                    R[rn] = nb
            return R, S
        if record is not None and rd:
            for r in bits(rd):
                v = R.get(r)
                if v and v[0] == 'E':
                    record('bad', v[1], i, 0)
        if w & 0x7f800000 == 0x11000000 or w & 0x7f800000 == 0x51000000:        # ADD / SUB (immediate), X form only
            rn, rd_ = w >> 5 & 31, w & 31
            imm = (w >> 10 & 0xfff) << (12 if w >> 22 & 1 else 0)
            b = R.get(rn) if w >> 31 else None
            if rd_ in R:
                R[rd_] = ('S', b[1] + (-imm if w >> 30 & 1 else imm)) if b and b[0] == 'S' else b if not imm else None
            return R, S
        for r in bits(wr):
            if r in R:
                R[r] = None
        return R, S

    turns = 0
    while work:
        i = work.pop()
        turns += 1
        if turns > 400 * n + 1000:
            return True, {}
        R, S = step(i, None)
        for s in succ[i]:
            if s >= n:
                continue
            o = state[s]
            if o is None:
                state[s] = (R, S)
                work.append(s)
                continue
            r2 = {k: v if o[0][k] == v else None for k, v in R.items()}
            s2 = {k: v for k, v in S.items() if o[1].get(k) == v}
            if r2 != o[0] or s2 != o[1]:
                state[s] = (r2, s2)
                work.append(s)
    for i in range(n):
        if state[i] is None:
            continue
        R, _ = step(i, lambda what, r, at, j: found.setdefault((what, r), set()).add((at, j)))
        if i in exits:
            for r, v in R.items():
                if r != LR and v != (('S', 0) if r == SP else ('E', r)):
                    return True, {}
    gone = {}
    for r in SAVED_LIST:
        if ('bad', r) in found or ('save', r) not in found:
            continue
        for at, j in found[('save', r)] | found.get(('restore', r), set()):
            gone.setdefault(at, set()).add(j)
    out = {}
    for i, js in gone.items():
        load, rr, rn, off, mode, size = memory(word(i))
        b = regs.cpu(rn)
        stay = [(j, r) for j, r in enumerate(rr) if j not in js]
        # a register that stays in the pair must not be the base of the access after it was loaded
        if any(r == rn for _, r in stay):
            continue
        code = f'{b} = {b} + {off & ALL:#x}ull; ' if mode == 'pre' else ''
        for j, r in stay:
            ea = f'{b} + {(j * size + (off if mode == "off" else 0)) & ALL:#x}ull'
            if load:
                if r is None:
                    continue
                code += (f'c->x[{r}] = LD64({ea}); ' if r < V0 else f'c->v[{r - V0}] = LD64({ea}); ')
            else:
                value = '0' if r is None else f'c->x[{r}]' if r < V0 else f'((uint64_t *)&c->v[{r - V0}])[0]'
                code += f'ST64({ea}, {value}); '
        if mode == 'post':
            code += f'{b} = {b} + {off & ALL:#x}ull; '
        out[i] = code.strip()
    return False, out


class Function:
    """One function as survey() and Emitter.function see it."""

    def __init__(self, mod, entry, end, insns, tables, noreturn, dropping=True):
        # A call as the last instruction does not return, or the function would run into the next one.
        if insns[-1].kind not in ('b', 'br', 'ret', 'trap', 'bl'):
            insns = [*insns, Insn('b', target=end)]       # falls through into the next function
        n = len(insns)
        self.entry, self.n, self.insns = entry, n, insns
        self.outside = 'all' in tables.values()
        self.use = [use(x.code or '') if x.kind in ('op', 'trap') else use(x.cond) if x.kind == 'bcond'
                    else use(str(x.target)) if x.kind in ('blr', 'br') else (0, 0, 0) for x in insns]
        self.succ, self.exits = [], {}       # exits: {instruction: target address, or 'ret', or None (any function)}
        for i, x in enumerate(insns):
            k, a, s = x.kind, entry + 4 * i, []
            inside = k in ('b', 'bcond') and entry <= x.target < end
            if k in ('op', 'blr', 'bcond') or (k == 'bl' and x.target not in noreturn and i + 1 < n):
                s.append(i + 1)
            if inside:
                s.append((x.target - entry) // 4)
            elif k in ('b', 'bcond'):
                self.exits[i] = x.target
            elif k == 'br':
                t = tables.get(a)
                if t and t != 'all':
                    s += [(q - entry) // 4 for q in t if entry <= q < end]
                else:
                    self.exits[i] = None
            elif k == 'ret':
                self.exits[i] = 'ret'
            self.succ.append([q for q in s if q < n])
        self.drop = {}
        if not self.outside:
            self.outside, self.drop = frame(lambda i: mod.word(entry + 4 * i) if entry + 4 * i < end else 0, insns, self.use, self.succ, self.exits)
            if not dropping:
                self.drop = {}
        if self.drop:
            for i, code in self.drop.items():
                self.use[i] = use(code)

class Plan:
    pass


def plan(f, needs, wants=RESULTS):
    """Where the function's registers meet the Cpu. needs(target): what the function there reads of its caller; target
    None is any function. wants: the results some caller of f reads. The callee-saved registers stay out of it: what
    a function reads of its caller's is only the value it saves or an undefined lane, and the Cpu's are the home of
    those of the functions outside the convention, which nobody else may write."""
    n = f.n
    is_call = [x.kind in ('bl', 'blr') for x in f.insns]
    sync = [x.kind == 'op' and bool(regs.ESCAPE.search(x.code)) for x in f.insns]
    asks = [0] * n          # what a sync point needs in the Cpu
    for i, x in enumerate(f.insns):
        if is_call[i]:
            asks[i] = needs(x.target if x.kind == 'bl' else None) & ~FRAME & ~SAVED
        elif sync[i]:
            asks[i] = SCRATCH      # the runtime reads no callee-saved register, and the Cpu's are the callers'
        elif i in f.exits:
            t = f.exits[i]
            asks[i] = (wants if t == 'ret' else needs(t)) & ~FRAME & ~SAVED
    # X29 and SP: a function that calls nothing leaves the Cpu's alone (they are at each exit what they were at the
    # entry). Others store them where they change, which is the prologue and the epilogue.
    calls = any(is_call) or any(sync)
    # forward: registers whose local may differ from the Cpu
    dirty, seen = [0] * n, [False] * n
    work = [0]
    seen[0] = True
    while work:
        i = work.pop()
        d = dirty[i]
        if is_call[i]:
            d &= ~SCRATCH
        elif sync[i]:
            d &= ~SCRATCH
        else:
            d |= f.use[i][2] & ~FRAME
        for s in f.succ[i]:
            if not seen[s] or d & ~dirty[s]:
                seen[s] = True
                dirty[s] |= d
                work.append(s)
    p = Plan()
    p.spill, p.reload = [0] * n, [0] * n
    p.store = [f.use[i][2] & FRAME if calls and not is_call[i] else 0 for i in range(n)]
    for i in range(n):
        if asks[i]:
            d = dirty[i] | (f.use[i][2] if not is_call[i] else 0)
            p.spill[i] = d & asks[i]
    # backward: which locals are read later
    pred = [[] for _ in range(n)]
    for i in range(n):
        for s in f.succ[i]:
            pred[s].append(i)
    live, out = [0] * n, [0] * n
    work, queued = list(range(n)), [True] * n
    while work:
        i = work.pop()
        queued[i] = False
        o = 0
        for s in f.succ[i]:
            o |= live[s]
        out[i] = o
        rd, kill, _ = f.use[i]
        if is_call[i]:
            v = (o & ~SCRATCH) | rd | p.spill[i]
        elif sync[i]:
            v = (o & SAVED) | p.spill[i] | rd
        else:
            v = (o & ~kill) | rd | p.spill[i] & ~kill
        if v != live[i]:
            live[i] = v
            for q in pred[i]:
                if not queued[q]:
                    queued[q] = True
                    work.append(q)
    for i in range(n):
        if is_call[i]:
            p.reload[i] = out[i] & SCRATCH
        elif sync[i]:
            p.reload[i] = out[i] & ~SAVED
    p.entry = live[0] if n else 0
    used = 0
    for i in range(n):
        used |= f.use[i][0] | f.use[i][2] | p.spill[i] | p.reload[i]
    p.used = used
    return p


# ------------------------------------------------------------------------------------------------ the whole module

def summary(f):
    """What the fixpoints need of f, as a small graph: [(read, wholly written, call or exit, successors)] with node 0 the
    entry. call or exit: ('c', target or None), ('x', target or None) or ('r',)."""
    n = f.n
    pred = [0] * n
    for i in range(n):
        for s in f.succ[i]:
            pred[s] += 1
    ends = [f.insns[i].kind in ('bl', 'blr') or i in f.exits or len(f.succ[i]) != 1 or f.succ[i][0] != i + 1
            or pred[i + 1] > 1 or f.insns[i + 1].kind in ('bl', 'blr') for i in range(n)]
    number, nodes, first = {}, [], 0
    for i in range(n):
        if ends[i]:
            number[first] = len(nodes)
            rd = kill = 0
            for j in range(first, i + 1):
                r, k, _ = f.use[j]
                rd |= r & ~kill
                kill |= k
                if f.insns[j].kind == 'op' and regs.ESCAPE.search(f.insns[j].code):
                    rd |= (SCRATCH | FRAME) & ~kill
            x, what = f.insns[i], None
            if x.kind in ('bl', 'blr'):
                what = ('c', x.target if x.kind == 'bl' else None)
            elif i in f.exits:
                t = f.exits[i]
                what = ('r',) if t == 'ret' else ('x', t)
            nodes.append((rd, kill, what, f.succ[i]))
            first = i + 1
    return [(rd, kill, what, [number[s] for s in succ]) for rd, kill, what, succ in nodes]


def liveness(nodes, needs, wants):
    """(read of the caller, [(call target, results read after it)], [tail targets]) of a summary()"""
    n = len(nodes)
    live, work = [0] * n, list(range(n))
    pred = [[] for _ in range(n)]
    for i, (_, _, _, succ) in enumerate(nodes):
        for s in succ:
            pred[s].append(i)
    queued = [True] * n
    while work:
        i = work.pop()
        queued[i] = False
        rd, kill, what, succ = nodes[i]
        o = 0
        for s in succ:
            o |= live[s]
        if what is None:
            pass
        elif what[0] == 'c':
            o = (o & ~SCRATCH) | needs(what[1])
        elif what[0] == 'x':
            o |= needs(what[1])
        else:
            o |= wants
        v = rd | (o & ~kill)
        if v != live[i]:
            live[i] = v
            for q in pred[i]:
                if not queued[q]:
                    queued[q] = True
                    work.append(q)
    calls = []
    for rd, kill, what, succ in nodes:
        if what and what[0] == 'c' and what[1] is not None:
            o = 0
            for s in succ:
                o |= live[s]
            calls.append((what[1], o & RESULTS))
    return live[0], calls, [what[1] for _, _, what, _ in nodes if what and what[0] == 'x' and what[1] is not None]


def graph(insns, entry, end, tables):
    """What never_return() needs of a function: ([successors], {node: call target}, {node: tail target or None})."""
    n = len(insns)
    succ, calls, exits = [], {}, {}
    for i, x in enumerate(insns):
        k, s = x.kind, []
        inside = k in ('b', 'bcond') and entry <= x.target < end
        if k in ('op', 'bl', 'blr', 'bcond'):
            if i + 1 < n:
                s.append(i + 1)
            elif k != 'bl':
                exits[i] = end
        if k == 'bl':
            calls[i] = x.target
        if inside:
            s.append((x.target - entry) // 4)
        elif k in ('b', 'bcond'):
            exits[i] = x.target
        elif k == 'br':
            t = tables.get(entry + 4 * i)
            if t and t != 'all':
                s += [(q - entry) // 4 for q in t if entry <= q < end]
            else:
                exits[i] = None
        elif k == 'ret':
            exits[i] = None
        succ.append(s)
    # straight lines as one node
    heads = {0} | set(calls) | set(exits) | {t for i, s in enumerate(succ) for t in s if t != i + 1} | \
        {i + 1 for i, s in enumerate(succ) if s != [i + 1] and i + 1 < n}
    order = sorted(heads)
    number = {i: j for j, i in enumerate(order)}
    out, calls2, exits2 = [], {}, {}
    for j, i in enumerate(order):
        last = (order[j + 1] if j + 1 < len(order) else n) - 1
        if i in calls:
            calls2[j] = calls[i]
        if last in exits:
            exits2[j] = exits[last]
        out.append([number[t] for t in succ[last]])
    return out, calls2, exits2


def never_return(graphs, plt):
    """Functions no path of which reaches an exit. graphs: {address: ([successors], {node: call target}, {node: tail
    target or None})}"""
    dead = set()
    while True:
        before = len(dead)
        for a, (succ, calls, exits) in graphs.items():
            if a in dead:
                continue
            seen, work, out = set(), [0], False
            while work and not out:
                i = work.pop()
                if i in seen:
                    continue
                seen.add(i)
                if i in exits and (exits[i] is None or exits[i] not in dead):
                    out = True
                if calls.get(i) not in dead or i not in calls:
                    work += succ[i]
            if not out:
                dead.add(a)
        dead |= {a for a, t in plt.items() if t in dead}
        if len(dead) == before:
            return dead


FAR = 4096      # instructions between an ADRP and an ADD that uses it: compilers move the ADRPs of a long function to its start


def taken(mod):
    """Addresses in .text the program can call without naming them: exports, relocated words, ADR and ADRP + ADD results.
    One too many costs a store, one too few loses a result: an ADD counts with every ADRP of its register before it."""
    w, n, lo = mod.words, len(mod.words), mod.lo
    out = {mod.base + value for _, info, shndx, value, _ in mod.nso.syms if shndx}
    out |= {mod.base + add for _, _, _, add in mod.nso.relocs if add > 0}

    def imm21(v):
        x = ((v >> 5) & 0x7FFFF) << 2 | ((v >> 29) & 3)
        return x - (1 << 21) if x >> 20 else x

    adds = np.flatnonzero((w & 0xFFC00000) == 0x91000000)
    by_reg = {r: adds[(w[adds] >> 5 & 31) == r] for r in range(32)}
    for i in np.flatnonzero((w & 0x1F000000) == 0x10000000).tolist():
        v = int(w[i])
        if not v >> 31:
            out.add(lo + 4 * i + imm21(v))
            continue
        base, r = ((lo + 4 * i) & ~0xFFF) + (imm21(v) << 12), v & 31
        at = by_reg[r]
        near = at[np.searchsorted(at, i, 'right'):np.searchsorted(at, min(i + FAR, n))]
        out.update((base + (w[near] >> 10 & 0xFFF).astype(np.int64)).tolist())
    return {a for a in out if mod.lo <= a < mod.hi}


JUMP_SLOT, GLOB_DAT = 1026, 1025


def stubs(mods, starts):
    """{PLT stub: the function of the program it goes to} of modules [Module]"""
    defined, out = {}, {}
    for m in mods:
        for name, info, shndx, value, _ in m.nso.syms:
            if name and shndx and info & 15 == 2:
                defined.setdefault(name, m.base + value)
    for m in mods:
        slot = {m.base + off: defined.get(m.nso.syms[sym][0]) for off, kind, sym, _ in m.nso.relocs
                if kind in (JUMP_SLOT, GLOB_DAT) and sym < len(m.nso.syms)}
        w = m.words
        # adrp x16; ldr x17, [x16, #n]; add x16, x16, #n; br x17
        at = np.flatnonzero((w[:-3] & 0x9F00001F == 0x90000010) & (w[1:-2] & 0xFFC003FF == 0xF9400211) &
                            (w[2:-1] & 0xFFC003FF == 0x91000210) & (w[3:] == 0xD61F0220))
        for i in at.tolist():
            a, v = m.lo + 4 * i, int(w[i])
            x = ((v >> 5) & 0x7FFFF) << 2 | ((v >> 29) & 3)
            page = (a & ~0xFFF) + ((x - (1 << 21) if x >> 20 else x) << 12)
            t = slot.get(page + (int(w[i + 1]) >> 10 & 0xFFF) * 8)
            if t in starts and a in starts:
                out[a] = t
    return out


def solve(graphs, outside, held, plt, native=(), rounds=4):
    """({function: what it reads of its caller}, {function: results some caller reads}) from the functions' summary()s.
    held: taken(); plt: stubs(); native: functions that may read more than their lifted code does."""
    needs, wants = {}, {}
    any_ = lambda t: ARGS if t is None else needs.get(t, ARGS)
    for r in range(rounds):
        found, asked = {}, {t: RESULTS for ts in outside.values() for t in ts}
        for a, g in graphs.items():
            live, calls, tails = liveness(g, any_, wants.get(a, RESULTS))
            found[a] = live
            for t, o in calls:
                asked[t] = asked.get(t, 0) | o
            for t in tails:
                asked[t] = asked.get(t, 0) | wants.get(a, RESULTS)
        new = {}
        for a, v in found.items():
            if a in native:
                v |= ARGS
            new[a] = v
        for a, t in plt.items():
            if t in new:
                new[a] = new[t]
        for a in outside:
            new[a] = ARGS | SCRATCH & ~(1 << LR)       # lifted with the whole Cpu in mind
        needs = new
        # results: a tail call hands on what the caller of the caller asks, so this goes down by one call a round
        # (who calls a function that no call names is not known: it hands back everything)
        wants = {a: RESULTS if a in held or a in outside else asked.get(a, RESULTS) for a in graphs}
    return needs, wants
