package android.database;

public interface Cursor {
    boolean moveToFirst();
    String getString(int column);
    int getInt(int column);
    void close();
}
