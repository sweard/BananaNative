#!/usr/bin/env python3
"""Prewarm lists of the Vulkan replay (dm/gfx/vk_android/vka_pwlist.h): the pipeline keys a run made, which the next start makes ahead on background threads.

A profile's seed list, dm/games/<id>/vk_prewarm.bin, is compiled into the Android host (dm/games/game.py seed) and gives a first start the keys of our own runs, so the
pipelines of the game's first scenes are made while it plays its logos and menus instead of all at once at its first 3D frame. It is made from the <cache>.keys files
that phone runs of the current host write beside their pipeline cache (DM_VK_PCACHE=<file> writes <file>.keys), one run per driver (the system driver and Turnip may
take different vertex input paths, so their keys differ), the earliest-needed keys first.

Usage:
  vk_prewarm.py show <list>...                      counts by kind, the header's key layout
  vk_prewarm.py merge -o <out> <list>...            the records of every list, each once, in the order of the first list, then the keys the next ones add
  vk_prewarm.py seed <id> <list>...                 merge into the profile's dm/games/<id>/vk_prewarm.bin (replaced), then show it
  vk_prewarm.py import-compute <id> <manifest> -o <out> [--nxnative-revision <commit> --main <build ID> ...]   extract Vulkan compute seed candidates from a Metal pso_manifest.tsv[.gz]
A list of another key layout than the first is refused (exit 1): every list must come from the same host build. So is a damaged one (its header's checksum; 0: not recorded). After a change to vka_gkey (vka_gkey.h) the profiles'
seeds no longer load (the host logs a [RED] line; dm/host/tests t_android_pwlist fails): make them again from runs of the new host.
"""
import argparse
import gzip
import hashlib
import re
import struct
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
MAGIC1, MAGIC2 = b'NXVKPW1\0', b'NXVKPW2\0'
HDR1, HDR2 = struct.Struct('<8sII'), struct.Struct('<8sIIII')   # pwhdr, pwhdr2
REC = struct.Struct('<BBBBI5Q')                                  # pwrec: kind, bad, inst[2], klen, key[5]
KINDS = {0: 'vertex', 1: 'compute', 2: 'mesh'}


class Error(Exception):
    pass


def import_compute(manifest: Path, shader_map: Path) -> tuple[list[str], int]:
    """Return unique base compute keys in manifest order and the number missing from the map."""
    keys: dict[str, bool] = {}
    opener = gzip.open if manifest.suffix == '.gz' else open
    with opener(manifest, 'rt', encoding='utf-8') as f:
        for line in f:
            row = line.split()
            if not row or row[0] != 'C':
                continue
            if len(row) != 2 or not re.fullmatch(r'[0-9a-fA-F]{16}(?:_b)?', row[1]):
                continue
            key = row[1].removesuffix('_b').lower()
            keys[key] = False
    with shader_map.open(encoding='utf-8') as f:
        for line in f:
            cols = line.split('\t', 4)
            if len(cols) >= 4 and cols[2] == 'compute':
                key = cols[3].lower()
                if key in keys and key != '0' * 16:
                    keys[key] = True
    matched = [key for key, present in keys.items() if present]
    return matched, len(keys) - len(matched)


def xxh64(data):
    """XXH64 (seed 0), as vkpg_hash64 (dm/gfx/vk_android/vka_psogate.h) computes it"""
    p1, p2, p3, p4, p5 = 0x9E3779B185EBCA87, 0xC2B2AE3D27D4EB4F, 0x165667B19E3779F9, 0x85EBCA77C2B2AE63, 0x27D4EB2F165667C5
    mask, n = (1 << 64) - 1, len(data)

    def rot(x, r):
        return (x << r | x >> (64 - r)) & mask

    def step(acc, word):
        return rot((acc + word * p2) & mask, 31) * p1 & mask

    end = n & ~31
    if end:
        a, b, c, d = (p1 + p2) & mask, p2, 0, -p1 & mask
        for w0, w1, w2, w3 in struct.iter_unpack('<4Q', data[:end]):
            a, b, c, d = step(a, w0), step(b, w1), step(c, w2), step(d, w3)
        h = (rot(a, 1) + rot(b, 7) + rot(c, 12) + rot(d, 18)) & mask
        for acc in (a, b, c, d):
            h = ((h ^ step(0, acc)) * p1 + p4) & mask
    else:
        h = p5
    h = (h + n) & mask
    o = end
    while o + 8 <= n:
        h = (rot(h ^ step(0, int.from_bytes(data[o:o + 8], 'little')), 27) * p1 + p4) & mask; o += 8
    if o + 4 <= n:
        h = (rot(h ^ (int.from_bytes(data[o:o + 4], 'little') * p1 & mask), 23) * p2 + p3) & mask; o += 4
    for byte in data[o:]:
        h = rot(h ^ (byte * p5 & mask), 11) * p1 & mask
    h = (h ^ h >> 33) * p2 & mask
    h = (h ^ h >> 29) * p3 & mask
    return h ^ h >> 32


def checksum(data):
    """An NXVKPW2 list's checksum, the header's last field (vka_pwlist.h vka_pw_sum): over the header with that field 0 and the records; never 0, which means not recorded"""
    v = xxh64(struct.pack('<2Q', xxh64(data[:HDR2.size - 4] + bytes(4)), xxh64(data[HDR2.size:])))
    return (v ^ v >> 32) & 0xffffffff or 1


def parse(data, name='list'):
    """(gkey_size, layout, [(record bytes with bad zeroed, kind)]) of a list's bytes; a list that does not match the checksum it carries is refused"""
    if data[:8] == MAGIC2 and len(data) >= HDR2.size:
        _, gsz, n, layout, recorded = HDR2.unpack_from(data); o = HDR2.size
        if recorded and recorded != checksum(data):
            raise Error(f'{name}: damaged (its contents do not match its checksum)')
    elif data[:8] == MAGIC1 and len(data) >= HDR1.size:
        _, gsz, n = HDR1.unpack_from(data); layout = None; o = HDR1.size
    else:
        raise Error(f'{name}: not a prewarm list (NXVKPW1 / NXVKPW2)')
    recs = []
    for index in range(n):   # a bad record still counts towards the header's total.
        if o + REC.size > len(data):
            raise Error(f'{name}: missing or incomplete header for record {index + 1} of {n}')
        kind, bad, i0, i1, klen, *keys = REC.unpack_from(data, o)
        size = REC.size + ((klen + 7) & ~7)
        if klen > gsz or o + size > len(data):
            raise Error(f'{name}: record {index} runs past the file')
        if not bad:   # retained records already have a zero bad flag.
            recs.append((bytes(data[o:o + size]), kind))
        o += size
    return gsz, layout, recs


def merge(lists):
    """[(name, bytes)] → one list's bytes (NXVKPW2): every record once, in first-seen order"""
    if not lists:
        raise Error('no list given')
    gsz0 = layout0 = None; seen = set(); out = []
    for name, data in lists:
        gsz, layout, recs = parse(data, name)
        if layout is None:
            raise Error(f'{name}: an NXVKPW1 list has no key layout fingerprint: take a list written by a current host')
        if gsz0 is None:
            gsz0, layout0 = gsz, layout
        elif (gsz, layout) != (gsz0, layout0):
            raise Error(f'{name}: key layout {layout:08x} (size {gsz}) is not the first list\'s {layout0:08x} (size {gsz0}): lists of different host builds')
        for rec, _ in recs:
            if rec not in seen:
                seen.add(rec); out.append(rec)
    return HDR2.pack(MAGIC2, gsz0, len(out), layout0, 0) + b''.join(out)


# The TSV represents only plain compute and vertex/pixel[/geometry] pipelines.
# Sparse fields name vka_gkey members, in little endian for the Android host.
STATE_FIELDS = {
    'cfmt0': (0, 'I'), 'cfmt1': (4, 'I'), 'dfmt': (32, 'I'), 'sfmt': (36, 'I'),
    'ncolor': (40, 'B'), 'samples': (41, 'B'), 'topo': (42, 'B'), 'depth_clamp': (44, 'B'),
    'gl_depth': (48, 'B'), 'vin_u': (52, 'I'), 'tex_u4': (96, 'Q'), 'vin_static': (208, 'I'),
}
for attachment in range(2):
    for index, field in enumerate(('en', 'src', 'dst', 'op', 'srca', 'dsta', 'opa', 'mask')):
        STATE_FIELDS[f'att{attachment}.{field}'] = (144 + attachment * 8 + index, 'B')


def recipe_state(fields):
    state = bytearray(992)
    for field in fields:
        name, value = field.split('=')
        offset, fmt = STATE_FIELDS[name]
        struct.pack_into('<' + fmt, state, offset, int(value))
    return bytes(state if state[208] else state[:212])


def recipe_keys(shader_map):
    keys = {}
    for line in shader_map.read_text(encoding='utf-8').splitlines():
        row = line.split('\t', 4)
        if len(row) >= 4 and row[2] in ('vertex', 'pixel', 'geometry', 'compute'):
            keys[row[3]] = row[2]
    return keys


def recipe_list(profile, path):
    """Compile the reviewable build-specific recipes, checking shader keys and stages."""
    keys = recipe_keys(profile.table('shader_map.tsv'))
    states, records, modules = {}, {}, {}
    for i, line in enumerate(path.read_text(encoding='utf-8').splitlines(), 1):
        if not line or line.startswith('#'):
            continue
        kind, *args = line.split('\t')
        try:
            if kind == 'build' and not modules:
                version, *ids = args
                modules = dict(pair.split('=') for pair in ids)
                expected = profile.builds()[version].copy()
                del expected['display']
                if modules != expected or 'main' not in modules or any(
                        not re.fullmatch(r'[a-zA-Z0-9_]+', m) or not re.fullmatch(r'[0-9a-f]{32}', b)
                        for m, b in modules.items()):
                    raise ValueError('capture does not match the registered modules')
                continue
            if kind == 'state' and args[0] not in states:
                states[args[0]] = recipe_state(args[1:])
                continue
            if kind == 'compute' and len(args) == 1:
                stages, body = ['compute'], b''
            elif kind == 'draw' and len(args) in (3, 4):
                body = states[args.pop(0)]
                stages = ['vertex', 'pixel', 'geometry'][:len(args)]
            else:
                raise ValueError('unknown or malformed recipe')
            if [keys[k] for k in args] != stages:
                raise ValueError('shader stage mismatch')
            slots = [int(k, 16) for k in args] + [0] * (5 - len(args))
            record = REC.pack(int(kind == 'compute'), 0, 0, 0, len(body), *slots)
            records[record + body + bytes(-len(body) % 8)] = None
        except (ValueError, KeyError, IndexError, struct.error) as e:
            raise ValueError(f'{path}:{i}: invalid pipeline recipe: {e}') from e
    if not modules or not records:
        raise ValueError(f'{path}: expected a build and pipeline recipes')
    return modules, HDR2.pack(MAGIC2, 992, len(records), 0x3710792d, 0) + b''.join(records)


def show(name, data):
    gsz, layout, recs = parse(data, name)
    by = {}
    for _, k in recs:
        by[KINDS.get(k, f'kind {k}')] = by.get(KINDS.get(k, f'kind {k}'), 0) + 1
    lay = f'{layout:08x}' if layout is not None else 'none (NXVKPW1)'
    return f'{name}: {len(recs)} keys ({", ".join(f"{v} {k}" for k, v in sorted(by.items())) or "none"}), key size {gsz}, layout {lay}, {len(data)} bytes'


def main(argv):
    a = argv[1:]
    try:
        if len(a) >= 2 and a[0] == 'show':
            for p in a[1:]:
                print(show(p, Path(p).read_bytes()))
        elif len(a) >= 4 and a[0] == 'merge' and a[1] == '-o':
            out = Path(a[2]); data = merge([(p, Path(p).read_bytes()) for p in a[3:]])
            tmp = out.with_name(out.name + '.tmp'); tmp.write_bytes(data); tmp.replace(out); print(show(str(out), data))
        elif len(a) >= 3 and a[0] == 'seed':
            sys.path.insert(0, str(REPO / 'dm/games')); import game
            out = game.load(a[1]).dir / game.SEED; data = merge([(p, Path(p).read_bytes()) for p in a[2:]])
            tmp = out.with_name(out.name + '.tmp'); tmp.write_bytes(data); tmp.replace(out); print(show(str(out), data))
        elif a and a[0] == 'import-compute':
            parser = argparse.ArgumentParser(prog='vk_prewarm.py import-compute')
            parser.add_argument('id')
            parser.add_argument('manifest', type=Path)
            parser.add_argument('--nxnative-revision', help='full seedds/nxnative commit for the source notice')
            parser.add_argument('--main', action='append', default=[], help='matching main module build ID, repeatable')
            parser.add_argument('-o', '--output', type=Path, required=True)
            args = parser.parse_args(a[1:])
            sys.path.insert(0, str(REPO / 'dm/games')); import game
            profile = game.load(args.id)
            keys, missing = import_compute(args.manifest, profile.table('shader_map.tsv'))
            if not keys:
                raise Error(f'{args.manifest}: no base compute keys match the profile')
            header = ['# Vulkan compute prewarm shader keys, in capture order.']
            if args.nxnative_revision:
                if not re.fullmatch('[0-9a-f]{40}', args.nxnative_revision) or not args.main:
                    raise Error('nxnative imports need the full commit hash and at least one --main build ID')
                header = ['# SPDX-License-Identifier: MIT', '# Copyright (c) 2026 seedds. See LICENSE at the repository root.',
                          '# Base compute keys in manifest order, matched to this profile. Source:',
                          f'# https://github.com/seedds/nxnative/blob/{args.nxnative_revision}/dm/games/{profile.id}/pso_manifest.tsv.gz',
                          '# Original SHA-256 ' + hashlib.sha256(args.manifest.read_bytes()).hexdigest()]
            if args.main:
                known = {row.get('main') for row in profile.builds().values()}
                if not set(args.main) <= known:
                    raise Error('unregistered --main build ID')
                header.append('# main ' + ' '.join(sorted(set(args.main))))
            game.write_if_changed(args.output, '\n'.join(header + keys) + '\n')
            print(f'{args.output}: {len(keys)} compute keys ({missing} missing from the profile shader map)')
        else:
            print(__doc__, file=sys.stderr); return 1
    except (Error, OSError, EOFError, UnicodeError) as e:
        print(f'vk_prewarm.py: {e}', file=sys.stderr); return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
