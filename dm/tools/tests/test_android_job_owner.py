"""Pack ownership for on-device jobs shared by release and test applications."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class JobOwner(unittest.TestCase):
    def test_android_data_owner(self):
        src = Path(__file__).resolve().parents[3] / 'android/app/src'
        with tempfile.TemporaryDirectory() as out:
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', out,
                            src / 'ondevice/java/dev/nxnative/android/OtherApp.java',
                            src / 'jvmtest/java/dev/nxnative/android/OtherAppJvmTest.java'], check=True)
            subprocess.run(['java', '-cp', out, 'dev.nxnative.android.OtherAppJvmTest'], check=True)
