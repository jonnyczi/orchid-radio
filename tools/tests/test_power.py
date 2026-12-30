import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(shutil.which("g++"), "needs g++")
class PowerTest(unittest.TestCase):
    def test_gps_rest_and_battery_log(self):
        with tempfile.TemporaryDirectory() as folder:
            program = f"{folder}/test"
            subprocess.run(["g++", "-std=gnu++17", "-g", "-O1", "-fsanitize=address,undefined", "-Wall", "-Wextra", "-I", ROOT / "src",
                            ROOT / "src/lcd/battery_log.cpp", ROOT / "tools/tests/power_test.cpp", "-o", program], check=True)
            result = subprocess.run([program, folder], capture_output=True, text=True, timeout=120)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
