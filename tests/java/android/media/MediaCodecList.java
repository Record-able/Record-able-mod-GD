package android.media;

public final class MediaCodecList {
    public static MediaCodecInfo[] installed = new MediaCodecInfo[0];
    public MediaCodecList(int kind) { if (kind != 0) throw new IllegalArgumentException("not REGULAR_CODECS"); }
    public MediaCodecInfo[] getCodecInfos() { return installed; }
}
