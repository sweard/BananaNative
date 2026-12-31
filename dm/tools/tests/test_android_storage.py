"""The launcher's Settings > Storage (StorageScan.java with android/app/src/jvmtest's StorageScanJvmTest; StorageUi shows it on the phone): the save guard, what the
scan lists and keeps, Remove game data, and a deletion that leaves every save as it was. Also checks that the file names StorageScan repeats still match the classes
that write them. The JVM part is skipped without a JDK."""
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
WORDS = REPO / 'android/app/src/main/java/dev/nxnative/android/Words.java'   # the pure classes' text (Words), compiled with them
SRC = REPO / 'android/app/src/main/java/dev/nxnative/android'
TEST = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android/StorageScanJvmTest.java'


class StorageNames(unittest.TestCase):
    def test_names_match(self):
        scan = (SRC / 'StorageScan.java').read_text()

        def const(text, name):
            m = re.search(r'\b' + name + r'\s*=\s*"([^"]*)"', text)
            self.assertIsNotNone(m, name)
            return m.group(1)
        pz, dz, lp = (SRC / 'PackZip.java').read_text(), (SRC / 'DriverZip.java').read_text(), (SRC / 'LogProvider.java').read_text()
        self.assertEqual(const(scan, 'PACK_PARTIAL'), const(pz, 'PARTIAL'))
        self.assertEqual(const(scan, 'PACK_REPLACED'), const(pz, 'REPLACED'))
        self.assertEqual(const(scan, 'DRIVER_INSTALLING'), const(dz, 'INSTALLING'))
        self.assertEqual(const(scan, 'DRIVER_REPLACED'), const(dz, 'REPLACED'))
        self.assertEqual(const(scan, 'DIGEST'), const(lp, 'DIGEST'))


    def test_a_game_stays_while_a_job_reads_it(self):   # also an edition's paused job with the card's edition switch off, which Ondevice.shows leaves to its own tile
        delete = (SRC / 'GameDelete.java').read_text(encoding='utf-8')
        self.assertIn('Ondevice.holds(g)', delete)
        self.assertNotIn('Ondevice.shows', delete)
        od = (REPO / 'android/app/src/ondevice/java/dev/nxnative/android/Ondevice.java').read_text(encoding='utf-8')
        body = od[od.index('static boolean holds(Game g)'):]
        body = body[:body.index('\n    }\n')]
        self.assertIn('GameList.samePath(g.gameDir, j.dump().getPath())', body)
        self.assertNotIn('Edition.on', body)


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class StorageScanJvm(unittest.TestCase):
    def test_jvm(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            r = subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', str(d / 'classes'), str(WORDS), str(SRC / 'StorageScan.java'), str(SRC / 'CopyPlan.java'),
                                str(TEST)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            (d / 'run').mkdir()
            r = subprocess.run(['java', '-cp', str(d / 'classes'), 'dev.nxnative.android.StorageScanJvmTest', str(d / 'run')], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()
