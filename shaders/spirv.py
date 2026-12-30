"""The little these tools need to know about SPIR-V modules."""
import struct

MAGIC = 0x07230203
VERTEX, FRAGMENT, COMPUTE = 0, 4, 5         # execution models
ENTRY, CAPABILITY, TYPE_IMAGE, FUNCTION, FUNCTION_END, VARIABLE, DECORATE = 15, 17, 25, 54, 56, 59, 71


def words(spv):
    return struct.unpack(f"<{len(spv) // 4}I", spv)


def pack(w):
    return struct.pack(f"<{len(w)}I", *w)


def valid(spv):
    """Whether it starts and ends as a module: with the end of a function, which one that was cut off does not"""
    return len(spv) >= 24 and not len(spv) % 4 and struct.unpack_from("<I", spv)[0] == MAGIC and \
        struct.unpack_from("<I", spv, len(spv) - 4)[0] == 1 << 16 | FUNCTION_END


def instructions(w):
    """(opcode, operands) of every instruction."""
    i = 5
    while i < len(w):
        n = w[i] >> 16
        if not n or n > len(w) - i:
            raise ValueError("a damaged SPIR-V module")
        yield w[i] & 0xffff, w[i + 1:i + n]
        i += n


def declarations(w):
    """The instructions before the first function."""
    for op, a in instructions(w):
        if op == FUNCTION:
            return
        yield op, a


def model(spv):
    """The execution model of the module's entry point."""
    return next((a[0] for op, a in declarations(words(spv)) if op == ENTRY), None)


def interface(spv):
    """(execution model, input locations, output locations)"""
    kind, location, storage = None, {}, {}
    for op, a in declarations(words(spv)):
        if op == ENTRY:
            kind = a[0]
        elif op == DECORATE and a[1] == 30:         # Location
            location[a[0]] = a[2]
        elif op == VARIABLE:
            storage[a[1]] = a[2]
    at = lambda k: frozenset(location[v] for v, c in storage.items() if c == k and v in location)
    return kind, at(1), at(3)
