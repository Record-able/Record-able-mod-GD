#include "android/java.hpp"

#include <sys/prctl.h>

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace gdr::java {

namespace {

// Written once by startWith(), before any thread of ours exists.
JavaVM* g_vm = nullptr;
jobject g_context = nullptr;
int g_sdk = 0;
const char* g_from = "nowhere";

constexpr char32_t kReplacement = 0xFFFD;  // stands for whatever cannot be read

// Android's jni.h wants a JNIEnv** here and the desktop's a void**.
template <class Vm>
jint attach(Vm* vm, JNIEnv** env, JavaVMAttachArgs* arguments) {
    if constexpr (requires { vm->AttachCurrentThread(env, arguments); }) return vm->AttachCurrentThread(env, arguments);
    else return vm->AttachCurrentThread(reinterpret_cast<void**>(env), arguments);
}

// Null when Java does not know the calling thread.
JNIEnv* knownEnv(JavaVM* vm) {
    JNIEnv* env = nullptr;
    if (!vm || vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) return nullptr;
    return env;
}

bool firstHalf(char32_t unit) { return unit >= 0xD800 && unit < 0xDC00; }  // of a character that takes two units of UTF-16
bool secondHalf(char32_t unit) { return unit >= 0xDC00 && unit < 0xE000; }

std::string toUtf8(const std::vector<jchar>& units) {
    std::string text;
    const auto add = [&](char32_t bits) { text += static_cast<char>(bits); };
    for (std::size_t i = 0; i < units.size(); i += 1) {
        char32_t code = units[i];
        if (firstHalf(code) && i + 1 < units.size() && secondHalf(units[i + 1])) {
            i += 1;
            code = 0x10000 + ((code - 0xD800) << 10) + (units[i] - 0xDC00);
        } else if (firstHalf(code) || secondHalf(code)) {
            code = kReplacement;
        }
        if (code < 0x80) {
            add(code);
            continue;
        }
        if (code < 0x800) {
            add(0xC0 | (code >> 6));
        } else {
            if (code < 0x10000) {
                add(0xE0 | (code >> 12));
            } else {
                add(0xF0 | (code >> 18));
                add(0x80 | ((code >> 12) & 0x3F));
            }
            add(0x80 | ((code >> 6) & 0x3F));
        }
        add(0x80 | (code & 0x3F));
    }
    return text;
}

// Takes the first character off the text. A byte that is not part of one becomes the replacement.
char32_t takeCharacter(std::string_view& text) {
    const auto lead = static_cast<std::uint8_t>(text[0]);
    std::size_t bytes = 0;
    if (lead < 0x80) bytes = 1;
    if (lead >= 0xC2 && lead <= 0xDF) bytes = 2;
    if (lead >= 0xE0 && lead <= 0xEF) bytes = 3;
    if (lead >= 0xF0 && lead <= 0xF4) bytes = 4;
    char32_t code = bytes == 1 ? lead : lead & (0xFF >> (bytes + 1));
    bool good = bytes != 0 && bytes <= text.size();
    for (std::size_t i = 1; good && i < bytes; i += 1) {
        const auto next = static_cast<std::uint8_t>(text[i]);
        good = (next & 0xC0) == 0x80;
        code = (code << 6) | (next & 0x3F);
    }
    const bool tooLong = (bytes == 3 && code < 0x800) || (bytes == 4 && code < 0x10000);  // fewer bytes would have done
    good = good && !tooLong && !firstHalf(code) && !secondHalf(code) && code <= 0x10FFFF;
    text.remove_prefix(good ? bytes : 1);
    return good ? code : kReplacement;
}

std::vector<jchar> toUtf16(std::string_view text) {
    std::vector<jchar> units;
    while (!text.empty()) {
        const char32_t code = takeCharacter(text);
        if (code < 0x10000) {
            units.push_back(static_cast<jchar>(code));
        } else {
            units.push_back(static_cast<jchar>(0xD800 + ((code - 0x10000) >> 10)));
            units.push_back(static_cast<jchar>(0xDC00 + ((code - 0x10000) & 0x3FF)));
        }
    }
    return units;
}

std::string contentOf(JNIEnv* env, jstring text) {
    std::vector<jchar> units(static_cast<std::size_t>(env->GetStringLength(text)));
    env->GetStringRegion(text, 0, static_cast<jsize>(units.size()), units.data());
    return toUtf8(units);
}

// What the exception says about itself. Nothing may be pending, and nothing is afterwards.
std::string describe(JNIEnv* env, jthrowable thrown) {
    jstring text = nullptr;
    if (const jclass type = env->FindClass("java/lang/Throwable")) {
        if (const jmethodID toString = env->GetMethodID(type, "toString", "()Ljava/lang/String;")) {
            text = static_cast<jstring>(env->CallObjectMethod(thrown, toString));
        }
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        text = nullptr;
    }
    return text ? contentOf(env, text) : "an exception without a text";
}

}  // namespace

Status startWith(JavaVM* vm, jobject anyContext) {
    JNIEnv* const env = knownEnv(vm);
    if (!env) return std::unexpected("this thread is not known to Java");
    Calls java(env);
    const jint version = java.fieldStatic<jint>("android/os/Build$VERSION.SDK_INT:I");
    const jobject application = java.call(anyContext, "android/content/Context.getApplicationContext()Landroid/content/Context;");
    if (!java.ok()) return std::unexpected(java.error());
    // There is none while the application object is still being made. Then the given one has to do.
    const jobject kept = env->NewGlobalRef(application ? application : anyContext);
    if (!kept) return std::unexpected("no room for the Android context");
    if (g_context) env->DeleteGlobalRef(g_context);
    // Only now: whoever has an env can then count on a Context too.
    g_vm = vm;
    g_context = kept;
    g_sdk = version;
    return {};
}

Status start(JavaVM* vm) {
    if (g_context) return {};
    JNIEnv* const env = knownEnv(vm);
    if (!env) return std::unexpected("this thread is not known to Java");

    struct Way {
        const char* name;
        jobject (*find)(Calls& java);
    };
    constexpr Way kWays[] = {
        {"launcher activity",
         [](Calls& java) {
             const jobject weak = java.fieldStatic("com/customRobTop/BaseRobTopActivity.me:Ljava/lang/ref/WeakReference;");
             return java.call(weak, "java/lang/ref/WeakReference.get()Ljava/lang/Object;");
         }},
        {"FMOD", [](Calls& java) { return java.fieldStatic("org/fmod/FMOD.gContext:Landroid/content/Context;"); }},
        {"ActivityThread",
         [](Calls& java) {
             return java.callStatic("android/app/ActivityThread.currentApplication()Landroid/app/Application;");
         }},
    };
    std::string tried;
    for (const Way& way : kWays) {
        Calls java(env);
        if (const jobject found = java.need(way.find(java), "context")) {
            Status started = startWith(vm, found);
            if (started) {
                g_from = way.name;
                return {};
            }
            java.fail(std::move(started.error()));
        }
        tried += (tried.empty() ? "" : "; ") + std::string(way.name) + ": " + java.error();
    }
    return std::unexpected("no Android context: " + tried);
}

void forget() {
    if (JNIEnv* const env = knownEnv(g_vm); env && g_context) env->DeleteGlobalRef(g_context);
    g_vm = nullptr;
    g_context = nullptr;
    g_sdk = 0;
    g_from = "nowhere";
}

jobject context() { return g_context; }
int sdk() { return g_sdk; }
const char* contextFrom() { return g_from; }

Attached::Attached(const char* threadName) : env_(knownEnv(g_vm)) {
    if (env_ || !g_vm) return;
    // Without a name Android would call it "Thread-3" or so, and not only in Java: the thread itself would lose its name.
    char ownName[16] = {};
    if (!threadName && prctl(PR_GET_NAME, ownName) == 0) threadName = ownName;
    JavaVMAttachArgs arguments{JNI_VERSION_1_6, const_cast<char*>(threadName), nullptr};
    if (attach(g_vm, &env_, &arguments) == JNI_OK) mine_ = true;
    else env_ = nullptr;
}

Attached::~Attached() {
    if (mine_) g_vm->DetachCurrentThread();
}

Calls::Calls(JNIEnv* env, jint localReferences) : env_(env) {
    if (!env_) {
        error_ = "no Java on this thread";
        return;
    }
    env_->ExceptionClear();  // somebody else's, and almost nothing may be called while one is pending
    framed_ = env_->PushLocalFrame(localReferences) == JNI_OK;
    if (!framed_) {
        env_->ExceptionClear();
        error_ = "no room for Java references";
    }
}

Calls::~Calls() {
    if (framed_) env_->PopLocalFrame(nullptr);
}

bool Calls::check(const char* what) {
    const jthrowable thrown = env_->ExceptionOccurred();
    if (!thrown) return ok();
    env_->ExceptionClear();
    fail(shortName(what) + ": " + describe(env_, thrown));
    return false;
}

// "Uri.parse" for "android/net/Uri.parse(Ljava/lang/String;)Landroid/net/Uri;"
std::string Calls::shortName(const char* what) {
    std::string_view name = what;
    name = name.substr(0, name.find_first_of("(:"));
    return std::string(name.substr(name.rfind('/') + 1));  // npos + 1 is 0
}

Calls::Member Calls::member(const char* what, Kind kind) {
    if (!ok()) return {};
    const std::string_view whole = what;
    const std::size_t end = whole.find_first_of("(:");
    const std::size_t dot = end == whole.npos ? whole.npos : whole.rfind('.', end);
    if (dot == whole.npos) {
        fail("not a Java name: " + std::string(whole));
        return {};
    }
    const std::string type(whole.substr(0, dot));
    const std::string name(whole.substr(dot + 1, end - dot - 1));
    const std::string signature(whole.substr(whole[end] == ':' ? end + 1 : end));
    Member found;
    found.type = env_->FindClass(type.c_str());
    if (!check(what)) return {};
    switch (kind) {
        case Kind::Method: found.method = env_->GetMethodID(found.type, name.c_str(), signature.c_str()); break;
        case Kind::StaticMethod: found.method = env_->GetStaticMethodID(found.type, name.c_str(), signature.c_str()); break;
        case Kind::Field: found.field = env_->GetFieldID(found.type, name.c_str(), signature.c_str()); break;
        case Kind::StaticField: found.field = env_->GetStaticFieldID(found.type, name.c_str(), signature.c_str()); break;
    }
    return check(what) ? found : Member{};
}

jstring Calls::text(std::string_view utf8) {
    if (!ok()) return nullptr;
    const std::vector<jchar> units = toUtf16(utf8);
    const jstring made = env_->NewString(units.data(), static_cast<jsize>(units.size()));
    return check("a new text") ? made : nullptr;
}

jobjectArray Calls::texts(std::initializer_list<std::string_view> values) {
    if (!ok()) return nullptr;
    constexpr const char* kWhat = "a new list of texts";
    const jclass type = env_->FindClass("java/lang/String");
    if (!check(kWhat)) return nullptr;
    const jobjectArray made = env_->NewObjectArray(static_cast<jsize>(values.size()), type, nullptr);
    if (!check(kWhat)) return nullptr;
    jsize at = 0;
    for (const std::string_view value : values) {
        const jstring part = text(value);
        if (!part) return nullptr;
        env_->SetObjectArrayElement(made, at, part);
        if (!check(kWhat)) return nullptr;
        env_->DeleteLocalRef(part);
        at += 1;
    }
    return made;
}

std::string Calls::read(jobject javaString) {
    return env_ && javaString ? contentOf(env_, static_cast<jstring>(javaString)) : std::string();
}

jobject Calls::need(jobject value, const char* what) {
    if (!value) fail(std::string(what) + ": nothing came back");
    return ok() ? value : nullptr;
}

}  // namespace gdr::java
