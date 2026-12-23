"""dm/tools/vk_prewarm.py: prewarm lists (dm/gfx/vk_android/vka_pwlist.h) merged into a profile's seed, each record once in first-seen order, lists of another key
layout refused; and dm/games/game.py seed, which compiles a profile's seed into the Android host's vk_prewarm_seed.h byte for byte."""
import gzip
import hashlib
import shutil
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/tools')); sys.path.insert(0, str(REPO / 'dm/games'))
import vk_prewarm  # noqa: E402

GSZ, LAYOUT = 1048, 0x1234abcd
C_SUM = 0x279b44e9   # vka_pw_sum of test_checksum's list


def rec(kind, keys, klen=0, fill=0):
    keys = (list(keys) + [0] * 5)[:5]
    body = bytes([fill]) * klen + b'\0' * (((klen + 7) & ~7) - klen)
    return vk_prewarm.REC.pack(kind, 0, 0, 0, klen, *keys) + body


def lst(recs, layout=LAYOUT, gsz=GSZ, magic=vk_prewarm.MAGIC2):
    if magic == vk_prewarm.MAGIC1:
        return vk_prewarm.HDR1.pack(magic, gsz, len(recs)) + b''.join(recs)
    return vk_prewarm.HDR2.pack(magic, gsz, len(recs), layout, 0) + b''.join(recs)


class Formats(unittest.TestCase):
    def test_c_sizes(self):
        """The record and header as vka_pwlist.h lays them out (pwrec 48 bytes, pwhdr2 24)"""
        self.assertEqual(vk_prewarm.REC.size, 48)
        self.assertEqual(vk_prewarm.HDR2.size, 24)
        h = (REPO / 'dm/gfx/vk_android/vka_pwlist.h').read_text()
        self.assertIn('typedef struct { uint8_t kind, bad, inst[2]; uint32_t klen; uint64_t key[5]; } pwrec;', h)
        self.assertIn('typedef struct { char magic[8]; uint32_t gkey_size, n, layout, sum; } pwhdr2;', h)
        kinds = dict((int(v), k) for k, v in re.findall(r'VKA_PW_(GFX|CS|MESH) = (\d)', h))
        self.assertEqual(kinds, {0: 'GFX', 1: 'CS', 2: 'MESH'})

    def test_merge_order_and_dedupe(self):
        a, b, c, m = rec(0, [1, 2], 152, 7), rec(1, [3]), rec(0, [4, 5], 152, 9), rec(2, [6, 7, 8], 152, 1)
        out = vk_prewarm.merge([('one', lst([a, b])), ('two', lst([b, c, a, m]))])
        gsz, layout, recs = vk_prewarm.parse(out)
        self.assertEqual((gsz, layout), (GSZ, LAYOUT))
        self.assertEqual([r for r, _ in recs], [a, b, c, m])
        self.assertEqual([k for _, k in recs], [0, 1, 0, 2])
        self.assertIn('4 keys (1 compute, 1 mesh, 2 vertex)', vk_prewarm.show('x', out))

    def test_bad_flag_not_identity(self):
        a = rec(0, [1, 2], 16, 3); bad = bytearray(a); bad[1] = 1
        _, _, recs = vk_prewarm.parse(lst([a]))
        self.assertEqual(len(recs), 1)
        _, _, recs = vk_prewarm.parse(lst([bytes(bad)]))
        self.assertEqual(recs, [], 'a record marked bad is left out')

    def test_record_count_includes_bad_records(self):
        # stop at the declared count and require every declared record header.
        bad = bytearray(rec(1, [1])); bad[1] = 1
        good = rec(1, [2])
        for magic in (vk_prewarm.MAGIC1, vk_prewarm.MAGIC2):
            self.assertEqual(vk_prewarm.parse(lst([bad], magic=magic) + good)[2], [])
            for missing in (1, len(good)):
                with self.subTest(magic=magic, missing=missing), self.assertRaisesRegex(vk_prewarm.Error, 'header for record 2 of 2'):
                    vk_prewarm.parse(lst([bad, good], magic=magic)[:-missing])

    def test_checksum(self):
        # XXH64's reference values, then a list and its checksum as vka_pw_sum (C) gives it
        self.assertEqual(vk_prewarm.xxh64(b''), 0xEF46DB3751D8E999)
        self.assertEqual(vk_prewarm.xxh64(b'abc'), 0x44BC2CF5AD770999)
        self.assertEqual(vk_prewarm.xxh64(b'Nobody inspects the spammish repetition'), 0xFBCEA83C8A378BF1)
        plain = lst([rec(0, [1, 2], 152, 7), rec(1, [3]), rec(2, [6, 7, 8], 13, 1)])
        self.assertEqual(vk_prewarm.checksum(plain), C_SUM)
        good = plain[:20] + struct.pack('<I', vk_prewarm.checksum(plain)) + plain[24:]
        self.assertEqual(vk_prewarm.parse(good), vk_prewarm.parse(plain), 'the same records with and without a checksum')
        for at in (12, 16, 24 + 8, len(good) - 9):   # record count, layout, a key, a state byte
            bad = bytearray(good); bad[at] ^= 1
            with self.subTest(at=at), self.assertRaisesRegex(vk_prewarm.Error, 'two: damaged'):
                vk_prewarm.merge([('one', plain), ('two', bytes(bad))])
        with self.assertRaisesRegex(vk_prewarm.Error, 'damaged'):
            vk_prewarm.parse(good + bytes(8))

    def test_refusals(self):
        a = rec(0, [1], 16)
        with self.assertRaisesRegex(vk_prewarm.Error, 'key layout'):
            vk_prewarm.merge([('one', lst([a])), ('two', lst([a], layout=LAYOUT + 1))])
        with self.assertRaisesRegex(vk_prewarm.Error, 'NXVKPW1'):
            vk_prewarm.merge([('old', lst([a], magic=vk_prewarm.MAGIC1))])
        with self.assertRaisesRegex(vk_prewarm.Error, 'not a prewarm list'):
            vk_prewarm.parse(b'garbage garbage garbage garbage')
        with self.assertRaisesRegex(vk_prewarm.Error, 'runs past'):
            vk_prewarm.parse(lst([a])[:-8])

    def test_cli_merge(self):
        with tempfile.TemporaryDirectory() as d:
            p1, p2, out = Path(d, 'a.keys'), Path(d, 'b.keys'), Path(d, 'out.keys')
            p1.write_bytes(lst([rec(1, [5])])); p2.write_bytes(lst([rec(1, [5]), rec(1, [6])]))
            r = subprocess.run([sys.executable, str(REPO / 'dm/tools/vk_prewarm.py'), 'merge', '-o', str(out), str(p1), str(p2)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(len(vk_prewarm.parse(out.read_bytes())[2]), 2)
            p2.write_bytes(lst([rec(1, [6])], layout=1))
            r = subprocess.run([sys.executable, str(REPO / 'dm/tools/vk_prewarm.py'), 'merge', '-o', str(out), str(p1), str(p2)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 1)


class MetalImport(unittest.TestCase):
    def test_compute_order_stage_filter_and_gzip(self):
        first, second, vertex = 'aabbccddeeff0001', '1234567890abcdef', '1234567890abcdee'
        rows = (f'R\t{vertex}\nC\t{first.upper()}_b\nC\t{second}\nC\t{first}\n'
                f'C\t{vertex}_b\nC\t{second}_other\nM\t-\tignored\n')
        with tempfile.TemporaryDirectory() as d:
            p = Path(d)
            shader_map = p / 'shader_map.tsv'
            shader_map.write_text(f'a.bin\t0\tcompute\t{first}\tsource\n'
                                  f'a.bin\t1\tcompute\t{second}\tsource\n'
                                  f'a.bin\t2\tvertex\t{vertex}\tsource\n')
            plain, compressed = p / 'pso_manifest.tsv', p / 'pso_manifest.tsv.gz'
            plain.write_text(rows)
            compressed.write_bytes(gzip.compress(rows.encode()))
            for manifest in (plain, compressed):
                self.assertEqual(vk_prewarm.import_compute(manifest, shader_map), ([first, second], 1))


class BuildRecipes(unittest.TestCase):
    def test_build_and_stage_checks(self):
        import game
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            build = 'build\tv1\tmain=' + 'a' * 32
            (root / 'game.tsv').write_text(build.replace('v1', 'v1\t1.0') + '\n')
            (root / 'shader_map.tsv').write_text('shader\t0\tcompute\t1122334455667788\tsource\n')
            path = root / 'vk_prewarm.tsv'
            profile = game.Game(root)
            record = 'compute\t1122334455667788\n'
            path.write_text(build + '\n' + record * 2)
            modules, data = vk_prewarm.recipe_list(profile, path)
            self.assertEqual(modules, {'main': 'a' * 32})
            self.assertEqual(len(vk_prewarm.parse(data)[2]), 1)
            path.write_text(build[:-1] + 'b\n' + record)
            with self.assertRaisesRegex(ValueError, 'registered modules'):
                vk_prewarm.recipe_list(profile, path)
            path.write_text(build + '\nstate\t1\tsamples=1\ndraw\t1\t1122334455667788\t1122334455667788\n')
            with self.assertRaisesRegex(ValueError, 'stage mismatch'):
                vk_prewarm.recipe_list(profile, path)

    def test_compiled_recipes(self):
        import game
        # Digests cover the ordered, accepted capture records before factoring out repeated state.
        expected = {
            '040077201BE50000': (3805, '719ec323d9fee31fbe42c8b55d07d53bf8920c2a142cb8b8edb04afc3855bf57'),
            '0400486024DEC000': (2060, '07636c0c7e8370b66342569cd68cb8c25b927aac0e127eab707c6bbaa4c04aac'),
        }
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            for title, (count, digest) in expected.items():
                profile = game.load(title)
                text = game.seed_header(profile)
                body = text.split('dm_vk_recipes[]', 1)[1].split('= {', 1)[1].split('};', 1)[0]
                data = bytes(map(int, re.findall(r'\d+', body)))
                self.assertEqual(hashlib.sha256(data[vk_prewarm.HDR2.size:]).hexdigest(), digest)
                self.assertEqual(len(vk_prewarm.parse(data)[2]), count)
                original = profile.dir / game.SEED
                if original.exists():
                    old = original.read_bytes()
                    merged = vk_prewarm.merge([('original', old), ('recipes', data)])
                    self.assertEqual(len(vk_prewarm.parse(merged)[2]), count + len(vk_prewarm.parse(old)[2]))
                (root / title).mkdir()
                (root / title / game.SEED).write_bytes(data)
            if shutil.which('clang'):
                checker = root / 'check'
                subprocess.run(['clang', '-O1', f'-DGAMES_DIR="{root}"', str(REPO / 'dm/host/tests/t_android_pwlist.c'),
                                '-o', str(checker)], check=True)
                subprocess.run([str(checker)], check=True)


class SeedHeader(unittest.TestCase):
    def test_header_bytes(self):
        """game.py seed: the profile's vk_prewarm.bin byte for byte, or an empty seed for a profile without one"""
        import game
        for g in game.all_games():
            text = game.seed_header(g)
            n = int(re.search(r'dm_vk_prewarm_seed_len = (\d+);', text).group(1))
            body = text.split('= {', 1)[1].split('};', 1)[0]
            vals = [int(x) for x in re.findall(r'\d+', body)]
            p = g.dir / game.SEED
            if p.is_file():
                self.assertEqual(bytes(vals[:n]), p.read_bytes(), g.id)
                vk_prewarm.parse(p.read_bytes(), str(p))   # readable (the C test t_android_pwlist checks its key layout against the host's)
            else:
                self.assertEqual(n, 0, g.id)
            compute = g.dir / game.COMPUTE_SEED
            lines = compute.read_text().splitlines() if compute.is_file() else []
            keys = [line for line in lines if line and not line.startswith('#')]
            starter = g.table('shader_first.tsv')
            order = starter.read_text().splitlines() if starter.exists() else []
            first = [row.split()[0] for row in order if row.endswith('\tcs') and row.split()[0] in keys]
            expected = list(dict.fromkeys(first + keys))
            self.assertEqual(len(expected), len(keys), g.id)
            self.assertEqual(re.findall(r'UINT64_C\(0x([0-9a-f]{16})\)', text), expected, g.id)
            self.assertIn(f'dm_vk_compute_first = {len(first)};', text)
            if keys:
                matches = vk_prewarm.recipe_keys(g.table('shader_map.tsv'))
                self.assertTrue(all(matches.get(k) == 'compute' for k in keys), g.id)
                builds = [m for line in lines if line.startswith('# main ') for m in line.split()[2:]]
                self.assertTrue(builds, g.id)
                for build in builds:
                    self.assertIn(f'"{build}"', text)


if __name__ == '__main__':
    unittest.main()
