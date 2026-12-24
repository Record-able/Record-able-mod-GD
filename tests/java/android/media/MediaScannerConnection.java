package android.media;

import java.util.ArrayList;
import java.util.List;

public class MediaScannerConnection {
    public interface OnScanCompletedListener { void onScanCompleted(String path, android.net.Uri uri); }

    /** The answer of look() for a file that nobody asked to scan. */
    public static final int UNKNOWN = -1;
    /** Every file that was asked for, with its type. */
    public static final List<String> scanned = new ArrayList<>();
    /** How often scanFile() was called. */
    public static int requests = 0;
    /** How many looks still find a scanned file pending. */
    public static int slow = 0;
    public static boolean refuse = false;

    public static void reset() {
        scanned.clear();
        requests = 0;
        slow = 0;
        refuse = false;
    }

    /** 1: still pending, 0: every app can see it. */
    public static int look(String path) {
        if (!scanned.contains(path + " video/mp4")) return UNKNOWN;
        if (slow == 0) return 0;
        slow -= 1;
        return 1;
    }

    public static void scanFile(android.content.Context context, String[] paths, String[] types, OnScanCompletedListener listener) {
        if (context == null) throw new NullPointerException("context");
        if (refuse) throw new IllegalStateException("no scanner");
        requests += 1;
        for (int i = 0; i < paths.length; i += 1) scanned.add(paths[i] + " " + types[i]);
    }
}
