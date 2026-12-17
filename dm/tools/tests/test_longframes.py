"""Frame-path work and blocking on another thread's pipeline are separate counters."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import longframes


class PipelineWaits(unittest.TestCase):
    def classify(self, new=0, make=0, wait=0, gpu=4, extra=''):
        line = (f'[dm] [longframe] frame 123 (7.32 s) whole frame 50.0 ms, submit+present 0.5 ms, GPU {gpu} ms'
                f', span {gpu} ms; new pipelines {new} + shader libraries 0, {make} ms in all; '
                f'cache save 41.0, waited for prewarm {wait}{extra}')
        return longframes.cause(longframes.parse(line))

    def test_background_wait_without_frame_build(self):
        for new in (0, 1):
            self.assertEqual(self.classify(new, wait=30), 'pipelines')
        self.assertEqual(self.classify(make=30), 'pipelines')
        self.assertEqual(self.classify(make=9, wait=11), 'pipelines')
        self.assertEqual(self.classify(make=9, wait=10.9), 'unexplained')

    def test_other_causes(self):
        self.assertEqual(self.classify(), 'unexplained')
        self.assertEqual(self.classify(wait=2, gpu=25), 'GPU')
        self.assertEqual(self.classify(wait=5, extra='; guest waits 26'), 'game thread waiting on a game thread')
        self.assertEqual(self.classify(wait=22, extra='; lock waited for: replay 25, others 0'), 'waiting for a pool placement (lock)')
        self.assertEqual(longframes.cause({'fr': 50, 'gpu': 28, 'pso': 1}), 'pipelines (old line: GPU = recording stall)')
