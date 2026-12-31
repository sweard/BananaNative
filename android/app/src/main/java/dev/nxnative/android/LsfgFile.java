// SPDX-License-Identifier: MIT
package dev.nxnative.android;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.file.AtomicMoveNotSupportedException;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Locale;

/**
 * Validates and atomically installs a user-picked Lossless.dll.
 * PE/RCDATA shader checks mirror dm/gfx/vk_android/lsfg/lsfg_dll.c:parse() for both shader graphs.
 * No Android types so LsfgFileJvmTest exercises it directly on the host JVM.
 */
final class LsfgFile {
    static final long MIN_DLL = 100_000L;
    static final long MAX_DLL = 64L << 20;
    private static final int CHUNK = 1 << 16;
    private static final int MAX_EMPTY_READS = 16;
    private static final long MAX_ITERS = MAX_DLL * MAX_EMPTY_READS + 1L;

    private static final int DOS_MAGIC = 0x5A4D;
    private static final long PE_SIGNATURE = 0x00004550L;
    private static final int PE32_MAGIC = 0x010B;
    private static final int PE32_PLUS_MAGIC = 0x020B;
    private static final int DOS_LFANEW_OFF = 0x3C;
    private static final int DOS_HEADER_SIZE = DOS_LFANEW_OFF + 4;
    private static final int COFF_SIZE = 20;
    private static final int OPT_SIZE_OFF = 16;
    private static final int SEC_SIZE = 40;
    private static final int MAX_SEC = 96;
    private static final int DD_OFF_PE32 = 96;
    private static final int DD_OFF_PE32_PLUS = 112;
    private static final int DD_ENTRY_SIZE = 8;
    private static final int RES_DD_INDEX = 2;
    private static final int RES_DIR_SIZE = 16;
    private static final int RES_NAMED_OFF = 12;
    private static final int RES_ID_OFF = 14;
    private static final int RES_ENTRY_SIZE = 8;
    private static final long RES_SUBDIR_BIT = 0x80000000L;
    private static final int RES_TYPE_RCDATA = 10;
    private static final int MAX_DIR_ENTS = 4096;
    private static final int MAX_LANG_ENTS = 64;
    private static final int MAX_RCDATA = 4096;
    private static final long SPIRV_MAGIC = 0x07230203L;
    private static final long DXBC_MAGIC = 0x43425844L;
    private static final int NATIVE_FP16_OFF = 49;
    private static final int[] PERF_IDS = makePerfIds();
    private static final int LSFG4_FIRST = 401, LSFG4_LAST = 432;
    private static final String LSFG4_SHA256 = "3514a3db9af6e18275760fe150423f190913782445cc13e6cbba9498de359805";

    private LsfgFile() {}

    private static int[] makePerfIds() {
        int[] ids = new int[25];
        ids[0] = 255;
        ids[1] = 256;
        for (int i = 0; i < 23; i++) ids[i + 2] = 280 + i;
        return ids;
    }

    private static final class Sec {
        final long va, vsize, raw, rsize;
        Sec(long va, long vsize, long raw, long rsize) {
            this.va = va; this.vsize = vsize; this.raw = raw; this.rsize = rsize;
        }
    }

    private static final class Res {
        final int id;
        final long off;
        final long sz;
        Res(int id, long off, long sz) {
            this.id = id; this.off = off; this.sz = sz;
        }
    }

    private static int u16le(byte[] b, int off) {
        return (b[off] & 0xff) | ((b[off + 1] & 0xff) << 8);
    }

    private static int i32le(byte[] b, int off) {
        return (b[off] & 0xff) | ((b[off + 1] & 0xff) << 8)
                | ((b[off + 2] & 0xff) << 16) | ((b[off + 3] & 0xff) << 24);
    }

    private static long u32le(byte[] b, int off) {
        return i32le(b, off) & 0xffffffffL;
    }

    private static int rd16(RandomAccessFile f, long len, long off) throws IOException {
        if (off < 0 || off > len || len - off < 2) return -1;
        f.seek(off);
        byte[] b = new byte[2];
        f.readFully(b);
        return u16le(b, 0);
    }

    private static long rdU32(RandomAccessFile f, long len, long off) throws IOException {
        if (off < 0 || off > len || len - off < 4) return -1L;
        f.seek(off);
        byte[] b = new byte[4];
        f.readFully(b);
        return u32le(b, 0);
    }

    /** True when h[0..len) starts with MZ and its little-endian e_lfanew points at PE\0\0 inside [64, len - 4]. */
    static boolean peHeader(byte[] h, int len) {
        if (h == null || len < DOS_HEADER_SIZE || len > h.length || h[0] != 0x4D || h[1] != 0x5A) return false;
        long pe = u32le(h, DOS_LFANEW_OFF);
        if (pe < DOS_HEADER_SIZE || pe > (long) len - 4L) return false;
        int off = (int) pe;
        return h[off] == 0x50 && h[off + 1] == 0x45 && h[off + 2] == 0 && h[off + 3] == 0;
    }

    private static long rvaToOff(Sec[] sec, long rva) {
        for (int i = 0; i < sec.length; i++) {
            Sec s = sec[i];
            long span = Math.max(s.vsize, s.rsize);
            if (span == 0 || rva < s.va) continue;
            long rel = rva - s.va;
            if (rel < span) return s.raw + rel;
        }
        return -1L;
    }

    private static long[][] readResDir(RandomAccessFile f, long len, long dir, int max) throws IOException {
        int nn = rd16(f, len, dir + RES_NAMED_OFF);
        int ni = rd16(f, len, dir + RES_ID_OFF);
        if (nn < 0 || ni < 0) return null;
        int t = Math.min(nn + ni, max);
        long[][] ent = new long[t][2];
        byte[] buf = new byte[RES_ENTRY_SIZE];
        for (int i = 0; i < t; i++) {
            long o = dir + RES_DIR_SIZE + (long) i * RES_ENTRY_SIZE;
            if (o < 0 || o > len || len - o < RES_ENTRY_SIZE) return null;
            f.seek(o);
            f.readFully(buf);
            ent[i][0] = u32le(buf, 0);
            ent[i][1] = u32le(buf, 4);
        }
        return ent;
    }

    private static int collectName(RandomAccessFile f, long len, Sec[] sec, long base,
                                   long nameId, long subOff, Res[] out, int k) throws IOException {
        long[][] le = readResDir(f, len, base + subOff, MAX_LANG_ENTS);
        if (le == null) return -1;
        for (int c = 0; c < le.length; c++) {
            if ((le[c][1] & RES_SUBDIR_BIT) != 0) continue;
            long leaf = base + le[c][1];
            long rva = rdU32(f, len, leaf);
            long sz = rdU32(f, len, leaf + 4);
            if (rva < 0 || sz <= 0) continue;
            long off = rvaToOff(sec, rva);
            if (off < 0 || off > len || len - off < sz) continue;
            if (k < out.length) out[k++] = new Res((int) nameId, off, sz);
            break;
        }
        return k;
    }

    private static int collectRcdata(RandomAccessFile f, long len, Sec[] sec, long base, Res[] out) throws IOException {
        long[][] te = readResDir(f, len, base, MAX_DIR_ENTS);
        if (te == null) return -1;
        int k = 0;
        for (int a = 0; a < te.length; a++) {
            if ((te[a][0] & RES_SUBDIR_BIT) != 0 || te[a][0] != RES_TYPE_RCDATA) continue;
            if ((te[a][1] & RES_SUBDIR_BIT) == 0) continue;
            long[][] ne = readResDir(f, len, base + (te[a][1] & ~RES_SUBDIR_BIT), MAX_DIR_ENTS);
            if (ne == null) return -1;
            for (int b = 0; b < ne.length; b++) {
                if ((ne[b][0] & RES_SUBDIR_BIT) != 0 || (ne[b][1] & RES_SUBDIR_BIT) == 0) continue;
                k = collectName(f, len, sec, base, ne[b][0], ne[b][1] & ~RES_SUBDIR_BIT, out, k);
                if (k < 0) return -1;
            }
        }
        return k;
    }

    private static boolean hasShader(RandomAccessFile f, long len, Res[] res, int nres, int id) throws IOException {
        int twin = id + NATIVE_FP16_OFF;
        for (int j = 0; j < nres; j++) {
            if (res[j].id == twin && res[j].sz >= 20 && (res[j].sz % 4) == 0) {
                long m = rdU32(f, len, res[j].off);
                if (m == SPIRV_MAGIC) return true;
            }
        }
        for (int j = 0; j < nres; j++) {
            if (res[j].id == id) {
                return res[j].sz >= 4 && rdU32(f, len, res[j].off) == DXBC_MAGIC;
            }
        }
        return false;
    }

    // Match lsfg4_find: one DXBC resource per ID, hashed in ID order with a little-endian size prefix.
    private static boolean hasLsfg4(RandomAccessFile f, long len, Res[] res, int nres) throws IOException {
        Res[] shaders = new Res[LSFG4_LAST - LSFG4_FIRST + 1];
        for (int i = 0; i < nres; i++) {
            Res r = res[i];
            if (r.id < LSFG4_FIRST || r.id > LSFG4_LAST) continue;
            int k = r.id - LSFG4_FIRST;
            if (shaders[k] != null || r.sz < 32 || r.sz > (1 << 20) || rdU32(f, len, r.off) != DXBC_MAGIC) return false;
            shaders[k] = r;
        }
        for (Res r : shaders) if (r == null) return false;
        MessageDigest hash;
        try {
            hash = MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new IOException(e);
        }
        byte[] buf = new byte[CHUNK];
        for (Res r : shaders) {
            for (int shift = 0; shift < 32; shift += 8) hash.update((byte) (r.sz >>> shift));
            f.seek(r.off);
            for (int left = (int) r.sz; left > 0; ) {
                int count = Math.min(left, buf.length);
                f.readFully(buf, 0, count);
                hash.update(buf, 0, count);
                left -= count;
            }
        }
        StringBuilder hex = new StringBuilder(64);
        for (byte b : hash.digest()) hex.append(String.format(Locale.ROOT, "%02x", b & 0xff));
        return LSFG4_SHA256.contentEquals(hex);
    }

    /** Accept the known LSFG 4.0 graph or all 25 legacy performance shaders (native FP16 SPIR-V or DXBC). */
    static boolean validDll(File f) {
        if (f == null || !f.isFile()) return false;
        long len = f.length();
        if (len <= 0 || len > MAX_DLL) return false;
        try (RandomAccessFile raf = new RandomAccessFile(f, "r")) {
            if (rd16(raf, len, 0) != DOS_MAGIC) return false;
            long pe = rdU32(raf, len, DOS_LFANEW_OFF);
            if (pe < DOS_HEADER_SIZE || rdU32(raf, len, pe) != PE_SIGNATURE) return false;
            long opt = pe + 4 + COFF_SIZE;
            int om = rd16(raf, len, opt);
            if (om != PE32_MAGIC && om != PE32_PLUS_MAGIC) return false;
            long dd = opt + (om == PE32_MAGIC ? DD_OFF_PE32 : DD_OFF_PE32_PLUS);
            int nsec = rd16(raf, len, pe + 4 + 2);
            int osz = rd16(raf, len, pe + 4 + OPT_SIZE_OFF);
            if (nsec < 0 || osz < 0) return false;
            Sec[] sec = readSections(raf, len, opt + osz, Math.min(nsec, MAX_SEC));
            if (sec == null) return false;
            long rrva = rdU32(raf, len, dd + RES_DD_INDEX * DD_ENTRY_SIZE);
            if (rrva <= 0) return false;
            long base = rvaToOff(sec, rrva);
            if (base < 0) return false;
            Res[] res = new Res[MAX_RCDATA];
            int nres = collectRcdata(raf, len, sec, base, res);
            if (nres < 0) return false;
            if (hasLsfg4(raf, len, res, nres)) return true;
            for (int i = 0; i < PERF_IDS.length; i++) {
                if (!hasShader(raf, len, res, nres, PERF_IDS[i])) return false;
            }
            return true;
        } catch (IOException e) {
            return false;
        }
    }

    private static Sec[] readSections(RandomAccessFile f, long len, long tab, int ns) throws IOException {
        Sec[] sec = new Sec[ns];
        byte[] buf = new byte[SEC_SIZE];
        for (int i = 0; i < ns; i++) {
            long o = tab + (long) i * SEC_SIZE;
            if (o < 0 || o > len || len - o < SEC_SIZE) return null;
            f.seek(o);
            f.readFully(buf);
            sec[i] = new Sec(u32le(buf, 12), u32le(buf, 8), u32le(buf, 20), u32le(buf, 16));
        }
        return sec;
    }

    private static void moveReplace(File tmp, File to) throws IOException {
        try {
            Files.move(tmp.toPath(), to.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
        } catch (AtomicMoveNotSupportedException e) {
            Files.move(tmp.toPath(), to.toPath(), StandardCopyOption.REPLACE_EXISTING);
        }
    }

    private static boolean copyToTemp(InputStream in, File tmp) throws IOException {
        long size = 0;
        int emptyReads = 0;
        boolean eof = false;
        try (OutputStream out = new FileOutputStream(tmp)) {
            byte[] buf = new byte[CHUNK];
            for (long iters = 0; iters < MAX_ITERS; iters++) {
                int n = in.read(buf);
                if (n < 0) { eof = true; break; }
                if (n == 0) {
                    if (++emptyReads >= MAX_EMPTY_READS) return false;
                    continue;
                }
                emptyReads = 0;
                if (n > MAX_DLL - size) return false;
                out.write(buf, 0, n);
                size += n;
            }
        }
        return eof && size >= MIN_DLL;
    }

    /**
     * Copy in completely (until EOF) to a sibling .pick file, validate size and PE/RCDATA shaders,
     * and atomically replace to only if valid. Returns false on rejection, leaving any existing to untouched.
     */
    static boolean installStream(InputStream in, File to) throws IOException {
        File dir = to.getParentFile();
        if (dir != null && !dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create " + dir);
        File tmp = new File(to.getPath() + ".pick");
        boolean ok = false;
        try {
            if (!copyToTemp(in, tmp)) return false;
            if (!validDll(tmp)) return false;
            moveReplace(tmp, to);
            ok = true;
            return true;
        } finally {
            if (!ok && tmp.exists() && !tmp.delete()) tmp.deleteOnExit();
        }
    }
}
