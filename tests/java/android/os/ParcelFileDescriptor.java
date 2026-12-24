package android.os;

import java.io.File;
import java.io.FileDescriptor;
import java.io.FileNotFoundException;
import java.io.RandomAccessFile;
import java.lang.reflect.Field;
import java.util.ArrayList;
import java.util.List;

/** Hands out a real file descriptor, so that the native copy loop writes a real file. */
public class ParcelFileDescriptor {
    /** Never collected, so that Java does not close what belongs to C++ now. */
    static final List<Object> kept = new ArrayList<>();
    private final RandomAccessFile file;

    public ParcelFileDescriptor(File path) throws FileNotFoundException { file = new RandomAccessFile(path, "rw"); }

    public int detachFd() {
        try {
            Field number = FileDescriptor.class.getDeclaredField("fd");
            number.setAccessible(true);
            kept.add(file);
            return number.getInt(file.getFD());
        } catch (Exception e) {
            throw new IllegalStateException(e);
        }
    }
}
