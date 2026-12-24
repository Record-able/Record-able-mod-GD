#include "android/java.hpp"

#include <doctest/doctest.h>
#include <sys/prctl.h>

#include <string>
#include <thread>

#include "services/phone.hpp"

using namespace gdr;
using namespace gdr::test;
using java::Calls;

namespace {

// How many threads Java knows.
int threads(JNIEnv* env) {
    Calls java(env);
    const jobject group = java.call(java.callStatic("java/lang/Thread.currentThread()Ljava/lang/Thread;"),
                                    "java/lang/Thread.getThreadGroup()Ljava/lang/ThreadGroup;");
    return java.call<jint>(group, "java/lang/ThreadGroup.activeCount()I");
}
std::string threadName(JNIEnv* env) {
    Calls java(env);
    return java.read(java.call(java.callStatic("java/lang/Thread.currentThread()Ljava/lang/Thread;"),
                               "java/lang/Thread.getName()Ljava/lang/String;"));
}

}  // namespace

TEST_CASE("java: finds a Context in the launcher's order") {
    Phone phone;
    java::forget();
    CHECK(java::context() == nullptr);
    CHECK(java::sdk() == 0);
    for (const char* way : {"ActivityThread", "FMOD", "launcher activity"}) {  // each comes before the one that is there already
        CAPTURE(way);
        phone.openWay(way);
        java::forget();
        REQUIRE(java::start(vm()));
        CHECK(java::contextFrom() == std::string(way));
        CHECK(phone.kindOf(java::context()) == "application");  // never the activity
        CHECK(java::sdk() == 36);
    }
}

TEST_CASE("java: a second start changes nothing") {
    Phone phone;
    const jobject context = java::context();
    phone.openWay("FMOD");
    phone.set("android.os.Build$VERSION.SDK_INT", "30");
    CHECK(java::start(vm()));
    CHECK(java::contextFrom() == std::string("ActivityThread"));
    CHECK(java::context() == context);
    CHECK(java::sdk() == 36);
}

TEST_CASE("java: while the application is still being made, the activity has to do") {
    Phone phone;
    phone.openWay("launcher activity");
    phone.set("android.content.Context.applicationReady", "false");
    java::forget();
    REQUIRE(java::start(vm()));
    CHECK(phone.kindOf(java::context()) == "activity");
}

TEST_CASE("java: without any Context one text holds all reasons") {
    Phone phone;
    phone.set("android.app.ActivityThread.app", "null");
    java::forget();
    const Status started = java::start(vm());
    REQUIRE(!started);
    CHECK(started.error() == "no Android context: launcher activity: WeakReference.get: called on null; FMOD: context: nothing came back; "
                             "ActivityThread: context: nothing came back");
    CHECK(java::context() == nullptr);
    CHECK(java::sdk() == 0);
    const java::Attached thread("gdr-save");  // whoever uses Java then finds out at once
    CHECK(thread.env() == nullptr);
    Calls java(thread.env());
    CHECK(java.text("a") == nullptr);
    CHECK(java.error() == "no Java on this thread");
}

TEST_CASE("java: without a JavaVM, or on a thread Java does not know, start only says so") {
    Phone phone;
    java::forget();
    CHECK(java::start(nullptr).error() == "this thread is not known to Java");
    std::string error;
    std::thread([&] { error = java::start(vm()).error(); }).join();
    CHECK(error == "this thread is not known to Java");
}

TEST_CASE("java: a failure becomes a text, and nothing after it is called") {
    Phone phone;
    Calls java(env());
    SUBCASE("a class that is not there") {
        CHECK(java.callStatic("no/such/Thing.now()Ljava/lang/Object;") == nullptr);
        CHECK(java.error() == "Thing.now: java.lang.NoClassDefFoundError: no/such/Thing");
    }
    SUBCASE("a method that is not there") {
        java.call<void>(java::context(), "android/content/Context.noSuchCall()V");
        CHECK(java.error() == "Context.noSuchCall: java.lang.NoSuchMethodError: noSuchCall");
    }
    SUBCASE("a field that is not there") {
        CHECK(java.fieldStatic<jint>("android/os/Build$VERSION.NO:I") == 0);
        CHECK(java.error() == "Build$VERSION.NO: java.lang.NoSuchFieldError: NO");
    }
    SUBCASE("a call on null") {
        CHECK(!java.call<bool>(nullptr, "android/media/MediaCodecInfo.isEncoder()Z"));
        CHECK(java.error() == "MediaCodecInfo.isEncoder: called on null");
    }
    SUBCASE("a field of null") {
        CHECK(java.field(nullptr, "android/media/MediaCodecInfo$CodecCapabilities.colorFormats:[I") == nullptr);
        CHECK(java.error() == "MediaCodecInfo$CodecCapabilities.colorFormats: read from null");
    }
    SUBCASE("an exception") {
        CHECK(java.callStatic("java/lang/Integer.valueOf(Ljava/lang/String;)Ljava/lang/Integer;", java.text("abc")) == nullptr);
        CHECK(java.error() == "Integer.valueOf: java.lang.NumberFormatException: For input string: \"abc\"");
    }
    SUBCASE("a constructor that throws") {
        CHECK(java.make("android/media/MediaCodecList.<init>(I)V", jint(1)) == nullptr);
        CHECK(java.error() == "MediaCodecList.<init>: java.lang.IllegalArgumentException: not REGULAR_CODECS");
    }
    SUBCASE("nothing where something is needed") {
        CHECK(java.need(nullptr, "the list") == nullptr);
        CHECK(java.error() == "the list: nothing came back");
    }
    SUBCASE("a name that is none") {
        CHECK(java.callStatic("Uri") == nullptr);
        CHECK(java.error() == "not a Java name: Uri");
    }
    CHECK(!java.ok());
    CHECK(!env()->ExceptionCheck());
    const std::string first = java.error();
    CHECK(java.text("still nothing") == nullptr);
    CHECK(java.texts({"nothing"}) == nullptr);
    CHECK(java.make("android/content/ContentValues.<init>()V") == nullptr);
    CHECK(java.need(java::context(), "context") == nullptr);
    java.fail("another reason");
    CHECK(java.error() == first);
}

TEST_CASE("java: a Calls takes its references with it") {
    Phone phone;
    jweak text = nullptr;  // does not keep the text alive
    const auto gone = [&] {
        Calls java(env());
        java.callStatic<void>("java/lang/System.gc()V");
        return env()->IsSameObject(text, nullptr) == JNI_TRUE;
    };
    {
        Calls java(env());
        text = env()->NewWeakGlobalRef(java.text("a"));
        CHECK(!gone());
    }
    CHECK(gone());
    env()->DeleteWeakGlobalRef(text);
}

TEST_CASE("java: an exception that somebody left behind does not count as ours") {
    Phone phone;
    env()->ThrowNew(env()->FindClass("java/lang/IllegalStateException"), "not ours");
    Calls java(env());
    CHECK(java.read(java.text("a")) == "a");
    CHECK(java.ok());
}

TEST_CASE("java: text survives the way there and back") {
    Phone phone;
    Calls java(env());
    const auto thereAndBack = [&](std::string_view text) { return java.read(java.text(text)); };
    const std::string text = "Caf\xC3\xA9 \xE2\x9C\x93 \xF0\x9F\x8E\xAE end";  // accent, check mark, an emoji outside the first plane
    CHECK(thereAndBack(text) == text);
    CHECK(env()->GetStringLength(java.text("\xF0\x9F\x8E\xAE")) == 2);
    CHECK(thereAndBack("") == "");
    CHECK(thereAndBack("bad \xFF\xC3") == "bad \xEF\xBF\xBD\xEF\xBF\xBD");
    CHECK(thereAndBack("\xED\xA0\x80") == "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD");      // half an emoji
    CHECK(thereAndBack("\xF7\xBF\xBF\xBF|") == "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD|");  // beyond Unicode
    CHECK(java.read(nullptr) == "");
    CHECK(java.ok());
}

TEST_CASE("java: a thread is known to Java only while the guard lives") {
    Phone phone;
    const int before = threads(env());
    int during = 0;
    std::string name;
    std::thread([&] {
        const java::Attached thread("gdr-save");
        REQUIRE(thread.env());
        {
            const java::Attached inner("other");
            CHECK(inner.env() == thread.env());
        }
        name = threadName(thread.env());  // still attached, and not renamed
        during = threads(thread.env());
    }).join();
    CHECK(name == "gdr-save");
    CHECK(during == before + 1);
    CHECK(threads(env()) == before);
}

// Android gives a thread that comes without a name one like "Thread-3", and renames the thread itself to that.
TEST_CASE("java: a thread that brings no name is known by the one it has") {
    Phone phone;
    std::string name;
    std::thread([&] {
        prctl(PR_SET_NAME, "gdr-encoder");
        const java::Attached thread(nullptr);
        name = threadName(thread.env());
    }).join();
    CHECK(name == "gdr-encoder");
}
