"""Per-image Android display timing, including asynchronous and absent feedback."""
import contextlib
import csv
import io
import sys
import tempfile
import unittest
from unittest.mock import patch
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


def ticket(game, delay=0, post=1):
    ready = round(game * 1e9 / 30) - 2000000 - delay
    totals = ' '.join(f'{key}={game * 3000}' for key in trace.TIMERS)
    return [f'fgtrace replay game={game} taken={ready+1000} perf=800 post={post} direct=1 submits={game*4} {totals}',
            f'fgtrace source game={game} entry={ready-500} capped={ready-100} ready={ready} '
            f'pushed={ready+2000} cpu={4000 if game > 1 else 0} sync=600']


def work(game, parts=2):
    ready = round(game * 1e9 / 30) - 2000000
    return (f'fgtrace work game={game} parts={parts} first_begin={ready-9000} first_end={ready-5000} '
            f'last_begin={ready-3000} last_end={ready+500} pso=0 make={game*30} pw={game*5000}')


def breakdown(game, count=6):
    start = round(game * 1e9 / 30) - count * 1000000
    last = start + (count - 1) * 1000000
    yield (f'fgtrace work game={game} parts={count} first_begin={start} first_end={start+900000} '
           f'last_begin={last} last_end={last+900000} pso=0 make=0 pw=0')
    for i in range(count):
        sr = int(i == 2)
        yield (f'fgtrace part game={game} idx={i+1} start={start+i*1000000} wall=900000 cpu={300000+i} '
               f'calls={sr} graphs={sr*2} setup={sr*24000} input={sr*10000} flush={sr*30000} '
               f'fence={sr*200000} queue={sr*9000} graph={sr*500000} incomplete=0')


class TraceTests(unittest.TestCase):
    def test_previous_fg_overlap_is_clipped_and_only_uses_adjacent_tickets(self):
        rows = trace.read_trace(capture(120, 4) + list(breakdown(2, 3)))
        start = rows[2]['first_begin']
        rows[1].update(begin=start+500000, end=start+2000000)
        def overlaps():
            return [p.get('prev_fg_overlap') for p in trace.part_rows(trace.with_intervals(rows))]

        self.assertEqual(overlaps(), [400000, 900000, 0])
        rows[1].update(begin=0, end=0)
        self.assertEqual(overlaps(), [None]*3)
        rows[1].update(begin=start, end=start+500000, gen=1)
        self.assertEqual(overlaps(), [None]*3)
        rows[1].update(gen=0, swap=9)
        self.assertEqual(overlaps(), [])

    def test_command_boundaries_survive_a_park_and_reject_partial_data(self):
        work_line, first, second = breakdown(2, 2)
        def annotate(line, offset, parked):
            start = round(2e9 / 30) - 2000000 + offset
            return (line + f' serial=8 submit_fence=12 continued={1-parked} parked={parked}'
                    f' cmd_start={start+100000} cmd_end={start+800000} cmd_cpu=290000'
                    ' draws=24 dispatches=1 skipped=0 reads=53 scans=2 slot=7000 join=2000 encoder=4000')

        def rows(a, b):
            lines = capture(120, 4) + [b, work_line, a]
            return list(trace.part_rows(trace.with_intervals(trace.read_trace(lines))))

        a, b = annotate(first, 0, 1), annotate(second, 1000000, 0)
        parts = rows(a, b)
        self.assertEqual([(p['submit_fence'], p['parked'], p['continued']) for p in parts], [(12, 1, 0), (12, 0, 1)])
        for p in parts:
            self.assertEqual([p[k] for k in trace.COMMAND_TIMES], [100000, 700000, 100000])
        for broken in (second, b.replace(' encoder=4000', ''), b.replace('scans=2', 'scans=99'),
                       b.replace('cmd_start=', 'cmd_start=1 missing='), b.replace('cmd_end=', 'cmd_end=999999999 missing=')):
            self.assertEqual(rows(a, broken), [])
        self.assertNotIn('cmd_wall', rows(first, second)[0])
        self.assertNotIn('set_record', parts[0])
        timing = (' core_start=2 core_end=4 walk=230 writes=560 compare=20 sets=320 pipeline=90'
                  ' cs_hits=12 cs_lookups=13 offered=88 emitted=17')
        detailed = rows(a + timing, b + timing.replace('core_end=4', 'core_end=-1'))
        self.assertEqual([p['set_record'] for p in detailed], [300, 300])
        with contextlib.redirect_stdout(io.StringIO()) as buf:
            trace.report_parts([dict(advance=1, first_part=1, parts=2, detail=detailed)])
        self.assertIn('core_changed=1/1', buf.getvalue())
        self.assertIn('core_changed=0/0', buf.getvalue())
        for bad in ('', timing.replace(' walk=230', ''), timing.replace('compare=20', 'compare=400'),
                    timing.replace('cs_hits=12', 'cs_hits=14'), timing.replace('emitted=17', 'emitted=90'),
                    timing.replace('core_start=2', 'core_start=-2')):
            self.assertEqual(rows(a + timing, b + bad), [])
        self.assertEqual(rows(first + timing, second + timing), [])
        fields = ' variant=2 vs_write=100 fs_write=310 drv_write=6 vs_count=13 fs_count=3 drv_count=4'
        for variant in (0, 1, 2):
            extra = timing + fields.replace('variant=2', f'variant={variant}')
            self.assertEqual([r['variant'] for r in rows(a + extra, b + extra)], [variant, variant])
        for bad in ('', fields.replace('variant=2', 'variant=1'), fields.replace(' vs_count=13', ''),
                    fields.replace('drv_write=6', 'drv_write=-1')):
            self.assertEqual(rows(a + timing + fields, b + timing + bad), [])

    def test_sparse_feedback_never_enters_continuous_metrics(self):
        event = ('[vk] fgspike swap=1 seq=14 refresh=100 prev_game=8 game=9 prev_gen=0 gen=1 '
                 'prev_actual=800 actual=1150 prev_filled=460 filled=860 begin=870 end=932 acquire=15 '
                 'submit=949 present=991 returned=1001 prev_want=750 want=1050 earliest=1040 margin=33')
        log = capture(120, 4)
        self.assertEqual(trace.read_trace([event] + log), trace.read_trace(log))
        self.assertEqual(trace.read_spikes(log), [])
        row, = trace.read_spikes(log + [event, event])
        self.assertEqual([row[k] for k in trace.SPIKE_TIMES], [350, 400, 62, 59, 300, 100])
        for change in ('actual=1149', 'actual=0', 'present=8', 'refresh=0', 'gen=2', 'swap=-1'):
            with self.assertRaises(ValueError):
                trace.read_spikes([event + ' ' + change])
        for bad in ([event.split(' margin')[0]], [event, event.replace('margin=33', 'margin=1')]):
            with self.assertRaises(ValueError):
                trace.read_spikes(bad)
        with tempfile.TemporaryDirectory() as folder:
            src, dest = [Path(folder) / name for name in ('events.log', 'spikes.csv')]
            src.write_text(event)
            args = ['fg_trace', str(src), '--spikes-csv', str(dest)]
            with patch.object(sys, 'argv', args), contextlib.redirect_stdout(io.StringIO()):
                trace.main()
            with dest.open() as f:
                self.assertEqual(next(csv.DictReader(f))['gap'], '350')
            with patch.object(sys, 'argv', args[:-1] + [str(src)]), contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit):
                    trace.main()
            self.assertEqual(src.read_text(), event)

    def test_replay_parts_follow_the_advancing_image_only(self):
        lines = capture(120, 6) + list(reversed(list(breakdown(2)))) + list(breakdown(3, 1))
        parts = list(trace.part_rows(trace.with_intervals(trace.read_trace(lines))))
        self.assertEqual([p['idx'] for p in parts], [1, 2, 3, 4, 5, 6, 1])
        self.assertEqual({p['seq'] for p in parts}, {3, 5})
        self.assertEqual([p['cpu'] for p in parts[:6]], list(range(300000, 300006)))
        self.assertEqual([(p['graphs'], p['fence'], p['graph']) for p in parts if p['calls']], [(2, 200000, 500000)])

    def test_missing_or_invalid_parts_never_shift_indices(self):
        lines = capture(120, 4)
        detail = list(breakdown(2))
        for broken in (detail[:2] + detail[3:], detail[1:], detail[:-1],
                       [s.replace('idx=3', 'idx=7') for s in detail],
                       [s.replace('wall=900000', 'wall=1000001') for s in detail]):
            timed = trace.with_intervals(trace.read_trace(lines + broken))
            self.assertEqual(list(trace.part_rows(timed)), [])
            self.assertEqual(len([r for r in timed if 'gap' in r]), 3)
        for bad in ('fgtrace part game=2', detail[1].replace('cpu=300000', 'cpu=7')):
            with self.assertRaises(ValueError):
                trace.read_trace(lines + detail + [bad])
        late = trace.read_trace(lines + detail)
        late[2]['filled'] = late[2]['last_end'] - 1
        self.assertEqual(list(trace.part_rows(trace.with_intervals(late))), [])

    def test_part_export_and_missing_timed_bridge(self):
        lines = capture(120, 6) + list(breakdown(2))
        lines += [s.replace('incomplete=0', 'incomplete=1') if 'calls=1' in s else s for s in breakdown(3)]
        with tempfile.TemporaryDirectory() as folder:
            log, frames, parts = [Path(folder) / name for name in ('trace.log', 'frames.csv', 'parts.csv')]
            log.write_text('\n'.join(lines))
            buf = io.StringIO()
            args = ['fg_trace', str(log), '--stalls', '--csv', str(frames), '--parts-csv', str(parts)]
            with patch.object(sys, 'argv', args), contextlib.redirect_stdout(buf):
                trace.main()
            with frames.open() as f:
                self.assertEqual(len(list(csv.DictReader(f))), 6)
            with parts.open() as f:
                rows = list(csv.DictReader(f))
            self.assertEqual(len(rows), 12)
            self.assertEqual(rows[2]['fence'], '200000')
            self.assertIn('part=3/6 n=2 sr_samples=1 incomplete=1', buf.getvalue())
            self.assertIn('fence p50_ms=0.200', buf.getvalue())
            with patch.object(sys, 'argv', args[:-1] + [str(log)]), contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit):
                    trace.main()
            self.assertEqual(log.read_text(), '\n'.join(lines))

    def test_handoff_growth_and_replay_work(self):
        lines = capture(120, 8) + ticket(1) + ticket(2, delay=5000000) + ticket(3) + ticket(4)
        rows = trace.read_trace(lines)
        rows[6].pop('ready')
        rows[6]['replaycpu'] = 0
        out = trace.with_intervals(rows)
        self.assertEqual([r.get('handoff_change') for r in out[2:]], [5000000, None, -5000000, None, None, None])
        self.assertEqual([out[2][k + '_delta'] for k in ('replay', 'replaycpu', 'sr', 'graph')], [3000] * 4)
        self.assertNotIn('replaycpu_delta', out[6])
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            trace.stall_report(out, (250, 350))
        self.assertIn('growth_over_half_refresh=1/2', buf.getvalue())
        self.assertIn('handoff_change n=2 p50_ms=-5.000 p99_ms=5.000', buf.getvalue())

    def test_wait_without_new_pipeline_and_display_tail(self):
        lines = capture(120, 6) + [work(2), work(1)] + ticket(1) + ticket(2)
        lines[-1] += ' precpu=17000 guest=10000'
        rows = trace.read_trace(lines)
        rows[2]['actual'] += rows[2]['refresh']
        out = trace.with_intervals(rows)
        self.assertEqual([r.get('slow1') for r in out], [None, 0, 1, 0, 0, 0])
        a = out[2]
        self.assertEqual((a['pso_delta'], a['make_delta'], a['pw_delta']), (0, 30, 5000))
        self.assertEqual((a['precpu'], a['guest'], a['prewall']), (17000, 10000, a['entry'] - out[1]['pushed']))
        self.assertEqual((a['first_part'], a['last_part'], a['last_from_ready']), (4000, 3500, 500))
        self.assertEqual(out[3]['advance'], 0)
        for r in out[3:]:
            self.assertNotIn('pw_delta', r)
        self.assertNotIn('first_part', out[4])

    def test_stalls_use_same_intervals_as_display_rate(self):
        rows = trace.read_trace(capture(120, 242))
        rows[5]['result'] = -1
        rows[9].pop('actual')
        rows[49]['actual'] = rows[48]['actual']
        rows[83]['actual'] += rows[83]['refresh']
        del rows[12]
        timed = trace.with_intervals(rows)
        gaps = trace.summarize(rows)[0]['display_interval']
        self.assertEqual([r['gap'] for r in timed if 'gap' in r], gaps)
        slow = [r['gap'] for r in timed if r.get('slow1')]
        self.assertAlmostEqual(len(slow) * 1e9 / sum(slow), trace.distribution(gaps, True)['low1_fps'])
        self.assertEqual(sum(r.get('slow1', 0) for r in timed), 3)

    def test_stall_boundaries_and_counter_reset(self):
        rows = trace.read_trace(capture(120, 8) + [work(1), work(2, 0), work(3), work(4)])
        rows[2]['pw'] = 0
        rows[4]['refresh'] = 11111111
        rows[6]['swap'] = 2
        out = trace.with_intervals(rows)
        self.assertNotIn('pw_delta', out[2])
        self.assertNotIn('first_part', out[2])
        for i in (4, 5, 6):
            self.assertNotIn('gap', out[i])
        for bad in ('fgtrace work game=1', 'fgtrace stick at=20', work(1, 0)):
            with self.assertRaises(ValueError):
                trace.read_trace(capture(120, 2) + [work(1), bad])

    def test_instant_original_then_prediction(self):
        lines = capture(120, 8)
        for j in range(8):
            lines[j] = lines[j].replace(f'gen={(j+1)%2}', f'gen={j%2}') + ' response=1'
        for game in range(1, 5):
            lines.extend(ticket(game))
        lines.append('fgtrace stick at=50000000 lx=32767 ly=0 rx=0 ry=0')
        rows = trace.read_trace(lines)
        self.assertEqual([r['seq'] for r in rows if 'stick_to_original' in r], [3])
        self.assertEqual(rows[2]['stick_to_original'], rows[2]['actual'] - 50000000)
        for r in rows[::2]:
            r['end'] = r['begin']
        self.assertEqual(trace.summarize(rows)[0]['fg_host'], [5000000]*4)
        self.assertEqual(sum(v['observed'] for v in trace.cadence_30_to_60(rows).values()), 3)
        rows[2]['response'] = 0
        self.assertFalse(trace.adjacent(rows[1], rows[2]))
        self.assertEqual(sum(v['observed'] for v in trace.cadence_30_to_60(rows).values()), 2)
        missing = trace.read_trace([l for l in lines if 'fgtrace show seq=3 ' not in l])
        self.assertFalse(any('stick_to_original' in r for r in missing))

    def test_script_timing_and_csv(self):
        lines = capture(120, 36)
        for n in range(1, 19):
            lines.extend(ticket(n) + [work(n)])
            lines[-2] += f' precpu=1000 guest=0 nvn={n+100}'
        lines.extend(['fgtrace stick at=500000000 lx=0 ly=0 rx=0 ry=0',
                      'fgtrace stick at=10000000 lx=0 ly=0 rx=-32767 ry=0',
                      'fgtrace stick at=150000000 lx=0 ly=0 rx=-32767 ry=0'])
        with tempfile.TemporaryDirectory() as folder:
            log, output = Path(folder) / 'trace.log', Path(folder) / 'out.csv'
            log.write_text('\n'.join(lines))
            buf = io.StringIO()
            args = ['fg_trace', str(log), '--stalls', '--csv', str(output), '--turn-window-ms', '200', '300']
            with patch.object(sys, 'argv', args), contextlib.redirect_stdout(buf):
                trace.main()
            with output.open() as stream:
                joined = list(csv.DictReader(stream))
            self.assertEqual(int(joined[14]['stick_age']), int(joined[14]['entry']) - 10000000)
            self.assertEqual(joined[-1]['stick_age'], '')
            self.assertEqual(joined[14]['pw_delta'], '5000')
            self.assertEqual(joined[14]['handoff_change'], '0')
            self.assertEqual(joined[14]['replaycpu_delta'], '3000')
            self.assertEqual(joined[14]['nvn'], '108')
            self.assertEqual(joined[14]['nvn'], joined[15]['nvn'])
            self.assertEqual(joined[15]['pw_delta'], '')
            self.assertIn('turn intervals=6 new_tickets=3', buf.getvalue())
            self.assertIn('later_hold intervals=12 new_tickets=6', buf.getvalue())

    def test_ticket_join_and_overlap(self):
        # The worker takes the job before the submitting thread returns.
        lines = ticket(2) + capture(120, 4) + ticket(1, post=0) + ticket(2)
        rows = trace.read_trace(lines)
        series, counts, _ = trace.summarize(rows)
        self.assertEqual(series['ready_interval'], [33333334])
        self.assertEqual(series['fps_tick'], [400, 400])
        self.assertEqual(series['enqueue'], [2000, 2000])
        self.assertEqual(series['ready_to_replay'], [1000, 1000])
        self.assertEqual(series['replay_to_fill'], [1999000, 1999000])
        self.assertEqual(series['game_cpu'], [4000])
        self.assertEqual(series['perf_after'], [800])
        self.assertEqual(series['perf_before'], [800])
        self.assertEqual(series['original_ready_to_display'][0], rows[1]['actual'] - rows[1]['ready'])
        self.assertEqual(counts['queue_submits'], 4)
        self.assertEqual(counts['submit_samples'], 1)
        for name in trace.TIMERS:
            self.assertEqual(series[name], [3000])
        with tempfile.TemporaryDirectory() as folder:
            log, output = Path(folder) / 'trace.log', Path(folder) / 'out.csv'
            log.write_text('\n'.join(lines))
            with patch.object(sys, 'argv', ['fg_trace', str(log), '--csv', str(output)]), contextlib.redirect_stdout(io.StringIO()):
                trace.main()
            with output.open() as stream:
                joined = list(csv.DictReader(stream))
            self.assertEqual([row['post'] for row in joined], ['0', '0', '1', '1'])
            self.assertEqual(joined[3]['sr'], '6000')

    def test_ticket_missing_reset_and_boundaries(self):
        rows = trace.read_trace(capture(120, 8) + ticket(1) + ticket(3) + ticket(4))
        rows[6]['sr'] = 0
        series, counts, _ = trace.summarize(rows)
        self.assertEqual(counts['submit_samples'], 1)
        self.assertNotIn('sr', series)
        self.assertEqual(series['graph'], [3000])
        rows[6]['swap'] += 1
        self.assertNotIn('ready_interval', trace.summarize(rows)[0])
        for extra in (['fgtrace source game=2'], ['fgtrace replay game=2'], ticket(1, delay=1)):
            with self.assertRaises(ValueError):
                trace.read_trace(capture(120, 4) + ticket(1) + extra)

    def test_four_refresh_attribution(self):
        rows = trace.read_trace(capture(120, 4) + ticket(1) + ticket(2))
        rows[2]['actual'] += 2 * rows[2]['refresh']
        rows[2]['filled'] += 10000000
        group = trace.cadence_30_to_60(rows)['lead_at_least_refresh']
        self.assertEqual(group['four_or_more_traced'], 1)
        self.assertEqual(group['ready_long'], 0)
        self.assertEqual(group['handoff_grew_over_half_refresh'], 1)
        rows[2]['ready'] += 10000000
        group = trace.cadence_30_to_60(rows)['lead_at_least_refresh']
        self.assertEqual(group['ready_long'], 1)
        self.assertEqual(group['handoff_grew_over_half_refresh'], 0)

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
