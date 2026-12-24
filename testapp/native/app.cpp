// The native half of the test app: what com.capablecreations.gdrtest.Native calls.
#include <jni.h>

#include <atomic>
#include <string>
#include <utility>

#include "core/log.hpp"
#include "runner.hpp"

namespace {

JavaVM* g_vm = nullptr;
// Never destroyed: its threads run until the process ends, also while exit() runs.
std::atomic<gdrtest::Runner*> g_runner = nullptr;

std::string textOf(JNIEnv* env, jstring text) {
    if (!text) return {};
    const char* chars = env->GetStringUTFChars(text, nullptr);
    std::string copy = chars;
    env->ReleaseStringUTFChars(text, chars);
    return copy;
}

}  // namespace

#define NATIVE(name) extern "C" JNIEXPORT void JNICALL Java_com_capablecreations_gdrtest_Native_##name

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*) {
    g_vm = vm;
    return JNI_VERSION_1_6;
}

NATIVE(open)(JNIEnv* env, jclass, jstring shared, jstring internal) {
    if (g_runner) return g_runner.load()->newActivity();  // made anew in the same process
    g_runner = new gdrtest::Runner(g_vm, {.shared = textOf(env, shared), .internal = textOf(env, internal)});
    gdr::setLogSink([](gdr::LogLevel level, std::string_view line) { g_runner.load()->results().hear(level, line); });
}

NATIVE(command)(JNIEnv* env, jclass, jstring run, jstring plan, jstring switches) {
    g_runner.load()->command(textOf(env, run), textOf(env, plan), textOf(env, switches));
}

NATIVE(skip)(JNIEnv* env, jclass, jstring why) { g_runner.load()->skip(textOf(env, why)); }
NATIVE(focus)(JNIEnv*, jclass, jboolean has) { g_runner.load()->focus(has == JNI_TRUE); }
NATIVE(newContext)(JNIEnv*, jclass) { g_runner.load()->newContext(); }
NATIVE(resized)(JNIEnv*, jclass, jint width, jint height) { g_runner.load()->resized({width, height}); }
NATIVE(frame)(JNIEnv*, jclass) { g_runner.load()->frame(); }
NATIVE(pause)(JNIEnv*, jclass) { g_runner.load()->pause(); }
NATIVE(resume)(JNIEnv*, jclass) { g_runner.load()->resume(); }
NATIVE(away)(JNIEnv*, jclass) { g_runner.load()->away(); }
