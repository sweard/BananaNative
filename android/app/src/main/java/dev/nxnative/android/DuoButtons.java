package dev.nxnative.android;

import java.util.List;

/** The button a panel holds in the game. */
final class DuoButtons {
    // NpadButton bit order in dm_input.h
    private static final List<String> NAMES = List.of("A", "B", "X", "Y", "LS", "RS", "L", "R",
            "ZL", "ZR", "Plus", "Minus", "DLeft", "DUp", "DRight", "DDown");

    static long mask(String key) {
        int bit = NAMES.indexOf(key);
        return bit < 0 ? 0 : 1L << bit;
    }

    private int frames;
    private boolean held;

    /** A press lasts its frames. A held one also waits for the finger to lift. */
    void press(int count, boolean hold) {
        frames = Math.max(1, Math.min(600, count));
        held = hold;
    }

    // Each returns true when the game's button has to go up now.
    boolean frame() { return frames > 0 && --frames == 0 && !held; }
    boolean lift() {
        boolean up = held && frames == 0;
        held = false;
        return up;
    }
    /** No more frames will come to end the press. */
    boolean cancel() {
        boolean down = held || frames > 0;
        held = false;
        frames = 0;
        return down;
    }
}
