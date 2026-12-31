"""DM_FSLOG locality and interval coverage."""
from pathlib import Path
import runpy
import unittest

analyze = runpy.run_path(str(Path(__file__).resolve().parents[3] / "scripts/fs_read_stats.py"))["analyze"]


class ReadStats(unittest.TestCase):
    def test_interleaved(self):
        rows, unknown = analyze([
            "1\ta\t0\t30\t0x100\n",
            "2\ta\t10\t10\t0x100\n",
            "2\tb\t0\t10\t0x400\n",
            "2\ta\t20\t10\t0x100\tabcd\n",
            "3\ta\t0\t15\t0x200\n",
            "3\ta\t12\t3\t0x200\n",
            "3\t?\t0\t6\t0x200\n",
            "3\t?\t0\t6\t0x200\n",
            "4\ta\t0\t100\t0x100\n",
        ], 2, 4)
        self.assertEqual(rows, [("a", 4, 38, 30, 8, 1), ("b", 1, 10, 10, 0, 0)])
        self.assertEqual(unknown, 12)

    def test_invalid(self):
        for line in ("incomplete", "nan\ta\t0\t1\t0", "1\ta\t0\t-1\t0"):
            with self.assertRaisesRegex(ValueError, "row 1"):
                analyze([line])
