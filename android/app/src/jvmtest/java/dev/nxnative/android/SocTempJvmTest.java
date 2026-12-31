package dev.nxnative.android;

import java.io.File;

/**
 * SocTemp on the JVM, driven by dm/tools/tests/test_android_soctemp.py. Commands, one per run:
 * <pre>
 * read &lt;thermal folder&gt;   → "read &lt;degrees Celsius with one decimal, or NaN&gt;"
 * celsius &lt;reading&gt;       → "celsius &lt;the same&gt;"
 * </pre>
 */
public final class SocTempJvmTest {
    private static String text(float t) { return Float.isNaN(t) ? "NaN" : String.format(java.util.Locale.ROOT, "%.1f", t); }

    public static void main(String[] a) {
        switch (a[0]) {
            case "read": System.out.println("read " + text(new SocTemp(new File(a[1])).read())); break;
            case "celsius": System.out.println("celsius " + text(SocTemp.celsius(a[1]))); break;
            default: throw new IllegalArgumentException(a[0]);
        }
    }
}
