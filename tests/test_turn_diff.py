"""Native line comparison without xs, Git or a model."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


class TurnDiffTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("gcc"), "requires a C compiler")
    def test_line_edits(self):
        with tempfile.TemporaryDirectory() as folder:
            exe = Path(folder) / "turn-diff.exe"
            source = Path(__file__).parent / "fixtures/turn-diff.c"
            subprocess.run(["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            str(source), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=15)


if __name__ == "__main__":
    unittest.main()
