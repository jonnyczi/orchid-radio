import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(shutil.which("g++"), "needs g++")
class ImeTest(unittest.TestCase):
    def test_zhuyin(self):
        with tempfile.TemporaryDirectory() as folder:
            program = f"{folder}/test"
            subprocess.run(["g++", "-std=gnu++17", "-g", "-O1", "-fsanitize=address,undefined", "-Wall", "-Wextra", "-I", ROOT / "src",
                            f'-DZHUYIN_BIN="{ROOT / "src/ime/zhuyin.bin"}"', ROOT / "src/ime/dictionary.cpp",
                            ROOT / "src/ime/composer.cpp", ROOT / "tools/tests/ime_test.cpp", "-o", program], check=True)
            result = subprocess.run([program], capture_output=True, text=True, timeout=120)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
