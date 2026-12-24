#include "android/encoders.hpp"

#include <jni.h>
#include <strings.h>

#include <algorithm>
#include <cstddef>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "android/java.hpp"
#include "core/log.hpp"

namespace gdr {

namespace {

using java::Calls;

constexpr const char* kType = "video/avc";
constexpr jint kRegularCodecs = 0;           // MediaCodecList.REGULAR_CODECS
constexpr jint kSurfaceInput = 0x7F000789;   // CodecCapabilities.COLOR_FormatSurface
constexpr jint kVariableBitrate = 1;         // EncoderCapabilities.BITRATE_MODE_VBR
constexpr jint kHighProfile = 8;             // CodecProfileLevel.AVCProfileHigh
constexpr int kHasNewQuestions = 29;         // Android 10: aliases, hardware, performance points

constexpr int kUnknownAlign = 16;            // every encoder takes multiples of this
constexpr int kMostAlign = 64;
constexpr Size kEveryoneCan{640, 360};       // an encoder that says it cannot is not believed
constexpr jint kEveryonesBitrate = 2'000'000;
constexpr Size kSample{1920, 1080};          // asked once for every encoder, for the log and to see whether it answers at all
constexpr int kSampleFps = 60;

// One encoder on its way into the list.
struct Found {
    EncoderLimits limits;
    bool surfaceInput = false;  // only a hint: not every phone reports it
    std::string facts;          // for the log
    std::string doubts;         // what was missing or cannot be true
};

void doubt(Found& found, std::string_view what) {
    if (!found.doubts.empty()) found.doubts += "; ";
    found.doubts += what;
}

// Everything asked of one encoder comes in groups with a Calls of their own, so that one bad answer costs only its group.
void endGroup(const Calls& java, Found& found) {
    if (!java.ok()) doubt(found, java.error());
}

// Each element gets a Calls of its own, which frees its references.
template <class Look>
void forEach(JNIEnv* env, jobjectArray array, Look look) {
    const jsize count = array ? env->GetArrayLength(array) : 0;
    for (jsize i = 0; i < count; i += 1) {
        Calls java(env);
        look(java, env->GetObjectArrayElement(array, i));
    }
}

struct Range {
    jint low = 0;
    jint high = 0;
};
Range readRange(Calls& java, jobject range) {
    const jobject low = java.call(range, "android/util/Range.getLower()Ljava/lang/Comparable;");
    const jobject high = java.call(range, "android/util/Range.getUpper()Ljava/lang/Comparable;");
    return {java.call<jint>(low, "java/lang/Number.intValue()I"), java.call<jint>(high, "java/lang/Number.intValue()I")};
}

void readColours(JNIEnv* env, jobject capabilities, Found& found) {
    Calls java(env);
    if (const auto colours = java.field<jintArray>(capabilities, "android/media/MediaCodecInfo$CodecCapabilities.colorFormats:[I")) {
        std::vector<jint> values(static_cast<std::size_t>(env->GetArrayLength(colours)));
        env->GetIntArrayRegion(colours, 0, static_cast<jsize>(values.size()), values.data());
        found.surfaceInput = std::ranges::contains(values, kSurfaceInput);
    }
    if (!found.surfaceInput) found.facts += ", no surface input listed";
    endGroup(java, found);
}

void readSteps(JNIEnv* env, jobject video, Found& found) {
    Calls java(env);
    const jint width = java.call<jint>(video, "android/media/MediaCodecInfo$VideoCapabilities.getWidthAlignment()I");
    const jint height = java.call<jint>(video, "android/media/MediaCodecInfo$VideoCapabilities.getHeightAlignment()I");
    endGroup(java, found);
    if (!java.ok()) return;
    const auto believable = [&](jint step, std::string_view what) {
        if (step == 1) return 2;  // the colours of a video have half the size, so odd numbers never work
        const bool powerOfTwo = step > 0 && (step & (step - 1)) == 0;
        if (powerOfTwo && step <= kMostAlign) return static_cast<int>(step);
        doubt(found, std::format("{} step {}", what, step));
        return kUnknownAlign;
    };
    found.limits.alignWidth = believable(width, "width");
    found.limits.alignHeight = believable(height, "height");
    found.facts += std::format(", steps {}x{}", found.limits.alignWidth, found.limits.alignHeight);
}

void readBitrate(JNIEnv* env, jobject video, Found& found) {
    Calls java(env);
    const Range range = readRange(
        java, java.call(video, "android/media/MediaCodecInfo$VideoCapabilities.getBitrateRange()Landroid/util/Range;"));
    endGroup(java, found);
    if (!java.ok()) return;
    if (range.high < kEveryonesBitrate || range.low > range.high) {
        doubt(found, std::format("bitrate {} to {}", range.low, range.high));
        return;
    }
    found.limits.maxBitrate = range.high;
    found.facts += std::format(", up to {} kbps", range.high / 1000);
}

bool sizesMakeSense(JNIEnv* env, jobject video, Found& found) {
    Calls java(env);
    const Range widths = readRange(
        java, java.call(video, "android/media/MediaCodecInfo$VideoCapabilities.getSupportedWidths()Landroid/util/Range;"));
    const Range heights = readRange(
        java, java.call(video, "android/media/MediaCodecInfo$VideoCapabilities.getSupportedHeights()Landroid/util/Range;"));
    endGroup(java, found);
    if (!java.ok()) return false;
    const std::string sizes = std::format("{}x{} to {}x{}", widths.low, heights.low, widths.high, heights.high);
    const auto believable = [](Range range, int side) { return range.low <= side && range.high >= side; };
    if (!believable(widths, kEveryoneCan.width) || !believable(heights, kEveryoneCan.height)) {
        doubt(found, "sizes " + sizes);
        return false;
    }
    found.facts += ", " + sizes;
    return true;
}

bool askSupports(Calls& java, jobject video, Size size, int fps) {
    return java.call<bool>(video, "android/media/MediaCodecInfo$VideoCapabilities.areSizeAndRateSupported(IID)Z", jint(size.width),
                           jint(size.height), double(fps));
}

// Null as a name leaves the thread the one it has: this is asked on the encoder thread, and whoever holds the last copy lets go.
constexpr const char* kKeepsItsName = nullptr;

// Empty when the phone's answer is worth nothing.
std::function<bool(Size, int fps)> supportsOf(JNIEnv* env, jobject video, Found& found) {
    if (!sizesMakeSense(env, video, found)) return {};
    Calls java(env);
    const bool sample = askSupports(java, video, kSample, kSampleFps);
    endGroup(java, found);
    if (!java.ok()) return {};
    found.facts += std::format(", {}x{} at {} {}", kSample.width, kSample.height, kSampleFps, sample ? "yes" : "no");

    const std::shared_ptr<_jobject> kept(env->NewGlobalRef(video), [](jobject reference) {
        const java::Attached thread(kKeepsItsName);
        if (thread.env()) thread.env()->DeleteGlobalRef(reference);
    });
    if (!kept) return {};
    return [kept, name = found.limits.name](Size size, int fps) {
        const java::Attached thread(kKeepsItsName);
        Calls asked(thread.env());
        const bool yes = askSupports(asked, kept.get(), size, fps);
        if (!asked.ok()) {
            writeLog(LogLevel::warn, std::format("encoder {}: {}x{} at {}: {}", name, size.width, size.height, fps, asked.error()));
        }
        return yes;
    };
}

void readBitrateModes(JNIEnv* env, jobject capabilities, Found& found) {
    Calls java(env);
    const jobject modes = java.call(
        capabilities, "android/media/MediaCodecInfo$CodecCapabilities.getEncoderCapabilities()Landroid/media/MediaCodecInfo$EncoderCapabilities;");
    found.limits.vbr = java.call<bool>(modes, "android/media/MediaCodecInfo$EncoderCapabilities.isBitrateModeSupported(I)Z", kVariableBitrate);
    if (found.limits.vbr) found.facts += ", VBR";
    endGroup(java, found);
}

void readProfiles(JNIEnv* env, jobject capabilities, Found& found) {
    Calls java(env);
    const auto pairs = java.field<jobjectArray>(
        capabilities, "android/media/MediaCodecInfo$CodecCapabilities.profileLevels:[Landroid/media/MediaCodecInfo$CodecProfileLevel;");
    endGroup(java, found);
    std::string listed;
    forEach(env, pairs, [&](Calls& one, jobject pair) {
        const jint profile = one.field<jint>(pair, "android/media/MediaCodecInfo$CodecProfileLevel.profile:I");
        const jint level = one.field<jint>(pair, "android/media/MediaCodecInfo$CodecProfileLevel.level:I");
        listed += std::format(" {}:{}", profile, level);
        // Android 8.0 may use B pictures with this profile, and the files cannot take those.
        if (profile == kHighProfile && java::sdk() > 26) found.limits.high = true;
        endGroup(one, found);
    });
    if (!listed.empty()) found.facts += ", profiles" + listed;
}

// Only for the log: many phones do not have them, and others contradict themselves.
void readPoints(JNIEnv* env, jobject video, Found& found) {
    if (java::sdk() < kHasNewQuestions) return;
    Calls java(env);
    const jobject points = java.call(
        video, "android/media/MediaCodecInfo$VideoCapabilities.getSupportedPerformancePoints()Ljava/util/List;");  // API 29
    const std::string listed = points ? java.read(java.call(points, "java/lang/Object.toString()Ljava/lang/String;")) : "none";
    if (java.ok()) found.facts += ", points " + listed;
    endGroup(java, found);
}

// The type as this encoder spells it, which is the only way to ask about it. Null when it is not one for H.264.
jobject avcTypeOf(Calls& java, jobject codec) {
    if (!java.call<bool>(codec, "android/media/MediaCodecInfo.isEncoder()Z")) return nullptr;
    const auto types = java.call<jobjectArray>(codec, "android/media/MediaCodecInfo.getSupportedTypes()[Ljava/lang/String;");
    const jsize count = types ? java.env()->GetArrayLength(types) : 0;
    for (jsize i = 0; i < count; i += 1) {
        const jobject type = java.env()->GetObjectArrayElement(types, i);
        if (strcasecmp(java.read(type).c_str(), kType) == 0) return type;
        java.env()->DeleteLocalRef(type);
    }
    return nullptr;
}

bool isHardware(Calls& java, jobject codec, std::string_view name) {
    if (java::sdk() < kHasNewQuestions) return !name.starts_with("OMX.google.") && !name.starts_with("c2.android.");
    return java.call<bool>(codec, "android/media/MediaCodecInfo.isHardwareAccelerated()Z");  // API 29
}

// Nothing when this codec is not one for us, or cannot even say that. Then `java` knows why.
std::optional<Found> readEncoder(Calls& java, jobject codec) {
    const jobject type = avcTypeOf(java, codec);
    if (!type) return std::nullopt;
    Found found;
    found.limits.name = java.read(java.call(codec, "android/media/MediaCodecInfo.getName()Ljava/lang/String;"));
    if (java.ok() && found.limits.name.empty()) java.fail("it has no name");
    if (found.limits.name.contains(".secure")) return std::nullopt;  // only for protected films
    // The same encoder under its old name would be tried twice.
    if (java::sdk() >= kHasNewQuestions && java.call<bool>(codec, "android/media/MediaCodecInfo.isAlias()Z")) return std::nullopt;  // API 29
    found.limits.hardware = isHardware(java, codec, found.limits.name);
    found.limits.alignWidth = found.limits.alignHeight = kUnknownAlign;
    if (!java.ok()) return std::nullopt;
    found.facts = found.limits.hardware ? "hardware" : "software";

    JNIEnv* const env = java.env();
    const jobject capabilities = java.need(
        java.call(codec, "android/media/MediaCodecInfo.getCapabilitiesForType(Ljava/lang/String;)Landroid/media/MediaCodecInfo$CodecCapabilities;",
                  type),
        "capabilities");
    if (!capabilities) {
        endGroup(java, found);
        return found;
    }
    readColours(env, capabilities, found);
    const jobject video = java.need(
        java.call(capabilities, "android/media/MediaCodecInfo$CodecCapabilities.getVideoCapabilities()Landroid/media/MediaCodecInfo$VideoCapabilities;"),
        "video capabilities");
    if (video) {
        found.limits.supports = supportsOf(env, video, found);
        readSteps(env, video, found);
        readBitrate(env, video, found);
    } else {
        endGroup(java, found);
    }
    readBitrateModes(env, capabilities, found);
    readProfiles(env, capabilities, found);
    if (video) readPoints(env, video, found);
    return found;
}

}  // namespace

std::vector<EncoderLimits> findEncoders() {
    std::vector<Found> all;
    {
        const java::Attached thread("gdr-save");  // the publish thread
        Calls java(thread.env());
        const jobject list = java.make("android/media/MediaCodecList.<init>(I)V", kRegularCodecs);
        const auto codecs = java.call<jobjectArray>(list, "android/media/MediaCodecList.getCodecInfos()[Landroid/media/MediaCodecInfo;");
        if (!java.ok()) writeLog(LogLevel::warn, "encoders: " + java.error());
        forEach(thread.env(), codecs, [&](Calls& one, jobject codec) {
            if (auto found = readEncoder(one, codec)) all.push_back(std::move(*found));
            else if (!one.ok()) writeLog(LogLevel::warn, "encoders: one is left out: " + one.error());
        });
    }
    const auto rank = [](const Found& found) { return (found.limits.hardware ? 0 : 2) + (found.surfaceInput ? 0 : 1); };
    std::ranges::stable_sort(all, {}, rank);

    std::vector<EncoderLimits> encoders;
    for (Found& found : all) {
        const std::string doubts = found.doubts.empty() ? "" : ", doubts: " + found.doubts;
        writeLog(LogLevel::info, std::format("encoder {}: {}{}", found.limits.name, found.facts, doubts));
        encoders.push_back(std::move(found.limits));
    }
    if (encoders.empty()) {
        writeLog(LogLevel::warn, "encoders: this phone lists none for H.264, only Android's own choice is left");
    }
    EncoderLimits androidsChoice;
    androidsChoice.alignWidth = androidsChoice.alignHeight = kUnknownAlign;
    encoders.push_back(androidsChoice);
    return encoders;
}

}  // namespace gdr
