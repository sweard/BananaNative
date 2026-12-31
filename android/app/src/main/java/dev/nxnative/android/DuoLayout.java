package dev.nxnative.android;

/** The packaged layout for a screen, and the part of the main screen that holds the game's HUD. No Android classes: checked on the JVM. */
final class DuoLayout {
    private DuoLayout() { }

    /** Index of the canvas whose shape is nearest to a w x h screen. canvases holds a width and a height for each layout, the package's default first. */
    static int nearest(int[] canvases, int w, int h) {
        int best = 0;
        double least = Double.MAX_VALUE;
        for (int i = 0; w > 0 && h > 0 && i * 2 + 1 < canvases.length; ++i) {
            if (canvases[i*2] <= 0 || canvases[i*2 + 1] <= 0) continue;
            double off = Math.abs(Math.log((double)w * canvases[i*2 + 1] / ((double)h * canvases[i*2])));
            if (off < least - 1e-9) { least = off; best = i; }
        }
        return best;
    }

    /** {left, top, right, bottom} of the 16:9 HUD in the view, normalized. A picture of another shape keeps its 2D layer in its middle 16:9. */
    static float[] hud(float x, float y, float w, float h, float aspect) {
        float wide = 16f / 9f, sx = 1, sy = 1;
        if (aspect > wide) sx = wide / aspect; else if (aspect > 0) sy = aspect / wide;
        x += w * (1 - sx) / 2;
        y += h * (1 - sy) / 2;
        return new float[]{x, y, x + w * sx, y + h * sy};
    }
}
