package dev.nxnative.android;

import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * FgChoice on the JVM (dm/tools/tests/test_android_fgchoice.py): the choice of a game (its own, else the main screen's default), the engine read from lsfg_engine, else
 * an earlier test build's fg_mode, else LSFG; the writes of each pick (lsfg always, lsfg_engine with an engine, nothing else); the overlay's word. Prints "ok".
 */
public final class FgChoiceJvmTest {
    private static final class Mem implements OwnSetting.Store {
        final Map<String, Object> m = new HashMap<>();
        @Override public boolean has(String k) { return m.containsKey(k); }
        @Override public boolean bool(String k, boolean d) { Object v = m.get(k); return v instanceof Boolean ? (Boolean) v : d; }
        @Override public int num(String k, int d) { Object v = m.get(k); return v instanceof Integer ? (Integer) v : d; }
        @Override public float real(String k, float d) { Object v = m.get(k); return v instanceof Float ? (Float) v : d; }
        void apply(List<FgChoice.Op> ops) { for (FgChoice.Op o : ops) m.put(o.key, o.value); }
    }
    private static void check(boolean ok, String what) { if (!ok) throw new AssertionError(what); }

    public static void main(String[] args) {
        String g = "04007EF01F8AE000", o = "0100000000010000";
        int L = FgChoice.LSFG, N = FgChoice.NATIVE, OFF = FgChoice.OFF;

        // nothing set: Off, the engine LSFG; an old "on" (lsfg true, no engine) reads as LSFG
        Mem s = new Mem();
        check(FgChoice.choice(s, g) == OFF && FgChoice.choice(s, null) == OFF && FgChoice.engine(s, g) == L, "nothing set: Off, LSFG");
        s.m.put("lsfg", true);
        check(FgChoice.choice(s, g) == L && FgChoice.choice(s, null) == L, "an old on: LSFG");

        // a game's own pick: Native FG for it only; the default stays
        s.apply(FgChoice.pick(g, N));
        check(FgChoice.choice(s, g) == N && FgChoice.choice(s, o) == L && FgChoice.choice(s, null) == L, "the game's own Native FG");
        check(s.m.get("lsfg@" + g).equals(true) && s.m.get("lsfg_engine@" + g).equals(N) && !s.has("lsfg_engine"), "its keys");
        // Off for the game keeps its engine (picked again later)
        s.apply(FgChoice.pick(g, OFF));
        check(FgChoice.choice(s, g) == OFF && FgChoice.engine(s, g) == N && s.m.get("lsfg_engine@" + g).equals(N), "Off keeps the engine");
        // the default's pick reaches a game without its own
        s.apply(FgChoice.pick(null, N));
        check(FgChoice.choice(s, o) == N && FgChoice.choice(s, g) == OFF, "the default's Native FG for a game without its own");
        // the writes: lsfg always, lsfg_engine with an engine
        for (int pick : new int[] {OFF, N, L})
            for (String id : new String[] {g, null}) {
                List<FgChoice.Op> ops = FgChoice.pick(id, pick);
                check(ops.size() == (pick == OFF ? 1 : 2), "write count");
                check(ops.get(0).key.equals(OwnSetting.key("lsfg", id)) && ops.get(0).value.equals(pick != OFF), "lsfg");
                if (pick != OFF) check(ops.get(1).key.equals(OwnSetting.key(FgChoice.KEY, id)) && ops.get(1).value.equals(pick), "lsfg_engine");
            }

        // an earlier test build's main-screen choice (fg_mode) when no engine is stored; lsfg_engine wins over it
        Mem f = new Mem(); f.m.put("fg_mode", 1); f.m.put("lsfg", true);
        check(FgChoice.choice(f, g) == N && FgChoice.choice(f, null) == N, "fg_mode 1: Native FG");
        f.m.put("fg_mode", 2); check(FgChoice.engine(f, g) == L, "fg_mode 2: LSFG");
        f.m.put("fg_mode", 1); f.m.put("lsfg_engine", L); check(FgChoice.engine(f, g) == L, "lsfg_engine before fg_mode");
        f.m.put("lsfg_engine@" + g, N); check(FgChoice.engine(f, g) == N && FgChoice.engine(f, o) == L, "a game's own engine");
        // a value this build does not know (another build's engine) reads as LSFG
        Mem u = new Mem(); u.m.put("lsfg", true); u.m.put("lsfg_engine", 2);
        check(FgChoice.choice(u, g) == L, "an unknown engine: LSFG");

        // Saved Vela engine IDs choose FG2 regardless of the retired preset.
        Mem v = new Mem();
        check(!FgChoice.vela(v, null) && !FgChoice.vela(v, g), "no Vela selection");
        v.m.put("vela_fg", true);
        check(FgChoice.vela(v, g), "legacy Vela default");
        v.m.put("vela_fg@" + g, false);
        for (int id : new int[] {1, 2, 6}) {
            v.m.put("vela_fg_model", id);
            check(FgChoice.vela(v, null) && FgChoice.vela(v, o) && !FgChoice.vela(v, g), "Vela inheritance");
            v.m.put("vela_fg_model@" + g, id);
            check(FgChoice.vela(v, g) && FgChoice.choice(v, g) == OFF, "Vela selection keeps Off");
            v.m.put("vela_fg_model@" + g, 0);
            check(!FgChoice.vela(v, g), "local GPU selection");
        }
        v.m.put("vela_fg_model", 0);
        check(!FgChoice.vela(v, o), "GPU overrides old Vela default");
        v.m.put("vela_fg_model@" + g, 99);
        check(!FgChoice.vela(v, g), "unknown Vela selection");

        Mem rates = new Mem();
        String rate = FgChoice.TARGET_KEY, ownRate = OwnSetting.key(rate, g);
        rates.m.put("lsfg_target", 120);
        check(FgChoice.target(rates, g) == 0, "independent of LSFG");
        for (int fps : new int[]{0, 60, 90, 120}) {
            rates.m.put(rate, fps);
            check(FgChoice.target(rates, null) == fps && FgChoice.target(rates, g) == fps, "inherit FG2 target");
            rates.m.put(ownRate, 0);
            check(FgChoice.target(rates, g) == 0 && FgChoice.target(rates, o) == fps, "explicit unlimited");
            rates.m.put(ownRate, 90);
            check(FgChoice.target(rates, g) == 90 && FgChoice.target(rates, null) == fps, "local FG2 target");
            rates.m.remove(ownRate);
        }
        rates.m.put(rate, 144);
        check(FgChoice.target(rates, g) == 0, "unknown FG2 target");

        // The host uses -1 for the midpoint, not for inheritance.
        Mem latency = new Mem();
        String k = FgChoice.LATENCY_KEY, own = OwnSetting.key(k, g);
        check(FgChoice.latency(latency, null) == -1 && FgChoice.latency(latency, g) == -1, "balanced on first use");
        check(FgChoice.FAST == 0 && FgChoice.INSTANT == 1 && FgChoice.MAX_SMOOTH == 2, "host latency IDs");
        for (int global = -1; global <= 2; global++) {
            latency.m.put(k, global);
            check(FgChoice.latency(latency, g) == global, "game follows global");
            for (int local = -1; local <= 2; local++) {
                latency.m.put(own, local);
                check(FgChoice.latency(latency, g) == local, "explicit mode, including balanced");
                check(FgChoice.latency(latency, null) == global && FgChoice.latency(latency, o) == global, "isolated game");
            }
            latency.m.remove(own);
            check(FgChoice.latency(latency, g) == global, "resume following global");
        }
        latency.m.put(own, -1);
        latency.m.put(k, FgChoice.INSTANT);
        check(FgChoice.latency(latency, g) == -1, "explicit midpoint stays pinned");
        latency.m.put(own, FgChoice.FAST);
        for (int engine : new int[] {N, L, OFF}) {
            latency.apply(FgChoice.pick(g, engine));
            check(FgChoice.latency(latency, g) == FgChoice.FAST, "engine switch keeps latency");
        }
        for (int bad : new int[] {-2, 3, Integer.MAX_VALUE}) {
            latency.m.put(own, bad);
            check(FgChoice.latency(latency, g) == -1, "unknown latency uses midpoint");
        }

        // the overlay's word: the host's status, else the pick
        check(FgChoice.overlayWord("1 generating (Native FG)", L).equals("Native FG"), "status Native FG");
        check(FgChoice.overlayWord("2 on, Native FG is not available for this game: no fg_mv row", N).equals("LSFG"), "fallback reads LSFG");
        check(FgChoice.overlayWord("2 on, waiting for a steady frame rate", N).equals("Native FG") && FgChoice.overlayWord(null, L).equals("LSFG"), "the pick");
        // Native FG running (the restart note after an upscaler change): it generates, or on and not generating with Native FG the engine; never the fallback
        check(FgChoice.nativeLive("1 generating (Native FG)", L) && !FgChoice.nativeLive("1 generating", N), "generating");
        check(FgChoice.nativeLive("2 on, waiting for a steady frame rate", N) && !FgChoice.nativeLive("2 on, waiting for a steady frame rate", L), "on, not generating");
        check(!FgChoice.nativeLive("2 on, Native FG is not available for this game: no fg_mv row", N) && !FgChoice.nativeLive("0 off", N) && !FgChoice.nativeLive(null, N), "fallback, off");
        System.out.println("ok");
    }
}
