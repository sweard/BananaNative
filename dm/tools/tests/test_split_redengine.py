"""shader_split: REDengine 3's shader caches (The Witcher 3: Wild Hunt — Complete Edition). shadernx.cache (rdhs_shaders) is a run of records {u64 hash, u8 1, u32 raw length,
u32 stored length, one zstd frame}, each a whole GLSLC output, ended by an index and the footer {u64 index offset, 'RDHS', u32 3}; staticshadernx.cache (fzlc_shaders) is a
'FZLC' header and a table of chunks whose joined zstd frames hold the GLSLC outputs, which run across chunk boundaries. Synthetic bytes only."""
import contextlib
import io
import struct
import tempfile
import unittest
import zlib
from pathlib import Path

from dm.tools.tests.test_split_gzip import fz, ss

ZSTD = ss.zstd_mod()


def program(salt):
    """A GLSLC output of a vertex and a pixel stage whose code differs by salt, so each program has keys of its own"""
    stages = []
    for ctl, code in (fz.VS, fz.PS):
        code = bytearray(code); code[-8:] = bytes.fromhex('0f00000000000000'); code[-16:-8] = struct.pack('<Q', 0x0f00 + salt); stages.append((ctl, bytes(code)))
    return fz.glslc(stages)


def rdhs(blobs, index=b'materials/a.w2mg\0', raw_delta=0):
    d = bytearray()
    for i, b in enumerate(blobs):
        z = ZSTD.compress(b); d += struct.pack('<QBII', 0x1000 + i, 1, len(b) + raw_delta, len(z)) + z
    at = len(d)
    return bytes(d) + index + struct.pack('<Q4sI', at, ss.RDHS, 3)


def fzlc(data, chunk, compress=True):
    parts = [data[i:i + chunk] for i in range(0, len(data), chunk)]
    stored = [ZSTD.compress(p) if compress else p for p in parts]
    at = 12 + 12 * len(parts); head = bytearray(ss.FZLC + struct.pack('<II', len(parts), at)); pos = at
    for p, s in zip(parts, stored): pos += len(s); head += struct.pack('<3I', len(s), len(p), pos)
    return bytes(head) + b''.join(stored)


def nvn2_record(key_size, stage, metadata=b'', attribute=None, ctl_size=0xd8):
    code = bytearray(0x100)
    struct.pack_into('<I', code, 0, {'vs': 0x400, 'ps': 0x1400, 'cs': 0}[stage])
    if attribute is not None: code[0x18 + attribute] = 0x02
    ctl = bytearray(ctl_size)
    struct.pack_into('<4sI', ctl, 0, ss.CTL_MAGIC, 0xc9)
    struct.pack_into('<I16xI', ctl, 0x30, len(ctl), len(code))
    if stage == 'cs':
        ctl[0x56] = 5
        if ctl_size >= 0x64: struct.pack_into('<3I', ctl, 0x58, 32, 1, 1)
    header = struct.pack('<8xII28xI', len(code), len(ctl), len(metadata) // 3)
    payload = header + code + ctl + metadata
    return bytes(key_size) + struct.pack('<I', len(payload)) + payload


def switch2_material(payload, raw_delta=0):
    compressed = zlib.compress(payload)
    record = struct.pack('<QBII', 0, 1, len(payload) + raw_delta, len(compressed)) + compressed
    return record + b'index' + struct.pack('<Q8xQ', len(record), len(record)) + ss.RDHS_SWITCH2


class RedEngineCaches(unittest.TestCase):
    def scan(self, data, name):
        with tempfile.TemporaryDirectory() as t, contextlib.redirect_stdout(io.StringIO()) as log:
            path = Path(t) / Path(name).name; path.write_bytes(data)
            result = ss.scan_file((str(path), name))
        return result, log.getvalue()

    def test_material_cache_records(self):
        (rel, keys, pairs, extra), log = self.scan(rdhs([program(1), program(2)]), 'content/content0/shadernx.cache')
        self.assertEqual(log, ''); self.assertEqual(extra, {})
        self.assertEqual(len(keys), 4); self.assertEqual(sorted(v[1] for v in keys.values()), ['ps', 'ps', 'vs', 'vs'])
        self.assertEqual(len(pairs), 2)

    def test_static_cache_joins_chunks(self):   # each program is cut across chunks: read chunk by chunk, no output would be whole
        data = program(1) + program(2)
        (rel, keys, pairs, extra), log = self.scan(fzlc(data, len(data) // 5), 'content/content0/staticshadernx.cache')
        self.assertEqual(log, ''); self.assertEqual(len(keys), 4); self.assertEqual(len(pairs), 2)

    def test_static_cache_stub(self):   # the DLCs' copies: one chunk kept uncompressed, no shaders
        (rel, keys, pairs, extra), log = self.scan(fzlc(bytes(28), 28, compress=False), 'dlc/dlc1/content/staticshadernx.cache')
        self.assertEqual((keys, log), ({}, ''))

    def test_damaged_record_is_named(self):
        (rel, keys, pairs, extra), log = self.scan(rdhs([program(1)], raw_delta=4), 'content/patch0/shadernx.cache')
        self.assertEqual(keys, {}); self.assertEqual(extra[0], 'unreadable')
        self.assertIn('content/patch0/shadernx.cache: record 0 at 0x0 decompresses to', log)

    def test_damaged_first_record_flag_is_named(self):
        data = bytearray(rdhs([program(1)])); data[8] = 2
        (_, keys, pairs, extra), log = self.scan(data, 'content/patch0/shadernx.cache')
        self.assertEqual((keys, pairs, extra[0]), ({}, set(), 'unreadable'))
        self.assertIn('record 0 at 0x0: flag 2', log)

    def test_zstd_errors_name_the_record_or_chunk(self):
        static = fzlc(program(1), len(program(1)))
        static_at = struct.unpack_from('<I', static, 8)[0]
        frames = [('shadernx.cache', rdhs([program(1)]), 17, 'record 0 at 0x0'),
                  ('staticshadernx.cache', static, static_at, f'chunk 0 at {static_at:#x}')]
        for name, cache, at, where in frames:
            with self.subTest(name=name):
                data = bytearray(cache); data[at + 4] |= 0x08   # the Zstandard frame descriptor's reserved bit
                (_, keys, pairs, extra), log = self.scan(data, name)
                self.assertEqual((keys, pairs, extra[0]), ({}, set(), 'unreadable'))
                self.assertIn(f'{name}: {where}: invalid zstd frame', log)

    def test_missing_static_chunk_reports_an_unreadable_file(self):
        first = program(1)
        data = bytearray(fzlc(first + program(2), len(first), compress=False))
        struct.pack_into('<I', data, 24, 0)   # second chunk's stored length, with its declared raw length intact
        (_, keys, pairs, extra), log = self.scan(data, 'content/content0/staticshadernx.cache')
        self.assertEqual((keys, pairs, extra[0]), ({}, set(), 'unreadable'))
        self.assertIn(f'chunk 1 at {36 + len(first):#x}: {len(first)} decoded bytes but no stored data', log)

    def test_flag_without_footer_is_not_a_cache(self):   # byte 8 is 1 but there is no RDHS footer: read as a plain file, where the program is still found
        data = bytes(8) + b'\x01' + bytes(7) + program(1)
        (rel, keys, pairs, extra), log = self.scan(data, 'other.bin')
        self.assertEqual(log, ''); self.assertEqual(len(keys), 2)

    def test_switch2_material_cache_reads_zlib_payload(self):
        payload = nvn2_record(16, 'vs', b'123456')[20:]
        (_, keys, pairs, extra), log = self.scan(switch2_material(payload), 'renamed.cache')
        self.assertEqual([v[1] for v in keys.values()], ['vs'])
        self.assertEqual((pairs, extra, log), (set(), {}, ''))

    def test_switch2_material_cache_rejects_wrong_decoded_size(self):
        payload = nvn2_record(16, 'vs')[20:]
        (_, keys, _, extra), log = self.scan(switch2_material(payload, raw_delta=-1), 'material.cache')
        self.assertEqual((keys, extra[0]), ({}, 'unreadable'))
        self.assertIn('RDHS record at 0x0: zlib stream does not match the declared lengths', log)

    def test_switch2_material_cache_rejects_impossible_decoded_size(self):
        payload = nvn2_record(16, 'vs')[20:]
        (_, keys, _, extra), log = self.scan(switch2_material(payload, raw_delta=1 << 30), 'material.cache')
        self.assertEqual((keys, extra[0]), ({}, 'unreadable'))
        self.assertIn('RDHS record at 0x0: impossible decoded length', log)

    def test_switch2_material_uses_footer_even_without_cache_suffix(self):
        data = switch2_material(nvn2_record(16, 'vs')[20:])
        for name in ('shader.CACHE', 'renamed.bin'):
            with self.subTest(name=name):
                (_, keys, _, extra), log = self.scan(data, name)
                self.assertEqual(([v[1] for v in keys.values()], extra, log), (['vs'], {}, ''))

    def test_switch2_static_footer_can_repeat_non_offsets(self):
        # The last four payload bytes and count look like a repeated 4 GiB index.
        footer = struct.pack('<I8xQ', 1, 1 << 32) + ss.RDHS_SWITCH2
        (_, keys, _, extra), log = self.scan(nvn2_record(16, 'ps') + footer, 'static.cache')
        self.assertEqual(([v[1] for v in keys.values()], extra, log), (['ps'], {}, ''))

    def test_switch2_cache_on_seekable_stream_without_fileno(self):
        record = nvn2_record(16, 'cs')
        data = record * 2 + struct.pack('<I16x', 2) + ss.RDHS_SWITCH2
        found = ss.rdhs_switch2_shaders(ss.ArchiveReader(io.BytesIO(data)), '/static.cache')
        self.assertEqual(len(found), 2)
        self.assertEqual(len(ss.uniq_keys(found)), 1)

    def test_switch2_truncated_compute_configuration_is_named(self):
        # The stage byte is present but the thread group and shared memory are missing.
        payload = nvn2_record(16, 'cs', ctl_size=0x58)[20:]
        (_, keys, _, extra), log = self.scan(switch2_material(payload), 'material.cache')
        self.assertEqual((keys, extra[0]), ({}, 'unreadable'))
        self.assertIn('RDHS record at 0x0: truncated NVN2 compute configuration', log)

    def test_switch2_static_cache_requires_footer_count(self):
        record = nvn2_record(16, 'cs', b'123')
        for count in (1, 2):
            with self.subTest(count=count):
                footer = struct.pack('<I16s', count, bytes(range(16))) + ss.RDHS_SWITCH2
                (_, keys, pairs, extra), log = self.scan(record + footer, 'renamed.cache')
                if count == 1:
                    self.assertEqual([v[1] for v in keys.values()], ['cs'])
                    self.assertEqual((pairs, extra, log), (set(), {}, ''))
                else:
                    self.assertEqual((keys, extra[0]), ({}, 'unreadable'))
                    self.assertIn('read 1 static shaders, expected 2', log)

    def test_switch2_vertex_outputs_cover_separately_bound_pixel_inputs(self):
        records = nvn2_record(16, 'vs') + nvn2_record(16, 'ps', attribute=3)
        footer = struct.pack('<I16s', 2, bytes(range(16))) + ss.RDHS_SWITCH2
        (_, keys, _, _), log = self.scan(records + footer, 'static.cache')
        cover, pixels = ss.separable_pairs(keys)
        self.assertEqual(cover, {(v, p) for v in keys if keys[v][1] == 'vs' for p in keys if keys[p][1] == 'ps'})
        self.assertEqual((len(pixels), log), (1, ''))

    def test_cooked_asset_headers_and_texture_footer_are_not_shader_caches(self):
        for data, name in ((b'POTATO70' + program(1), 'data.bundle'),
                           (b'CC3W' + program(1), 'collision.cache'),
                           (b'CS3W' + program(1), 'sounds.cache'),
                           (b'CSPW' + program(1), 'en.w3speech'),
                           (program(1) + b'HCXT\x07\0\0\0', 'texture.cache')):
            with self.subTest(name=name):
                (_, keys, pairs, extra), log = self.scan(data, name)
                self.assertEqual((keys, pairs, extra, log), ({}, set(), {}, ''))


if __name__ == '__main__':
    unittest.main()
