package dev.nxnative.android;

/**
 * Each app's packs live in its own Android/data/&lt;package&gt; folder, which no other app may write. A build job sits beside the game files (&lt;title ID&gt;-work),
 * where every app that builds the game finds it: a job another app left there names a pack in that app's folder, and resuming it stops at the first write
 * (PermissionError, 2026-12-15: 0.2.2.1 resumed a 0.3.0 test app's paused job of Ori and the Blind Forest). Prepare starts its own job instead.
 */
final class OtherApp {
    private OtherApp() { }

    private static final java.util.regex.Pattern DATA = java.util.regex.Pattern.compile("/Android/data/([^/]+)", java.util.regex.Pattern.CASE_INSENSITIVE);

    /** The package whose Android/data folder holds this path, null when the path is in no app's folder */
    static String owner(String path) {
        if (path == null) return null;
        path = new java.io.File(path).toPath().normalize().toString().replace(java.io.File.separatorChar, '/');
        // Android shared storage resolves Android/data regardless of case.
        java.util.regex.Matcher m = DATA.matcher(path);
        return m.find() ? m.group(1) : null;
    }

    /** Whether this path is in another app's Android/data folder (a pack this app cannot write) */
    static boolean foreign(String path, String ownPackage) {
        String o = owner(path);
        return o != null && !o.equalsIgnoreCase(ownPackage);
    }
}
