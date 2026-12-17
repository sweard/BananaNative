#!/usr/bin/env python3
"""Analyze one Android DM_VK_FG_TRACE or DM_VK_FG_SPIKE run. Times are in ns."""
import argparse
from bisect import bisect_right
import csv
import math
import re
from collections import Counter, defaultdict
from itertools import groupby
from pathlib import Path


FIELDS = {
    'send': 'seq swap game gen refresh filled begin end acquire submit present returned want timing result',
    'gpu': 'seq span done',
    'show': 'seq actual earliest margin',
}
TIMERS = 'room replay replaycpu encoder slot join qlock qcall sr graph'.split()
TICKET_FIELDS = {
    'source': 'game entry capped ready pushed cpu sync',
    'replay': 'game taken perf post direct submits ' + ' '.join(TIMERS),
    'work': 'game parts first_begin first_end last_begin last_end pso make pw',
}
OPTIONAL_FIELDS = 'precpu guest nvn stick_age response stick_to_original'.split()
PART_FIELDS = 'game idx start wall cpu calls graphs setup input flush fence queue graph incomplete'.split()
COMMAND_FIELDS = ('serial submit_fence continued parked cmd_start cmd_end cmd_cpu '
                  'draws dispatches skipped reads scans slot join encoder').split()
COMMAND_TIMES = 'pre_cmd cmd_wall post_cmd'.split()
RECORD_TIMES = 'walk writes compare sets pipeline'.split()
RECORD_COUNTS = 'cs_hits cs_lookups offered emitted'.split()
RECORD_FIELDS = RECORD_TIMES + RECORD_COUNTS + ['core_start', 'core_end']
STAGE_TIMES = 'vs_write fs_write drv_write'.split()
STAGE_COUNTS = 'vs_count fs_count drv_count'.split()
STAGE_FIELDS = ['variant'] + STAGE_TIMES + STAGE_COUNTS
PART_CONTEXT = 'seq swap nvn gen parts direct post gap slow1 stick_age handoff handoff_change'.split()
STALL_COUNTERS = ('replay', 'replaycpu', 'sr', 'graph', 'pso', 'make', 'pw')
INTERVAL_FIELDS = ('gap slow1 advance prewall handoff handoff_change first_part last_part last_from_ready'.split()
                   + [k + '_delta' for k in STALL_COUNTERS])


def join_parts(ticket):
    # Keep a whole ticket or none. A missing middle record must not shift the part numbers.
    work, detail = ticket.get('work'), ticket.get('detail')
    if not work or not detail or len(detail) != work['parts']:
        return
    parts = [detail[i] for i in sorted(detail)]
    commands = any(k in p for p in parts for k in COMMAND_FIELDS)
    record = any(k in p for p in parts for k in RECORD_FIELDS)
    stages = any(k in p for p in parts for k in STAGE_FIELDS)
    end = work['first_begin']
    for i, part in enumerate(parts, 1):
        if part['idx'] != i or part['start'] < end or min(part['wall'], part['cpu']) < 0:
            return
        end = part['start'] + part['wall']
        if commands:
            if (any(part.get(k, -1) < 0 for k in COMMAND_FIELDS)
                    or not part['start'] <= part['cmd_start'] <= part['cmd_end'] <= end
                    or part['scans'] > part['reads'] or max(part['continued'], part['parked']) > 1):
                return
            part['pre_cmd'] = part['cmd_start'] - part['start']
            part['cmd_wall'] = part['cmd_end'] - part['cmd_start']
            part['post_cmd'] = end - part['cmd_end']
        if record:
            if (not commands or any(part.get(k, -1) < 0 for k in RECORD_TIMES + RECORD_COUNTS)
                    or any(part.get(k, -2) < -1 for k in ('core_start', 'core_end'))
                    or part['compare'] > part['sets'] or part['emitted'] > part['offered']
                    or part['cs_hits'] > part['cs_lookups']):
                return
            part['set_record'] = part['sets'] - part['compare']
        if stages and (not record or part.get('variant') not in (0, 1, 2)
                       or part['variant'] != parts[0]['variant']
                       or any(part.get(k, -1) < 0 for k in STAGE_TIMES + STAGE_COUNTS)):
            return
    if (parts[0]['start'] == work['first_begin'] and parts[0]['start'] + parts[0]['wall'] == work['first_end']
            and parts[-1]['start'] == work['last_begin'] and end == work['last_end']):
        work['detail'] = parts


SPIKE_FIELDS = ('swap seq refresh prev_game game prev_gen gen prev_actual actual prev_filled filled '
                'begin end acquire submit present returned prev_want want earliest margin').split()
SPIKE_TIMES = 'gap publication_gap fg_host present_to_target target_gap target_to_display'.split()


def read_spikes(lines):
    """Sparse samples have no denominator. Never include them in FPS, lows or percentiles."""
    found = {}
    for number, line in enumerate(lines, 1):
        match = re.search(r'\bfgspike (.*)', line)
        if not match:
            continue
        data = {k: int(v) for k, v in re.findall(r'(\w+)=(-?\d+)', match[1])}
        if (any(data.get(k, -1) < 0 for k in SPIKE_FIELDS)
                or not all(data[k] for k in ('seq', 'refresh', 'prev_actual'))
                or max(data['gen'], data['prev_gen']) > 1
                or not data['begin'] <= data['end'] <= data['submit'] <= data['present'] <= data['returned']
                or 2 * (data['actual'] - data['prev_actual']) < 7 * data['refresh']):
            raise ValueError(f'invalid fgspike on line {number}')
        row = {k: data[k] for k in SPIKE_FIELDS}
        row['gap'] = data['actual'] - data['prev_actual']
        if data['filled'] and data['prev_filled']:
            row['publication_gap'] = data['filled'] - data['prev_filled']
        row['fg_host'] = data['end'] - data['begin']
        if data['want']:
            row['present_to_target'] = data['want'] - data['present']
            row['target_to_display'] = data['actual'] - data['want']
            if data['prev_want']:
                row['target_gap'] = data['want'] - data['prev_want']
        key = row['swap'], row['seq']
        if found.setdefault(key, row) != row:
            raise ValueError(f'conflicting fgspike on line {number}, use one run per log')
    return [found[key] for key in sorted(found)]


def read_trace(lines):
    # Display reports arrive in batches. GPU results arrive on slot reuse.
    events, tickets = defaultdict(dict), defaultdict(dict)
    sticks = []
    for number, line in enumerate(lines, 1):
        match = re.search(r'\bfgtrace (send|show|gpu|source|replay|work|stick|part) (.*)', line)
        if not match:
            continue
        kind, text = match.groups()
        data = {k: int(v) for k, v in re.findall(r'(\w+)=(-?\d+)', text)}
        if kind == 'stick':
            try:
                sticks.append((data['at'], tuple(data[k] for k in ('lx', 'ly', 'rx', 'ry'))))
            except KeyError:
                raise ValueError(f'incomplete stick record on line {number}') from None
            continue
        if kind == 'part':
            if not all(k in data for k in PART_FIELDS) or data['idx'] < 1:
                raise ValueError(f'incomplete part record on line {number}')
            detail = tickets[data['game']].setdefault('detail', {})
            if detail.setdefault(data['idx'], data) != data:
                raise ValueError(f'conflicting part on line {number}, use one run per log')
            continue
        by_ticket = kind in TICKET_FIELDS
        fields = TICKET_FIELDS if by_ticket else FIELDS
        if not all(k in data for k in fields[kind].split()):
            raise ValueError(f'incomplete {kind} record on line {number}')
        sequence = tickets[data['game']] if by_ticket else events[data['seq']]
        if kind in sequence and sequence[kind] != data:
            raise ValueError(f'conflicting {kind} on line {number}, use one run per log')
        sequence[kind] = data
    for ticket in tickets.values():
        join_parts(ticket)
    rows = []
    for _, event in sorted(events.items()):
        if 'send' in event:
            ticket = tickets.get(event['send']['game'], {})
            rows.append({**event['send'], **event.get('gpu', {}), **event.get('show', {}),
                         **ticket.get('source', {}), **ticket.get('replay', {}), **ticket.get('work', {})})
    if not rows:
        raise ValueError('no fgtrace submissions found')
    # Gameplay can be several display slots ahead. Match the command at source entry,
    # not the time when the image appeared or when the log line was written.
    times, axes = [], []
    for at, state in sorted(sticks, key=lambda s: s[0]):
        if not axes or axes[-1] != state:
            times.append(at)
            axes.append(state)
    previous_original = None
    for row in rows:
        i = bisect_right(times, row.get('entry', 0)) - 1
        if i >= 0 and any(axes[i]):
            row['stick_age'] = row['entry'] - times[i]
        if not row['gen']:
            # First original whose source entry follows a changed stick.
            # This measures injection to display, not the game's input sampling.
            p = previous_original
            if (p and 'stick_age' in row and 0 < p.get('entry', 0) < times[i]
                    and p['game'] + 1 == row['game'] and 1 <= row['seq'] - p['seq'] <= 2
                    and p['swap'] == row['swap'] and panel(p) == panel(row)
                    and p.get('response') == row.get('response') and row['timing']
                    and row['result'] in (0, 1000001003) and row.get('actual', 0) >= row['entry']):
                row['stick_to_original'] = row['actual'] - times[i]
            previous_original = row
    return rows


def panel(row):
    hz = 1e9 / row['refresh'] if row['refresh'] else 0
    for nominal in (60, 90, 120):
        if abs(hz - nominal) <= 1:
            return nominal
    return round(hz, 1)


def adjacent(a, b):
    return (b['seq'] == a['seq'] + 1 and b['game'] - a['game'] in (0, 1)
            and a['swap'] == b['swap'] and panel(a) == panel(b)
            and a.get('response') == b.get('response'))


def summarize(rows):
    series = defaultdict(list)
    counts = Counter()
    gaps = Counter()
    previous = None
    for r in rows:
        kind = 'generated' if r['gen'] else 'original'
        counts[kind] += 1
        if r['result'] not in (0, 1000001003):  # VK_SUCCESS or VK_SUBOPTIMAL_KHR
            counts['failed'] += 1
            previous = None
            continue
        shown = r.get('actual', 0)
        if not r['timing']:
            counts['unsupported'] += 1
        elif not shown:
            counts['no_feedback'] += 1
        if 'span' in r:
            series['present_gpu_span'].append(r['span'])
            if not r.get('done'):
                counts['no_calibration'] += 1
        else:
            counts['no_gpu'] += 1
        series['acquire'].append(r['acquire'])
        series['submit_to_present_call'].append(r['present'] - r['submit'])
        series['present_call'].append(r['returned'] - r['present'])
        if not r['gen']:
            # One sample per original. The replay can start before the game returns
            # from enqueue, so never use pushed as the start of the worker wait.
            for start, end, name in [('entry', 'capped', 'fps_tick'), ('capped', 'ready', 'after_tick'),
                                     ('ready', 'pushed', 'enqueue'), ('ready', 'taken', 'ready_to_replay'),
                                     ('taken', 'filled', 'replay_to_fill'), ('ready', 'filled', 'ready_to_fill')]:
                if 0 < r.get(start, 0) <= r.get(end, 0):
                    series[name].append(r[end] - r[start])
            if r.get('cpu'):
                series['game_cpu'].append(r['cpu'])
            if 'sync' in r:
                series['game_sync'].append(r['sync'])
            if 'perf' in r:
                series['perf_after' if r['post'] else 'perf_before'].append(r['perf'])
            if 'stick_to_original' in r:
                series['stick_to_original'].append(r['stick_to_original'])
        # Instant submits the original before inference. Only the predicted
        # send carries the inference timestamps in this mode.
        if bool(r['gen']) == (r.get('response') == 1):
            series['fg_host'].append(r['end'] - r['begin'])
            if r['filled'] and r['begin'] >= r['filled']:
                series['filled_to_fg'].append(r['begin'] - r['filled'])
        if r.get('done', 0) >= r['submit'] > 0:
            series['submit_to_gpu_done'].append(r['done'] - r['submit'])
        if shown:
            for key in ('entry', 'ready', 'filled', 'present', 'done'):
                start = r.get(key, 0)
                if start and shown >= start:
                    series[f'{kind}_{key}_to_display'].append(shown - start)
            if r['want']:
                series['actual_minus_request'].append(shown - r['want'])
                if r['refresh'] and shown - r['want'] >= r['refresh']:
                    counts['over_one_refresh_after_request'] += 1
        if previous:
            p = previous
            delta_game = r['game'] - p['game']
            if not adjacent(p, r):
                counts['discontinuities'] += 1
            else:
                # Both sends carry their ticket's counters. Difference only the
                # transition to a new ticket, including original -> generated.
                if delta_game:
                    for key in ('entry', 'ready'):
                        if 0 < p.get(key, 0) < r.get(key, 0):
                            series[key + '_interval'].append(r[key] - p[key])
                    for key in TIMERS:
                        if key in p and key in r and r[key] >= p[key]:
                            series[key].append(r[key] - p[key])
                    if 'submits' in p and 'submits' in r and r['submits'] >= p['submits']:
                        counts['submit_samples'] += 1
                        counts['queue_submits'] += r['submits'] - p['submits']
                if delta_game and p['filled'] and r['filled'] > p['filled']:
                    series['game_interval'].append(r['filled'] - p['filled'])
                if shown and p.get('actual'):
                    delta = shown - p['actual']
                    if delta > 0:
                        series['display_interval'].append(delta)
                        before = 'generated' if p['gen'] else 'original'
                        series[f'{before}_to_{kind}'].append(delta)
                        if r['refresh']:
                            gaps[round(delta / r['refresh'])] += 1
                    else:
                        counts['nonincreasing'] += 1
        previous = r
    return series, counts, gaps


def distribution(values, rates=False):
    ordered = sorted(values)
    n = len(ordered)
    result = {'n': n}
    for q in (50, 95, 99):
        result[f'p{q}_ms'] = ordered[math.ceil(q * n / 100) - 1] / 1e6
    if rates:
        tail = ordered[-math.ceil(n / 100):]
        result['fps'] = n * 1e9 / sum(ordered)
        result['low1_fps'] = len(tail) * 1e9 / sum(tail)
    return result


def cadence_30_to_60(rows):
    """Classify the crossing to a new source ticket in either 2x order."""
    groups = defaultdict(lambda: Counter(observed=0, long=0, game_samples=0, game_gaps=0,
                                         both_long=0, long_calibrated=0, long_gpu_by_request=0))
    for a, b in zip(rows, rows[1:]):
        if (a['gen'], b['gen']) != ((1, 0) if b.get('response') == 1 else (0, 1)) or not adjacent(a, b):
            continue
        if b['game'] != a['game'] + 1:
            continue
        hz = panel(b)
        if hz not in (60, 90, 120) or panel(a) != hz:
            continue
        if any(r['result'] not in (0, 1000001003) or not r['timing'] or not r.get('actual') for r in (a, b)):
            continue
        gap = b['actual'] - a['actual']
        if gap <= 0:
            continue
        # At 90 Hz the longer half of the normal 1/2 pattern is two refreshes.
        refresh = b['refresh']
        budget = (1 if hz == 60 else 2) * refresh
        want = b['want']
        if not want:
            group = 'no_request'
        elif want > a['actual'] + budget:
            group = 'request_after_slot'
        elif not b['present']:
            group = 'unknown_lead'
        elif want - b['present'] < refresh:
            group = 'lead_under_refresh'
        else:
            group = 'lead_at_least_refresh'
        counts = groups[group]
        counts['observed'] += 1
        long_gap = gap > budget + refresh / 2
        counts['long'] += long_gap
        if 0 < a['filled'] < b['filled']:
            counts['game_samples'] += 1
            if b['filled'] - a['filled'] > 1e9 / 30 + refresh / 2:
                counts['game_gaps'] += 1
                counts['both_long'] += long_gap
            if hz == 120 and gap > 3.5 * refresh and 0 < a.get('ready', 0) < b.get('ready', 0):
                ready = b['ready'] - a['ready']
                counts['four_or_more_traced'] += 1
                counts['ready_long'] += ready > 1e9 / 30 + refresh / 2
                counts['handoff_grew_over_half_refresh'] += b['filled'] - a['filled'] - ready > refresh / 2
        if long_gap and want and 0 < b['submit'] <= b.get('done', 0) <= b['actual']:
            counts['long_calibrated'] += 1
            counts['long_gpu_by_request'] += b['done'] <= want
    return groups


def with_intervals(rows):
    """Attach each valid interval to its ending image. Use the same tail as distribution()."""
    out = []
    for _, group in groupby(rows, lambda r: (r['swap'], panel(r))):
        timed = []
        previous = None
        for row in group:
            r = row.copy()
            out.append(r)
            a = previous
            previous = r if r['result'] in (0, 1000001003) and r.get('actual', 0) > 0 else None
            if not (a and previous and adjacent(a, r) and r['actual'] > a['actual']):
                continue
            r['gap'] = r['actual'] - a['actual']
            r['slow1'] = 0
            timed.append(r)
            r['advance'] = r['game'] - a['game']
            if not r['advance']:
                continue  # same ticket in either order
            # The preceding ticket's host FG call can still be running during replay.
            # Its intersection with the whole SR part is an upper bound on SR overlap.
            if r.get('detail') and bool(a['gen']) == (a.get('response') == 1) and 0 < a['begin'] < a['end']:
                r['detail'] = [dict(p, prev_fg_overlap=max(0, min(a['end'], p['start'] + p['wall'])
                                                          - max(a['begin'], p['start']))) for p in r['detail']]
            if 0 < a.get('pushed', 0) <= r.get('entry', 0) and r.get('precpu', -1) >= 0:
                r['prewall'] = r['entry'] - a['pushed']
            if 0 < r.get('ready', 0) <= r['filled']:
                r['handoff'] = r['filled'] - r['ready']
                if 0 < a.get('ready', 0) <= a['filled']:
                    r['handoff_change'] = r['handoff'] - (a['filled'] - a['ready'])
            if r.get('parts', 0) and 0 < r['first_begin'] <= r['first_end'] <= r['last_end'] <= r['filled']:
                r['first_part'] = r['first_end'] - r['first_begin']
                if r['first_begin'] <= r['last_begin'] <= r['last_end']:
                    r['last_part'] = r['last_end'] - r['last_begin']
                    if r.get('ready', 0):
                        r['last_from_ready'] = r['last_end'] - r['ready']
            for key in STALL_COUNTERS:
                if key in a and key in r and r[key] >= a[key]:
                    r[key + '_delta'] = r[key] - a[key]
        for r in sorted(timed, key=lambda r: -r['gap'])[:math.ceil(len(timed) / 100)]:
            r['slow1'] = 1
    return out


def part_rows(rows):
    for r in rows:
        if r.get('advance') and 'first_part' in r:
            for part in r.get('detail', ()):
                yield {**{k: r[k] for k in PART_CONTEXT if k in r}, **part}


def report_parts(rows):
    groups = defaultdict(list)
    for p in part_rows(rows):
        groups[p['parts'], p['idx']].append(p)
    for (count, idx), parts in sorted(groups.items()):
        sr = [p for p in parts if p['calls'] and p['graphs'] and not p['incomplete']]
        print(f'    part={idx}/{count} n={len(parts)} sr_samples={len(sr)} '
              f"incomplete={sum(bool(p['incomplete']) for p in parts)}")
        overlaps = [p['prev_fg_overlap'] for p in parts if 'prev_fg_overlap' in p]
        if overlaps:
            print(f'      prev_fg_overlap={sum(t > 0 for t in overlaps)}/{len(overlaps)}')
        commands = [p for p in parts if 'cmd_wall' in p]
        if commands:
            print('      commands', ' '.join(f'{k}={sum(p[k] for p in commands)}'
                                            for k in ('draws', 'dispatches', 'skipped', 'reads', 'scans', 'continued', 'parked')))
        record = [p for p in parts if 'set_record' in p]
        if record:
            cores = [p for p in record if min(p['core_start'], p['core_end']) >= 0]
            print('      recording', ' '.join(f'{k}={sum(p[k] for p in record)}' for k in RECORD_COUNTS),
                  f"core_changed={sum(p['core_start'] != p['core_end'] for p in cores)}/{len(cores)}")
        stages = [p for p in record if 'variant' in p]
        if stages:
            print('      variants', sorted({p['variant'] for p in stages}),
                  ' '.join(f'{k}={sum(p[k] for p in stages)}' for k in STAGE_COUNTS))
        for samples, keys in ((parts, ('wall', 'cpu')),
                              (commands, COMMAND_TIMES + ['cmd_cpu', 'slot', 'join', 'encoder']),
                              (record, RECORD_TIMES + ['set_record']),
                              (stages, STAGE_TIMES),
                              (sr, ('setup', 'input', 'flush', 'fence', 'queue', 'graph'))):
            if not samples:
                continue
            for key in keys:
                stats = distribution([p[key] for p in samples])
                print(f"      {key} p50_ms={stats['p50_ms']:.3f} p99_ms={stats['p99_ms']:.3f}")


def stall_report(batch, window):
    """Compare matched intervals without attributing a ticket's work twice."""
    timed = [r for r in batch if 'gap' in r]
    start, end = window
    groups = {
        'slowest_1pct': [r for r in timed if r['slow1']],
        'other': [r for r in timed if not r['slow1']],
        'turn': [r for r in timed if start * 1e6 <= r.get('stick_age', -1) < end * 1e6],
        'later_hold': [r for r in timed if r.get('stick_age', -1) >= end * 1e6],
    }
    print(f'  scripted_turn_ms=[{start},{end})')
    for label, samples in groups.items():
        advancing = [r for r in samples if r['advance']]
        measured = [r for r in advancing if 'handoff' in r and r['refresh'] > 0]
        late = sum(r['handoff'] > r['refresh'] / 2 for r in measured)
        changes = [r for r in measured if 'handoff_change' in r]
        grew = sum(r['handoff_change'] > r['refresh'] / 2 for r in changes)
        print(f'  {label} intervals={len(samples)} new_tickets={len(advancing)} '
              f'handoff_over_half_refresh={late}/{len(measured)} growth_over_half_refresh={grew}/{len(changes)}')
        for key in ('gap', 'prewall', 'precpu', 'guest', 'handoff', 'handoff_change', 'first_part', 'last_part',
                    'last_from_ready', 'replay_delta', 'replaycpu_delta', 'sr_delta', 'graph_delta', 'make_delta', 'pw_delta'):
            values = [r[key] for r in (samples if key == 'gap' else advancing)
                      if key in r and (key in ('last_from_ready', 'handoff_change') or r[key] >= 0)]
            if values:
                stats = distribution(values)
                print(f"    {key} n={len(values)} p50_ms={stats['p50_ms']:.3f} p99_ms={stats['p99_ms']:.3f}")
        report_parts(advancing)


def report(rows, cadence=False, window=None):
    # Do not bridge a refresh transition or a swapchain recreation.
    for (swap, hz, response), group in groupby(rows, lambda r: (r['swap'], panel(r), r.get('response'))):
        batch = list(group)
        series, counts, gaps = summarize(batch)
        label = '' if response is None else f' response={response}'
        print(f"swap={swap} panel={hz or 'unknown'} seq={batch[0]['seq']}..{batch[-1]['seq']}{label}",
              ' '.join(f'{k}={v}' for k, v in sorted(counts.items())))
        if gaps:
            print('  refresh_intervals', ' '.join(f'{k}x={v}' for k, v in sorted(gaps.items())))
        if cadence:
            for group, values in sorted(cadence_30_to_60(batch).items()):
                print('  generated_to_original' if response == 1 else '  original_to_generated', group, ' '.join(f'{k}={v}' for k, v in values.items()))
        if window:
            stall_report(batch, window)
        for name, samples in sorted(series.items()):
            stats = distribution(samples, name in ('display_interval', 'game_interval', 'entry_interval', 'ready_interval'))
            print(f'  {name} n={len(samples)}', ' '.join(f'{k}={v:.3f}' for k, v in stats.items() if k != 'n'))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--csv', type=Path, help='export joined measurements')
    parser.add_argument('--parts-csv', type=Path, help='export complete replay breakdowns from DM_VK_FG_TRACE=2')
    parser.add_argument('--spikes-csv', type=Path, help='export only DM_VK_FG_SPIKE events, without frame statistics')
    parser.add_argument('--cadence-30-to-60', action='store_true',
                        help='compare game and display gaps for 2× FG at 30 game FPS on 60/90/120 Hz displays')
    parser.add_argument('--stalls', action='store_true', help='compare the slowest display intervals and scripted turns')
    parser.add_argument('--turn-window-ms', nargs=2, type=int, metavar=('START', 'END'), default=(250, 350),
                        help='scripted stick interval for --stalls (default 250 350)')
    args = parser.parse_args()
    if not 0 <= args.turn_window_ms[0] < args.turn_window_ms[1]:
        parser.error('turn window must have 0 <= START < END')
    try:
        if args.spikes_csv:
            if args.csv or args.parts_csv or args.stalls or args.cadence_30_to_60:
                parser.error('export sparse events separately from continuous traces')
            if args.log.resolve() == args.spikes_csv.resolve():
                parser.error('select separate log and CSV paths')
            with args.log.open(encoding='utf-8', errors='replace') as f:
                spikes = read_spikes(f)
            with args.spikes_csv.open('w', newline='', encoding='utf-8') as f:
                writer = csv.DictWriter(f, SPIKE_FIELDS + SPIKE_TIMES)
                writer.writeheader()
                writer.writerows(spikes)
            print(f'fgspike records={len(spikes)} (sparse display feedback only)')
            return
        with args.log.open(encoding='utf-8', errors='replace') as f:
            rows = read_trace(f)
        paths = [path.resolve() for path in (args.log, args.csv, args.parts_csv) if path]
        if len(set(paths)) != len(paths):
            parser.error('select separate log and CSV paths')
        if args.stalls or args.csv or args.parts_csv:
            rows = with_intervals(rows)
        if args.csv:
            with args.csv.open('w', newline='', encoding='utf-8') as f:
                fields = {**FIELDS, **TICKET_FIELDS}
                names = list(dict.fromkeys(' '.join(fields.values()).split())) + OPTIONAL_FIELDS + INTERVAL_FIELDS
                writer = csv.DictWriter(f, names)
                writer.writeheader()
                writer.writerows({k: v for k, v in r.items() if k != 'detail'} for r in rows)
        if args.parts_csv:
            with args.parts_csv.open('w', newline='', encoding='utf-8') as f:
                writer = csv.DictWriter(f, PART_CONTEXT + PART_FIELDS + COMMAND_FIELDS + COMMAND_TIMES
                                        + ['prev_fg_overlap'] + RECORD_FIELDS + ['set_record'] + STAGE_FIELDS)
                writer.writeheader()
                writer.writerows(part_rows(rows))
        report(rows, args.cadence_30_to_60, args.turn_window_ms if args.stalls else None)
    except (OSError, ValueError) as error:
        parser.error(str(error))


if __name__ == '__main__':
    main()
