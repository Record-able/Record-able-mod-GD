package gdr;

import android.app.Activity;
import android.app.ActivityThread;
import android.app.Application;
import android.content.ContentResolver;
import android.content.Context;
import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import android.media.MediaScannerConnection;
import com.customRobTop.BaseRobTopActivity;
import java.io.File;
import java.lang.ref.WeakReference;
import java.lang.reflect.Array;
import java.lang.reflect.Field;
import java.util.Arrays;
import org.fmod.FMOD;

/** The hand of the C++ tests on the stand-ins. A field is named like "android.os.Build$VERSION.SDK_INT". */
public final class Phone {
    static final Activity activity = new Activity();

    /** A phone with Android 16, without encoders and without a way to a Context. Its shared storage is this folder. */
    public static void reset(String storage) {
        ActivityThread.app = null;
        FMOD.init(null);
        BaseRobTopActivity.me = null;
        Context.applicationReady = true;
        Context.storageGranted = false;
        android.os.Build.VERSION.SDK_INT = 36;
        android.os.Environment.root = new File(storage);
        MediaCodecList.installed = new MediaCodecInfo[0];
        MediaScannerConnection.reset();
        ContentResolver.reset(new File(storage));
    }

    /** Opens one more way to a Context, named as in contextFrom(). */
    public static void open(String way) {
        switch (way) {
            case "launcher activity" -> BaseRobTopActivity.me = new WeakReference<>(activity);
            case "FMOD" -> FMOD.init(activity);
            case "ActivityThread" -> ActivityThread.app = new Application();
            default -> throw new IllegalArgumentException(way);
        }
    }

    public static String kindOf(Object context) {
        return context == null ? "none" : context == Context.application ? "application" : context == activity ? "activity" : "other";
    }

    public static void set(String field, String value) throws Exception {
        Field found = find(field);
        found.set(null, parse(found.getType(), value));
    }

    public static String get(String field) throws Exception { return String.valueOf(find(field).get(null)); }

    /** What MediaStore was asked since the last time, one call in each line. */
    public static String takeCalls() {
        String calls = String.join("\n", ContentResolver.log);
        ContentResolver.log.clear();
        return calls;
    }

    /** Facts are fields of MediaCodecInfo, as in "name=c2.x.avc.encoder maxW=1920 levels=1:512,8:512". An _ is a space. */
    public static void addEncoder(String facts) throws Exception {
        MediaCodecInfo codec = new MediaCodecInfo();
        for (String fact : facts.split(" ")) {
            String[] parts = fact.split("=", 2);
            Field field = MediaCodecInfo.class.getField(parts[0]);
            field.set(codec, parse(field.getType(), parts[1].replace('_', ' ')));
        }
        MediaCodecInfo[] before = MediaCodecList.installed == null ? new MediaCodecInfo[0] : MediaCodecList.installed;
        MediaCodecInfo[] all = Arrays.copyOf(before, before.length + 1);
        all[all.length - 1] = codec;
        MediaCodecList.installed = all;
    }

    private static Field find(String field) throws Exception {
        int dot = field.lastIndexOf('.');
        return Class.forName(field.substring(0, dot)).getField(field.substring(dot + 1));
    }

    private static Object parse(Class<?> type, String text) {
        if (text.equals("null")) return null;
        if (type == int.class) return Integer.decode(text);
        if (type == long.class) return Long.decode(text);
        if (type == boolean.class) return Boolean.valueOf(text);
        if (type == File.class) return new File(text);
        if (!type.isArray()) return text;
        Class<?> part = type.getComponentType();
        String[] texts = text.split(part.isArray() ? "," : "[,:]");
        Object array = Array.newInstance(part, texts.length);
        for (int i = 0; i < texts.length; i += 1) Array.set(array, i, parse(part, texts[i]));
        return array;
    }
}
