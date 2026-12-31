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

    static String fgLabel(String id) {
        boolean trial = id != null && !Profile.of(id).velaFg.equals("1");
        return Tx.s(trial ? R.string.vela_fg_experimental : R.string.vela_fg, Tx.s(R.string.vela_fg2));
    }
    static boolean fg(Context c, String id) {
        return offersFg(id) && FgChoice.vela(Prefs.store(Prefs.of(c)), id);
    }
    private static int fgModel(Context c, String id) { return fg(c, id) ? 1 : 0; }
    private static String targetEnv(Context c, String id) {
        return "DM_VELA_FG_TARGET=" + FgChoice.target(Prefs.store(Prefs.of(c)), id);
    }
    private static String latencyEnv(Context c, String id) {
        return "DM_VELA_LATENCY=" + FgChoice.latency(Prefs.store(Prefs.of(c)), id);
    }

    // Stable dispatch IDs match vela/dispatch.h. Each game inherits the global plan.
    static final String DISPATCH_KEY = "vela_dispatch";
    static final int AUTO = -1, BASELINE = 0, PLAN_A = 1, PLAN_B = 2, PLAN_C = 3, ADAPTIVE = 4;
    static int dispatch(Context c, String id) {
        int plan = OwnSetting.num(Prefs.store(Prefs.of(c)), DISPATCH_KEY, id, AUTO);
        return plan >= AUTO && plan <= ADAPTIVE ? plan : BASELINE;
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
            w.write("env " + targetEnv(c, id) + "\n");
            if (fg(c, id)) w.write("env " + latencyEnv(c, id) + "\n");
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
            env.add(targetEnv(c, id));
            if (fg(c, id)) env.add(latencyEnv(c, id));
            env.add("DM_VELA_FG=" + fgModel(c, id));
        } catch (Exception e) { Native.note("[RED] Vela models: " + e); }
    }
}
