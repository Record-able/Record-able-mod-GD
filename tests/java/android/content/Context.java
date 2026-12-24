package android.content;

public class Context {
    public static boolean storageGranted = false;
    /** False while the application object is still being made. */
    public static boolean applicationReady = true;
    public static final Context application = new android.app.Application();
    static final ContentResolver resolver = new ContentResolver();

    public Context getApplicationContext() { return applicationReady ? application : null; }
    public ContentResolver getContentResolver() { return resolver; }
    public int checkSelfPermission(String permission) {
        return permission.equals("android.permission.WRITE_EXTERNAL_STORAGE") && storageGranted ? 0 : -1;
    }
}
