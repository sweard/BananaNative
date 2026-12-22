"""SoC meter windows and active-core estimates for frame generation runs."""
import contextlib
import io
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'scripts'))
import fg_power as power


SECOND = 1_000_000_000
PROFILE = """
    cpu.clusters.cores=[1.0, 1.0]
    cpu.core_speeds.cluster0=[100.0, 200.0]
    cpu.core_power.cluster0=[10.0, 20.0]
    cpu.core_speeds.cluster1=[300.0]
    cpu.core_power.cluster1=[50.0]
"""


class PowerTests(unittest.TestCase):
    def test_frame_window(self):
        self.assertEqual(power.frame_window([{'actual': t} for t in ('', '21', '0', '31')]), (21, 31))
        for times in ([], ['0'], ['10', '10'], ['31', '21']):
            with self.assertRaises(ValueError):
                power.frame_window([{'actual': t} for t in times])

    def test_interpolate_microjoules_at_both_boundaries(self):
        samples = [(0, 100), (SECOND, 1000100), (2*SECOND, 4000100)]
        self.assertAlmostEqual(power.watts(samples, SECOND//2, 3*SECOND//2), 2.0)

    def test_absent_stuck_reset_gap_or_partial(self):
        for samples in ([], [(0, 0), (SECOND, 0)], [(0, 57), (SECOND, 57)],
                        [(0, 3), (SECOND//2, 1), (SECOND, 7)], [(0, 0), (2*SECOND, 5)],
                        [(1, 1), (SECOND, 10)], [(0, 3), (SECOND-1, 4)]):
            with self.subTest(samples=samples):
                self.assertIsNone(power.watts(samples, 0, SECOND))

    def test_consumer_is_separate_and_partial_meters_have_no_sum(self):
        def row(kind, name, t, value):
            return dict(kind=kind, channel=name, ts=t, value=value)

        rows = [row('clock', 'offset', 100, 0)]
        for kind, pattern, gpu in [('power_rails', 'power.{}_uws', 0),
                                   ('android_energy_estimation_breakdown', '{}', 2)]:
            for name, w in [('cpu', 1), ('gpu', gpu)]:
                rows += [row(kind, pattern.format(name), 100, 0),
                         row(kind, pattern.format(name), 100+SECOND, w*1_000_000)]
        with contextlib.redirect_stdout(io.StringIO()) as out:
            power.report(iter(rows), SECOND, ['cpu', 'gpu'])
        self.assertIn('power_rails gpu unavailable', out.getvalue())
        self.assertNotIn('power_rails selected sum', out.getvalue())
        self.assertIn('android_energy_estimation_breakdown selected sum 3.0000 W', out.getvalue())

    def test_clock_drift_and_lost_events(self):
        clock = dict(kind='clock', ts=1000, value=0)
        for rows in ([], [dict(clock, value=3_000_000)],
                     [clock, dict(kind='loss', channel='overrun', ts=0, value=1)]):
            with self.assertRaises(ValueError):
                power.report(iter(rows), SECOND, ['cpu'])

    def test_cluster_currents_exclude_idle(self):
        times = {0: {100: 25, 200: 50, 0: 25}, 1: {300: 50, 0: 50}}
        self.assertAlmostEqual(power.cpu_estimate(PROFILE, times, [3900000, 4100000], 100), 0.15)

    def test_incomplete_model(self):
        for times, volts in [({0: {100: 100}}, [4_000_000]),
                             ({0: {100: 100}, 1: {300: 100}}, []),
                             ({0: {100: 100}, 1: {200: 100}}, [4_000_000]),
                             ({0: {100: 100}, 1: {300: 99}}, [4_000_000])]:
            with self.assertRaises(ValueError):
                power.cpu_estimate(PROFILE, times, volts, 100)


if __name__ == '__main__':
    unittest.main()
