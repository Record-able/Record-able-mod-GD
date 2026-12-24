#pragma once
// JNI that is hard to get wrong. Needs jni.h only, so the tests run the same code in a desktop JVM.
//
// A Java name is one text with class, member and signature, so that tools/check_jni_names.py can check them all:
//   "android/net/Uri.parse(Ljava/lang/String;)Landroid/net/Uri;"          a method
//   "android/content/ContentValues.<init>()V"                             a constructor
//   "android/media/MediaCodecInfo$CodecCapabilities.colorFormats:[I"      a field
// Name the public class that declares the member, never the class an object happens to have: hidden classes may be blocked.
#include <jni.h>

#include <initializer_list>
#include <string>
#include <string_view>
#include <type_traits>

#include "core/common.hpp"

namespace gdr::java {

/// Remembers the JavaVM, finds a Context and reads the Android version. Call it on the game's GL thread, inside a call that
/// came from Java: only there does FindClass see the launcher's classes. Does nothing when it has already worked.
/// Tries com.customRobTop.BaseRobTopActivity.me, then org.fmod.FMOD.gContext, then ActivityThread.currentApplication().
/// Keeps the application's Context and never the activity. On failure the text holds all three reasons.
Status start(JavaVM* vm);
/// The same with a Context that is already known, and the way back. For tests.
Status startWith(JavaVM* vm, jobject anyContext);
void forget();

jobject context();          // global reference, good on every thread; null before start()
int sdk();                  // 36 for Android 16; 0 before start()
const char* contextFrom();  // "launcher activity", "FMOD" or "ActivityThread", for the log

/// Makes the calling thread known to Java for as long as this object lives. A thread that ends while still attached aborts
/// the whole app, so this is the first local variable of every thread that uses Java. Nesting is fine.
class Attached {
public:
    explicit Attached(const char* threadName);  // at most 15 letters
    ~Attached();
    Attached(const Attached&) = delete;
    Attached& operator=(const Attached&) = delete;
    JNIEnv* env() const { return env_; }  // null when it did not work; Calls copes with that

private:
    JNIEnv* env_ = nullptr;
    bool mine_ = false;
};

/// A chain of Java calls. After each one a pending exception is cleared and kept as text. The first failure sticks: every
/// later call does nothing and gives null, 0 or false, so one look at ok() at the end is enough.
/// Frees all local references made through it when it goes away. One thread only, and never kept as a member.
class Calls {
public:
    explicit Calls(JNIEnv* env, jint localReferences = 64);
    ~Calls();
    Calls(const Calls&) = delete;
    Calls& operator=(const Calls&) = delete;

    bool ok() const { return error_.empty(); }
    const std::string& error() const { return error_; }  // "ContentResolver.insert: java.lang.IllegalArgumentException: ..."
    void fail(std::string text) { if (ok()) error_ = std::move(text); }
    JNIEnv* env() const { return env_; }

    jstring text(std::string_view utf8);  // through UTF-16: NewStringUTF aborts on emoji and broken bytes
    jobjectArray texts(std::initializer_list<std::string_view> values);
    std::string read(jobject javaString);  // UTF-8; empty for null
    jobject need(jobject value, const char* what);  // fails with "<what>: nothing came back" when value is null

    /// Arguments may be jobject, jint, jlong, double, bool or nullptr. R may be jobject and its kinds, jint, jlong, bool or void.
    template <class... A> jobject make(const char* constructor, A... arguments);
    template <class R = jobject, class... A> R call(jobject target, const char* method, A... arguments);
    template <class R = jobject, class... A> R callStatic(const char* method, A... arguments);
    template <class R = jobject> R field(jobject target, const char* field);  // jobject kinds and jint
    template <class R = jobject> R fieldStatic(const char* field);

private:
    enum class Kind { Method, StaticMethod, Field, StaticField };
    struct Member { jclass type = nullptr; jmethodID method = nullptr; jfieldID field = nullptr; };
    Member member(const char* what, Kind kind);
    bool check(const char* what);
    static std::string shortName(const char* what);
    static jvalue value(jobject v) { jvalue j; j.l = v; return j; }
    static jvalue value(std::nullptr_t) { jvalue j; j.l = nullptr; return j; }  // jvalue{} would clear one byte only
    static jvalue value(jint v) { jvalue j; j.i = v; return j; }
    static jvalue value(jlong v) { jvalue j; j.j = v; return j; }
    static jvalue value(double v) { jvalue j; j.d = v; return j; }
    static jvalue value(bool v) { jvalue j; j.z = v ? JNI_TRUE : JNI_FALSE; return j; }

    JNIEnv* env_ = nullptr;
    bool framed_ = false;
    std::string error_;
};

template <class... A> jobject Calls::make(const char* what, A... arguments) {
    Member m = member(what, Kind::Method);
    if (!m.method) return nullptr;
    jvalue values[sizeof...(A) + 1] = {value(arguments)...};
    jobject made = env_->NewObjectA(m.type, m.method, values);
    return check(what) ? made : nullptr;
}
template <class R, class... A> R Calls::call(jobject target, const char* what, A... arguments) {
    if (ok() && !target) fail(shortName(what) + ": called on null");
    Member m = member(what, Kind::Method);
    if (!m.method) return R();
    jvalue values[sizeof...(A) + 1] = {value(arguments)...};
    if constexpr (std::is_void_v<R>) {
        env_->CallVoidMethodA(target, m.method, values);
        check(what);
    } else {
        R result = R();
        if constexpr (std::is_same_v<R, bool>) result = env_->CallBooleanMethodA(target, m.method, values) == JNI_TRUE;
        else if constexpr (std::is_same_v<R, jint>) result = env_->CallIntMethodA(target, m.method, values);
        else if constexpr (std::is_same_v<R, jlong>) result = env_->CallLongMethodA(target, m.method, values);
        else result = static_cast<R>(env_->CallObjectMethodA(target, m.method, values));
        return check(what) ? result : R();
    }
}
template <class R, class... A> R Calls::callStatic(const char* what, A... arguments) {
    Member m = member(what, Kind::StaticMethod);
    if (!m.method) return R();
    jvalue values[sizeof...(A) + 1] = {value(arguments)...};
    if constexpr (std::is_void_v<R>) {
        env_->CallStaticVoidMethodA(m.type, m.method, values);
        check(what);
    } else {
        R result = static_cast<R>(env_->CallStaticObjectMethodA(m.type, m.method, values));
        return check(what) ? result : R();
    }
}
template <class R> R Calls::field(jobject target, const char* what) {
    if (ok() && !target) fail(shortName(what) + ": read from null");
    Member m = member(what, Kind::Field);
    if (!m.field) return R();
    if constexpr (std::is_same_v<R, jint>) return env_->GetIntField(target, m.field);
    else return static_cast<R>(env_->GetObjectField(target, m.field));
}
template <class R> R Calls::fieldStatic(const char* what) {
    Member m = member(what, Kind::StaticField);
    if (!m.field) return R();
    if constexpr (std::is_same_v<R, jint>) return env_->GetStaticIntField(m.type, m.field);
    else return static_cast<R>(env_->GetStaticObjectField(m.type, m.field));
}

}  // namespace gdr::java
