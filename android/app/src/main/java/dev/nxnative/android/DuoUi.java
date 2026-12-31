package dev.nxnative.android;

import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.widget.Toast;
import java.io.*;

final class DuoUi {
    static final int PICK = 3071;

    static File file(Context c, String id) {
        return new File(c.getFilesDir(), "companions/" + id + ".zip");
    }

    static boolean enabled(Context c, String id) {
        return id != null && id.matches("[0-9A-F]{16}") && file(c, id).isFile() &&
                !new File(file(c, id) + ".off").exists();
    }

    /** The game files do not say which build they are: the message is the reason, shown as it is */
    private static final class NoBuild extends IOException {
        NoBuild(String why) { super(why); }
    }

    /**
     * Whether the companion supports the game's build: its setup's, else the one its files hold. A companion can so be added before the game is set up, and to a
     * Switch 2 Edition whose switch was just turned on
     */
    private static boolean compatible(Game g, DuoPackage p) throws IOException {
        File pack = g.packDir == null ? null : new File(g.packDir);
        String main;
        if (pack != null && new File(pack, "pack.tsv").isFile()) main = BuildCheck.builds(Pack.read(pack)).get("main");
        else {
            DumpLayout.Found f = DumpLayout.find(new File(g.gameDir), true, g.titleId);
            main = f.buildIds.get("main");
            if (main == null && f.error != null) throw new NoBuild(f.error);
            main = DuoPackage.hostBuild(main);
        }
        return p.data(main) != null;
    }

    static Ui.Setting row(MainActivity a, Game g, Runnable again) {
        return new Ui.Setting(a, "🖥", Tx.s(R.string.duo_title), v -> show(a, g, again))
                .value(Tx.s(enabled(a, g.titleId) ? R.string.game_on : R.string.game_off)).chevron(a);
    }

    private static void show(MainActivity a, Game g, Runnable again) {
        File f = file(a, g.titleId);
        if (!f.isFile()) { dialog(a, g, again, null, false); return; }
        new Thread(() -> {
            String version = "";
            boolean supported = false;
            try (InputStream in = new FileInputStream(f)) {
                DuoPackage p = new DuoPackage(in, g.titleId);
                version = p.version;
                supported = compatible(g, p);
            } catch (IOException | RuntimeException ignored) { }
            String installed = version;
            boolean usable = supported;
            a.runOnUiThread(() -> {
                if (!a.isFinishing() && !a.isDestroyed()) dialog(a, g, again, installed, usable);
            });
        }, "Duo check").start();
    }

    private static void dialog(MainActivity a, Game g, Runnable again, String version, boolean compatible) {
        File f = file(a, g.titleId), off = new File(f + ".off");
        AlertDialog.Builder b = new AlertDialog.Builder(a).setTitle(R.string.duo_title);
        String message = Tx.s(R.string.duo_note, g.name);
        if (version != null) {
            message = Tx.s(R.string.duo_installed) + " · " + version + "\n\n" + message;
            if (!compatible) message += "\n" + Tx.s(R.string.duo_build);
            if (compatible || !off.exists()) b.setNeutralButton(off.exists() ? R.string.game_on : R.string.game_off, (d, i) -> {
                try {
                    if (!(off.exists() ? off.delete() : off.createNewFile())) throw new IOException();
                } catch (IOException e) { toast(a, R.string.duo_error); }
                again.run();
            });
            b.setNegativeButton(R.string.common_remove, (d, i) -> {
                if (f.delete()) off.delete(); else toast(a, R.string.duo_error);
                again.run();
            });
        }
        b.setMessage(message).setPositiveButton(R.string.duo_install, (d, i) -> {
            a.startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT)
                    .addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), PICK);
        }).show();
    }

    private static void toast(Context c, int id) { Toast.makeText(c, id, Toast.LENGTH_LONG).show(); }

    /** The picked file for a card. It goes to the edition that Play starts, which is the one the settings page showed. */
    static void result(MainActivity a, Game card, Runnable again, Uri uri) {
        if (uri == null || card == null) return;
        new Thread(() -> {
            Game g = Edition.forSettings(a, card);
            try (InputStream in = a.getContentResolver().openInputStream(uri)) {
                if (in == null) throw new IOException();
                DuoPackage p = new DuoPackage(in, g.titleId);
                if (!compatible(g, p)) { done(a, again, R.string.duo_build); return; }
                if (p.module() == null) { install(a, g, again, p); return; }
                // Confirm the exact bytes that will be installed. Never reopen the provider URI.
                a.runOnUiThread(() -> {
                    if (a.isFinishing() || a.isDestroyed()) return;
                    new AlertDialog.Builder(a).setTitle(R.string.duo_title)
                            .setMessage(Tx.s(R.string.duo_native, g.name, p.version))
                            .setNegativeButton(R.string.common_cancel, null)
                            .setPositiveButton(R.string.duo_install, (d, i) ->
                                    installAsync(a, g, again, p)).show();
                });
            } catch (NoBuild e) {
                a.runOnUiThread(() -> { if (!a.isFinishing() && !a.isDestroyed()) a.error(e.getMessage()); });
            } catch (IOException | RuntimeException e) { done(a, again, R.string.duo_error); }
        }, "Duo import").start();
    }

    private static void installAsync(MainActivity a, Game g, Runnable again, DuoPackage p) {
        new Thread(() -> install(a, g, again, p), "Duo install").start();
    }

    private static void install(MainActivity a, Game g, Runnable again, DuoPackage p) {
        try {
            p.install(file(a, g.titleId));
            done(a, again, R.string.duo_installed);
        } catch (IOException | RuntimeException e) { done(a, again, R.string.duo_error); }
    }

    private static void done(MainActivity a, Runnable again, int result) {
        a.runOnUiThread(() -> {
            if (a.isFinishing() || a.isDestroyed()) return;
            toast(a, result);
            again.run();
        });
    }
}
