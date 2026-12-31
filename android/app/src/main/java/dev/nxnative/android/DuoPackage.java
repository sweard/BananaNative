package dev.nxnative.android;

import java.io.*;
import java.security.*;
import java.nio.charset.StandardCharsets;
import java.util.*;
import java.util.zip.*;

/** Validate the same archive at import and launch. The module digest checks integrity only.
 * ZIP paths stay in memory. Only the selected library is ever handed to the native loader.
 * An archive can serve several editions of a game: its root is one package, and editions/&lt;title ID&gt;/ holds a complete one for another title. */
final class DuoPackage {
    final Map<String, byte[]> entries = new HashMap<>();
    final byte[] archive;
    final String version;
    final String title;
    private final Set<String> builds = new HashSet<>();

    static String hash(byte[] bytes) throws IOException {
        try {
            StringBuilder s = new StringBuilder();
            for (byte b : MessageDigest.getInstance("SHA-256").digest(bytes))
                s.append(Integer.toHexString(256 + (b & 255)).substring(1));
            return s.toString();
        } catch (NoSuchAlgorithmException e) { throw new IOException(e); }
    }

    private static byte[] read(InputStream in, int limit) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buf = new byte[16384];
        for (int n; (n = in.read(buf)) != -1;) {
            if (n > limit - out.size()) throw new IOException();
            out.write(buf, 0, n);
        }
        return out.toByteArray();
    }

    private static Map<?, ?> object(Object value) throws IOException {
        if (!(value instanceof Map)) throw new IOException("Expected object");
        return (Map<?, ?>) value;
    }

    private Map<?, ?> json(String path) throws IOException {
        byte[] bytes = entries.get(path);
        if (bytes == null || bytes.length > 4 << 20) throw new IOException(path);
        try { return object(Json.parse(new String(bytes, StandardCharsets.UTF_8))); }
        catch (IllegalArgumentException e) { throw new IOException(path, e); }
    }

    private static void header(Map<?, ?> m) throws IOException {
        if (!Long.valueOf(1).equals(m.get("format"))) throw new IOException("Package format");
        if (m.containsKey("min_runtime")) {
            String min = String.valueOf(m.get("min_runtime"));
            if (!min.matches("[0-9]{1,9}") || Integer.parseInt(min) > 13) throw new IOException("Runtime version");
        }
    }

    private static Set<String> pages(Map<?, ?> layout) throws IOException {
        if (!(layout.get("pages") instanceof List)) throw new IOException("Page layout");
        Set<String> names = new HashSet<>();
        for (Object value : (List<?>)layout.get("pages")) {
            Map<?, ?> page = object(value);
            String name = Json.str(page, "id");
            if (name == null || name.isEmpty() || !names.add(name) || !(page.get("widgets") instanceof List))
                throw new IOException("Page layout");
        }
        return names;
    }

    DuoPackage(InputStream in, String id) throws IOException {
        if (id == null || !id.matches("[0-9A-F]{16}")) throw new IOException("Title");
        title = id;
        archive = read(in, 8 << 20);
        try (ZipInputStream zip = new ZipInputStream(new ByteArrayInputStream(archive))) {
            int remaining = 32 << 20;
            for (ZipEntry e; (e = zip.getNextEntry()) != null;) {
                String path = e.getName();
                if (path.startsWith("/") || path.contains("..") || path.contains("\\")
                        || entries.containsKey(path) || entries.size() >= 10000) throw new IOException();
                byte[] data = read(zip, remaining);
                entries.put(path, data);
                remaining -= data.length;
            }
        }
        String part = "editions/" + id + "/";
        if (entries.containsKey(part + "package.json")) {
            Map<String, byte[]> all = new HashMap<>(entries);
            entries.clear();
            all.forEach((path, data) -> { if (path.startsWith(part)) entries.put(path.substring(part.length()), data); });
        }
        Map<?, ?> pkg = json("package.json"), manifest = json("dualscreen/manifest.json");
        header(pkg);
        header(manifest);
        version = Json.str(pkg, "version");
        if (!"dual-screen-mod".equals(pkg.get("type")) || !id.equals(pkg.get("title_id"))
                || (manifest.containsKey("title_id") && !id.equals(manifest.get("title_id")))
                || version == null || version.length() > 256 || !version.matches("[0-9]+\\.[0-9]+\\.[0-9]+([-+][A-Za-z0-9.+-]+)?")
                || !(manifest.get("pages") instanceof List) || ((List<?>)manifest.get("pages")).isEmpty())
            throw new IOException("Package metadata");
        Set<String> pages = pages(manifest);
        Object layouts = manifest.get("layouts");
        if (layouts != null) {
            if (!(layouts instanceof List) || ((List<?>)layouts).size() > 32) throw new IOException("Layouts");
            for (Object value : (List<?>)layouts) {
                Map<?, ?> layout = object(value);
                for (String side : new String[]{"canvas_w", "canvas_h"}) {
                    Object n = layout.get(side);
                    if (!(n instanceof Long) || (Long)n < 1 || (Long)n > 16384) throw new IOException("Layout canvas");
                }
                // Actions and page rules name pages by ID, whichever layout is shown.
                if (!pages.equals(pages(layout))) throw new IOException("Layout pages");
            }
        }
        if (!Objects.equals(pkg.get("module"), manifest.get("module"))) throw new IOException("Module declarations");
        if (manifest.get("module") == null) {
            if (module() != null || Json.bool(manifest, "requires_module") || Json.bool(pkg, "requires_module"))
                throw new IOException("Missing module declaration");
            return;
        }
        Map<?, ?> mod = object(manifest.get("module"));
        if (!id.equals(manifest.get("title_id")) || !Long.valueOf(1).equals(mod.get("abi")) || module() == null)
            throw new IOException("Android module");
        Map<?, ?> lib = object(object(mod.get("libraries")).get("android-arm64-v8a"));
        if (!("modules/android-arm64-v8a/" + title + ".so").equals(lib.get("path"))
                || !hash(module()).equals(lib.get("sha256"))) throw new IOException("Module checksum or path");
        if (!(mod.get("build_ids") instanceof List)) throw new IOException("Module builds");
        List<?> ids = (List<?>)mod.get("build_ids");
        if (ids.isEmpty() || ids.size() > 256) throw new IOException("Module builds");
        for (Object value : ids) {
            if (!(value instanceof String) || !((String)value).matches("(?i)[0-9a-f]{16}([0-9a-f]{48})?"))
                throw new IOException("Module build");
            builds.add(((String)value).toUpperCase(Locale.ROOT));
        }
    }

    byte[] module() { return entries.get("dualscreen/modules/android-arm64-v8a/" + title + ".so"); }

    /** A file's NSO ID as a setup and the running game know it (its first 16 bytes): a package that asks for more is refused when it is added, as it is at the start */
    static String hostBuild(String build) { return build != null && build.length() > 32 ? build.substring(0, 32) : build; }

    // The host knows 16 bytes of the NSO ID. Never guess the missing half of a 32-byte requirement.
    String data(String build) throws IOException {
        if (build == null || !build.matches("(?i)[0-9a-f]{32}([0-9a-f]{32})?")) return null;
        String full = build.toUpperCase(Locale.ROOT), key = full.substring(0, 16);
        if (!builds.isEmpty() && !builds.contains(key) && !builds.contains(full)) return null;
        for (String name : new String[]{key, key.toLowerCase(Locale.ROOT), "data"}) {
            String path = "dualscreen/" + name + ".json";
            if (entries.containsKey(path)) {
                json(path);
                return new String(entries.get(path), StandardCharsets.UTF_8);
            }
        }
        for (String path : entries.keySet())
            if (path.matches("dualscreen/[A-Fa-f0-9]{16}\\.json")) return null;
        return "{}";
    }

    /** What a module's create() receives: the manifest as packaged, with the running build and whether a data file names exactly that build. */
    String config(String build) {
        String text = new String(entries.get("dualscreen/manifest.json"), StandardCharsets.UTF_8);
        String full = build.toUpperCase(Locale.ROOT), key = full.substring(0, 16);
        boolean match = entries.containsKey("dualscreen/" + key + ".json")
                || entries.containsKey("dualscreen/" + key.toLowerCase(Locale.ROOT) + ".json");
        int at = text.indexOf('{') + 1;
        return text.substring(0, at) + "\"_build_match\":" + match + ",\"_build_id\":\"" + full + "\"," + text.substring(at);
    }

    void install(File file) throws IOException {
        File dir = file.getParentFile();
        if (!dir.isDirectory() && !dir.mkdirs() && !dir.isDirectory()) throw new IOException();
        File tmp = File.createTempFile("duo", ".part", dir);
        try {
            try (FileOutputStream stream = new FileOutputStream(tmp)) { stream.write(archive); }
            if (!tmp.renameTo(file)) throw new IOException();
        } finally { tmp.delete(); }
    }
}
