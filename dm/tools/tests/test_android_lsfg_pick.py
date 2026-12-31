"""Atomic validation of hand-picked Lossless.dll (LsfgFile.java with LsfgFileJvmTest and native lsfg_dll_validate parity)."""
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
JAVA = REPO / "android/app/src/main/java/dev/nxnative/android"
SRC = [JAVA / "LsfgFile.java"]
TEST = REPO / "android/app/src/jvmtest/java/dev/nxnative/android/LsfgFileJvmTest.java"
LSFG_DIR = REPO / "dm/gfx/vk_android/lsfg"
PERF_IDS = [255, 256, *range(280, 303)]
SUBDIR = 0x80000000


def _make_pe(pe64=True, spirv=False, drop_id=None, corrupt_id=None, bad_sig=False, no_rsrc=False, lsfg4=False):
    ids = [i for i in (range(401, 433) if lsfg4 else PERF_IDS) if i != drop_id]
    stride = 32 if lsfg4 else 20
    count = len(ids)
    pe, opt, osz = 0x80, 0x98, (240 if pe64 else 224)
    sec_off = opt + osz
    rsrc_va, rsrc_raw = 0x2000, 0x400
    root_size, type_dir = 24, 24
    name_dir_size = 16 + count * 8
    lang_dirs = type_dir + name_dir_size
    data_ents = lang_dirs + count * 24
    payload_off = data_ents + count * 16
    rsrc_size = payload_off + count * stride
    b = bytearray(rsrc_raw + rsrc_size)
    b[0:2] = b"MZ"
    struct.pack_into("<I", b, 0x3C, pe)
    if bad_sig:
        return bytes(b)
    struct.pack_into("<I", b, pe, 0x00004550)
    struct.pack_into("<H", b, pe + 6, 1)
    struct.pack_into("<H", b, pe + 20, osz)
    struct.pack_into("<H", b, opt, 0x020B if pe64 else 0x010B)
    dd = opt + (112 if pe64 else 96)
    if not no_rsrc:
        struct.pack_into("<II", b, dd + 2 * 8, rsrc_va, rsrc_size)
    struct.pack_into("<IIII", b, sec_off + 8, rsrc_size, rsrc_va, rsrc_size, rsrc_raw)
    struct.pack_into("<H", b, rsrc_raw + 14, 1)
    struct.pack_into("<II", b, rsrc_raw + 16, 10, SUBDIR | type_dir)
    struct.pack_into("<H", b, rsrc_raw + type_dir + 14, count)
    for idx, i in enumerate(ids):
        res_id = i + 49 if spirv else i
        lang_off = lang_dirs + idx * 24
        de_off = data_ents + idx * 16
        p_off = payload_off + idx * stride
        struct.pack_into("<II", b, rsrc_raw + type_dir + 16 + idx * 8, res_id, SUBDIR | lang_off)
        struct.pack_into("<H", b, rsrc_raw + lang_off + 14, 1)
        struct.pack_into("<II", b, rsrc_raw + lang_off + 16, 1033, de_off)
        struct.pack_into("<II", b, rsrc_raw + de_off, rsrc_va + p_off, stride if spirv or lsfg4 else 16)
        magic = 0xDEADBEEF if i == corrupt_id else (0x07230203 if spirv else 0x43425844)
        struct.pack_into("<I", b, rsrc_raw + p_off, magic)
    return bytes(b)


def _make_dup_pe(spirv=False, dup_id=255):
    entries = []
    for i in PERF_IDS:
        res_id = i + 49 if spirv else i
        if i == dup_id:
            entries.append((res_id, 0xDEADBEEF))
        entries.append((res_id, 0x07230203 if spirv else 0x43425844))
    count = len(entries)
    pe, opt, osz = 0x80, 0x98, 240
    sec_off = opt + osz
    rsrc_va, rsrc_raw = 0x2000, 0x400
    type_dir = 24
    lang_dirs = type_dir + 16 + count * 8
    data_ents = lang_dirs + count * 24
    payload_off = data_ents + count * 16
    rsrc_size = payload_off + count * 20
    b = bytearray(rsrc_raw + rsrc_size)
    b[0:2] = b"MZ"
    struct.pack_into("<I", b, 0x3C, pe)
    struct.pack_into("<I", b, pe, 0x00004550)
    struct.pack_into("<H", b, pe + 6, 1)
    struct.pack_into("<H", b, pe + 20, osz)
    struct.pack_into("<H", b, opt, 0x020B)
    struct.pack_into("<II", b, opt + 112 + 2 * 8, rsrc_va, rsrc_size)
    struct.pack_into("<IIII", b, sec_off + 8, rsrc_size, rsrc_va, rsrc_size, rsrc_raw)
    struct.pack_into("<H", b, rsrc_raw + 14, 1)
    struct.pack_into("<II", b, rsrc_raw + 16, 10, SUBDIR | type_dir)
    struct.pack_into("<H", b, rsrc_raw + type_dir + 14, count)
    for idx, (res_id, magic) in enumerate(entries):
        lang_off = lang_dirs + idx * 24
        de_off = data_ents + idx * 16
        p_off = payload_off + idx * 20
        struct.pack_into("<II", b, rsrc_raw + type_dir + 16 + idx * 8, res_id, SUBDIR | lang_off)
        struct.pack_into("<H", b, rsrc_raw + lang_off + 14, 1)
        struct.pack_into("<II", b, rsrc_raw + lang_off + 16, 1033, de_off)
        struct.pack_into("<II", b, rsrc_raw + de_off, rsrc_va + p_off, 20 if spirv else 16)
        struct.pack_into("<I", b, rsrc_raw + p_off, magic)
    return bytes(b)


@unittest.skipUnless(shutil.which("javac") and shutil.which("java"), "no JDK")
class LsfgFileJvm(unittest.TestCase):
    def test_jvm(self):
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(
                ["javac", "-Xlint:all", "-Werror", "-encoding", "UTF-8", "-d", d, *map(str, SRC), str(TEST)],
                check=True, capture_output=True, text=True,
            )
            r = subprocess.run(["java", "-cp", d, "dev.nxnative.android.LsfgFileJvmTest"], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), "ok")

    @unittest.skipUnless(shutil.which("clang") or shutil.which("gcc"), "no C compiler")
    def test_native_parity(self):
        cc = shutil.which("clang") or shutil.which("gcc")
        with tempfile.TemporaryDirectory() as d:
            dp = Path(d)
            subprocess.run(
                ["javac", "-Xlint:all", "-Werror", "-encoding", "UTF-8", "-d", d, *map(str, SRC), str(TEST)],
                check=True, capture_output=True, text=True,
            )
            harness = dp / "chk.c"
            harness.write_text(
                "#include \"lsfg.h\"\n"
                "#include \"lsfg_dxbc.h\"\n"
                "#include <stdio.h>\n"
                "int lsfg_dxbc_to_spirv(const uint8_t *d, size_t n, uint32_t **w, uint32_t *nw) {(void)d;(void)n;(void)w;(void)nw;return 0;}\n"
                "int main(int c, char **v) { if (c < 2) return 2; printf(\"%d\\n\", lsfg_dll_validate(v[1]) == LSFG_OK ? 1 : 0); return 0; }\n",
                encoding="utf-8",
            )
            exe = dp / "chk"
            subprocess.run([cc, "-O2", "-Wall", "-Wextra", "-Werror", f"-I{LSFG_DIR}", f"-I{REPO / 'dm/host'}",
                            "-o", str(exe), str(harness), str(LSFG_DIR / "lsfg_dll.c")], check=True)
            cases = {
                "non_pe": b"not a pe" * 64,
                "mz_only": _make_pe(bad_sig=True),
                "no_rsrc": _make_pe(no_rsrc=True),
                "lsfg4_unknown_revision": _make_pe(lsfg4=True),
                "lsfg4_incomplete": _make_pe(lsfg4=True, drop_id=420),
                "pe64_dxbc_ok": _make_pe(pe64=True, spirv=False),
                "pe64_spirv_ok": _make_pe(pe64=True, spirv=True),
                "pe32_spirv_ok": _make_pe(pe64=False, spirv=True),
                "missing_290_dxbc": _make_pe(pe64=True, spirv=False, drop_id=290),
                "bad_290_dxbc": _make_pe(pe64=True, spirv=False, corrupt_id=290),
                "missing_290_spirv": _make_pe(pe64=True, spirv=True, drop_id=290),
                "bad_290_spirv": _make_pe(pe64=True, spirv=True, corrupt_id=290),
                "dup_255_dxbc_bad_first": _make_dup_pe(spirv=False, dup_id=255),
                "dup_255_spirv_bad_first_ok": _make_dup_pe(spirv=True, dup_id=255),
            }
            for name, blob in cases.items():
                fp = dp / f"{name}.dll"
                fp.write_bytes(blob)
                jv = subprocess.run(["java", "-cp", d, "dev.nxnative.android.LsfgFileJvmTest", "--validate", str(fp)], check=True, capture_output=True, text=True).stdout.strip()
                nv = subprocess.run([str(exe), str(fp)], check=True, capture_output=True, text=True).stdout.strip()
                want = "1" if name.endswith("_ok") else "0"
                self.assertEqual(jv, want, f"{name}: java={jv} want={want}")
                self.assertEqual(nv, want, f"{name}: native={nv} want={want}")


class Wiring(unittest.TestCase):
    def test_install_uses_lsfgfile(self):
        src = (JAVA / "Lsfg.java").read_text(encoding="utf-8")
        self.assertIn("LsfgFile.installStream(in, privateCopy(c))", src)
        self.assertNotIn("privateCopy(c).delete()", src)


if __name__ == "__main__":
    unittest.main()
