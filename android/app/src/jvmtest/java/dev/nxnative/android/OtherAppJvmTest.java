package dev.nxnative.android;

public final class OtherAppJvmTest {
    private static int n;

    private static void eq(Object want, Object got, String what) {
        n++;
        if (want == null ? got != null : !want.equals(got)) throw new AssertionError(what + ": want " + want + ", got " + got);
    }

    public static void main(String[] a) {
        String own = "dev.nxnative.android";
        eq("dev.nxnative.android.play", OtherApp.owner("/storage/emulated/0/Android/data/dev.nxnative.android.play/files/packs/010061D00DB74000"), "a test app's pack");
        eq(true, OtherApp.foreign("/storage/emulated/0/Android/data/dev.nxnative.android.play/files/packs/010061D00DB74000", own), "the case of 2026-12-15");
        eq(false, OtherApp.foreign("/storage/emulated/0/Android/data/dev.nxnative.android/files/packs/010061D00DB74000", own), "this app's own pack");
        eq(false, OtherApp.foreign("/storage/emulated/0/Rooms/Switch/Ori/010061D00DB74000/pack", own), "a pack in a build folder (no app's folder)");
        eq(false, OtherApp.foreign("/storage/6A11-00EE/Android/data/dev.nxnative.android/files/packs/x", own), "this app's folder on an SD card");
        eq(true, OtherApp.foreign("/storage/6A11-00EE/Android/data/dev.bananative.app/files/packs/x", own), "the old test app's folder on an SD card");
        eq(null, OtherApp.owner(null), "no path");
        eq(null, OtherApp.owner("/storage/emulated/0/Android/data/"), "the data folder itself");
        eq(true, OtherApp.foreign("/sdcard/Android//data/" + own + "/../other/files", own), "normalized owner");
        eq(false, OtherApp.foreign("/sdcard/Android/media/other/files", own), "shared media");
        eq(true, OtherApp.foreign("/sdcard/android/DATA/other/files", own), "case-folded foreign owner");
        eq(false, OtherApp.foreign("/sdcard/ANDROID/data/DEV.NXNATIVE.ANDROID/files", own), "case-folded own path");
        System.out.println("ok " + n);
    }
}
