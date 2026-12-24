package android.media;

import android.util.Range;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/** One encoder with every number open for a test to set, nonsense included. See gdr.Phone. */
public class MediaCodecInfo {
    public String name = "c2.fake.avc.encoder";
    public boolean encoder = true;
    public boolean alias = false;
    public boolean hardware = true;
    public String[] types = {"video/avc"};
    public int[] colors = {0x7F000789, 0x7F420888};
    public int[][] levels = {{1, 0x8000}, {8, 0x8000}};
    public int minW = 160, maxW = 3840, minH = 128, maxH = 2176, stepW = 2, stepH = 2, minBits = 1, maxBits = 160_000_000;
    /** Blocks of 16 by 16 pixels. The ranges above say nothing about these limits, on real phones too. */
    public long blocksPerPicture = 36_864, blocksPerSecond = 1_958_400;
    public int[][] points = {{3840, 2160, 60}, {1920, 1080, 120}};
    public boolean vbr = true;
    /** What goes wrong: "caps", "video", "video null", "widths", "modes", "fits" and so on, see the calls of trouble(). */
    public String[] broken = {};

    boolean is(String fault) { return Arrays.asList(broken).contains(fault); }
    void trouble(String where) { if (is(where)) throw new IllegalStateException("broken " + where); }

    public String getName() { trouble("name"); return name; }
    public boolean isEncoder() { trouble("kind"); return encoder; }
    public boolean isAlias() { newerThan28(); return alias; }
    public boolean isHardwareAccelerated() { newerThan28(); return hardware; }
    public String[] getSupportedTypes() { return types; }

    static void newerThan28() {
        if (android.os.Build.VERSION.SDK_INT < 29) throw new NoSuchMethodError("Android 10");
    }

    /** As on Android, the type has to be spelled the way the encoder does. */
    public CodecCapabilities getCapabilitiesForType(String type) {
        trouble("caps");
        if (!Arrays.asList(types).contains(type)) throw new IllegalArgumentException("codec does not support type");
        return new CodecCapabilities(this);
    }

    public static final class CodecProfileLevel { public int profile, level; }

    public static final class CodecCapabilities {
        public int[] colorFormats;
        public CodecProfileLevel[] profileLevels;
        final MediaCodecInfo of;

        CodecCapabilities(MediaCodecInfo info) {
            of = info;
            colorFormats = info.colors;
            if (info.levels == null) return;
            profileLevels = new CodecProfileLevel[info.levels.length];
            for (int i = 0; i < info.levels.length; i += 1) {
                profileLevels[i] = new CodecProfileLevel();
                profileLevels[i].profile = info.levels[i][0];
                profileLevels[i].level = info.levels[i][1];
            }
        }
        public VideoCapabilities getVideoCapabilities() {
            of.trouble("video");
            return of.is("video null") ? null : new VideoCapabilities(of);
        }
        public EncoderCapabilities getEncoderCapabilities() {
            of.trouble("modes");
            return new EncoderCapabilities(of);
        }
    }

    public static final class EncoderCapabilities {
        final MediaCodecInfo of;
        EncoderCapabilities(MediaCodecInfo info) { of = info; }
        public boolean isBitrateModeSupported(int mode) { return mode == 1 && of.vbr; }
    }

    public static final class VideoCapabilities {
        final MediaCodecInfo of;
        VideoCapabilities(MediaCodecInfo info) { of = info; }

        public Range<Integer> getSupportedWidths() {
            of.trouble("widths");
            return of.is("widths null") ? null : new Range<>(of.minW, of.maxW);
        }
        public Range<Integer> getSupportedHeights() { return new Range<>(of.minH, of.maxH); }
        public int getWidthAlignment() { return of.stepW; }
        public int getHeightAlignment() { return of.stepH; }
        public Range<Integer> getBitrateRange() {
            of.trouble("bitrate");
            return new Range<>(of.minBits, of.maxBits);
        }
        public boolean areSizeAndRateSupported(int width, int height, double fps) {
            of.trouble("fits");
            long blocks = (long) ((width + 15) / 16) * ((height + 15) / 16);
            return width >= of.minW && width <= of.maxW && height >= of.minH && height <= of.maxH && width % of.stepW == 0
                && height % of.stepH == 0 && blocks <= of.blocksPerPicture && blocks * fps <= of.blocksPerSecond;
        }
        public List<PerformancePoint> getSupportedPerformancePoints() {
            newerThan28();
            of.trouble("points");
            if (of.points == null) return null;
            List<PerformancePoint> all = new ArrayList<>();
            for (int[] point : of.points) all.add(new PerformancePoint(point));
            return all;
        }

        public static final class PerformancePoint {
            final int[] point;
            PerformancePoint(int[] widthHeightFps) { point = widthHeightFps; }
            public String toString() { return "PerformancePoint(" + point[0] + "x" + point[1] + "@" + point[2] + ")"; }
        }
    }
}
