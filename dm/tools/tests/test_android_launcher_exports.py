"""The launcher's weak host functions (nxlaunch.c) are ones libnxhost.so exports. A weak symbol the library keeps to itself links and loads, and its call
silently does nothing: the name must be global in libnxhost.map and its declaration or definition must have default visibility (the host builds with hidden)."""
from fnmatch import fnmatchcase
from pathlib import Path
import re
import unittest

REPO = Path(__file__).resolve().parents[3]
EXPORTED = re.compile(r'(?:NXHOST_API|__attribute__\(\(visibility\("default"\)\)\))[^;{}()]*?\b(\w+)\s*\(')


class LauncherExports(unittest.TestCase):
    def test_weak_functions_are_exported(self):
        weak = re.findall(r'^#pragma weak (\w+)', (REPO / 'android/app/src/main/cpp/nxlaunch.c').read_text(encoding='utf-8'), re.M)
        self.assertGreater(len(weak), 40)
        glob = (REPO / 'android/host/libnxhost.map').read_text(encoding='utf-8').split('global:')[1].split('local:')[0]
        names = re.findall(r'([\w*]+);', glob)
        visible = set()
        for d in ('dm/host', 'dm/gfx'):
            for f in (REPO / d).rglob('*.[ch]'):
                if 'tests' not in f.parts:
                    visible.update(EXPORTED.findall(f.read_text(encoding='utf-8', errors='replace')))
        for w in weak:
            with self.subTest(w):
                self.assertTrue(any(fnmatchcase(w, n) for n in names), 'not global in libnxhost.map')
                self.assertIn(w, visible, 'no default visibility: hidden in libnxhost.so')


if __name__ == '__main__':
    unittest.main()
