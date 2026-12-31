package dev.nxnative.android;

import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.zip.*;

public final class DuoPackageJvmTest {
    private static final String TITLE = "0100000000001234";
    private static final String BUILD = "AABBCCDDEEFF0099";
    private static final String FULL = BUILD + "0102030405060708";
    private static final String MODULE = "modules/android-arm64-v8a/" + TITLE + ".so";
    private static final String BASE = "\"format\":1,\"title_id\":\"" + TITLE + "\"";
    private static final String FILE = "dualscreen/" + BUILD + ".json";

    private static byte[] zip(String metadata, String... pairs) throws IOException {
        ByteArrayOutputStream data = new ByteArrayOutputStream();
        try (ZipOutputStream zip = new ZipOutputStream(data)) {
            add(zip, "package.json", "{" + BASE + ",\"type\":\"dual-screen-mod\",\"name\":\"Custom\",\"version\":\"7.2.1-beta\"" + metadata + "}");
            add(zip, "dualscreen/manifest.json", "{" + BASE + ",\"pages\":[{\"id\":\"map\",\"widgets\":[]}]" + metadata + "}");
            for (int i = 0; i < pairs.length; i += 2) add(zip, pairs[i], pairs[i+1]);
        }
        return data.toByteArray();
    }

    private static void add(ZipOutputStream out, String name, String content) throws IOException {
        out.putNextEntry(new ZipEntry(name));
        out.write(content.getBytes(StandardCharsets.UTF_8));
        out.closeEntry();
    }

    private static DuoPackage parse(byte[] bytes) throws IOException {
        return new DuoPackage(new ByteArrayInputStream(bytes), TITLE);
    }

    private static void reject(byte[] data, String title) {
        try {
            new DuoPackage(new ByteArrayInputStream(data), title);
            throw new AssertionError("invalid package accepted");
        } catch (IOException expected) { }
    }

    private static void near(float[] got, double... want) {
        for (int i = 0; i < want.length; ++i) assert Math.abs(got[i] - want[i]) < 1e-4 : java.util.Arrays.toString(got);
    }

    private static void layouts() throws IOException {
        // A square default, wide and tall
        int[] sizes = {1240, 1080, 1920, 1080, 810, 1440};
        assert DuoLayout.nearest(sizes, 1240, 1080) == 0 && DuoLayout.nearest(sizes, 1080, 1080) == 0;
        assert DuoLayout.nearest(sizes, 3840, 2160) == 1 && DuoLayout.nearest(sizes, 5120, 1440) == 1;
        assert DuoLayout.nearest(sizes, 1080, 2400) == 2 && DuoLayout.nearest(sizes, 0, 0) == 0;
        assert DuoLayout.nearest(new int[]{0, 0, 1920, 1080}, 100, 100) == 1;
        near(DuoLayout.hud(0, 0, 1, 1, 16f/9), 0, 0, 1, 1);
        near(DuoLayout.hud(.1f, .2f, .5f, .5f, 16f/9), .1, .2, .6, .7);
        near(DuoLayout.hud(0, 0, 1, 1, 21f/9), 5./42, 0, 37./42, 1);   // 21:9: bars at the sides
        near(DuoLayout.hud(0, 0, 1, 1, 4f/3), 0, .125, 1, .875);
        String page = "\"pages\":[{\"id\":\"map\",\"widgets\":[]}]", size = "\"canvas_w\":1920,\"canvas_h\":1080,";
        parse(zip(",\"layouts\":[{" + size + page + "}]"));
        reject(zip(",\"layouts\":[{" + page + "}]"), TITLE);
        reject(zip(",\"layouts\":[{" + size.replace("1080", "0") + page + "}]"), TITLE);
        reject(zip(",\"layouts\":[{" + size + page.replace("map", "other") + "}]"), TITLE);
        reject(zip(",\"layouts\":[{" + size + "\"pages\":[]}]"), TITLE);
        reject(zip(",\"layouts\":{}"), TITLE);
    }

    private static void presses() {
        DuoButtons b = new DuoButtons();
        b.press(2, false);
        assert !b.frame() && b.frame() && !b.frame() && !b.lift() && !b.cancel();
        b.press(1, true);   // held longer than its frames
        assert !b.frame() && b.lift() && !b.lift();
        b.press(3, true);   // lifted early: the frames still run
        assert !b.frame() && !b.lift() && !b.frame() && b.frame();
        b.press(600, true);   // the display goes away, before or after the lift
        assert !b.lift() && b.cancel() && !b.cancel() && !b.frame();
        b.press(1, true);
        assert !b.frame() && b.cancel() && !b.lift();
    }

    private static void config() throws IOException {
        java.util.Map<?, ?> m = (java.util.Map<?, ?>)Json.parse(parse(zip("", FILE, "{\"points\":{}}")).config(FULL.toLowerCase(java.util.Locale.ROOT)));
        assert Boolean.TRUE.equals(m.get("_build_match")) && FULL.equals(m.get("_build_id"));
        assert m.get("pages") instanceof java.util.List && !m.containsKey("points");
        assert parse(zip("", FILE.toLowerCase(java.util.Locale.ROOT), "{}")).config(FULL).startsWith("{\"_build_match\":true,");
        for (byte[] shared : new byte[][]{zip(""), zip("", "dualscreen/data.json", "{}")})
            assert parse(shared).config(FULL).startsWith("{\"_build_match\":false,");
    }

    public static void main(String[] args) throws IOException {
        layouts();
        presses();
        config();
        assert DuoButtons.mask("L") == 64 && DuoButtons.mask("X") == 4;
        assert DuoButtons.mask("Minus") == 2048 && DuoButtons.mask("DUp") == 8192;
        assert DuoButtons.mask("unknown") == 0;
        byte[] zip = zip("", FILE, "{}");
        DuoPackage pkg = parse(zip);
        assert pkg.version.equals("7.2.1-beta");
        assert pkg.data(FULL.toLowerCase(java.util.Locale.ROOT)) != null;
        assert pkg.data(BUILD) == null && pkg.data(null) == null;
        assert pkg.data("00000000000000000102030405060708") == null;
        assert pkg.module() == null;
        assert parse(zip("")).data(FULL).equals("{}");
        assert parse(zip("", FILE.toLowerCase(java.util.Locale.ROOT), "{\"x\":1}", "dualscreen/data.json", "{}"))
                .data(FULL).equals("{\"x\":1}");
        assert parse(zip("", "dualscreen/data.json", "{}")).data(FULL).equals("{}");
        String mod = ",\"requires_module\":true,\"module\":{\"abi\":1,\"build_ids\":[\"" + BUILD
                + "\"],\"libraries\":{\"android-arm64-v8a\":{\"path\":\"" + MODULE + "\",\"sha256\":\""
                + DuoPackage.hash(new byte[]{65}) + "\"}}}";
        String lib = "dualscreen/" + MODULE;
        DuoPackage nativePkg = parse(zip(mod, lib, "A"));
        assert nativePkg.module()[0] == 65 && nativePkg.data(FULL) != null;
        assert nativePkg.data("00000000000000000102030405060708") == null;
        // A game's own files hold all 32 bytes of the ID, its setup and the host 16: a package that asks for 32 is refused at both, not added and then never started
        String nso = FULL + "00112233445566778899AABBCCDDEEFF";
        assert DuoPackage.hostBuild(nso).equals(FULL) && DuoPackage.hostBuild(FULL).equals(FULL) && DuoPackage.hostBuild(null) == null;
        DuoPackage strict = parse(zip(mod.replace(BUILD, nso), lib, "A"));
        assert strict.data(nso) != null && strict.data(DuoPackage.hostBuild(nso)) == null;
        assert nativePkg.data(DuoPackage.hostBuild(nso)) != null;
        reject(zip(mod, lib, "B"), TITLE);
        reject(zip(mod), TITLE);
        reject(zip("", lib, "A"), TITLE);
        reject(zip(mod.replace("\"abi\":1", "\"abi\":2"), lib, "A"), TITLE);
        reject(zip(",\"min_runtime\":\"14\""), TITLE);
        File dest = new File(args[0], "companions/game.zip");
        pkg.install(dest);
        assert java.util.Arrays.equals(zip, Files.readAllBytes(dest.toPath()));
        editions();
        reject(zip, "0100000000001235");
        reject(new byte[0], TITLE);
        for (String bad : new String[]{"/absolute", "../parent", "x\\y"}) reject(zip("", bad, "{}"), TITLE);
        reject(new byte[(8 << 20) + 1], TITLE);
        if (args.length == 4) {
            try (InputStream in = new FileInputStream(args[2])) {
                assert new DuoPackage(in, args[1]).data(args[3]) != null;
            }
        }
    }

    private static final String FIRST = "0100000000005670", SECOND = "0400000000005671";

    private static String meta(String id, String version, String module) {
        return "{\"format\":1,\"title_id\":\"" + id + "\",\"type\":\"dual-screen-mod\",\"version\":\"" + version
                + "\",\"pages\":[{\"id\":\"map\",\"widgets\":[]}]" + module + "}";
    }

    /** One archive with the second edition at its root and the first in a folder */
    private static byte[] both(String version, String module, String... pairs) throws IOException {
        ByteArrayOutputStream data = new ByteArrayOutputStream();
        try (ZipOutputStream zip = new ZipOutputStream(data)) {
            for (String name : new String[]{"package.json", "dualscreen/manifest.json"}) {
                add(zip, name, meta(SECOND, version, module));
                add(zip, "editions/" + FIRST + "/" + name, meta(FIRST, version, ""));
            }
            for (int i = 0; i < pairs.length; i += 2) add(zip, pairs[i], pairs[i+1]);
        }
        return data.toByteArray();
    }

    private static DuoPackage open(byte[] bytes, String id) throws IOException {
        return new DuoPackage(new ByteArrayInputStream(bytes), id);
    }

    private static void editions() throws IOException {
        String path = "modules/android-arm64-v8a/" + SECOND + ".so";
        String module = ",\"module\":{\"abi\":1,\"build_ids\":[\"" + BUILD + "\"],\"libraries\":{\"android-arm64-v8a\":{\"path\":\""
                + path + "\",\"sha256\":\"" + DuoPackage.hash(new byte[]{65}) + "\"}}}";
        byte[] zip = both("1.0.0", module, "dualscreen/" + path, "A");
        DuoPackage first = open(zip, FIRST), second = open(zip, SECOND);
        assert first.module() == null && second.module()[0] == 65;
        assert !first.entries.containsKey("editions/" + FIRST + "/package.json");
        assert first.data("0".repeat(32)) != null && second.data("0".repeat(32)) == null;
        reject(zip, "0100000000005671");
        reject(both("1.0.0", module, "dualscreen/" + path, "B"), SECOND);
    }
}
