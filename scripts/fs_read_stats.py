#!/usr/bin/env python3
"""Measure read locality in a DM_FSLOG trace, using completion order per guest path."""
import argparse
from collections import defaultdict
import math
from pathlib import Path
import sys


def analyze(lines, start=0, end=math.inf):
    files = defaultdict(list)
    unknown = 0
    for number, line in enumerate(lines, 1):
        parts = line.rstrip("\r\n").split("\t")
        try:
            if len(parts) not in (5, 6):
                raise ValueError
            time, path, offset, length = parts[:4]
            time, offset, length = float(time), int(offset), int(length)
            if not math.isfinite(time) or length < 0 or (offset < 0 and length):
                raise ValueError
        except ValueError:
            raise ValueError(f"invalid DM_FSLOG row {number}") from None
        if not length or not start <= time < end:
            continue
        if path in ("", "?"):
            unknown += length
        else:
            files[path].append((offset, offset + length))

    rows = []
    for path, spans in files.items():
        total = sum(b - a for a, b in spans)
        sequential = sum(b == c for (_, b), (c, _) in zip(spans, spans[1:]))
        high = unique = 0
        for a, b in sorted(spans):
            unique += max(0, b - max(a, high))
            high = max(high, b)
        rows.append((path, len(spans), total, unique, total - unique, sequential))
    return sorted(rows, key=lambda row: (-row[2], row[0])), unknown


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    parser.add_argument("--start", type=float, default=0, help="first included second")
    parser.add_argument("--end", type=float, default=math.inf, help="first excluded second")
    args = parser.parse_args()
    if not 0 <= args.start < args.end:
        parser.error("expected 0 <= start < end")
    try:
        with args.trace.open(encoding="utf-8", errors="replace") as stream:
            rows, unknown = analyze(stream, args.start, args.end)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
    print("path", "reads", "bytes", "unique_bytes", "reread_bytes", "sequential_reads", sep="\t")
    for row in rows:
        print(*row, sep="\t")
    if unknown:
        print(f"Excluded {unknown} bytes with unknown paths", file=sys.stderr)


if __name__ == "__main__":
    main()
