package dev.nxnative.android;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.SequenceInputStream;
import java.nio.file.Files;
import java.util.Arrays;

/** Host JVM checks for LsfgFile.peHeader, LsfgFile.validDll, and atomic LsfgFile.installStream replacement. */
public final class LsfgFileJvmTest {
    private static final int[] PERF_IDS = makePerfIds();
    private static final int SPIRV_MAGIC = 0x07230203;
    private static final int DXBC_MAGIC = 0x43425844;
    private static final int SUBDIR = 0x80000000;

    private static int[] makePerfIds() {
        int[] ids = new int[25];
        ids[0] = 255;
        ids[1] = 256;
        for (int i = 0; i < 23; i++) ids[i + 2] = 280 + i;
        return ids;
    }

    private static void w16(byte[] b, int o, int v) {
        b[o] = (byte) (v & 0xff);
        b[o + 1] = (byte) ((v >>> 8) & 0xff);
    }

    private static void w32(byte[] b, int o, int v) {
        b[o] = (byte) (v & 0xff);
        b[o + 1] = (byte) ((v >>> 8) & 0xff);
        b[o + 2] = (byte) ((v >>> 16) & 0xff);
        b[o + 3] = (byte) ((v >>> 24) & 0xff);
    }

    private static byte[] makePeStub(int size, int eLfanew) {
        byte[] b = new byte[size];
        b[0] = 0x4D; b[1] = 0x5A;
        w32(b, 0x3C, eLfanew);
        if (eLfanew >= 64 && eLfanew + 4 <= size) {
            b[eLfanew] = 0x50; b[eLfanew + 1] = 0x45;
        }
        return b;
    }

    private static byte[] makeLsfgPe(int totalSize, boolean pe64, boolean spirv, int dropId, int corruptId) {
        return makeLsfgPe(totalSize, pe64, spirv, dropId, corruptId, 0x80);
    }

    private static byte[] makeLsfgPe(int totalSize, boolean pe64, boolean spirv, int dropId, int corruptId, int pe) {
        int count = 0;
        for (int id : PERF_IDS) if (id != dropId) count++;
        int opt = pe + 24, osz = pe64 ? 240 : 224, secOff = opt + osz;
        int rsrcVa = 0x2000, rsrcRaw = 0x400;
        int rootSize = 24, typeDirOff = rootSize, nameDirSize = 16 + count * 8;
        int langDirsOff = typeDirOff + nameDirSize;
        int dataEntsOff = langDirsOff + count * 24;
        int payloadOff = dataEntsOff + count * 16;
        int payloadSize = count * 20;
        int rsrcSize = payloadOff + payloadSize;
        int fileSize = Math.max(totalSize, rsrcRaw + rsrcSize);
        byte[] b = new byte[fileSize];
        b[0] = 0x4D; b[1] = 0x5A;
        w32(b, 0x3C, pe);
        w32(b, pe, 0x00004550);
        w16(b, pe + 6, 1);
        w16(b, pe + 20, osz);
        w16(b, opt, pe64 ? 0x020B : 0x010B);
        int dd = opt + (pe64 ? 112 : 96);
        w32(b, dd + 2 * 8, rsrcVa);
        w32(b, dd + 2 * 8 + 4, rsrcSize);
        w32(b, secOff + 8, rsrcSize);
        w32(b, secOff + 12, rsrcVa);
        w32(b, secOff + 16, rsrcSize);
        w32(b, secOff + 20, rsrcRaw);
        // Root dir: 1 ID entry for RCDATA (10)
        w16(b, rsrcRaw + 14, 1);
        w32(b, rsrcRaw + 16, 10);
        w32(b, rsrcRaw + 20, SUBDIR | typeDirOff);
        // Type 10 dir: count ID entries
        w16(b, rsrcRaw + typeDirOff + 14, count);
        int idx = 0;
        for (int id : PERF_IDS) {
            if (id == dropId) continue;
            int resId = spirv ? id + 49 : id;
            int langOff = langDirsOff + idx * 24;
            int deOff = dataEntsOff + idx * 16;
            int pOff = payloadOff + idx * 20;
            w32(b, rsrcRaw + typeDirOff + 16 + idx * 8, resId);
            w32(b, rsrcRaw + typeDirOff + 20 + idx * 8, SUBDIR | langOff);
            w16(b, rsrcRaw + langOff + 14, 1);
            w32(b, rsrcRaw + langOff + 16, 1033);
            w32(b, rsrcRaw + langOff + 20, deOff);
            w32(b, rsrcRaw + deOff, rsrcVa + pOff);
            w32(b, rsrcRaw + deOff + 4, spirv ? 20 : 16);
            int magic = (id == corruptId) ? 0xDEADBEEF : (spirv ? SPIRV_MAGIC : DXBC_MAGIC);
            w32(b, rsrcRaw + pOff, magic);
            idx++;
        }
        return b;
    }

    private static byte[] makeDupLsfgPe(int totalSize, boolean spirv, int dupId) {
        int count = PERF_IDS.length + 1;
        int pe = 0x80, opt = pe + 24, osz = 240, secOff = opt + osz;
        int rsrcVa = 0x2000, rsrcRaw = 0x400;
        int rootSize = 24, typeDirOff = rootSize, nameDirSize = 16 + count * 8;
        int langDirsOff = typeDirOff + nameDirSize;
        int dataEntsOff = langDirsOff + count * 24;
        int payloadOff = dataEntsOff + count * 16;
        int rsrcSize = payloadOff + count * 20;
        int fileSize = Math.max(totalSize, rsrcRaw + rsrcSize);
        byte[] b = new byte[fileSize];
        b[0] = 0x4D; b[1] = 0x5A;
        w32(b, 0x3C, pe);
        w32(b, pe, 0x00004550);
        w16(b, pe + 6, 1);
        w16(b, pe + 20, osz);
        w16(b, opt, 0x020B);
        w32(b, opt + 112 + 2 * 8, rsrcVa);
        w32(b, opt + 112 + 2 * 8 + 4, rsrcSize);
        w32(b, secOff + 8, rsrcSize);
        w32(b, secOff + 12, rsrcVa);
        w32(b, secOff + 16, rsrcSize);
        w32(b, secOff + 20, rsrcRaw);
        w16(b, rsrcRaw + 14, 1);
        w32(b, rsrcRaw + 16, 10);
        w32(b, rsrcRaw + 20, SUBDIR | typeDirOff);
        w16(b, rsrcRaw + typeDirOff + 14, count);
        int idx = 0;
        for (int id : PERF_IDS) {
            int resId = spirv ? id + 49 : id;
            int repeats = (id == dupId) ? 2 : 1;
            for (int r = 0; r < repeats; r++) {
                int langOff = langDirsOff + idx * 24;
                int deOff = dataEntsOff + idx * 16;
                int pOff = payloadOff + idx * 20;
                w32(b, rsrcRaw + typeDirOff + 16 + idx * 8, resId);
                w32(b, rsrcRaw + typeDirOff + 20 + idx * 8, SUBDIR | langOff);
                w16(b, rsrcRaw + langOff + 14, 1);
                w32(b, rsrcRaw + langOff + 16, 1033);
                w32(b, rsrcRaw + langOff + 20, deOff);
                w32(b, rsrcRaw + deOff, rsrcVa + pOff);
                w32(b, rsrcRaw + deOff + 4, spirv ? 20 : 16);
                int magic = (id == dupId && r == 0) ? 0xDEADBEEF : (spirv ? SPIRV_MAGIC : DXBC_MAGIC);
                w32(b, rsrcRaw + pOff, magic);
                idx++;
            }
        }
        return b;
    }

    private static byte[] readAll(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            return in.readAllBytes();
        }
    }

    private static InputStream chunked(byte[] data, int maxChunk) {
        return new InputStream() {
            int pos = 0;
            @Override public int read() { return pos < data.length ? data[pos++] & 0xff : -1; }
            @Override public int read(byte[] b, int off, int len) {
                if (pos >= data.length) return -1;
                int n = Math.min(Math.min(len, maxChunk), data.length - pos);
                System.arraycopy(data, pos, b, off, n);
                pos += n;
                return n;
            }
        };
    }

    private static void checkHeaders() {
        byte[] ok = makePeStub(256, 0x80);
        if (!LsfgFile.peHeader(ok, ok.length)) throw new AssertionError("valid PE rejected");
        if (LsfgFile.peHeader(null, 256)) throw new AssertionError("null accepted");
        if (LsfgFile.peHeader(ok, 63)) throw new AssertionError("truncated header accepted");
        if (LsfgFile.peHeader(ok, 0x83)) throw new AssertionError("truncated PE sig accepted");
        byte[] badMz = ok.clone(); badMz[0] = 0x58;
        if (LsfgFile.peHeader(badMz, badMz.length)) throw new AssertionError("non-MZ accepted");
        if (LsfgFile.peHeader(makePeStub(256, 32), 256)) throw new AssertionError("e_lfanew < 64 accepted");
        if (LsfgFile.peHeader(makePeStub(256, 500), 256)) throw new AssertionError("e_lfanew past end accepted");
        byte[] badPe = ok.clone(); badPe[0x80] = 0x58;
        if (LsfgFile.peHeader(badPe, badPe.length)) throw new AssertionError("bad PE sig accepted");
    }

    private static void checkRejectStream(InputStream in, File target, byte[] expected, String label) throws IOException {
        if (LsfgFile.installStream(in, target)) throw new AssertionError(label + " accepted");
        if (!Arrays.equals(readAll(target), expected)) throw new AssertionError(label + " clobbered target");
        if (new File(target.getPath() + ".pick").exists()) throw new AssertionError(label + " left .pick");
    }

    // Keep the full shader table and stream the padding without allocating a 64 MiB array.
    private static InputStream paddedPe(long size) {
        byte[] pe = makeLsfgPe(4096, true, false, -1, -1);
        return new SequenceInputStream(new ByteArrayInputStream(pe), new InputStream() {
            long left = size - pe.length;
            @Override public int read() { return left-- > 0 ? 0 : -1; }
            @Override public int read(byte[] b, int off, int len) {
                if (left <= 0) return -1;
                int n = (int) Math.min(Math.min(len, 8192), left);
                Arrays.fill(b, off, off + n, (byte) 0);
                left -= n;
                return n;
            }
        });
    }

    private static void checkStreamEdges(File target, byte[] expected) throws IOException {
        checkRejectStream(paddedPe(99_999), target, expected, "one byte below minimum");
        checkRejectStream(paddedPe((64L << 20) + 1), target, expected, "one byte above maximum");

        InputStream stalled = new InputStream() {
            int calls = 0;
            @Override public int read() { return 0; }
            @Override public int read(byte[] b, int off, int len) {
                if (++calls > 100) throw new AssertionError("stalled stream unbounded");
                return 0;
            }
        };
        checkRejectStream(stalled, target, expected, "stalled 0-byte");

        InputStream midFail = new InputStream() {
            int sent = 0;
            @Override public int read() { return -1; }
            @Override public int read(byte[] b, int off, int len) throws IOException {
                if (sent >= 4096) throw new IOException("boom");
                int n = Math.min(len, 2048);
                Arrays.fill(b, off, off + n, (byte) 0);
                sent += n;
                return n;
            }
        };
        try {
            LsfgFile.installStream(midFail, target);
            throw new AssertionError("midFail did not throw");
        } catch (IOException e) {
            if (!Arrays.equals(readAll(target), expected)) throw new AssertionError("midFail clobbered target");
            if (new File(target.getPath() + ".pick").exists()) throw new AssertionError("midFail left .pick");
        }
    }

    public static void main(String[] args) throws Exception {
        if (args.length == 2 && "--validate".equals(args[0])) {
            System.out.println(LsfgFile.validDll(new File(args[1])) ? "1" : "0");
            return;
        }
        checkHeaders();
        File dir = Files.createTempDirectory("lsfg-test").toFile();
        try {
            File target = new File(dir, "lsfg/Lossless.dll");
            byte[] dxbc = makeLsfgPe(2_101_504, true, false, -1, -1);
            if (!LsfgFile.installStream(chunked(dxbc, 65536), target)) throw new AssertionError("64K DXBC fail");
            if (!Arrays.equals(readAll(target), dxbc)) throw new AssertionError("64K DXBC mismatch");

            byte[] spirv = makeLsfgPe(2_101_504, true, true, -1, -1);
            if (!LsfgFile.installStream(chunked(spirv, 1024), target)) throw new AssertionError("1K SPIR-V fail");
            if (!Arrays.equals(readAll(target), spirv)) throw new AssertionError("1K SPIR-V mismatch");

            byte[] mzOnly = new byte[120_000];
            mzOnly[0] = 0x4D; mzOnly[1] = 0x5A;
            checkRejectStream(new ByteArrayInputStream(mzOnly), target, spirv, "MZ-only");
            checkRejectStream(new ByteArrayInputStream(makePeStub(120_000, 0x80)), target, spirv, "no-rsrc PE");
            byte[] overlapping = makeLsfgPe(120_000, true, false, -1, -1, 32);
            checkRejectStream(new ByteArrayInputStream(overlapping), target, spirv, "PE overlaps DOS header");
            checkRejectStream(new ByteArrayInputStream(makeLsfgPe(120_000, true, false, 290, -1)), target, spirv, "missing 290");
            checkRejectStream(new ByteArrayInputStream(makeLsfgPe(120_000, true, false, -1, 290)), target, spirv, "bad magic 290");
            checkRejectStream(new ByteArrayInputStream(makeLsfgPe(120_000, true, true, 290, -1)), target, spirv, "missing spirv 290");
            checkRejectStream(new ByteArrayInputStream(makeLsfgPe(120_000, true, true, -1, 290)), target, spirv, "bad spirv magic 290");
            checkRejectStream(new ByteArrayInputStream(makeDupLsfgPe(2_101_504, false, 255)), target, spirv, "dup dxbc 255 bad-first");
            byte[] dupSpirv = makeDupLsfgPe(2_101_504, true, 255);
            if (!LsfgFile.installStream(chunked(dupSpirv, 65536), target)) throw new AssertionError("dup spirv 304 bad-first rejected");
            if (!Arrays.equals(readAll(target), dupSpirv)) throw new AssertionError("dup spirv 304 mismatch");
            spirv = dupSpirv;
            checkStreamEdges(target, spirv);

            byte[] pe32 = makeLsfgPe(120_000, false, true, -1, -1);
            if (!LsfgFile.installStream(chunked(pe32, 4096), target)) throw new AssertionError("PE32 SPIR-V fail");
            if (!Arrays.equals(readAll(target), pe32)) throw new AssertionError("PE32 mismatch");
            byte[] minimum = makeLsfgPe(100_000, true, false, -1, -1, 64);
            if (!LsfgFile.installStream(new ByteArrayInputStream(minimum), target)
                    || !Arrays.equals(readAll(target), minimum)) throw new AssertionError("minimum size or offset rejected");
            if (!LsfgFile.installStream(paddedPe(64L << 20), target)
                    || target.length() != (64L << 20)) throw new AssertionError("maximum size rejected or truncated");
            System.out.println("ok");
        } finally {
            File sub = new File(dir, "lsfg");
            File[] inner = sub.listFiles();
            if (inner != null) for (File f : inner) f.delete();
            sub.delete();
            dir.delete();
        }
    }
}
