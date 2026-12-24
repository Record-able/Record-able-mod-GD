package android.provider;

import android.net.Uri;

public final class MediaStore {
    public static final class Video {
        public static final class Media {
            public static Uri getContentUri(String volume) { return new Uri("content://media/" + volume + "/video/media"); }
        }
    }
}
