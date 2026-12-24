package android.content;

import java.util.TreeMap;

public class ContentValues {
    public final TreeMap<String, Object> map = new TreeMap<>();
    public void put(String key, String value) { map.put(key, value); }
    public void put(String key, Integer value) { map.put(key, value); }
}
