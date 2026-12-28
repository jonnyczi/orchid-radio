import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(shutil.which("g++"), "needs g++")
class ChatStoreTest(unittest.TestCase):
    def test_store(self):
        with tempfile.TemporaryDirectory() as folder:
            program = f"{folder}/test"
            subprocess.run(["g++", "-std=gnu++17", "-g", "-fsanitize=address,undefined", "-Wall", "-I", ROOT / "src",
                            ROOT / "src/lcd/chat_store.cpp", ROOT / "tools/tests/chat_store_test.cpp", "-o", program], check=True)
            result = subprocess.run([program, folder], capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
