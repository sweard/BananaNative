"""The in-game overlay's chip temperature (android/README.md, Overlay; SocTemp.java with android/app/src/jvmtest's SocTempJvmTest): the hottest of the CPU and GPU
sensors in a /sys/class/thermal folder, never the battery's, a power chip's or a modem's. The JVM part is skipped without a JDK."""
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
MAIN = REPO / 'android/app/src/main/java/dev/nxnative/android'
TEST = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android/SocTempJvmTest.java'
# sensors of a Snapdragon 8 Gen 2 handheld, plugged in, with a game running (AYN Thor, 2026-12-30)
THOR = {'pa': 56100, 'aoss-0': 56100, 'cpuss-0': 61700, 'cpu-1-1': 71200, 'cpu-1-10': 74800, 'cpu-0-2': 58100, 'gpuss-4': 56500, 'ddr': 57300, 'pm8550_tz': 51342,
        'socd': 1, 'usb-therm': 45157, 'vbat': 4384, 'wireless': -40000, 'battery': 24000}


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class SocTemp(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix='soctemp_'))
        subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', str(cls.tmp / 'classes'), str(MAIN / 'SocTemp.java'), str(TEST)], check=True, capture_output=True, text=True)

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.tmp, ignore_errors=True)

    def java(self, *a):
        r = subprocess.run(['java', '-cp', str(self.tmp / 'classes'), 'dev.nxnative.android.SocTempJvmTest', *map(str, a)], capture_output=True, text=True, encoding='utf-8')
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.rstrip('\n').split(' ', 1)[1]

    def read(self, sensors):   # sensor name → its reading (None: the driver refuses, as for a part that is off)
        d = Path(tempfile.mkdtemp(dir=self.tmp)); (d / 'cooling_device0').mkdir()
        for i, (name, v) in enumerate(sensors.items()):
            z = d / f'thermal_zone{i}'; z.mkdir(); (z / 'type').write_text(f'{name}\n')
            if v is not None: (z / 'temp').write_text(f'{v}\n')
        return self.java('read', d)

    def test_hottest_of_cpu_and_gpu(self):
        self.assertEqual(self.read(THOR), '74.8')
        self.assertEqual(self.read({**THOR, 'gpuss-4': 81000}), '81.0')
        self.assertEqual(self.read({'cpu-0-0': None, 'gpuss-0': 50300, 'battery': 24000}), '50.3')   # a sensor without a reading

    def test_hardware_trip_zones(self):
        trips = {'cpu-hw-trip-0': 95000, 'cpu-hw-trip-1': 95000}
        self.assertEqual(self.read({**trips, 'cpu-0-5-0': 65600, 'gpuss-7': 69300}), '69.3')
        self.assertEqual(self.read({**trips, 'battery': 36600}), 'NaN')
        self.assertEqual(self.read({'GPU_HW_TRIP_0': 105000, 'cpu-0-5-0': 95000}), '95.0')
        self.assertEqual(self.read({**trips, 'gpuss-7': 97800}), '97.8')

    def test_other_makers_names(self):   # from their kernels' sources, not seen on a phone here
        for name in ('mtktscpu', 'soc_max', 'BIG', 'G3D', 'cpu-thermal', 'soc_thermal', 'tsens_tz_sensor3', 'gpuss-0-usr'):
            self.assertEqual(self.read({name: 63000, 'battery': 24000}), '63.0', name)

    def test_nothing_to_read(self):
        self.assertEqual(self.read({'battery': 24000, 'pm8550_tz': 51342, 'socd': 1}), 'NaN')
        self.assertEqual(self.java('read', self.tmp / 'missing'), 'NaN')   # a phone that lets no app list the sensors

    def test_units(self):
        self.assertEqual(self.java('celsius', 59300), '59.3')
        self.assertEqual(self.java('celsius', 59), '59.0')
        for v in ('-40960', '0', '1', '999', '', 'x'): self.assertEqual(self.java('celsius', v), 'NaN', v)


class Overlay(unittest.TestCase):
    def test_every_item_is_a_game_setting(self):   # an item missing in Prefs.OVERLAY_KEYS would survive "the game follows the main screen"
        items = re.findall(r'\{"(\w+)", Tx\.s\(', (MAIN / 'Overlay.java').read_text(encoding='utf-8'))
        keys = re.search(r'OVERLAY_KEYS = \{(.*?)\}', (MAIN / 'Prefs.java').read_text(encoding='utf-8'))[1]
        self.assertIn('soc', items)
        self.assertEqual(items + ['simple'], re.findall(r'"(\w+)"', keys))


if __name__ == '__main__':
    unittest.main()
