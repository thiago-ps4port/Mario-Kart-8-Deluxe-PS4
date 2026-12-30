"""The signatures by which a library's native routines find their functions (tools/hle/hle_scan.py)."""
import struct
import sys
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools" / "hle"))
import hle_scan  # noqa: E402

BASE = 0x7000000000
RET = 0xD65F03C0


def module(words, data=b""):
    image = struct.pack(f"<{len(words)}I", *words).ljust(0x1000, b"\0") + data.ljust(0x3000, b"\0")
    with mock.patch.object(hle_scan, "symbols", return_value=[]):      # no dynamic section here
        return hle_scan.Module("main", BASE, len(image), image)


def adrp(reg, pages):
    return 0x90000000 | (pages & 3) << 29 | (pages >> 2 & 0x7FFFF) << 5 | reg


class Signatures(unittest.TestCase):
    def test_addresses_of_data(self):
        """The hash of the code leaves out where a function's data lies; the hash at its address does not."""
        ldp = 0x2D400500                                               # ldp s0, s1, [x8]
        one, two = (module([adrp(8, n), ldp, RET]) for n in (1, 2))
        self.assertEqual(hle_scan.code_hash(one, BASE, BASE + 12, []), hle_scan.code_hash(two, BASE, BASE + 12, []))
        self.assertNotEqual(hle_scan.code_hash_at(one, BASE, BASE + 12), hle_scan.code_hash_at(two, BASE, BASE + 12))
        moved = module([RET, adrp(8, 1), ldp, RET])
        self.assertEqual(hle_scan.code_hash(one, BASE, BASE + 12, []),
                         hle_scan.code_hash(moved, BASE + 4, BASE + 16, []))
        self.assertNotEqual(hle_scan.code_hash_at(one, BASE, BASE + 12),
                            hle_scan.code_hash_at(moved, BASE + 4, BASE + 16))

    def test_constants(self):
        """Both cover a floating-point constant that the function loads from its data."""
        code = [adrp(8, 1), 0xBD400100, RET]                           # ldr s0, [x8]
        one, two = (module(code, struct.pack("<f", v)) for v in (1.0, 2.0))
        for sign in (lambda m: hle_scan.code_hash(m, BASE, BASE + 12, []),
                     lambda m: hle_scan.code_hash_at(m, BASE, BASE + 12)):
            self.assertNotEqual(sign(one), sign(two))
        self.assertEqual(hle_scan.code_hash(one, BASE, BASE + 12), hle_scan.code_hash(two, BASE, BASE + 12))

    def test_comparison(self):
        """A function that only subtracts a u16 of two objects is known by its offset, and nothing that looks like it."""
        same = [0x79402408, 0x79402429, 0x4B090100, RET]               # ldrh w8, [x0, #0x12]; ldrh w9, [x1, #0x12]; sub; ret
        self.assertEqual(hle_scan.u16_key(module(same), BASE, BASE + 16), 0x12)
        other = [0x79402408, 0x79402829, 0x4B090100, RET]              # the second at 0x14
        turned = [0x79402408, 0x79402429, 0x4B080120, RET]             # sub w0, w9, w8: the other way round
        for words, size in ((other, 16), (turned, 16), (same[:3] + [0], 16), (same, 12)):
            self.assertIsNone(hle_scan.u16_key(module(words), BASE, BASE + size))


if __name__ == "__main__":
    unittest.main()
