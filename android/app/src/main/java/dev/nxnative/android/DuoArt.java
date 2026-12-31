package dev.nxnative.android;

import android.graphics.*;
import android.util.LruCache;
import org.json.*;
import java.io.IOException;
import java.nio.*;
import java.util.HashMap;
import java.util.Map;
import java.nio.charset.StandardCharsets;

/** Data-only packages reference textures inside the running title's own archives. */
final class DuoArt {
    private final LruCache<String, byte[]> containers = new LruCache<String, byte[]>(96 << 20) {
        protected int sizeOf(String key, byte[] bytes) { return bytes.length; }
    };

    private final Map<String, Msbt> messages = new HashMap<>();
    private final Map<String, String> labels = new HashMap<>();

    void prepareMessages(JSONObject manifest) {
        JSONObject paths = manifest.optJSONObject("msbt");
        JSONArray lang = manifest.optJSONArray("msbt_lang_fallback");
        if (paths == null || lang == null || !messages.isEmpty()) return;
        for (java.util.Iterator<String> it = paths.keys(); it.hasNext();) {
            String id = it.next();
            String path = paths.optString(id).replace("{REGION}", lang.optString(0)).replace("{LANG}", lang.optString(1));
            byte[] data = DuoRuntime.file(path);
            messages.put(id, null);
            try {
                if (data != null) messages.put(id, Msbt.read(data));
            } catch (IOException | RuntimeException e) { Native.note("companion: skipped " + id + " " + e); }
        }
    }

    String label(String key) {
        if (!key.startsWith("msbt:")) return key;
        return labels.computeIfAbsent(key, k -> {
            int split = k.indexOf('#');
            if (split < 5) return "";
            Msbt table = messages.get(k.substring(5, split));
            byte[] raw = table == null ? null : table.get(k.substring(split+1));
            if (raw == null) return "";
            String s = new String(raw, StandardCharsets.UTF_16LE);
            StringBuilder plain = new StringBuilder();
            for (int i = 0; i < s.length(); i++) {
                char ch = s.charAt(i);
                if (ch == 14 && i + 3 < s.length()) i += 3 + s.charAt(i+3)/2;
                else if (ch == 15) i += 2;
                else if (ch >= 32 || ch == 10) plain.append(ch == 10 ? ' ' : ch);
            }
            return plain.toString();
        });
    }

    Bitmap load(JSONObject manifest, String key) {
        try {
            if (key.startsWith("composite:")) {
                JSONObject spec = manifest.getJSONObject("composites").getJSONObject(key.substring(10));
                Bitmap b = Bitmap.createBitmap(spec.getInt("w"), spec.getInt("h"), Bitmap.Config.ARGB_8888);
                Canvas c = new Canvas(b);
                c.drawColor(Color.parseColor(spec.optString("background", "#00000000")));
                JSONArray layers = spec.getJSONArray("layers");
                Paint paint = new Paint(Paint.FILTER_BITMAP_FLAG);
                for (int i = 0; i < layers.length(); ++i) {
                    JSONObject layer = layers.getJSONObject(i);
                    Bitmap src = load(manifest, layer.optString("src"));
                    if (src == null) continue;
                    JSONArray r = layer.getJSONArray("rect");
                    int x = r.getInt(0), y = r.getInt(1);
                    Bitmap mask = layer.has("mask_src") ? load(manifest, layer.optString("mask_src")) : null;
                    if (mask != null) c.saveLayer(null, null);
                    c.drawBitmap(src, null, new Rect(x,y,x+r.getInt(2),y+r.getInt(3)), paint);
                    if (mask != null) {
                        paint.setXfermode(new PorterDuffXfermode(PorterDuff.Mode.DST_IN));
                        c.drawBitmap(mask, null, new Rect(0,0,b.getWidth(),b.getHeight()), paint);
                        paint.setXfermode(null);
                        c.restore();
                    }
                }
                return b;
            }
            if (!key.startsWith("romfs:") || !key.contains("#")) return null;
            int split = key.lastIndexOf('#');
            String archive = key.substring(0, split);
            byte[] data = containers.get(archive);
            if (data == null) {
                String[] parts = archive.split("#");
                data = DuoRuntime.file(parts[0]);
                if (data == null) return null;
                for (int i = 1; i < parts.length; ++i) {
                    Sarc.Entry entry = Sarc.read(data).get(parts[i]);
                    if (entry == null) return null;
                    data = entry.data;
                }
                containers.put(archive, data);
            }
            int at = Bntx.find(data, key.substring(split+1));
            return at < 0 ? null : texture(ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN), at);
        } catch (IOException | JSONException | RuntimeException e) {
            Native.note("companion: skipped image " + key + " " + e);
            return null;
        }
    }

    private static Bitmap texture(ByteBuffer b, int p) {
        int f = b.getInt(p+28) >>> 8, w = b.getInt(p+36), h = b.getInt(p+40);
        if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return null;
        boolean bc = f >= 0x1a && f <= 0x1d;
        int block = bc ? 4 : 1;
        int bytes = bc ? (f == 0x1a || f == 0x1d ? 8 : 16) : f == 2 ? 1 : f == 9 ? 2 : 4;
        if (!bc && f != 2 && f != 9 && f != 11 && f != 12) return null;
        int offset = (int)b.getLong((int)b.getLong(p+112));
        int bh = 1 << (b.getInt(p+52) & 7), pitch = ((w+block-1)/block*bytes + 63)/64;
        int[] pixels = new int[w*h], colors = new int[4], alpha = new int[8];
        for (int y = 0; y*block < h; ++y) for (int x = 0; x*block < w; ++x) {
            int u = x*bytes;
            int a = offset + ((y/(8*bh)*pitch + u/64)*bh + y/8%bh)*512
                    + u/32%2*256 + y/2%4*64 + u/16%2*32 + y%2*16 + u%16;
            if (!bc) {
                int r = b.get(a)&255;
                int v = bytes == 4 ? b.getInt(a) : ((bytes == 2 ? b.get(a+1) : r) << 24) | (bytes == 2 ? r*0x10101 : 0xffffff);
                pixels[y*w+x] = f == 11 ? (v & 0xff00ff00) | ((v&255)<<16) | (v>>16 & 255) : v;
                continue;
            }
            int c = a+bytes-8;
            int first = b.getShort(c)&65535, second = b.getShort(c+2)&65535;
            colors[0] = rgb(first);
            colors[1] = rgb(second);
            boolean full = f != 0x1a || first > second;
            colors[2] = mix(colors[0],colors[1],full ? 2 : 1);
            colors[3] = full ? mix(colors[1],colors[0],2) : 0;
            int indices = b.getInt(c+4);
            long bits = b.getLong(a);
            alpha[0] = (int)bits&255;
            alpha[1] = (int)(bits>>>8)&255;
            int steps = alpha[0] > alpha[1] ? 7 : 5;
            alpha[6] = 0; alpha[7] = 255;
            for (int i = 1; i < steps; i++) alpha[i+1] = ((steps-i)*alpha[0] + i*alpha[1])/steps;
            for (int i = 0; i < 16; ++i) {
                int px = x*4+i%4, py = y*4+i/4;
                if (px >= w || py >= h) continue;
                int v = colors[indices >>> (2*i)&3];
                if (f != 0x1a) {
                    int opacity = f == 0x1b ? (int)(bits >>> (4*i)&15)*17 : alpha[(int)(bits >>> (16+3*i))&7];
                    v = (opacity<<24) | (f == 0x1d ? 0xffffff : v&0xffffff);
                }
                pixels[py*w+px] = v;
            }
        }
        return Bitmap.createBitmap(pixels, w, h, Bitmap.Config.ARGB_8888);
    }

    private static int rgb(int c) { return Color.rgb((c>>11)*255/31, (c>>5&63)*255/63, (c&31)*255/31); }
    private static int mix(int a, int b, int k) {
        return Color.rgb((Color.red(a)*k+Color.red(b))/(k+1), (Color.green(a)*k+Color.green(b))/(k+1),
                (Color.blue(a)*k+Color.blue(b))/(k+1));
    }
}
