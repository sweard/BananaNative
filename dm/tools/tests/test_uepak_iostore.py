"""IoStore shader resolution using synthetic TOCs, libraries and shader groups; no game files or keys."""
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/gfx/tools'))
import uepak


def chunk_id(n, kind):
    return struct.pack('<QHBB', n, 0, 0, kind)


LIB = chunk_id(1, uepak.IO_SHADER_LIBRARY)
GROUP = chunk_id(2, uepak.IO_SHADER_CODE)
OTHER = chunk_id(3, uepak.IO_SHADER_CODE)


def library(groups):
    """One shader per group: (chunk ID, decoded bytes, stored bytes), frequency pixel."""
    n = len(groups)
    b = struct.pack('<II', 1, 1) + bytes(20) + struct.pack('<I', n) + bytes(20 * n)
    b += struct.pack('<I', n) + b''.join(gid for gid, _, _ in groups)
    b += struct.pack('<III', 1, 0, n) + struct.pack('<I', n)
    b += b''.join(struct.pack('<Q', 3 | i << 4) for i in range(n))
    b += struct.pack('<I', n)
    b += b''.join(struct.pack('<IIII', i, 1, len(raw), len(stored)) for i, (_, raw, stored) in enumerate(groups))
    return b + struct.pack(f'<I{n}I', n, *range(n))


def container(root, name, chunks, encrypted=False, compressed=False, version=8):
    """A minimal TOC with each chunk in a separate 4 KB block. Oodle's test stand-in is zlib."""
    path = root / name
    path.parent.mkdir(parents=True, exist_ok=True)
    head = bytearray(144); head[:16] = uepak.TOC_MAGIC; head[16] = version
    struct.pack_into('<9I', head, 20, 144, len(chunks), len(chunks), 12, int(compressed), 32, 4096, 0, 1)
    head[80] = 2 if encrypted else 0
    ids, ranges, blocks, data = bytearray(), bytearray(), bytearray(), bytearray()
    for i, (gid, raw) in enumerate(chunks):
        stored = zlib.compress(raw) if compressed else raw
        ids += gid; ranges += (i * 4096).to_bytes(5, 'big') + len(raw).to_bytes(5, 'big')
        blocks += len(data).to_bytes(5, 'little') + len(stored).to_bytes(3, 'little') + len(raw).to_bytes(3, 'little') + bytes([int(compressed)])
        data += stored
    path.write_bytes(head + ids + ranges + blocks + (b'Oodle' + bytes(27) if compressed else b''))
    path.with_suffix('.ucas').write_bytes(data)
    return path


class IoStore(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(); self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name); self.romfs = self.root / 'RomFS'; self.romfs.mkdir()
        self.work = self.root / 'work'

    def run_job(self, decode=None):
        # The NSO and pak paths are outside this test's scope; TOC parsing, resolution and archive writing are real.
        with patch.object(uepak, 'nso_image', return_value=(b'', 0, 0)), patch.object(uepak, 'unreal_paks', return_value=[]):
            return uepak.job(str(self.romfs), 'unused-main', str(self.work), decode=decode or (lambda data, size: data))

    def shaders(self, entry):
        b = (self.work / 'archives' / entry['name']).read_bytes(); a: dict = uepak.archive(b)
        self.assertEqual(a['maps'], [(0, len(a['shaders']))])
        self.assertEqual(a['indices'], list(range(len(a['shaders']))))
        self.assertTrue(all(e[1] == e[2] and e[3] == 3 for e in a['shaders']))
        return [b[a['code'] + e[0]:a['code'] + e[0] + e[1]] for e in a['shaders']]

    # an asset-only sibling must not force an archive decode for inline shaders.
    def test_movie_pak_is_neither_inline_nor_archive(self):
        with patch.object(uepak, 'footer', return_value=(0, 0, 40, b'', 11)):
            for filename, expected in (
                (b'Movie.bk2\0', None),
                (b'Material.uexp\0', True),
                (b'ShaderArchive-Game.ushaderbytecode\0', False),
            ):
                with self.subTest(filename=filename):
                    p = self.romfs / 'Game.pak'
                    index = struct.pack('<iiQiiQQ', 0, 1, 0, 0, 1, 40, len(filename))
                    p.write_bytes(index + filename)
                    self.assertIs(uepak.inline_shaders(str(p)), expected)

    def test_inline_probe_reads_adjacent_toc_only(self):
        path = self.romfs / 'content.pak'
        adjacent = container(self.romfs, 'Base.utoc', [(chunk_id(1, uepak.IO_EXPORT_BUNDLE), b'export')])
        container(self.romfs, 'Nested/Other.utoc', [(LIB, b'shader library')])
        with patch.object(uepak, 'Toc', wraps=uepak.Toc) as read:
            self.assertTrue(uepak.inline_in_containers(str(path)))
        read.assert_called_once_with(str(adjacent))

    def test_desktop_lzna_and_bitknit(self):
        import shader_split as split
        try: import ooz  # noqa: F401
        except ImportError: self.skipTest('desktop pack dependency pyooz')
        with patch.dict(split.os.environ, {}, clear=True), patch.object(split, '_OODLE', None):
            for codec in (5, 11):
                with self.subTest(codec=codec):
                    self.assertEqual(split.oodle(bytes((0x8c, codec, 0x7f, 0xff, 65)), 64), b'A' * 64)
                    data = bytes(range(64))
                    self.assertEqual(split.oodle(bytes((0xcc, codec)) + data, len(data)), data)

    def test_desktop_inline_oodle_without_host(self):
        import shader_split as split
        try: import ooz  # noqa: F401
        except ImportError: self.skipTest('desktop pack dependency pyooz')
        # Kraken memset quantum, then a stored quantum wrapping a shader table.
        block = bytes.fromhex('8c0607ffff41')
        table = struct.pack('<I20sII', 1, bytes(20), 1, len(block)) + block + struct.pack('<IB', 64, 3)
        with patch.dict(split.os.environ, {}, clear=True), patch.object(split, '_OODLE', None):
            self.assertIsNone(split.oodle_supposed(block[:2], 64))
            with patch.object(zlib, 'compress', return_value=b'\xcc\x06' + table):
                path = container(self.romfs, 'Game.utoc', [(chunk_id(1, uepak.IO_EXPORT_BUNDLE), table)], compressed=True)
            data = uepak.Toc(str(path)).read(0, decode=split.oodle)
            self.assertEqual(data, table)
            out = []
            with patch.object(uepak, 'sage_record', return_value=(None, b'ctl', b'code')) as record, \
                    patch.object(split, 'nvn2_stage', return_value='pixel'), patch.object(split, 'check', return_value=None):
                split.ue_inline_shaders(data, 'package', out)
            record.assert_called_once_with(b'A' * 64)
            self.assertEqual(out, [('package#UE20', 'pixel', b'ctl', b'code')])

    def test_oodle_dead_worker_is_reaped_without_losing_log(self):
        import shader_split as split
        from io import BytesIO
        from unittest.mock import Mock
        request = Mock()
        request.flush.side_effect = BrokenPipeError()
        request.close.side_effect = BrokenPipeError()
        response = Mock()
        err = BytesIO(b'decoder stopped')
        worker = Mock()
        worker.poll.return_value = 1
        with patch.object(split, '_OODLE', (request, response, err, worker)):
            self.assertEqual(split.oodle_ask(b'data', 10), (None, True))
            self.assertEqual(split.oodle_said(), 'decoder stopped')
            self.assertEqual(split.oodle_ask(b'data', 10), (None, True))
        request.close.assert_called_once()
        response.close.assert_called_once()
        worker.wait.assert_called_once_with(timeout=2)

    def test_oodle_host_logs_windows_pipe_error_and_short_payload(self):
        import errno
        from io import BytesIO
        from unittest.mock import Mock
        decoder = uepak.OodleHost.__new__(uepak.OodleHost)
        decoder.err = BytesIO(b'decoder stopped')
        decoder.p = Mock(stdin=BytesIO(), stdout=BytesIO(struct.pack('<Q', 10) + b'short'))
        with self.assertRaisesRegex(ValueError, 'decoder stopped'):
            decoder(b'data', 10)
        decoder.p.stdin = Mock()
        decoder.p.stdin.flush.side_effect = OSError(errno.EINVAL, 'closed pipe')
        with self.assertRaisesRegex(ValueError, 'decoder stopped'):
            decoder(b'data', 10)

    def test_framed_oodle_minimum_is_checked_before_decode(self):
        import shader_split as split
        stream = b'\x8c\x06\0\0\4' + bytes(5)
        short = struct.pack('<QI', 217, len(stream)) + stream
        plausible = struct.pack('<QI', uepak.LSLG_MIN_SIZE, len(stream)) + stream
        material = struct.pack('<QI', 2048, 256) + b'\x8c\x0c' + bytes(254)
        invalid = struct.pack('<QI', 16776960, 27392) + b'\x8c\x06\xff\xff\xff' + bytes(27387)
        with patch.object(split, '_OODLE', object()), patch.object(split, 'oodle_supposed', return_value=None) as decode:
            split.ue_inline_shaders(short + material + invalid + plausible, 'fixture', [])
        decode.assert_called_once_with(stream, uepak.LSLG_MIN_SIZE)

    def test_single_container_and_finish(self):
        raw = b'LSLG-single-container'
        container(self.romfs, 'Game.utoc', [(LIB, library([(GROUP, raw, raw)])), (GROUP, raw)])
        entries, records = self.run_job()
        self.assertEqual((len(entries), records), (1, 0)); self.assertEqual(self.shaders(entries[0]), [raw])
        out = self.root / 'finished'; self.assertEqual(uepak.finish(str(self.work), str(out)), [entries[0]['name']])
        self.assertEqual((out / entries[0]['name']).read_bytes(), (self.work / 'archives' / entries[0]['name']).read_bytes())
        self.assertEqual(json.loads((self.work / 'job.json').read_text())['records'], [])

    def test_patch_library_uses_base_and_patch_groups(self):
        base, updated = b'LSLG-unchanged', b'LSLG-updated'
        container(self.romfs, 'Game.utoc', [(LIB, library([(GROUP, base, base)])), (GROUP, base)])
        container(self.romfs, 'Game_0_P.utoc', [(LIB, library([(GROUP, base, base), (OTHER, updated, updated)])), (OTHER, updated)])
        entries, records = self.run_job()
        self.assertEqual((len(entries), records), (1, 0))
        self.assertEqual(entries[0]['pak'], 'Game_0_P.utoc'); self.assertEqual(self.shaders(entries[0]), [base, updated])

    def test_numeric_patch_priority_and_group_only_override(self):
        raw = b'LSLG-new'
        # Deliberately create in a different order from mount order; 10 must beat 2.
        container(self.romfs, 'Game_10_P.utoc', [(GROUP, raw)])
        container(self.romfs, 'Game_2_P.utoc', [(LIB, library([(GROUP, raw, raw)])), (GROUP, b'LSLG-old')])
        container(self.romfs, 'Game.utoc', [(LIB, library([(OTHER, b'obsolete', b'obsolete')]))])
        entries, _ = self.run_job()
        self.assertEqual(len(entries), 1); self.assertEqual(self.shaders(entries[0]), [raw])
        self.assertEqual(entries[0]['pak'], 'Game_2_P.utoc')

    def test_unnumbered_and_lowercase_patch_priority(self):
        for name in ('A_P.utoc', 'A_p.utoc'):
            with self.subTest(name=name), tempfile.TemporaryDirectory(dir=self.romfs) as td:
                root = Path(td); raw = b'LSLG-patch'
                container(root, 'Z.utoc', [(LIB, library([(GROUP, b'LSLG-base!', b'LSLG-base!')])), (GROUP, b'LSLG-base!')])
                container(root, name, [(LIB, library([(GROUP, raw, raw)])), (GROUP, raw)])
                entries, _ = self.run_job()
                self.assertEqual(self.shaders(entries[0]), [raw])

    def test_two_compression_layers_across_containers(self):
        raw = b'LSLG' + b'compressed shader' * 50; stored = zlib.compress(raw)
        self.assertLess(len(stored), len(raw))
        container(self.romfs, 'Game.utoc', [(GROUP, stored)], compressed=True)
        container(self.romfs, 'Game_0_P.utoc', [(LIB, library([(GROUP, raw, stored)]))], compressed=True)
        calls = []
        def decode(data, size):
            out = zlib.decompress(data); self.assertEqual(len(out), size); calls.append(size); return out
        entries, _ = self.run_job(decode)
        self.assertEqual(self.shaders(entries[0]), [raw]); self.assertEqual(len(calls), 3)

    def test_missing_group_names_library_and_chunk(self):
        container(self.romfs, 'Game_0_P.utoc', [(LIB, library([(GROUP, b'missing', b'missing')]))])
        with self.assertRaisesRegex(ValueError, rf'Game_0_P.utoc: shader group 0 \({GROUP.hex()}\).*no container'):
            self.run_job()

    def test_encrypted_group_is_refused_before_data_read(self):
        raw = b'LSLG-encrypted'
        container(self.romfs, 'Game.utoc', [(GROUP, raw)], encrypted=True)
        container(self.romfs, 'Game_0_P.utoc', [(LIB, library([(GROUP, raw, raw)]))])
        with patch.object(uepak, 'aes_decrypt', side_effect=AssertionError('must not decrypt with a dummy key')) as aes:
            with self.assertRaisesRegex(ValueError, 'Game.utoc:.*encrypted.*no key'):
                self.run_job()
            aes.assert_not_called()

    def test_encrypted_library_is_detected_but_refused_on_read(self):
        container(self.romfs, 'Game.utoc', [(LIB, library([]))], encrypted=True)
        self.assertEqual(uepak.io_shader_tocs(str(self.romfs)), [str(self.romfs / 'Game.utoc')])
        with self.assertRaisesRegex(ValueError, 'Game.utoc:.*encrypted.*no key'):
            self.run_job()

    def test_superseded_encrypted_library_is_not_read(self):
        raw = b'LSLG-patch'
        container(self.romfs, 'Game.utoc', [(LIB, library([]))], encrypted=True)
        container(self.romfs, 'Game_0_P.utoc', [(LIB, library([(GROUP, raw, raw)])), (GROUP, raw)])
        entries, _ = self.run_job()
        self.assertEqual(len(entries), 1); self.assertEqual(self.shaders(entries[0]), [raw])

    def test_irrelevant_encrypted_and_ue4_containers_are_not_read(self):
        container(self.romfs, 'unrelated.utoc', [(OTHER, b'unrelated')], encrypted=True)
        container(self.romfs, 'ue4.utoc', [(LIB, b'not a UE5 library')], version=2)
        (self.romfs / 'not-a-toc.utoc').write_bytes(b'not a toc')
        self.assertEqual(uepak.io_shader_tocs(str(self.romfs)), [])
        self.assertEqual(self.run_job(), ([], 0))



class DirectoryIndex(unittest.TestCase):   # Toc.names: the container's directory index, whose lists link by index
    NONE = 0xffffffff

    def names(self, dirs, files, strs):
        def fstr(s): b = s.encode() + b'\0'; return struct.pack('<i', len(b)) + b
        d = fstr('../../../') + struct.pack('<i', len(dirs)) + b''.join(struct.pack('<4I', *r) for r in dirs)
        d += struct.pack('<i', len(files)) + b''.join(struct.pack('<3I', *r) for r in files) + struct.pack('<i', len(strs)) + b''.join(map(fstr, strs))
        t = object.__new__(uepak.Toc); t.dir_index = d; t.path = 'x.utoc'
        return t.names()

    def test_paths(self):   # root (no name) -> Game -> a.bin, b.bin
        N = self.NONE
        self.assertEqual(self.names([(N, 1, N, N), (0, N, N, 0)], [(1, 1, 7), (2, N, 9)], ['Game', 'a.bin', 'b.bin']), {7: 'Game/a.bin', 9: 'Game/b.bin'})

    def test_lists_that_link_back_are_refused(self):   # each would never end
        N = self.NONE
        for name, dirs, files in (('file links to itself', [(N, N, N, 0)], [(0, 0, 0)]),
                                  ('directory sibling links back', [(N, 1, N, N), (0, N, 1, N)], []),
                                  ('child links to the root', [(N, 1, N, N), (0, 0, N, N)], [])):
            with self.subTest(name), self.assertRaisesRegex(ValueError, 'twice'): self.names(dirs, files, ['a.bin'])

    def test_index_out_of_range_is_refused(self):
        N = self.NONE
        for name, dirs, files in (('directory', [(N, 5, N, N)], []), ('file', [(N, N, N, 3)], [(0, N, 0)]), ('string', [(N, N, N, 0)], [(4, N, 0)])):
            with self.subTest(name), self.assertRaisesRegex(ValueError, 'of 1'): self.names(dirs, files, ['a.bin'])


if __name__ == '__main__': unittest.main()
