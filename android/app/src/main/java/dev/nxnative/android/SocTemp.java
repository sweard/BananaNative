package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.regex.Pattern;

/**
 * The chip's temperature for the overlay: the hottest of the kernel's CPU and GPU sensors (/sys/class/thermal/thermal_zone&lt;n&gt;: type names the sensor, temp is its
 * reading), as the phone's own limits go by the hottest part. Android offers an app no call for it: BatteryManager's temperature is the battery's, which stays near
 * the room's on a handheld that is plugged in while its CPU is at 70 °C. Whether an app may read the sensors is up to the phone's maker (SELinux); on a phone that refuses them
 * there is no reading, and the overlay shows the battery's, named as such.
 */
final class SocTemp {
    /** Sensor names: Qualcomm (cpuss-0, cpu-1-10, gpuss-7, cpu-0-0-usr, tsens_tz_sensor3), MediaTek (mtktscpu, soc_max), Exynos and Tensor (BIG, MID, LITTLE, G3D), and the generic cpu-thermal, soc_thermal */
    private static final Pattern SENSOR = Pattern.compile("(?i)(mtkts)?(cpu|gpu).*|soc[-_].*|tsens_tz_sensor\\d+|big|mid|little|g3d");
    // Zones such as cpu-hw-trip-0 expose a fixed trip threshold in temp. A live sensor can legitimately reach the same temperature.
    private static final Pattern HW_TRIP = Pattern.compile("(?i)[-_]hw[-_]trip(?:[-_]|$)");

    private final File root;
    private List<File> sensors;   // the temp files of the chip's sensors, found at the first read; one that is off now (a sleeping GPU) may give a reading later

    SocTemp(File root) { this.root = root; }

    /** Degrees Celsius, NaN when no sensor can be read. Reads files (about 30 on a Snapdragon 8 Gen 2): not on the UI thread */
    float read() {
        if (sensors == null) sensors = find();
        float hottest = Float.NaN;
        for (File f : sensors) {
            float t = celsius(text(f));
            if (!Float.isNaN(t) && !(t <= hottest)) hottest = t;
        }
        return hottest;
    }

    private List<File> find() {
        List<File> out = new ArrayList<>();
        File[] zones = root.listFiles((d, n) -> n.startsWith("thermal_zone"));
        if (zones == null) return out;
        for (File z : zones) {
            String type = text(new File(z, "type"));
            if (type != null && SENSOR.matcher(type).matches() && !HW_TRIP.matcher(type).find()) out.add(new File(z, "temp"));
        }
        return out;
    }

    /** A reading in degrees Celsius: the kernel's unit is a thousandth of a degree, a few drivers give whole degrees. NaN for none, and for a value no running chip has */
    static float celsius(String s) {
        if (s == null) return Float.NaN;
        long v;
        try { v = Long.parseLong(s); } catch (NumberFormatException e) { return Float.NaN; }
        float t = Math.abs(v) >= 1000 ? v / 1000f : v;
        return t > 1 && t < 150 ? t : Float.NaN;
    }

    private static String text(File f) {
        try { return new String(Files.readAllBytes(f.toPath()), StandardCharsets.US_ASCII).trim(); }
        catch (IOException | RuntimeException e) { return null; }
    }
}
