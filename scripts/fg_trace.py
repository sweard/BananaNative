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


def read_trace(lines):
    # Display reports arrive in batches. GPU results arrive on slot reuse.
    events = defaultdict(dict)
    for number, line in enumerate(lines, 1):
        match = re.search(r'\bfgtrace (send|show|gpu) (.*)', line)
        if not match:
            continue
        kind, text = match.groups()
        data = {k: int(v) for k, v in re.findall(r'(\w+)=(-?\d+)', text)}
        if not all(k in data for k in FIELDS[kind].split()):
            raise ValueError(f'incomplete {kind} record on line {number}')
        sequence = events[data['seq']]
        if kind in sequence and sequence[kind] != data:
            raise ValueError(f'conflicting {kind} on line {number}, use one run per log')
        sequence[kind] = data
    rows = []
    for _, event in sorted(events.items()):
        if 'send' in event:
            rows.append({**event['send'], **event.get('gpu', {}), **event.get('show', {})})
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
            series['fg_host'].append(r['end'] - r['begin'])
            if r['filled'] and r['begin'] >= r['filled']:
                series['filled_to_fg'].append(r['begin'] - r['filled'])
        if r.get('done', 0) >= r['submit'] > 0:
            series['submit_to_gpu_done'].append(r['done'] - r['submit'])
        if shown:
            for key in ('filled', 'present', 'done'):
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
            if r['seq'] != p['seq'] + 1 or delta_game not in (0, 1):
                counts['discontinuities'] += 1
            else:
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


def report(rows):
    # Do not bridge a refresh transition or a swapchain recreation.
    for (swap, hz), group in groupby(rows, lambda r: (r['swap'], panel(r))):
        batch = list(group)
        series, counts, gaps = summarize(batch)
        print(f"swap={swap} panel={hz or 'unknown'} seq={batch[0]['seq']}..{batch[-1]['seq']}",
              ' '.join(f'{k}={v}' for k, v in sorted(counts.items())))
        if gaps:
            print('  refresh_intervals', ' '.join(f'{k}x={v}' for k, v in sorted(gaps.items())))
        for name, samples in sorted(series.items()):
            stats = distribution(samples, name in ('display_interval', 'game_interval'))
            print(f'  {name} n={len(samples)}', ' '.join(f'{k}={v:.3f}' for k, v in stats.items() if k != 'n'))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--csv', type=Path, help='export joined measurements')
    args = parser.parse_args()
    try:
        with args.log.open(encoding='utf-8', errors='replace') as f:
            rows = read_trace(f)
        if args.csv:
            if args.log.resolve() == args.csv.resolve():
                parser.error('select a separate CSV output')
            with args.csv.open('w', newline='', encoding='utf-8') as f:
                writer = csv.DictWriter(f, list(dict.fromkeys(' '.join(FIELDS.values()).split())))
                writer.writeheader()
                writer.writerows(rows)
        report(rows)
    except (OSError, ValueError) as error:
        parser.error(str(error))


if __name__ == '__main__':
    main()
