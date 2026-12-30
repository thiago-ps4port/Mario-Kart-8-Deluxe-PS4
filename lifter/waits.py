"""Loops that wait for another thread (gen.py).

A program that waits for a flag in memory reads it again on every pass, with an ordinary LDR: `volatile` in its source
leaves no trace in the instructions. The lifted C reads it with an ordinary load too, and there the C compiler may read
once and repeat only the branch: a jump to itself that nothing ends. In one game a thread that waited for a job's state
word did that, and the game stood still whenever the job was not done on the first look.

So plan() finds the loops that read an address they do not change, and gen.py puts RT_REREAD() (runtime/cpu.h) on the way
back to the start of each: the compiler has to read memory again after it. That costs no instruction. The compiler that
made the program would have taken a read out of such a loop if it had been free to, so there is nothing to lose for ours
either. A read whose address changes from pass to pass (an array, a list) cannot be taken out and needs nothing.

A loop whose passes are all the same as long as memory is, so that only another thread can end it, gets RT_WAIT(): the
same with the processor's hint for such loops.

A call counts as such a read: the compiler may see that a function of the same file only reads, and call it once.
"""
import abi
import flags
import regs
import vlocals

FLAGS = 1 << 64         # NZCV, beside abi.use()'s registers
X = (1 << 32) - 1       # X0-X30 and SP: what an address is made of
SMALL = 64              # instructions of a loop that may be one that only waits


def memory(w):
    """'load', 'store' (also what reads and writes) or None for an instruction word"""
    if w & 0x0a000000 != 0x08000000:
        return None
    if w & 0xffc00000 == 0xf9800000 or w & 0xffe00c00 in (0xf8a00800, 0xf8800000) or w & 0xff000000 == 0xd8000000:
        return None                                         # PRFM
    if w & 0x3b000000 == 0x18000000:                        # literal
        return 'load'
    if w & 0x3a000000 == 0x38000000:                        # one register
        if w & 0x3b200c00 == 0x38200000:                    # LSE atomics
            return 'store'
        opc = w >> 22 & 3
        return 'store' if opc == 0 or (opc == 2 and w >> 26 & 1 and w >> 30 == 0) else 'load'
    return 'load' if w >> 22 & 1 else 'store'               # pairs, exclusives, LD1-LD4


def loops(succ):
    """[(nodes, starts)] of the loops of a flow graph, the inner ones too: the strongly connected parts, and of each what
    is left of it without the ways back to its starts (the nodes that are entered from outside). So every way round
    goes through a start of a loop in the list."""
    n = len(succ)
    if not any(t <= i for i, s in enumerate(succ) for t in s):
        return []
    pred = [[] for _ in range(n)]
    for i, s in enumerate(succ):
        for t in s:
            pred[t].append(i)
    found, work = [], [(set(range(n)), ())]
    while work:
        inside, cut = work.pop()
        for part in _components(sorted(inside), lambda i: [t for t in succ[i] if t in inside and t not in cut]):
            starts = {t for t in part if t == 0 or any(p in inside and p not in part for p in pred[t])} or {min(part)}
            found.append((part, starts))
            if len(part) > 1:
                work.append((part, starts))
    return found


def _components(nodes, edges):
    """The strongly connected parts with a cycle, as sets (Tarjan, without recursion)"""
    index, low, on, stack, out = {}, {}, set(), [], []
    for root in nodes:
        if root in index:
            continue
        index[root] = low[root] = len(index)
        stack.append(root)
        on.add(root)
        way = [(root, iter(edges(root)))]
        while way:
            i, rest = way[-1]
            for t in rest:
                if t not in index:
                    index[t] = low[t] = len(index)
                    stack.append(t)
                    on.add(t)
                    way.append((t, iter(edges(t))))
                    break
                if t in on:
                    low[i] = min(low[i], index[t])
            else:
                way.pop()
                if way:
                    low[way[-1][0]] = min(low[way[-1][0]], low[i])
                if low[i] == index[i]:
                    part = set()
                    while True:
                        t = stack.pop()
                        on.discard(t)
                        part.add(t)
                        if t == i:
                            break
                    if len(part) > 1 or i in edges(i):
                        out.append(part)
    return out


class _Loop:
    """What the registers of a loop's instructions are made of, as far as the loop makes it"""

    def __init__(self, part, succ, use):
        self.use = use
        self.pred = {i: [] for i in part}
        for i in part:
            for t in succ[i]:
                if t in self.pred:
                    self.pred[t].append(i)
        self.known = {}     # instruction: whether what it makes depends on what it made on an earlier pass

    def makers(self, i, want):
        """The instructions of the loop whose results instruction i can find in the registers want"""
        found, seen, work = set(), {}, [(p, want) for p in self.pred[i]]
        while work:
            p, m = work.pop()
            m &= ~seen.get(p, 0)
            if not m:
                continue
            seen[p] = seen.get(p, 0) | m
            _, kill, wr = self.use[p]
            if wr & m:
                found.add(p)
            m &= ~kill
            if m:
                work += [(q, m) for q in self.pred[p]]
        return found

    def changes(self, i, want):
        """Whether the registers want of instruction i depend on a value that the loop makes from its own last one"""
        for d in self.makers(i, want):
            if d in self.known:
                if self.known[d]:
                    return True
                continue
            on, way = {d}, [(d, iter(self.makers(d, self.use[d][0])))]
            while way:
                j, rest = way[-1]
                for k in rest:
                    if k in on or self.known.get(k):
                        self.known.update((e, True) for e, _ in way)
                        return True
                    if k not in self.known:
                        on.add(k)
                        way.append((k, iter(self.makers(k, self.use[k][0]))))
                        break
                else:
                    self.known[j] = False
                    on.discard(j)
                    way.pop()
        return False


def _alike(part, starts, succ, use):
    """Whether no pass of the loop reads a register that an earlier one wrote"""
    live, work = {i: 0 for i in part}, True
    while work:
        work = False
        for i in part:
            rd, kill, _ = use[i]
            o = 0
            for t in succ[i]:
                if t in part and t not in starts:
                    o |= live[t]
            o = o & ~kill | rd
            if o != live[i]:
                live[i], work = o, True
    wr = 0
    for i in part:
        wr |= use[i][2]
    return not any(live[t] & wr for t in starts)


def plan(insns, word, succ, patched=()):
    """{(instruction, start of a loop): 'RT_REREAD' or 'RT_WAIT'} for the ways back that need it. word(i): the
    instruction's word; succ: gen.py's flow(); patched: the instructions with more than one form."""
    found = loops(succ)
    if not found:
        return {}
    uses, kinds, out = {}, {}, {}

    def use(i):
        """(read, wholly written, written), or None where the C does not say"""
        if i not in uses:
            x = insns[i]
            code = {'op': x.code, 'bcond': x.cond, 'br': x.target}.get(x.kind) or ''
            try:
                rd, kill, wr = abi.use(code)
            except vlocals.Unsupported:
                uses[i] = None
            else:
                reads, writes = flags.effect(code)
                uses[i] = (rd | FLAGS if reads else rd, kill | FLAGS if writes else kill, wr | FLAGS if writes else wr)
        return uses[i]

    def kind(i):
        if i not in kinds:
            x = insns[i]
            kinds[i] = 'other' if i in patched or x.kind in ('bl', 'blr') or (x.kind == 'op' and regs.ESCAPE.search(x.code)) \
                else memory(word(i)) if x.kind == 'op' and x.code else None
        return kinds[i]

    for part, starts in found:
        what = {kind(i) for i in part}
        if 'other' in what:
            mark = 'RT_REREAD'
        elif 'load' not in what:
            continue
        elif any(use(i) is None for i in part):
            mark = 'RT_REREAD'
        else:
            loop = _Loop(part, succ, uses)
            if all(loop.changes(i, uses[i][0] & X) for i in part if kind(i) == 'load'):
                continue
            only = 'store' not in what and len(part) <= SMALL and any(t not in part for i in part for t in succ[i]) \
                and _alike(part, starts, succ, uses)
            mark = 'RT_WAIT' if only else 'RT_REREAD'
        for i in part:
            for t in succ[i]:
                if t in starts:
                    out[i, t] = mark
    return out
