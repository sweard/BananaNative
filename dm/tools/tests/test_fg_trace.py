"""Per-image Android display timing, including asynchronous and absent feedback."""
import contextlib
import io
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'scripts'))
import fg_trace as trace


def capture(hz, count=240):
    refresh = round(1e9 / hz)
    sends, feedback = [], []
    for i in range(count):
        seq, game = i + 1, i // 2 + 1
        filled = round(game * 1e9 / 30)
        shown = 100000000 + ((i * hz + 30) // 60) * refresh
        sends.append(f'[vk] fgtrace send seq={seq} swap=1 game={game} gen={seq % 2} '
                     f'refresh={refresh} filled={filled} begin={filled} end={filled+5000000} '
                     f'acquire=100000 submit={filled+6000000} present={filled+7000000} '
                     f'returned={filled+7200000} want={shown-refresh//2} timing=1 result=0')
        feedback.append(f'fgtrace show seq={seq} actual={shown} earliest={shown} margin=3000')
        feedback.append(f'fgtrace gpu seq={seq} span=300000 done={filled+9000000}')
    return sends + list(reversed(feedback))


class TraceTests(unittest.TestCase):
    def test_refresh_grid(self):
        for hz, ticks in ((60, {1}), (90, {1, 2}), (120, {2})):
            with self.subTest(hz=hz):
                rows = trace.read_trace(capture(hz))
                series, counts, gaps = trace.summarize(rows)
                self.assertEqual(trace.panel(rows[0]), hz)
                self.assertEqual(set(gaps), ticks)
                self.assertEqual(counts, {'original': 120, 'generated': 120})
                self.assertEqual(len(series['generated_to_original']), 120)
                self.assertEqual(len(series['original_to_generated']), 119)
                if hz == 90:
                    self.assertEqual(set(series['generated_to_original']), {2 * rows[0]['refresh']})
                    self.assertEqual(set(series['original_to_generated']), {rows[0]['refresh']})
                self.assertEqual(len(series['fg_host']), 120)
                self.assertEqual(len(series['original_done_to_display']), 120)
                self.assertAlmostEqual(trace.distribution(series['game_interval'], True)['fps'], 30, places=3)
                rates = trace.distribution(series['display_interval'], True)
                self.assertAlmostEqual(rates['fps'], 60, delta=0.1)
                self.assertAlmostEqual(rates['low1_fps'], 45 if hz == 90 else 60, places=3)

    def test_missing_observations(self):
        rows = trace.read_trace(capture(120, 8))
        del rows[1]['actual']
        rows[3]['actual'] = 0
        rows[3]['timing'] = 0
        del rows[5]['span']
        rows[5]['done'] = 0
        series, counts, _ = trace.summarize(rows)
        self.assertEqual(counts['no_feedback'], 1)
        self.assertEqual(counts['unsupported'], 1)
        self.assertEqual(counts['no_gpu'], 1)
        self.assertEqual(len(series['display_interval']), 3)
        self.assertEqual(len(series['original_done_to_display']), 1)
        self.assertEqual(len(series['game_interval']), 3)

    def test_cadence_budget(self):
        for hz in (60, 90, 120):
            with self.subTest(hz=hz):
                rows = trace.read_trace(capture(hz, 8))
                groups = trace.cadence_30_to_60(rows)
                self.assertEqual(set(groups), {'lead_at_least_refresh'})
                self.assertEqual(groups['lead_at_least_refresh']['observed'], 3)
                self.assertEqual(groups['lead_at_least_refresh']['long'], 0)
                self.assertEqual(groups['lead_at_least_refresh']['game_gaps'], 0)

    def test_cadence_request_and_game_gaps(self):
        rows = trace.read_trace(capture(120, 8))
        tick = rows[2]['refresh']
        # A late display with an on-time request and a short lead.
        rows[2]['actual'] += tick
        rows[2]['present'] = rows[2]['want'] - tick + 1
        # A late request after a longer game interval, without a calibrated end.
        rows[4]['actual'] += tick
        rows[4]['want'] += tick
        rows[4]['filled'] += tick
        rows[4]['done'] = 0
        # Exactly one refresh of lead is in the longer-lead group.
        rows[6]['present'] = rows[6]['want'] - tick
        groups = trace.cadence_30_to_60(rows)
        short = groups['lead_under_refresh']
        self.assertEqual((short['long'], short['both_long'], short['long_gpu_by_request']), (1, 0, 1))
        late = groups['request_after_slot']
        self.assertEqual((late['long'], late['both_long'], late['long_calibrated']), (1, 1, 0))
        self.assertEqual(groups['lead_at_least_refresh']['observed'], 1)

    def test_cadence_missing_data_and_boundaries(self):
        rows = trace.read_trace(capture(60, 20))
        del rows[1]['actual']
        rows[4]['swap'] += 1
        rows[6]['game'] += 1
        rows[8]['result'] = -4
        rows[10]['refresh'] = 11111111
        rows[12]['seq'] += 1
        rows[14]['want'] = 0
        rows[16]['present'] = 0
        rows[18]['timing'] = 0
        groups = trace.cadence_30_to_60(rows)
        self.assertEqual(set(groups), {'no_request', 'unknown_lead'})
        self.assertEqual(sum(c['observed'] for c in groups.values()), 2)

    def test_cadence_report_is_optional(self):
        rows = trace.read_trace(capture(120, 4))
        rows[2]['actual'] += rows[2]['refresh']
        rows[2]['done'] = rows[2]['want'] + 1
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            trace.report(rows)
        self.assertNotIn('lead_at_least_refresh', out.getvalue())
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            trace.report(rows, cadence=True)
        self.assertIn('lead_at_least_refresh observed=1 long=1', out.getvalue())
        self.assertIn('long_calibrated=1 long_gpu_by_request=0', out.getvalue())

    def test_boundary_and_clock_availability(self):
        rows = trace.read_trace(capture(60, 6))
        rows[2]['done'] = 0
        rows[3]['want'] -= rows[3]['refresh']
        series, counts, _ = trace.summarize(rows)
        self.assertEqual(len(series['submit_to_gpu_done']), 5)
        self.assertEqual(counts['no_calibration'], 1)
        self.assertEqual(counts['over_one_refresh_after_request'], 1)
        rows[2]['refresh'] = rows[3]['refresh'] = 11111111
        rows[5]['swap'] = 2
        report = io.StringIO()
        with contextlib.redirect_stdout(report):
            trace.report(rows)
        self.assertEqual(report.getvalue().count('swap='), 4)
        self.assertEqual(report.getvalue().count('display_interval n=1'), 2)

    def test_partial_log_and_failed_submit(self):
        rows = trace.read_trace(capture(60, 8)[1:])
        del rows[1]
        rows[-2]['result'] = -4
        series, counts, _ = trace.summarize(rows)
        self.assertEqual(counts['failed'], 1)
        self.assertEqual(counts['discontinuities'], 1)
        self.assertEqual(len(series['display_interval']), 2)

    def test_bad_input(self):
        for lines in ([], ['fgtrace send seq=1'], ['fgtrace gpu seq=2 span=500 done=0'] + capture(60, 2)):
            with self.assertRaises(ValueError):
                trace.read_trace(lines)

    def test_slow_tail(self):
        stats = trace.distribution([10000000] * 198 + [20000000, 30000000], True)
        self.assertEqual(stats['p99_ms'], 10)
        self.assertEqual(stats['low1_fps'], 40)


if __name__ == '__main__':
    unittest.main()
