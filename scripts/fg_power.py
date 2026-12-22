#!/usr/bin/env python3
"""Report selected SoC energy counters over one fg_trace.py display interval."""
import argparse
import csv
import io
import math
from pathlib import Path
import re
import subprocess
from collections import defaultdict


# Android presentation feedback uses MONOTONIC. Perfetto normally uses BOOTTIME.
# Reject suspend across the recording instead of aligning the two by wall time.
SQL = """
CREATE PERFETTO TABLE win AS
SELECT {start} + min(ts-clock_value) AS lo, {stop} + min(ts-clock_value) AS hi,
       max(ts-clock_value) - min(ts-clock_value) AS drift
FROM clock_snapshot WHERE clock_name='MONOTONIC';

CREATE PERFETTO VIEW states AS
SELECT c.ts, lead(c.ts, 1, trace_end()) OVER (PARTITION BY t.id ORDER BY c.ts, c.id) - c.ts AS dur,
       t.cpu, t.name, cast(c.value AS INT) AS val
FROM counter c JOIN cpu_counter_track t ON c.track_id=t.id
WHERE t.name IN ('cpufreq','cpuidle');
CREATE PERFETTO VIEW freq AS SELECT ts, dur, cpu, val AS khz FROM states WHERE name='cpufreq';
CREATE PERFETTO VIEW idle AS SELECT ts, dur, cpu, val AS state FROM states WHERE name='cpuidle';
CREATE VIRTUAL TABLE residency USING SPAN_JOIN(freq PARTITIONED cpu, idle PARTITIONED cpu);

SELECT 'clock' AS kind, 'offset' AS channel, lo AS ts, drift AS value FROM win
UNION ALL
SELECT 'loss', name, 0, value FROM stats WHERE severity='data_loss' AND value>0
UNION ALL
SELECT t.type, t.name, c.ts, cast(c.value AS INT)
FROM counter c JOIN counter_track t ON t.id=c.track_id
WHERE t.type IN ('power_rails','android_energy_estimation_breakdown') OR t.name='batt.voltage_uv'
UNION ALL
SELECT 'cpu', cpu, CASE WHEN state IN (-1,4294967295) THEN khz ELSE 0 END AS active_khz,
       sum(min(ts+dur,hi)-max(ts,lo))
FROM residency, win WHERE ts<hi AND ts+dur>lo AND dur>0 GROUP BY cpu, active_khz
"""


def frame_window(rows):
    times = [int(r['actual']) for r in rows if int(r['actual'] or 0) > 0]
    if len(times) < 2 or any(b <= a for a, b in zip(times, times[1:])):
        raise ValueError('need increasing display feedback for a single run')
    return times[0], times[-1]


def watts(samples, lo, hi):
    """Interpolate cumulative microjoules at both frame boundaries."""
    points = sorted(samples)
    if not points or points[0][0] > lo or points[-1][0] < hi:
        return None
    delta = 0.0
    for (a, x), (b, y) in zip(points, points[1:]):
        if b <= lo or a >= hi:
            continue
        if b <= a or b-a > 1_000_000_000 or x < 0 or y < x:
            return None
        delta += (y-x) * (min(b, hi)-max(a, lo)) / (b-a)
    return delta * 1000 / (hi-lo) if delta > 0 else None


def cpu_estimate(profile, residency, voltage_uv, duration):
    """Active cores only, using the device's per-frequency current model (mA)."""
    def array(name):
        match = re.search(r'^\s*' + re.escape(name) + r'=\[([^]]+)\]', profile, re.M)
        if not match:
            raise ValueError('missing ' + name)
        return [float(s) for s in match[1].split(',')]

    tables = []
    for i, cores in enumerate(array('cpu.clusters.cores')):
        speeds = array(f'cpu.core_speeds.cluster{i}')
        currents = array(f'cpu.core_power.cluster{i}')
        if not cores.is_integer() or cores < 1 or len(speeds) != len(currents):
            raise ValueError('inconsistent CPU profile')
        tables.extend([dict(zip(speeds, currents))] * int(cores))
    if set(residency) != set(range(len(tables))) or not voltage_uv or min(voltage_uv) <= 0:
        raise ValueError('missing CPU or voltage data')
    ma = 0.0
    for cpu, table in enumerate(tables):
        if sum(residency[cpu].values()) != duration:
            raise ValueError('incomplete CPU coverage')
        for khz, ns in residency[cpu].items():
            if khz:
                if khz not in table or not math.isfinite(table[khz]) or table[khz] <= 0:
                    raise ValueError(f'no current for cpu{cpu} at {khz} kHz')
                ma += table[khz] * ns / duration
    return ma * (sum(voltage_uv) / len(voltage_uv)) / 1e9


def report(rows, duration, channels, profile=None):
    tracks = defaultdict(list)
    residency = defaultdict(dict)
    voltage = []
    first = next(rows, None)
    if not first or first['kind'] != 'clock' or first['ts'] == '[NULL]' or int(first['value']) > 1_000_000:
        raise ValueError('missing or unstable MONOTONIC clock mapping')
    lo = int(first['ts'])
    hi = lo + duration
    for row in rows:
        kind, name = row['kind'], row['channel']
        ts, value = int(row['ts']), int(row['value'])
        if kind == 'loss':
            raise ValueError('trace data loss: ' + name)
        if kind == 'cpu':
            residency[int(name)][ts] = value
        elif name == 'batt.voltage_uv':
            if lo <= ts <= hi:
                voltage.append(value)
        else:
            tracks[kind, name].append((ts, value))

    # The meter and the EnergyConsumer can describe the same hardware.
    # Never add one to the other or fill gaps with the active-core model.
    for kind, pattern in [('power_rails', 'power.{}_uws'), ('android_energy_estimation_breakdown', '{}')]:
        powers = [watts(tracks[kind, pattern.format(name)], lo, hi) for name in channels]
        for name, power in zip(channels, powers):
            print(kind, name, 'unavailable' if power is None else f'{power:.4f} W')
        if len(channels) > 1 and None not in powers:
            print(kind, 'selected sum', f'{sum(powers):.4f} W')
    if profile is not None:
        try:
            estimate = cpu_estimate(profile, residency, voltage, duration)
        except ValueError as exc:
            print('CPU active-core estimate unavailable:', exc)
        else:
            print(f'CPU active-core estimate {estimate:.4f} W (all processes, excludes GPU and NPU)')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('trace', type=Path)
    parser.add_argument('frames', type=Path, help='CSV from fg_trace.py')
    parser.add_argument('--channels', nargs='+', required=True, help='distinct, non-overlapping channel names from dumpsys powerstats')
    parser.add_argument('--profile', type=Path, help='optional dumpsys batterystats --power-profile for CPU estimates')
    args = parser.parse_args()
    if len(set(args.channels)) != len(args.channels):
        parser.error('duplicate channels')
    try:
        with args.frames.open(newline='') as file:
            start, stop = frame_window(csv.DictReader(file))
        result = subprocess.run(['trace_processor', 'query', str(args.trace), SQL.format(start=start, stop=stop)],
                                capture_output=True, text=True)
        if result.returncode:
            parser.error(result.stderr)
        print(f'Display window {(stop-start)/1e9:.3f} s')
        report(csv.DictReader(io.StringIO(result.stdout.lstrip())), stop-start, args.channels,
               args.profile.read_text() if args.profile else None)
    except (ValueError, KeyError, OSError) as exc:
        parser.error(str(exc))


if __name__ == '__main__':
    main()
