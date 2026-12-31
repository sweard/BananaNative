"""Frame generation's choice (FgChoice.java with android/app/src/jvmtest's FgChoiceJvmTest): Off, Native FG or LSFG, each game's own else the main screen's default;
the engine in lsfg_engine (an earlier test build's fg_mode read when none is stored), the writes of each pick and the overlay's word. And the wiring: the launcher, the
rows, the reset list and the overlay use it. The JVM part is skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
JAVA = REPO / 'android/app/src/main/java/dev/nxnative/android'
SRC = [JAVA / 'OwnSetting.java', JAVA / 'FgChoice.java']
TEST = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android/FgChoiceJvmTest.java'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class FgChoiceJvm(unittest.TestCase):
    def test_jvm(self):
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, *map(str, SRC), str(TEST)], check=True, capture_output=True, text=True)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.FgChoiceJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


class Wiring(unittest.TestCase):
    def test_fg2_latency(self):
        rows = (JAVA / 'Lsfg.java').read_text(encoding='utf-8')
        prefs = (JAVA / 'Prefs.java').read_text(encoding='utf-8')
        vela = (JAVA / 'VelaNpu.java').read_text(encoding='utf-8')
        for source, group in ((rows, 'KEYS'), (prefs, 'GAME_SETTINGS')):
            self.assertIn('FgChoice.LATENCY_KEY', source.split('String[] ' + group + ' = {', 1)[1].split('}', 1)[0])
        self.assertIn('latencyRows(c, plansBox, titleId, update)', rows)
        self.assertIn('plansBox.setVisibility(npu ? View.VISIBLE : View.GONE)', rows)
        self.assertIn('if (mode == follow) e.remove(k)', rows)
        self.assertIn('"DM_VELA_LATENCY=" + FgChoice.latency(', vela)
        self.assertIn('env.add(latencyEnv(c, id))', vela)
        self.assertIn('w.write("env " + latencyEnv(c, id)', vela)

    def test_fg2_target(self):
        rows = (JAVA / 'Lsfg.java').read_text()
        prefs = (JAVA / 'Prefs.java').read_text()
        vela = (JAVA / 'VelaNpu.java').read_text()
        for source, group in ((rows, 'KEYS'), (prefs, 'GAME_SETTINGS')):
            self.assertIn('FgChoice.TARGET_KEY', source.split('String[] ' + group + ' = {', 1)[1].split('}', 1)[0])
        self.assertIn('targetRows(c, plansBox, titleId, update)', rows)
        self.assertIn('env.add(targetEnv(c, id))', vela)
        self.assertIn('w.write("env " + targetEnv(c, id)', vela)
        self.assertIn('"DM_VELA_FG_TARGET=" + FgChoice.target(', vela)

    def test_launcher_uses_fgchoice(self):
        l = (JAVA / 'Lsfg.java').read_text(encoding='utf-8')
        self.assertIn('FgChoice.pick(titleId, choice)', l)
        self.assertIn('"lsfg_quality", FgChoice.KEY}', l)                       # one of the game's frame generation settings (own / Use Settings' default)
        self.assertIn('env.add("DM_FG_MENU=" + (nativeFg(c, titleId) ? "mv" : "lsfg"));', l)
        self.assertIn('Native.frameGenEngine(nativeFg(c, titleId));', l)
        self.assertIn('"lsfg_quality", "lsfg_engine", "custom_card"', (JAVA / 'Prefs.java').read_text(encoding='utf-8'))   # Reset to defaults
        self.assertIn('Lsfg.overlayWord(ctx, game)', (JAVA / 'Overlay.java').read_text(encoding='utf-8'))
        self.assertIn('Lsfg.nativeFgLive(act, game())', (JAVA / 'SidePanel.java').read_text(encoding='utf-8'))   # the restart note: the game's own engine


if __name__ == '__main__':
    unittest.main()
