package android.os;

import java.io.File;

public class Environment {
    public static File root;
    public static File getExternalStoragePublicDirectory(String type) { return new File(root, type); }
}
