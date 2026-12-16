package dev.nxnative.android;

import android.content.Context;
import android.content.res.AssetManager;
import android.os.Build;
import java.io.File;
import java.io.FileOutputStream;
import java.io.FileWriter;
import java.io.IOException;
import java.io.InputStream;
import java.util.Arrays;
import java.util.List;

final class VelaNpu {
    private VelaNpu() {}
    // This stage contains QNN context binaries for HTP v81 on SM8850.
    static boolean supported() { return BuildConfig.NX_VELA && "SM8850".equalsIgnoreCase(Build.SOC_MODEL); }
    static boolean fgGame(String id) {
        if (!supported() || !BuildConfig.NX_LSFG) return false;
        Profile profile = Profile.of(id);
        return profile != null && profile.offersVelaFg();
    }
    static boolean offersFg(String id) {
        return id == null ? supported() && BuildConfig.NX_LSFG : fgGame(id);
    }

    // Engine IDs are the original vela_fg_model preference values. Model IDs also travel to the host.
    static final int LSFG = 0, MLFI = 1, RIFE = 2;
    static final int FG2 = 1, QUALITY = 2, FUSED = 3, ULTRA_FAST = 4, FAST = 5;
    private static boolean staged(int model) { return (BuildConfig.NX_FG_MODELS & (1 << model)) != 0; }

    static int[] models(int engine) {
        if (engine == MLFI) return staged(FUSED) ? new int[]{FG2, FUSED} : new int[]{FG2};
        return java.util.stream.IntStream.of(ULTRA_FAST, FAST, QUALITY).filter(VelaNpu::staged).toArray();
    }
    static String modelName(int model) {
        switch (model) {
            case FG2: return staged(FG2) ? "FG2 Fast · 192×112" : "MLFI";
            case FUSED: return "Fused · 320×180";
            case ULTRA_FAST: return "Ultra Fast · 224×128";
            case FAST: return "Fast · 256×160";
            case QUALITY: return "Quality · 288×160";
            default: return "LSFG";
        }
    }
    static String engineName(int engine) { return engine == MLFI ? "MLFI" : engine == RIFE ? "RIFE" : "LSFG"; }
    static String selectedLabel(int model) {
        if (model == LSFG) return "LSFG";
        if (model == FG2 && !staged(FG2)) return "MLFI";
        return engineName(model == FG2 || model == FUSED ? MLFI : RIFE) + " " + modelName(model);
    }
    static String fgLabel(String id, int model) {
        boolean trial = id != null && !Profile.of(id).velaFg.equals("1");
        return Tx.s(trial ? R.string.vela_fg_experimental : R.string.vela_fg, selectedLabel(model));
    }
    static boolean fg(Context c, String id) { return engine(c, id) != LSFG; }
    static int engine(Context c, String id) {
        if (!offersFg(id)) return LSFG;
        android.content.SharedPreferences p = Prefs.of(c);
        int global = p.getInt("vela_fg_model", p.getBoolean("vela_fg", false) ? MLFI : LSFG);
        String old = OwnSetting.key("vela_fg", id);
        int inherited = id != null && p.contains(old) ? (p.getBoolean(old, false) ? MLFI : LSFG) : global;
        int choice = p.getInt(OwnSetting.key("vela_fg_model", id), inherited);
        return choice == MLFI || (choice == RIFE && staged(QUALITY)) ? choice : LSFG;
    }
    static String presetKey(int engine) { return engine == MLFI ? "vela_mlfi_preset" : "vela_rife_preset"; }
    static int preset(Context c, String id, int engine) {
        int fallback = engine == MLFI ? FG2 : QUALITY;
        int selected = OwnSetting.num(Prefs.store(Prefs.of(c)), presetKey(engine), id, fallback);
        for (int model : models(engine)) if (model == selected) return model;
        return fallback;
    }
    static int fgModel(Context c, String id) {
        int backend = engine(c, id);
        return backend == LSFG ? LSFG : preset(c, id, backend);
    }
    // Stable dispatch IDs match vela/dispatch.h. Each game inherits the global plan.
    static final String DISPATCH_KEY = "vela_dispatch";
    static final int AUTO = -1, BASELINE = 0, PLAN_A = 1, PLAN_B = 2, PLAN_C = 3;
    static int dispatch(Context c, String id) {
        int plan = OwnSetting.num(Prefs.store(Prefs.of(c)), DISPATCH_KEY, id, AUTO);
        return plan >= AUTO && plan <= PLAN_C ? plan : BASELINE;
    }
    static String[] dlssModes() {
        String[] modes = Tx.arr(R.array.arr_dlss_modes);
        if (!supported()) return modes;
        String[] extended = Arrays.copyOf(modes, modes.length + 1);
        extended[modes.length] = Tx.s(R.string.vela_sr);
        return extended;
    }
    static void push(Context c, String id) {
        File dir = c.getExternalFilesDir(null);
        if (dir == null) return;
        try (FileWriter w = new FileWriter(new File(dir, "ctl.txt"), true)) {
            w.write("env DM_VELA_DISPATCH=" + dispatch(c, id) + "\n");
            w.write("env DM_VELA_FG=" + fgModel(c, id) + "\n");
        } catch (IOException e) { Native.note("[RED] Vela live setting: " + e); }
    }
    private static void unpack(AssetManager assets, String key, File dest) throws IOException {
        String[] children = assets.list(key);
        if (children != null && children.length > 0) {
            if (!dest.isDirectory() && !dest.mkdirs()) throw new IOException("Cannot create " + dest);
            for (String child : children) unpack(assets, key + "/" + child, new File(dest, child));
        } else {
            try (InputStream in = assets.open(key); FileOutputStream out = new FileOutputStream(dest)) {
                byte[] block = new byte[65536];
                for (int n; (n = in.read(block)) != -1;) out.write(block, 0, n);
            }
        }
    }
    static synchronized void env(Context c, List<String> env, String id) {
        if (!supported() || !(Prefs.dlssGame(id) || fgGame(id))) return;
        try {
            long version = c.getPackageManager().getPackageInfo(c.getPackageName(), 0).lastUpdateTime;
            File root = new File(c.getCacheDir(), "vela-" + version);
            if (!root.isDirectory()) {
                File tmp = new File(c.getCacheDir(), root.getName() + "-" + android.os.Process.myPid());
                unpack(c.getAssets(), "vela", tmp);
                if (!tmp.renameTo(root) && !root.isDirectory()) throw new IOException("Cannot publish model stage");
            }
            env.add("DM_VELA_ROOT=" + root.getPath());
            env.add("DM_VELA_DISPATCH=" + dispatch(c, id));
            env.add("DM_VELA_FG=" + fgModel(c, id));
        } catch (Exception e) { Native.note("[RED] Vela models: " + e); }
    }
}
