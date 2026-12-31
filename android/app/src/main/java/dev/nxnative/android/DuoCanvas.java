package dev.nxnative.android;

import android.graphics.*;
import android.util.LruCache;
import android.view.MotionEvent;
import org.json.*;
import java.util.*;

/** The panel uses manifest coordinates for both drawing and input. Only the worker touches this state. */
final class DuoCanvas {
    private final DuoRuntime state;
    private final JSONObject manifest, layout;
    private final android.content.SharedPreferences saved;
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
    private final Map<Integer, ColorFilter> filters = new HashMap<>();
    private final LruCache<String, Bitmap> images = new LruCache<String, Bitmap>(64 << 20) {
        protected int sizeOf(String key, Bitmap b) { return b.getAllocationByteCount(); }
    };
    private final Set<String> missing = new HashSet<>();
    private final DuoArt art = new DuoArt();
    private final List<JSONObject> visible = new ArrayList<>();
    private final RectF rect = new RectF(), mapRect = new RectF(), mapBounds = new RectF();
    private final Rect crop = new Rect(), ink = new Rect();
    private float scale, left, top, downX, downY, lastX, lastY, distance;
    private float zoom = 1, panX, panY;
    private float spread;
    private boolean wide, moving, more, touching;
    private int budget;
    private JSONObject mapWidget;

    /** layout holds the canvas and the pages: the manifest itself, or the entry of its layouts that suits the screen. saved keeps re-aimed game views. */
    DuoCanvas(DuoRuntime state, JSONObject manifest, JSONObject layout, android.content.SharedPreferences saved) {
        this.state = state;
        this.manifest = manifest;
        this.layout = layout;
        this.saved = saved;
        paint.setTypeface(Typeface.DEFAULT_BOLD);
    }

    private boolean shown(JSONObject w) {
        // anim.bind gates the entire widget even when transitions are instantaneous.
        // Filter before queuing assets, drawing or hit-testing alternate layouts.
        JSONObject anim = w.optJSONObject("anim");
        if (anim != null && state.num(anim.opt("bind")) == 0) return false;
        if (w.has("need_bind") && state.num(w.opt("need_bind")) == 0) return false;
        if (!w.has("hide_bind")) return true;
        double v = state.num(w.opt("hide_bind"));
        if (w.has("hide_eq")) return v != w.optInt("hide_eq");
        return v >= w.optDouble("keep_min", Double.NEGATIVE_INFINITY) && v <= w.optDouble("keep_max", Double.POSITIVE_INFINITY);
    }

    private String source(JSONObject w) {
        if (w.has("src_bind")) return state.string(w.optString("src_bind"));
        JSONArray names = w.optJSONArray("src_names");
        return names == null ? w.optString("src") : names.optString((int)state.num(w.opt("bind")), "");
    }

    private Bitmap load(String key) {
        if (key.isEmpty() || missing.contains(key)) return null;
        Bitmap b = images.get(key);
        if (b != null) return b;
        if (budget-- <= 0) { more = true; return null; }
        if (key.startsWith("module:")) {
            int[] p = DuoRuntime.image(key);
            if (p != null) b = Bitmap.createBitmap(p, 2, p[0], p[0], p[1], Bitmap.Config.ARGB_8888);
        } else b = art.load(manifest, key);
        if (b != null) images.put(key, b);
        else missing.add(key);
        return b;
    }

    private boolean live, pressed;
    private JSONObject drag;
    private final Map<JSONObject, RectF> regions = new IdentityHashMap<>();

    private RectF region(JSONObject widget) {
        return regions.computeIfAbsent(widget, w -> {
            JSONArray a = w.optJSONArray("src_rect");
            if (a == null) return new RectF(0, 0, 1, 1);
            RectF r = new RectF((float)a.optDouble(0), (float)a.optDouble(1), (float)a.optDouble(2), (float)a.optDouble(3));
            if (!w.optBoolean("pan") || !w.has("id")) return r;
            String[] v = saved.getString(w.optString("id"), "").split(" ");
            if (v.length != 4) return r;
            try {
                RectF s = new RectF(Float.parseFloat(v[0]), Float.parseFloat(v[1]), Float.parseFloat(v[2]), Float.parseFloat(v[3]));
                if (!(s.left >= 0 && s.top >= 0 && s.right <= 1.001f && s.bottom <= 1.001f && s.width() > .01f && s.height() > .01f)) return r;
                state.set("view_custom:" + w.optString("id"), 1);
                return s;
            } catch (NumberFormatException e) { return r; }
        });
    }
    private void aim(JSONObject w, RectF src) {
        src.offset(Math.max(-src.left, Math.min(0, 1-src.right)), Math.max(-src.top, Math.min(0, 1-src.bottom)));
        if (w.has("id")) state.set("view_custom:" + w.optString("id"), 1);
    }
    private void keep(JSONObject w) {
        RectF r = region(w);
        if (w.has("id")) saved.edit().putString(w.optString("id"), r.left + " " + r.top + " " + r.right + " " + r.bottom).apply();
    }
    boolean live() { return live; }

    /** The part of the game picture that the visible game views need */
    RectF wanted() {
        RectF all = new RectF();
        for (JSONObject w : visible) if ("game_view".equals(w.optString("type"))) all.union(region(w));
        return all;
    }

    // Captures cover only what the views showed a moment ago. Draw the overlap in its own place.
    private void drawView(Canvas c, JSONObject w, RectF r) {
        Bitmap b = state.frameBitmap();
        if (b == null) return;
        RectF src = region(w), have = state.frameArea(), part = new RectF(src);
        if (!part.intersect(have)) return;
        crop.set(Math.round((part.left-have.left)/have.width()*b.getWidth()), Math.round((part.top-have.top)/have.height()*b.getHeight()),
                Math.round((part.right-have.left)/have.width()*b.getWidth()), Math.round((part.bottom-have.top)/have.height()*b.getHeight()));
        c.drawBitmap(b, crop, new RectF(r.left+(part.left-src.left)/src.width()*r.width(), r.top+(part.top-src.top)/src.height()*r.height(),
                r.left+(part.right-src.left)/src.width()*r.width(), r.top+(part.bottom-src.top)/src.height()*r.height()), paint);
    }

    private boolean hit(JSONObject w, float x, float y) {
        JSONArray k = w.optJSONArray("clip");
        return box(w).contains(x, y) && (k == null || x >= k.optDouble(0) && y >= k.optDouble(1)
                && x < k.optDouble(0)+k.optDouble(2) && y < k.optDouble(1)+k.optDouble(3));
    }

    boolean pending() { return more; }

    // Resolve template names once when entering a page, before testing visibility. A repeat
    // can supply different bindings even when all copies have the same base rectangle.
    private JSONObject current;
    private final List<JSONObject> widgets = new ArrayList<>();
    private void expand(JSONObject page) throws JSONException {
        widgets.clear();
        regions.clear();
        drag = null;
        JSONArray source = page.getJSONArray("widgets");
        for (int i = 0; i < source.length(); ++i) {
            JSONObject w = source.getJSONObject(i);
            int count = w.optInt("repeat", 1), columns = w.optInt("repeat_cols", 1);
            if (count < 0 || columns <= 0 || count > 16384 - widgets.size()) throw new JSONException("Widget count");
            if (count == 1) { widgets.add(w); continue; }
            String template = w.toString();
            for (int k = 0; k < count; ++k) {
                JSONObject copy = new JSONObject(template.replace("{i}", Integer.toString(k)));
                int x = k % columns * w.optInt("repeat_dx");
                int y = k * w.optInt("repeat_dy") + k / columns * w.optInt("repeat_row_dy");
                for (String key : new String[]{"rect", "rect_alt"}) {
                    JSONArray r = copy.optJSONArray(key);
                    if (r != null) {
                        r.put(0, r.getDouble(0) + x);
                        r.put(1, r.getDouble(1) + y);
                    }
                }
                widgets.add(copy);
            }
        }
        current = page;
    }

    void prepare(JSONObject page) throws JSONException {
        if (page != current) expand(page);
        art.prepareMessages(manifest);
        visible.clear();
        more = live = false;
        budget = 5;
        mapWidget = null;
        for (JSONObject w : widgets) {
            if (!shown(w)) continue;
            visible.add(w);
            if ("game_view".equals(w.optString("type"))) live = true;
            if ("image".equals(w.optString("type"))) load(source(w));
            if ("map".equals(w.optString("type"))) {
                mapWidget = w;
                load(mapImage(area(w)));
                load(w.optString("marker_src"));
                load(mapAtlas());
            }
        }
    }

    private String mapImage(JSONObject area) {
        return area.has("image_bind") ? state.string(area.optString("image_bind")) : area.optString("image");
    }

    private String mapAtlas() {
        JSONObject map = manifest.optJSONObject("map");
        return map.has("atlas_bind") ? state.string(map.optString("atlas_bind")) : map.optString("atlas");
    }

    private JSONObject area(JSONObject w) {
        return manifest.optJSONObject("map").optJSONObject("areas").optJSONObject(w.optString("area"));
    }

    private RectF box(JSONObject w) {
        JSONArray r = w.optJSONArray(wide && w.has("rect_alt") ? "rect_alt" : "rect");
        float x = (float)(r.optDouble(0) + state.num(w.opt("x_bind")) * w.optDouble("x_scale", 1));
        float y = (float)(r.optDouble(1) + state.num(w.opt("y_bind")) * w.optDouble("y_scale", 1));
        rect.set(x, y, x + (float)r.optDouble(2), y + (float)r.optDouble(3));
        return rect;
    }

    private static int color(JSONObject w, String key, int fallback) {
        Object v = w.opt(key);
        if (v == null) return fallback;
        return v instanceof Number ? ((Number)v).intValue() : Color.parseColor(v.toString());
    }

    void draw(Canvas c, JSONObject page) {
        JSONObject alt = manifest.optJSONObject("canvas_wide");
        wide = alt != null && layout == manifest && c.getWidth() > 1.24f * c.getHeight();
        int width = wide ? alt.optInt("w") : layout.optInt("canvas_w");
        int height = wide ? alt.optInt("h") : layout.optInt("canvas_h");
        if (width <= 0 || height <= 0) { width = c.getWidth(); height = c.getHeight(); }
        scale = Math.min((float)c.getWidth()/width, (float)c.getHeight()/height);
        left = (c.getWidth()-width*scale)/2;
        top = (c.getHeight()-height*scale)/2;
        // No screen matches a canvas exactly. The background and any cover widget fill what is left.
        c.drawColor(color(manifest, "background", Color.BLACK));
        c.translate(left, top);
        c.scale(scale, scale);
        for (JSONObject w : visible) {
            c.save();
            RectF r = box(w);
            boolean cover = w.optBoolean("cover");
            if (cover) r.set(-left/scale, -top/scale, width+left/scale, height+top/scale);
            else c.clipRect(0, 0, width, height);
            JSONArray clip = w.optJSONArray("clip");
            if (clip != null) c.clipRect((float)clip.optDouble(0), (float)clip.optDouble(1),
                    (float)(clip.optDouble(0)+clip.optDouble(2)), (float)(clip.optDouble(1)+clip.optDouble(3)));
            int bg = color(w, "bg", 0), fg = color(w, "color", Color.WHITE);
            paint.setColorFilter(null);
            paint.setColor(bg);
            float radius = w.optBoolean("pill") ? r.height()/2 : 0;
            if (bg != 0) c.drawRoundRect(r, radius, radius, paint);
            paint.setColor(fg);
            switch (w.optString("type")) {
                case "map": drawMap(c, w, r); break;
                case "game_view": drawView(c, w, r); break;
                case "image":
                    Bitmap b = images.get(source(w));
                    if (b == null) break;
                    JSONArray uv = w.optJSONArray("src_rect");
                    if (cover) {
                        float fill = Math.max(r.width()/b.getWidth(), r.height()/b.getHeight());
                        // cover_y picks the part that stays: 0 keeps the top edge, 1 the bottom one.
                        float top = r.top + (r.height()-b.getHeight()*fill)*(float)w.optDouble("cover_y", .5);
                        r.set(r.centerX()-b.getWidth()*fill/2, top, r.centerX()+b.getWidth()*fill/2, top+b.getHeight()*fill);
                    } else if (uv != null) {
                        RectF src = region(w);
                        crop.set(Math.round(src.left*b.getWidth()), Math.round(src.top*b.getHeight()),
                                Math.round(src.right*b.getWidth()), Math.round(src.bottom*b.getHeight()));
                    }
                    if (fg != Color.WHITE) paint.setColorFilter(filters.computeIfAbsent(fg, k -> new LightingColorFilter(k, 0)));
                    c.save();
                    c.scale(w.optBoolean("flip_x") ? -1 : 1, w.optBoolean("flip_y") ? -1 : 1, r.centerX(), r.centerY());
                    c.drawBitmap(b, uv == null || cover ? null : crop, r, paint);
                    c.restore();
                    break;
                case "value": case "button": case "label":
                    String text = w.optString("text");
                    if (w.has("bind_text")) text = state.string(w.optString("bind_text"));
                    if (w.has("text_map")) text = w.optJSONObject("text_map").optString(Long.toString((long)state.num(w.opt("text_bind"))), text);
                    if ("value".equals(w.optString("type"))) {
                        int n = (int)state.num(w.opt("bind"));
                        text = w.has("table") ? manifest.optJSONObject("tables").optJSONArray(w.optString("table")).optString(n, "") : Integer.toString(n);
                    }
                    text = art.label(text);
                    if (text.isEmpty()) break;
                    text += w.optString("suffix");
                    float textScale = (float)w.optDouble("text_scale", 4);
                    float max = w.optInt(wide && w.has("wrap_width_alt") ? "wrap_width_alt" : "wrap_width", (int)r.width());
                    String align = w.optString("align", r.width() > 0 ? "center" : "left");
                    drawLabel(c, text, r, textScale, max, align);
                    break;
            }
            c.restore();
        }
    }

    private void drawLabel(Canvas c, String text, RectF r, float textScale, float max, String align) {
        paint.setTextSize(textScale * 9);
        if (max > 0) {
            float width = paint.measureText(text);
            if (width > max) paint.setTextSize(paint.getTextSize() * max / width);
        }
        // Point labels anchor the top of a line. The packaged layouts reserve about
        // 5.25 canvas units per scale step for its visible height. Keep the line centre
        // fixed when fitting long text. Android ascent includes extra space above the ink.
        float middle = r.height() > 0 ? r.centerY() : r.top + textScale * 5.25f / 2;
        paint.setTextAlign(Paint.Align.LEFT);
        paint.getTextBounds(text, 0, text.length(), ink);
        float x = "center".equals(align) ? r.centerX() - ink.exactCenterX()
                : "right".equals(align) ? r.right - ink.right : r.left - ink.left;
        c.drawText(text, x, middle - ink.exactCenterY(), paint);
    }

    private void drawMap(Canvas c, JSONObject w, RectF r) {
        mapRect.set(r);
        JSONObject a = area(w);
        JSONArray min = a.optJSONArray("min"), max = a.optJSONArray("max");
        float x0 = (float)min.optDouble(0), y0 = (float)min.optDouble(1);
        float dx = (float)max.optDouble(0)-x0, dy = (float)max.optDouble(1)-y0;
        float unit = zoom * r.width() / (float)w.optDouble("follow_window", dx);
        float px = (float)(state.num(w.opt("marker_x_bind"))*w.optDouble("marker_scale", 1));
        float py = (float)(state.num(w.opt("marker_y_bind"))*w.optDouble("marker_scale", 1));
        float x = r.centerX() + panX - px*unit, y = r.centerY() + panY + py*unit;
        c.save();
        c.clipRect(r);
        paint.setColor(Color.WHITE);
        Bitmap map = images.get(mapImage(a));
        mapBounds.set(x+x0*unit, y-(y0+dy)*unit, x+(x0+dx)*unit, y-y0*unit);
        if (map != null) c.drawBitmap(map, null, mapBounds, paint);
        JSONObject mapSpec = manifest.optJSONObject("map");
        Bitmap atlas = images.get(mapAtlas());
        for (String layer : new String[]{"icons", "labels", "dynamic_markers"}) {
            JSONArray items = a.optJSONArray(layer);
            for (int i = 0; items != null && i < items.length(); i++) {
                JSONObject item = items.optJSONObject(i);
                if (item.has("show_bind") && state.num(item.opt("show_bind")) == 0) continue;
                JSONObject groups = w.optJSONObject("groups");
                JSONObject group = groups == null ? null : groups.optJSONObject(item.optString("group"));
                if (group != null) {
                    if (zoom < group.optDouble("min_zoom", 0)) continue;
                    JSONArray hide = group.optJSONArray("hide_in");
                    boolean hidden = false;
                    for (int k = 0; hide != null && k < hide.length(); k++)
                        hidden |= hide.optInt(k) == state.num(group.opt("hide_bind"));
                    if (hidden) continue;
                }
                boolean dynamic = item.has("kind");
                int count = item.optInt("count", 1);
                if (count < 0 || count > 16384) throw new IllegalArgumentException("Marker count");
                for (int k = 0; k < count; ++k) {
                    String index = Integer.toString(k), icon = item.optString("i");
                    float ix, iy;
                    if (dynamic) {
                        int kind = (int)state.num(item.optString("kind").replace("{i}", index));
                        if (kind == item.optInt("hide_when_kind")) continue;
                        icon = item.optJSONObject("icon_by_kind").optString(Integer.toString(kind), item.optString("icon_default"));
                        ix = (float)state.num(item.optString("x").replace("{i}", index));
                        iy = (float)state.num(item.optString("y").replace("{i}", index));
                    } else {
                        ix = (float)item.optDouble("x");
                        iy = (float)item.optDouble("y");
                    }
                    float cx = x+ix*unit, cy = y-iy*unit;
                    if (item.has("text_src")) {
                        String name = art.label(item.optString("text_src"));
                        paint.setTextSize(24);
                        paint.setTextAlign(Paint.Align.CENTER);
                        paint.setStyle(Paint.Style.STROKE);
                        paint.setStrokeWidth(4);
                        paint.setColor(Color.WHITE);
                        c.drawText(name,cx,cy,paint);
                        paint.setStyle(Paint.Style.FILL);
                        paint.setColor(Color.BLACK);
                        c.drawText(name,cx,cy,paint);
                    } else if (atlas != null) {
                        JSONObject slot = mapSpec.optJSONObject("icons").optJSONObject(icon);
                        if (slot == null) continue;
                        int cell = mapSpec.optInt("cell"), u = slot.optInt("c")*cell, v = slot.optInt("r")*cell;
                        float size = item.optInt("size", cell)/2f;
                        crop.set(u, v, u+cell, v+cell);
                        paint.setColor(Color.WHITE);
                        c.drawBitmap(atlas, crop, new RectF(cx-size, cy-size, cx+size, cy+size), paint);
                    }
                }
            }
        }
        paint.setColor(Color.WHITE);
        Bitmap marker = images.get(w.optString("marker_src"));
        float mx = x+px*unit, my = y-py*unit;
        if (marker != null) c.drawBitmap(marker, null, new RectF(mx-38,my-74,mx+38,my+2), paint);
        else c.drawCircle(mx, my, 10, paint);
        c.restore();
    }

    void reset() {
        panX = panY = 0;
        zoom = 1;
        if (mapWidget != null) state.set("view_custom:" + mapWidget.optString("id"), 0);
        for (JSONObject w : visible) if ("game_view".equals(w.optString("type")) && w.optBoolean("pan") && w.has("id")) {
            saved.edit().remove(w.optString("id")).apply();
            regions.remove(w);
            state.set("view_custom:" + w.optString("id"), 0);
        }
    }

    void touch(MotionEvent e) {
        if (scale == 0) return;
        float x = (e.getX()-left)/scale, y = (e.getY()-top)/scale;
        if (pressed) {
            if (e.getActionMasked() == MotionEvent.ACTION_UP || e.getActionMasked() == MotionEvent.ACTION_CANCEL
                    || e.getActionMasked() == MotionEvent.ACTION_POINTER_UP || e.getActionMasked() == MotionEvent.ACTION_DOWN) {
                pressed = false;
                state.lift();
            }
            if (e.getActionMasked() != MotionEvent.ACTION_DOWN) return;
        }
        // The panel may have been replaced between down and up.
        if (!touching && e.getActionMasked() != MotionEvent.ACTION_DOWN) return;
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_CANCEL:
                touching = false;
                if (drag != null && moving) keep(drag);
                break;
            case MotionEvent.ACTION_DOWN:
                touching = true;
                drag = null;
                spread = 0;
                for (int i = visible.size()-1; i >= 0; --i) {
                    JSONObject w = visible.get(i);
                    if (!hit(w, x, y)) continue;
                    if ("game_view".equals(w.optString("type")) && w.optBoolean("pan") && w.has("src_rect")) {
                        drag = w;
                        break;
                    }
                    if (!w.has("on_press")) continue;
                    pressed = true;
                    touching = false;
                    state.perform(w.optString("on_press"), w.optInt("payload"), true);
                    return;
                }
                lastX = downX = x;
                lastY = downY = y;
                moving = false;
                distance = 0;
                break;
            case MotionEvent.ACTION_MOVE:
                if (drag != null) {
                    RectF r = box(drag), src = region(drag);
                    if (e.getPointerCount() >= 2) {   // two fingers change how much of the picture the view shows
                        float d = (float)Math.hypot(e.getX(1)-e.getX(), e.getY(1)-e.getY());
                        if (spread > 0 && d > 0) {
                            float by = Math.max(.05f/Math.min(src.width(), src.height()), Math.min(1/Math.max(src.width(), src.height()), spread/d));
                            float w2 = src.width()*by/2, h2 = src.height()*by/2, cx = src.centerX(), cy = src.centerY();
                            src.set(cx-w2, cy-h2, cx+w2, cy+h2);
                            aim(drag, src);
                        }
                        spread = d;
                        moving = true;
                        lastX = x;
                        lastY = y;
                        return;
                    }
                    if (spread > 0) { spread = 0; lastX = x; lastY = y; return; }   // the finger that stays is not where the first one was
                    if (!moving && Math.hypot(x-downX,y-downY) <= 10) return;
                    moving = true;
                    src.offset((lastX-x)*src.width()/r.width(), (lastY-y)*src.height()/r.height());
                    aim(drag, src);
                    lastX = x;
                    lastY = y;
                    return;
                }
                if (mapWidget == null || !mapWidget.optBoolean("pan_zoom") || !mapRect.contains(downX,downY)) return;
                if (e.getPointerCount() == 2) {
                    float d = (float)Math.hypot(e.getX(1)-e.getX(), e.getY(1)-e.getY());
                    if (distance > 0) zoom = (float)Math.max(mapWidget.optDouble("min_zoom", 1),
                            Math.min(mapWidget.optDouble("max_zoom", 1), zoom*d/distance));
                    distance = d;
                    moving = true;
                } else if (moving || Math.hypot(x-downX,y-downY) > 10) {
                    panX += x-lastX;
                    panY += y-lastY;
                    moving = true;
                }
                lastX = x;
                lastY = y;
                if (moving) state.set("view_custom:" + mapWidget.optString("id"), 1);
                break;
            case MotionEvent.ACTION_UP:
                touching = false;
                if (drag != null && moving) keep(drag);
                if (moving || Math.hypot(x-downX,y-downY) > 30) return;
                for (int i = visible.size()-1; i >= 0; --i) {
                    JSONObject w = visible.get(i);
                    if (!hit(w, x, y)) continue;
                    String key = w.has("on_hold") && e.getEventTime()-e.getDownTime() >= w.optInt("hold_ms", 500) ? "on_hold" : "on_tap";
                    if (w.has(key)) {
                        int payload = w.optInt("payload");
                        if (w == mapWidget && w.optBoolean("map_payload")) {
                            if (!mapBounds.contains(x, y)) return;
                            // Top-left origin in the image, independent of pan, zoom and display size.
                            int u = Math.round(65535 * (x-mapBounds.left) / mapBounds.width());
                            int v = Math.round(65535 * (y-mapBounds.top) / mapBounds.height());
                            payload = (u << 16) | v;
                        }
                        state.perform(w.optString(key), payload);
                        return;
                    }
                    if (w.has("select_group")) {
                        String group = w.optString("select_group");
                        int id = w.optInt("payload");
                        state.set("@sel:" + group, id);
                        state.set("@last:" + group, id);
                        return;
                    }
                    if (w.optBoolean("tap_block")) return;
                }
        }
    }
}
