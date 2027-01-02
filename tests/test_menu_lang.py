"""The quick menu's words in each language (runtime/menu_lang.c): every row of runtime/quickmenu.c has them, the formats
agree and what the menu keeps is long enough for them. The program is menu_lang_test.c."""
import subprocess
import tempfile
import unittest
from pathlib import Path

from nx2jaguar import build

TESTS = Path(__file__).resolve().parent
RUNTIME = TESTS.parent / "runtime"
PROFILE = """#define NX_VERSION "1"
#define NX_ABOUT "Switch version"
#define NX_CORES 1
"""


class Words(unittest.TestCase):
    def test_words(self):
        with tempfile.TemporaryDirectory() as folder:
            (Path(folder) / "profile.h").write_text(PROFILE)
            program = Path(folder) / "words"
            subprocess.run([build.tool("clang"), "-std=gnu11", "-g", "-fsanitize=address,undefined", "-Wall", "-I", folder,
                            "-I", RUNTIME, TESTS / "menu_lang_test.c", "-lm", "-o", program], check=True)
            said = subprocess.run([program], capture_output=True, text=True, check=True).stdout
        self.assertEqual(said.split("\n")[:-1], ["ok rows", "ok formats", "ok lengths", "ok Boost Mode", "ok notifications",
                                                       "ok choice"], said)


if __name__ == "__main__":
    unittest.main()
