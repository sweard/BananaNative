package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.util.Map;

/**
 * The one-time copy of a game's save from its old default folder on shared storage (&lt;Switch2 root&gt;/saves/&lt;id&gt; for the play app, saves-test/&lt;id&gt; for
 * the test app, the root being the folder that holds the game folder or the .nup: Prefs.oldSaveDefault) into the app's own storage (AppStorage.save:
 * Android/data/&lt;package&gt;/files/saves/&lt;id&gt;), with its device save &lt;save&gt;_device. No Android classes: the JVM test (LauncherJvmTest, run by
 * dm/tools/tests/test_android_saves.py) runs it on the Mac.
 * <ul>
 * <li>The old folder is only read: never written, moved or deleted (a lock file &lt;old&gt;.lock beside it, as every game start and backup of it took before, is all
 *     that is made there). An old save with an unfinished commit or restore (the host's or SaveStore's journal) is not copied: the start uses the old folder, whose
 *     recovery finishes it, and the next start copies.</li>
 * <li>Never over a save: an app save whose main folder holds a file is left as it is (APP_HAS_SAVE), and so is one with a journal of its own.</li>
 * <li>Under both saves' locks (SaveStore.Lock), so no backup, restore or game of either runs beside the copy.</li>
 * <li>The copy goes into a staging folder beside the app save (&lt;saves&gt;/.&lt;id&gt;.migrate/main, device), is checked file by file (path, size, SHA-256) against
 *     the old save, the old save is scanned again (a save that changed during the copy fails), and only then is it renamed into place: the device save first, the
 *     main save last. A manifest in staging marks publication until verification succeeds. After an interruption,
 *     reuse a verified device tree or recheck both saves against the manifest. When the old folder is gone by then, the manifest alone certifies the copy; when the
 *     old save has changed since, the copy, which no game has played, is taken back and made again. An app save that is not the manifest's is never touched: both
 *     stay intact and the caller uses the old save.</li>
 * </ul>
 */
final class SaveMigrate {
    enum State {
        /** the old save was copied in and checked: play the app save */
        COPIED,
        /** the app save has a save already (or a journal): nothing copied, play it */
        APP_HAS_SAVE,
        /** the old folder has no save: nothing copied, play the app save (empty: a new save) */
        NO_OLD_SAVE,
        /** nothing usable was copied: play the old folder for this start (message says why) */
        FAILED
    }

    static final class Result {
        final State state;
        final String message;
        final SaveStore.Manifest copied;   // COPIED: what was copied (main/…, device/…)

        Result(State s, String m, SaveStore.Manifest c) { state = s; message = m; copied = c; }

        @Override public String toString() { return state + (message != null ? ": " + message : ""); }
    }

    static final String STAGING = ".migrate";

    private SaveMigrate() {}

    /** Whether a save folder (main or its device save) holds any file */
    static boolean hasSave(File save) { return SaveStore.hasFiles(save) || SaveStore.hasFiles(SaveStore.device(save)); }

    /** Folders and launch must agree even between the two renames of a save swap. */
    static boolean needed(File old, File app) {
        return !SaveStore.same(old, app) && !useApp(app) && (hasSave(old) || recoveryPending(old));
    }

    private static boolean useApp(File app) {
        // Check the receipt after observing files. Publication writes it before
        // renaming the main tree and removes it only after verification.
        return recoveryPending(app) || (SaveStore.hasFiles(app) && !receipt(app).exists());
    }

    /** The staging folder beside the app save: &lt;parent&gt;/.&lt;id&gt;.migrate */
    static File staging(File app) { return new File(app.getAbsoluteFile().getParentFile(), "." + app.getName() + STAGING); }

    /** SaveStore covers the restore set and both host markers. Also recognize legacy swaps. */
    static boolean recoveryPending(File save) {
        return SaveStore.pending(save) || new File(save.getPath() + ".old").exists()
                || new File(SaveStore.device(save).getPath() + ".old").exists();
    }

    // A receipt survives publication until both directories have been verified.
    // Never recursively remove a published save, even on a failed verification.
    static File receipt(File app) { return new File(staging(app), "publishing"); }

    // hasFiles is a fast probe. A listing failure also returns false, so
    // remove only directories, and fail closed on files and unreadable paths.
    private static void removeEmptyDirs(File dir) throws IOException {
        if (!java.nio.file.Files.isDirectory(dir.toPath(), java.nio.file.LinkOption.NOFOLLOW_LINKS))
            throw new IOException("unexpected save entry " + dir);
        File[] entries = dir.listFiles();
        if (entries == null) throw new IOException("cannot list " + dir);
        for (File child : entries) removeEmptyDirs(child);
        if (!dir.delete()) throw new IOException("cannot remove empty folder " + dir);
    }

    /** No old save to read. Caller holds the app save's lock when a receipt exists */
    private static Result missingSource(File old, File app) throws IOException {
        if (!receipt(app).exists()) return new Result(State.NO_OLD_SAVE, null, null);
        if (!SaveStore.hasFiles(app)) return new Result(State.FAILED, "missing source for pending migration of " + app, null);
        return verify(old, app, SaveStore.readManifest(receipt(app)));   // published whole: its hashes say so without the old folder
    }

    /**
     * Takes back a copy published for an old save that has changed since. Only one that is still the receipt's, so never a save a game has written: with a receipt
     * there the old save is the one played. Both parts are checked before either moves. The main save goes first: without it the app has no save, whenever this stops,
     * and the next start takes the device save back too. The receipt stays until the new copy clears the staging folder
     */
    private static void withdraw(File app, SaveStore.Manifest pending) throws IOException {
        Map<String, File> published = new java.util.LinkedHashMap<>();
        published.put(SaveStore.MAIN, app);
        published.put(SaveStore.DEVICE, SaveStore.device(app));
        published.values().removeIf(f -> !SaveStore.hasFiles(f));
        for (Map.Entry<String, File> e : published.entrySet())
            if (!pending.entries.containsKey(e.getKey()) || pending.sub(e.getKey()).diff(SaveStore.scan(e.getValue())) != null)
                throw new IOException("original save changed during migration of " + app);
        for (Map.Entry<String, File> e : published.entrySet()) {
            File to = new File(staging(app), "withdrawn-" + e.getKey());
            if (to.exists()) SaveStore.deleteTree(to);
            if (!e.getValue().renameTo(to)) throw new IOException("cannot take back " + e.getValue());
            SaveStore.dirSync(e.getValue());
        }
    }

    private static Result verify(File old, File app, SaveStore.Manifest want) throws IOException {
        if (!old.getAbsolutePath().equals(want.source) || want.files == 0)
            throw new IOException("invalid migration receipt for " + app);
        Map<String, File> now = SaveStore.parts(app);
        if (!want.entries.containsKey(SaveStore.MAIN) && !SaveStore.hasFiles(app)) now.remove(SaveStore.MAIN);
        if (!want.entries.containsKey(SaveStore.DEVICE) && !SaveStore.hasFiles(SaveStore.device(app))) now.remove(SaveStore.DEVICE);
        String diff = want.diff(SaveStore.scanParts(now));
        if (diff != null) throw new IOException("migration verification failed for " + app + " (" + diff + ")");
        if (!receipt(app).delete()) throw new IOException("cannot commit migration of " + app);
        SaveStore.dirSync(receipt(app));
        return new Result(State.COPIED, null, want);
    }

    /** Copies the old save into the app save when the app save is empty (see the class comment); never throws */
    static Result migrate(File old, File app) {
        if (SaveStore.same(old, app)) return new Result(State.APP_HAS_SAVE, null, null);
        if (useApp(app)) return new Result(State.APP_HAS_SAVE, null, null);
        File stage = staging(app);
        if (!hasSave(old) && !recoveryPending(old)) {
            if (!receipt(app).exists()) return new Result(State.NO_OLD_SAVE, null, null);
            try (SaveStore.Lock la = SaveStore.lock(app)) {   // (no lock beside the old save: its folder may be gone)
                Result r = missingSource(old, app);
                if (!receipt(app).exists() && stage.exists()) SaveStore.deleteTree(stage);
                return r;
            } catch (IOException | RuntimeException e) {
                return new Result(State.FAILED, e.getMessage(), null);
            }
        }
        try (SaveStore.Lock la = SaveStore.lock(app); SaveStore.Lock lo = SaveStore.lock(old)) {
            try {
                // again under the locks: a restore or a game may have written either before they were taken
                if (useApp(app)) return new Result(State.APP_HAS_SAVE, null, null);
                if (recoveryPending(old)) return new Result(State.FAILED, "the save in " + old + " has an unfinished commit or restore: it is finished at this start, and copied at the next", null);
                if (!hasSave(old)) return missingSource(old, app);
                Map<String, File> parts = SaveStore.parts(old);
                if (!old.isDirectory()) parts.remove(SaveStore.MAIN);
                SaveStore.Manifest want = SaveStore.scanParts(parts);
                if (receipt(app).exists()) {
                    SaveStore.Manifest pending = SaveStore.readManifest(receipt(app));
                    if (pending.diff(want) != null) withdraw(app, pending);
                    else if (app.isDirectory()) return verify(old, app, pending);
                }
                want.source = old.getAbsolutePath();
                File appDevice = SaveStore.device(app);
                boolean reuseDevice = SaveStore.hasFiles(appDevice);
                if (reuseDevice) {
                    String d = parts.containsKey(SaveStore.DEVICE) ? want.sub(SaveStore.DEVICE).diff(SaveStore.scan(appDevice)) : "the old save has none";
                    if (d != null) return new Result(State.FAILED, appDevice + " holds a device save but " + app + " has no save, and it is not a copy of " + SaveStore.device(old) + " (" + d + ")", null);
                }
                if (stage.exists()) SaveStore.deleteTree(stage);   // a copy that stopped before its renames: only the launcher writes here
                if (stage.exists() || !stage.mkdirs()) throw new IOException("cannot create " + stage);
                for (Map.Entry<String, File> e : parts.entrySet()) SaveStore.copyTree(e.getValue(), new File(stage, e.getKey()));
                String d = want.diff(SaveStore.scan(stage));
                if (d != null) throw new IOException("the copy does not match the save (" + d + ")");
                String changed = want.diff(SaveStore.scanParts(parts));
                if (changed != null) throw new IOException("the save changed while it was copied (" + changed + ")");
                // device first, main last, then verify both before clearing the receipt
                File sd = new File(stage, SaveStore.DEVICE), sm = new File(stage, SaveStore.MAIN);
                // Reuse a verified device tree left by an interrupted attempt.
                if (sd.isDirectory() && !reuseDevice) {
                    if (appDevice.exists()) removeEmptyDirs(appDevice);
                    if (!sd.renameTo(appDevice)) throw new IOException("cannot publish " + appDevice);
                }
                if (app.exists()) removeEmptyDirs(app);
                SaveStore.writeManifest(want, receipt(app));
                SaveStore.dirSync(receipt(app));
                if (sm.isDirectory()) { if (!sm.renameTo(app)) throw new IOException("cannot move " + sm + " to " + app); }
                else if (!app.mkdirs()) throw new IOException("cannot create " + app);
                SaveStore.dirSync(app);
                return verify(old, app, want);
            } finally {
                // Cleanup belongs to the lock holder. A competing attempt that
                // failed to obtain the lock must never remove our working tree.
                if (!receipt(app).exists() && stage.exists()) SaveStore.deleteTree(stage);
            }
        } catch (IOException | RuntimeException e) {
            return new Result(State.FAILED, e.getMessage(), null);
        }
    }
}
