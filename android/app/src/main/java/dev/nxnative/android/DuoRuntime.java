package dev.nxnative.android;

import android.content.Context;
import android.graphics.*;
import android.os.*;
import android.view.MotionEvent;
import android.view.Surface;
import org.json.*;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.util.*;

/** One serial worker for the other display. No module calls on the game thread. The session outlives its surfaces:
 * a module can learn something only once, such as the course from a race's starting grid. */
final class DuoRuntime {
    private static final Handler worker;
    static {
        HandlerThread thread = new HandlerThread("Companion");
        thread.start();
        worker = new Handler(thread.getLooper());
    }
    private static native String build();
    private native boolean open(long title, String path, String config);
    private native void sample();
    private static native void stop();
    private static native boolean action(String name, long arg);
    private static native void button(long bits);
    static native int[] image(String key);
    static native byte[] file(String key);
    private static native long read(long addr, int size, boolean relative);

    private final Context app;
    private final String title;
    private final long installed;
    private Surface surface;   // worker thread, with the size
    private int width, height;
    private volatile Messenger feedback;
    private final Map<String, Double> values = new HashMap<>();
    private final Map<String, String> strings = new HashMap<>();
    private final Map<String, JSONObject> pages = new LinkedHashMap<>();
    private final List<JSONObject> derived = new ArrayList<>();
    private final Map<String, JSONObject> points = new LinkedHashMap<>();
    private final Runnable frame = this::run;
    private volatile boolean closed;
    private boolean ready, dirty = true;
    private JSONObject manifest, page;
    private String bound;
    private boolean failed;
    private DuoCanvas renderer;
    private final DuoButtons press = new DuoButtons();
    private DuoFrame picture;
    Bitmap frameBitmap() { return picture == null ? null : picture.bitmap(); }
    RectF frameArea() { return picture.area(); }
    void lift() { if (press.lift()) button(0); }
    private long nextDraw;

    DuoRuntime(Context app, String title) {
        this.app = app;
        this.title = title;
        installed = DuoUi.file(app, title).lastModified();
    }

    /** Whether this session can go on: same game, and the package was not replaced meanwhile */
    boolean suits(String title) { return !closed && title.equals(this.title) && installed == DuoUi.file(app, title).lastModified(); }

    /** Continue on a new or resized surface, or without one (null) until the next. */
    void show(Surface next, int w, int h, Messenger panel) {
        feedback = panel;
        worker.post(() -> {
            if (surface != null && surface != next) surface.release();
            surface = next;
            if (closed) { drop(); return; }
            lift();
            if (next == null) return;
            boolean moved = w != width || h != height;
            width = w;
            height = h;
            failed = false;
            dirty = true;
            nextDraw = 0;
            try { if (ready && moved) arrange(); } catch (JSONException | RuntimeException e) { fail(e); }
            worker.removeCallbacks(frame);
            worker.post(frame);
        });
    }

    /** The game left the screen: nothing is drawn or read until the next show(). */
    void park() {
        show(null, 0, 0, null);
        worker.post(() -> {
            worker.removeCallbacks(frame);
            if (press.cancel()) button(0);
        });
    }

    private void drop() {
        if (surface != null) surface.release();
        surface = null;
    }

    void close() {
        closed = true;
        worker.removeCallbacks(frame);
        worker.post(() -> {
            if (ready) stop();
            ready = false;
            drop();
        });
    }

    private void start(String build) throws Exception {
        DuoPackage p;
        try (InputStream in = new FileInputStream(DuoUi.file(app, title))) { p = new DuoPackage(in, title); }
        String json = p.data(build);
        if (json == null) throw new IOException("Unknown build " + build);
        JSONObject data = new JSONObject(json);
        manifest = new JSONObject(new String(p.entries.get("dualscreen/manifest.json"), StandardCharsets.UTF_8));
        points.clear();
        derived.clear();
        JSONObject flags = manifest.optJSONObject("flags");
        if (flags != null) for (Iterator<String> it = flags.keys(); it.hasNext();) {
            String name = it.next();
            values.putIfAbsent("@flag:" + name, flags.getDouble(name));
        }
        JSONObject sources = data.optJSONObject("points");
        if (sources != null) for (Iterator<String> it = sources.keys(); it.hasNext();) {
            String name = it.next();
            points.put(name, sources.getJSONObject(name));
        }
        for (JSONObject source : new JSONObject[]{data, manifest}) {
            JSONArray a = source.optJSONArray("derived");
            if (a != null) for (int i = 0; i < a.length(); i++) derived.add(a.getJSONObject(i));
        }
        arrange();
        File lib = null;
        try {
            if (p.module() != null) {
                lib = File.createTempFile("duo", ".so", app.getCodeCacheDir());
                try (FileOutputStream stream = new FileOutputStream(lib)) {
                    if (!lib.setReadOnly()) throw new IOException("module permissions");
                    stream.write(p.module());
                }
            }
            if (!open(Long.parseUnsignedLong(title, 16), lib == null ? null : lib.getPath(), p.config(build)))
                throw new IOException("Module ABI, capabilities or build");
            ready = true;
            Native.note("companion: " + title + " " + p.version + " main " + build);
        } finally { if (lib != null) lib.delete(); }
    }

    /** Lay the pages out for this surface. The open page, marks and module values stay. */
    private void arrange() throws JSONException {
        JSONObject layout = layout();
        JSONArray list = layout.getJSONArray("pages");
        String open = page == null ? "" : page.optString("id");
        pages.clear();
        for (int i = 0; i < list.length(); i++) {
            JSONObject item = list.getJSONObject(i);
            pages.put(item.getString("id"), item);
        }
        page = pages.getOrDefault(open, list.getJSONObject(0));
        values.keySet().removeIf(k -> k.startsWith("view_custom:"));
        renderer = new DuoCanvas(this, manifest, layout, app.getSharedPreferences("duo_views_" + title, Context.MODE_PRIVATE));
    }

    /** The manifest's own canvas and pages, or the entry of its layouts whose shape is nearest to this screen */
    private JSONObject layout() throws JSONException {
        JSONArray more = manifest.optJSONArray("layouts");
        if (more == null) return manifest;
        int[] canvases = new int[2 + 2*more.length()];
        for (int i = 0; i <= more.length(); ++i) {
            JSONObject one = i == 0 ? manifest : more.getJSONObject(i-1);
            canvases[2*i] = one.optInt("canvas_w");
            canvases[2*i + 1] = one.optInt("canvas_h");
        }
        int best = DuoLayout.nearest(canvases, width, height);
        Native.note("companion: screen " + width + "x" + height + ", layout " + canvases[2*best] + "x" + canvases[2*best + 1]);
        return best == 0 ? manifest : more.getJSONObject(best-1);
    }

    private void run() {
        if (closed || failed) return;
        boolean visible = surface != null && surface.isValid();
        if (!visible && !ready) return;
        long now = SystemClock.uptimeMillis();
        try {
            if (!ready) {
                String id = build();
                if (id == null) { worker.postDelayed(frame, 150); return; }
                start(id);
            }
            if (press.frame()) button(0);
            sample();
            for (Map.Entry<String, JSONObject> e : points.entrySet()) point(e.getKey(), e.getValue());
            for (JSONObject d : derived) set(d.optString("name"), evaluate(d));
            JSONArray rules = manifest.optJSONArray("page_binds");
            String next = "";
            for (int i = 0; rules != null && i < rules.length(); ++i) {
                JSONObject r = rules.optJSONObject(i);
                JSONObject target = r.optJSONObject(num(r.opt("point")) == r.optDouble("equals") ? "when_equal" : "when_not_equal");
                if (target != null) { next = target.optString("page"); break; }
            }
            if (!next.equals(bound)) {
                bound = next;
                change(next);
            }
            // The module's button timing runs at 60 Hz. Keep presentation and snapshot work separate.
            if (visible && renderer.live()) {
                if (picture == null) picture = new DuoFrame(worker, () -> dirty = true);
                picture.request(now, renderer.wanted());
            }
            if (visible && now >= nextDraw && (dirty || renderer.pending())) {
                nextDraw = now + 32;
                dirty = false;
                renderer.prepare(page);
                if (!closed && surface.isValid()) {
                    Canvas c = surface.lockHardwareCanvas();
                    try { renderer.draw(c, page); } finally { surface.unlockCanvasAndPost(c); }
                }
            }
            if (!closed) worker.postAtTime(frame, Math.max(now + (visible ? 17 : 100), SystemClock.uptimeMillis() + 1));
        } catch (Exception | LinkageError | OutOfMemoryError e) {
            fail(e);
        }
    }

    private void fail(Throwable e) {
        failed = true;
        if (!closed) {
            Native.note("[RED] companion: " + android.util.Log.getStackTraceString(e));
            new Handler(Looper.getMainLooper()).post(() ->
                android.widget.Toast.makeText(app, R.string.duo_failed, android.widget.Toast.LENGTH_LONG).show());
        }
        if (ready) { stop(); ready = false; }
    }

    private void change(String name) {
        if (pages.containsKey(name) && page != pages.get(name)) {
            page = pages.get(name);
            Native.note("companion: page " + name);
            dirty = true;
        }
    }

    private void publish(String key, double n, String s) {
        if (s == null) set(key, n);
        else if (!s.equals(strings.put(key, s))) dirty = true;
    }

    void set(String key, double n) {
        Double old = values.get(key);
        if (old == null || old != n) {
            values.put(key, n);
            dirty = true;
        }
    }
    double num(Object key) {
        if (key instanceof Number) return ((Number)key).doubleValue();
        Double value = values.get(key);
        return value == null ? 0 : value;
    }
    String string(String key) { return strings.getOrDefault(key, ""); }

    private static long offset(Object s) {
        if (s instanceof Number) return ((Number)s).longValue();
        String str = s.toString();
        return Long.decode(str.startsWith("main+") ? str.substring(5) : str);
    }
    private void point(String name, JSONObject p) {
        JSONArray path = p.optJSONArray("ptr");
        int count = p.optInt("count", 1);
        String type = p.optString("type");
        int bytes = type.endsWith("64") ? 8 : type.endsWith("32") ? 4 : type.endsWith("16") ? 2 : 1;
        if (count < 0 || count > 16384) throw new IllegalArgumentException("Point count");
        for (int index = 0; index < count; ++index) {
            long a = offset(path.opt(0));
            boolean relative = true;
            for (int i = 1; i < path.length(); ++i) {
                a = read(a, 8, relative);
                relative = false;
                if (a == 0) break;
                JSONObject step = path.optJSONObject(i);
                a += step == null ? offset(path.opt(i)) : step.optLong("offset") + index * step.optLong("stride");
            }
            a += offset(p.opt("offset")) + index * p.optLong("stride");
            String key = count == 1 ? name : name + index;
            if (type.equals("cstring")) {
                StringBuilder s = new StringBuilder();
                for (int i = 0; i < 128; i++) {
                    long c = read(a+i, 1, relative);
                    if (c == 0) break;
                    s.append((char)c);
                }
                publish(key, 0, s.toString());
                continue;
            }
            long v = read(a, bytes, relative);
            if (p.has("bit")) v = (v >>> p.optInt("bit")) & 1;
            v >>>= p.optInt("shift");
            if (p.has("mask")) v &= offset(p.opt("mask"));
            if (p.optBoolean("popcount")) v = Long.bitCount(v);
            if (type.startsWith("s")) v = v << (64 - bytes*8) >> (64 - bytes*8);
            set(key, type.equals("f32") ? (double)Float.intBitsToFloat((int)v) : v);
        }
    }

    private double evaluate(JSONObject d) {
        if (d.has("cmp")) {
            double a = num(d.opt("a")), b = num(d.opt("b"));
            switch (d.optString("cmp")) {
                case "eq": return a == b ? 1 : 0;
                case "ne": return a != b ? 1 : 0;
                case "lt": return a < b ? 1 : 0;
                case "gt": return a > b ? 1 : 0;
                case "le": return a <= b ? 1 : 0;
                case "ge": return a >= b ? 1 : 0;
            }
        }
        if (d.has("select")) return num(d.opt(num(d.opt("select")) != 0 ? "then" : "else"));
        boolean all = d.has("all_nonzero");
        JSONArray checks = d.optJSONArray(all ? "all_nonzero" : "any_nonzero");
        if (checks != null) {
            for (int i = 0; i < checks.length(); ++i) if ((num(checks.opt(i)) != 0) != all) return all ? 0 : 1;
            return all ? 1 : 0;
        }
        if (d.has("hold_last_nonzero")) {
            double v = num(d.opt("hold_last_nonzero"));
            return v != 0 && (!d.has("hold_gate") || num(d.opt("hold_gate")) != 0) ? v : num(d.opt("name"));
        }
        JSONObject eq = d.optJSONObject("any_eq");
        if (eq != null) {
            if (eq.optInt("count") > 16384) throw new IllegalArgumentException("Comparison count");
            int matches = 0;
            for (int i = 0; i < eq.optInt("count"); ++i)
                if (num(eq.optString("array") + i) == eq.optDouble("value")) ++matches;
            return matches;
        }
        double v = d.optDouble("add", 0);
        JSONArray terms = d.optJSONArray("terms");
        for (int i = 0; terms != null && i < terms.length(); i++) {
            JSONArray term = terms.optJSONArray(i);
            v += num(term.opt(0)) * term.optDouble(1, 1);
        }
        return d.optBoolean("floor") ? Math.floor(v) : v;
    }

    void touch(MotionEvent event) {
        MotionEvent copy = MotionEvent.obtain(event);
        worker.post(() -> {
            try { if (!closed && ready) { renderer.touch(copy); dirty = true; } }
            catch (RuntimeException | LinkageError | OutOfMemoryError e) { fail(e); }
            finally { copy.recycle(); }
        });
    }
    void perform(String id, int payload) { perform(id, payload, false); }

    void perform(String id, int payload, boolean down) {
        JSONObject actions = manifest.optJSONObject("actions");
        JSONObject a = actions == null ? null : actions.optJSONObject(id);
        if (a == null || (a.has("enabled_bind") && num(a.opt("enabled_bind")) == 0)) return;
        if (down && !"button".equals(a.optString("kind"))) return;
        String flag = "@flag:" + a.optString("flag");
        switch (a.optString("kind")) {
            case "page": change(a.optString("page")); break;
            case "flag": set(flag, num(flag) == 0 ? 1 : 0); break;
            case "set_value": set(flag, a.optInt("value", payload)); break;
            case "view_reset": renderer.reset(); break;
            case "module":
                if (!action(a.optString("action"), a.optLong("argument", payload))) return;
                if (a.optBoolean("view_reset")) renderer.reset();
                if (a.has("show_page")) change(a.optString("show_page"));
                break;
            case "button":
                long mask = DuoButtons.mask(a.optString("button"));
                if (mask == 0) return;
                press.press(a.optInt("frames", 5), down);
                button(mask);
                if (a.has("show_page")) change(a.optString("show_page"));
                break;
            default: return;
        }
        Messenger panel = feedback;   // the main thread clears it when the panel goes
        try { if (panel != null) panel.send(Message.obtain(null, SecondScreenActivity.HAPTIC)); }
        catch (RemoteException ignored) { }
    }
}
