package dev.nxnative.android;

import android.graphics.Bitmap;
import android.graphics.Rect;
import android.graphics.RectF;
import android.os.Handler;
import android.view.PixelCopy;
import android.view.Surface;

/** Only the game's own Surface, and only the part that the visible game_view widgets show. The part follows
 * the picture's real place (TouchControls), so Stretch, Picture size, its position and other shapes keep the HUD
 * where a package expects it. Never copy into the bitmap being drawn. */
final class DuoFrame {
    private static final int LIMIT = 1280;
    private static volatile Source current;
    private static volatile float[] hud = {0, 0, 1, 1};
    private static final class Source {
        final Surface surface;
        final int width, height;
        Source(Surface surface, int width, int height) {
            this.surface = surface;
            this.width = width;
            this.height = height;
        }
    }

    static void source(Surface surface, int width, int height) {
        current = new Source(surface, width, height);
    }
    static void detach(Surface surface) {
        Source src = current;
        if (src != null && src.surface == surface) current = null;
    }
    static void picture(float x, float y, float w, float h, float aspect) { hud = DuoLayout.hud(x, y, w, h, aspect); }

    private final Handler worker;
    private final Runnable changed;
    private Bitmap front, back;
    private RectF area = new RectF();
    private long next;
    private boolean pending;

    DuoFrame(Handler worker, Runnable changed) {
        this.worker = worker;
        this.changed = changed;
    }

    Bitmap bitmap() { return front; }
    /** The part of the 16:9 game picture that bitmap() holds, normalized */
    RectF area() { return area; }

    void request(long now, RectF want) {
        Source src = current;
        if (pending || now < next || src == null || !src.surface.isValid() || want.isEmpty()) return;
        next = now + 100;
        float[] h = hud;
        float w = (h[2] - h[0]) * src.width, t = (h[3] - h[1]) * src.height;
        Rect from = new Rect(Math.round(h[0]*src.width + want.left*w), Math.round(h[1]*src.height + want.top*t),
                Math.round(h[0]*src.width + want.right*w), Math.round(h[1]*src.height + want.bottom*t));
        if (!from.intersect(0, 0, src.width, src.height)) return;
        RectF part = new RectF((from.left - h[0]*src.width)/w, (from.top - h[1]*src.height)/t,
                (from.right - h[0]*src.width)/w, (from.bottom - h[1]*src.height)/t);
        float fit = Math.min(1, (float)LIMIT / Math.max(from.width(), from.height()));
        int bw = Math.max(1, Math.round(from.width()*fit)), bh = Math.max(1, Math.round(from.height()*fit));
        if (back == null || back.getWidth() != bw || back.getHeight() != bh) back = Bitmap.createBitmap(bw, bh, Bitmap.Config.ARGB_8888);
        pending = true;
        try {
            PixelCopy.request(src.surface, from, back, result -> {
                pending = false;
                if (result != PixelCopy.SUCCESS || current != src) return;
                Bitmap old = front;
                front = back;
                back = old;
                area = part;
                changed.run();
            }, worker);
        } catch (IllegalArgumentException e) {
            pending = false; // The source can disappear between isValid and request.
            if (src == current && src.surface.isValid()) throw e;
        }
    }
}
