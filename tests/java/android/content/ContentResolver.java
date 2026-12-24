package android.content;

import android.database.Cursor;
import android.media.MediaScannerConnection;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import java.io.File;
import java.io.FileNotFoundException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;

/** A tiny MediaStore: rows in memory, files in a folder. */
public class ContentResolver {
    /** The call that goes wrong: "insert", "open", "update", "delete", "query", or one of the special cases below. */
    public static String failAt = "";
    /** Every call, in order. */
    public static final List<String> log = new ArrayList<>();
    static File root;
    static final Map<String, Row> rows = new TreeMap<>();
    static int next;

    static class Row {
        File file;
        String name;
        boolean pending = true;
    }

    public static void reset(File storage) {
        root = storage;
        failAt = "";
        log.clear();
        rows.clear();
        next = 1;
    }

    static void trouble(String where) {
        if (failAt.equals(where)) throw new IllegalArgumentException("Primary directory " + where + " not allowed");
        if (failAt.equals(where + " security")) throw new SecurityException("no access in " + where);
    }

    public final Uri insert(Uri collection, ContentValues values) {
        log.add("insert " + collection + " " + values.map);
        trouble("insert");
        if (failAt.equals("insert null")) return null;
        File folder = new File(root, (String) values.map.get("relative_path"));
        folder.mkdirs();
        String name = (String) values.map.get("_display_name");
        String stem = name.replaceAll("\\.mp4$", "");
        for (int i = 1; new File(folder, name).exists(); i += 1) name = stem + " (" + i + ").mp4";
        Row row = new Row();
        row.name = name;
        row.file = new File(folder, ".pending-1800000000-" + name);
        String uri = collection + "/" + next;
        next += 1;
        rows.put(uri, row);
        return new Uri(uri);
    }

    public final ParcelFileDescriptor openFileDescriptor(Uri uri, String mode) throws FileNotFoundException {
        log.add("open " + uri + " " + mode);
        trouble("open");
        if (failAt.equals("open missing")) throw new FileNotFoundException("No item at " + uri);
        if (failAt.equals("open null")) return null;
        return new ParcelFileDescriptor(rows.get(uri.toString()).file);
    }

    public final int update(Uri uri, ContentValues values, String where, String[] args) {
        log.add("update " + uri + " " + values.map);
        trouble("update");
        if (failAt.equals("update nothing")) return 0;
        Row row = rows.get(uri.toString());
        File done = new File(row.file.getParentFile(), row.name);
        if (!row.file.renameTo(done)) return 0;
        row.file = done;
        row.pending = false;
        return 1;
    }

    public final int delete(Uri uri, String where, String[] args) {
        log.add("delete " + uri);
        trouble("delete");
        Row row = rows.remove(uri.toString());
        if (row != null) row.file.delete();
        return row == null ? 0 : 1;
    }

    public final Cursor query(Uri uri, String[] columns, String where, String[] args, String order) {
        log.add("query " + uri + " " + Arrays.toString(columns) + " " + where + " " + Arrays.toString(args));
        trouble("query");
        if (failAt.equals("query null")) return null;
        if (where != null) return new OneRow(MediaScannerConnection.look(args[0]), null);
        Row row = rows.get(uri.toString());
        if (row == null || failAt.equals("no row")) return new OneRow(MediaScannerConnection.UNKNOWN, null);
        return new OneRow(0, row.name);
    }

    /** What MediaStore answers about one video. */
    static class OneRow implements Cursor {
        final int pending;
        final String name;

        OneRow(int pending, String name) {
            this.pending = pending;
            this.name = name;
        }

        public boolean moveToFirst() {
            trouble("cursor");
            return pending != MediaScannerConnection.UNKNOWN;
        }
        public String getString(int column) { return name; }
        public int getInt(int column) { return pending; }
        public void close() { log.add("close cursor"); }
    }
}
