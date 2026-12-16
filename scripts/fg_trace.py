#!/usr/bin/env python3
"""Analyze one Android DM_VK_FG_TRACE run. Input times and CSV fields are in ns."""
import argparse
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
}


def read_trace(lines):
    # Display reports arrive in batches. GPU results arrive on slot reuse.
    events, tickets = defaultdict(dict), defaultdict(dict)
    for number, line in enumerate(lines, 1):
        match = re.search(r'\bfgtrace (send|show|gpu|source|replay) (.*)', line)
        if not match:
            continue
        kind, text = match.groups()
        data = {k: int(v) for k, v in re.findall(r'(\w+)=(-?\d+)', text)}
        by_ticket = kind in TICKET_FIELDS
        fields = TICKET_FIELDS if by_ticket else FIELDS
        if not all(k in data for k in fields[kind].split()):
            raise ValueError(f'incomplete {kind} record on line {number}')
        sequence = tickets[data['game']] if by_ticket else events[data['seq']]
        if kind in sequence and sequence[kind] != data:
            raise ValueError(f'conflicting {kind} on line {number}, use one run per log')
        sequence[kind] = data
    rows = []
    for _, event in sorted(events.items()):
        if 'send' in event:
            ticket = tickets.get(event['send']['game'], {})
            rows.append({**event['send'], **event.get('gpu', {}), **event.get('show', {}),
                         **ticket.get('source', {}), **ticket.get('replay', {})})
    if not rows:
        raise ValueError('no fgtrace submissions found')
    return rows


def panel(row):
    hz = 1e9 / row['refresh'] if row['refresh'] else 0
    for nominal in (60, 90, 120):
        if abs(hz - nominal) <= 1:
            return nominal
    return round(hz, 1)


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
            if r['seq'] != p['seq'] + 1 or delta_game not in (0, 1) or r['swap'] != p['swap'] or panel(r) != panel(p):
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
    """Classify original → generated intervals against a 60 FPS display budget."""
    groups = defaultdict(lambda: Counter(observed=0, long=0, game_samples=0, game_gaps=0,
                                         both_long=0, long_calibrated=0, long_gpu_by_request=0))
    for a, b in zip(rows, rows[1:]):
        if a['gen'] or not b['gen'] or a['swap'] != b['swap']:
            continue
        if b['seq'] != a['seq'] + 1 or b['game'] != a['game'] + 1:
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


def report(rows, cadence=False):
    # Do not bridge a refresh transition or a swapchain recreation.
    for (swap, hz), group in groupby(rows, lambda r: (r['swap'], panel(r))):
        batch = list(group)
        series, counts, gaps = summarize(batch)
        print(f"swap={swap} panel={hz or 'unknown'} seq={batch[0]['seq']}..{batch[-1]['seq']}",
              ' '.join(f'{k}={v}' for k, v in sorted(counts.items())))
        if gaps:
            print('  refresh_intervals', ' '.join(f'{k}x={v}' for k, v in sorted(gaps.items())))
        if cadence:
            for group, values in sorted(cadence_30_to_60(batch).items()):
                print('  original_to_generated', group, ' '.join(f'{k}={v}' for k, v in values.items()))
        for name, samples in sorted(series.items()):
            stats = distribution(samples, name in ('display_interval', 'game_interval', 'entry_interval', 'ready_interval'))
            print(f'  {name} n={len(samples)}', ' '.join(f'{k}={v:.3f}' for k, v in stats.items() if k != 'n'))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--csv', type=Path, help='export joined measurements')
    parser.add_argument('--cadence-30-to-60', action='store_true',
                        help='compare game and display gaps for 2× FG at 30 game FPS on 60/90/120 Hz displays')
    args = parser.parse_args()
    try:
        with args.log.open(encoding='utf-8', errors='replace') as f:
            rows = read_trace(f)
        if args.csv:
            if args.log.resolve() == args.csv.resolve():
                parser.error('select a separate CSV output')
            with args.csv.open('w', newline='', encoding='utf-8') as f:
                fields = {**FIELDS, **TICKET_FIELDS}
                writer = csv.DictWriter(f, list(dict.fromkeys(' '.join(fields.values()).split())))
                writer.writeheader()
                writer.writerows(rows)
        report(rows, args.cadence_30_to_60)
    except (OSError, ValueError) as error:
        parser.error(str(error))


if __name__ == '__main__':
    main()
