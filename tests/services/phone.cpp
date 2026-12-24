#include "services/phone.hpp"

#include <sched.h>
#include <sys/mount.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <mutex>
#include <sstream>
#include <string_view>
#include <utility>

#include "android/java.hpp"
#include "core/log.hpp"

namespace gdr::test {

namespace {

namespace fs = std::filesystem;

constexpr const char* kPhone = "gdr/Phone";
JavaVM* g_vm = nullptr;
JNIEnv* g_env = nullptr;

std::mutex g_mutex;  // for all below
std::string g_log;
std::vector<std::string> g_flushed;
int g_flushError = 0;
std::string g_flushPath;

[[noreturn]] void stop(const std::string& why) {
    std::printf("the test itself: %s\n", why.c_str());
    std::fflush(stdout);
    std::_Exit(3);
}

// A static method of the Java side, with texts only. Not through java::Calls, which is what is tested here.
jobject invoke(const char* method, const char* signature, std::initializer_list<jobject> arguments) {
    g_env->PushLocalFrame(16);
    const jclass type = g_env->FindClass(kPhone);
    const jmethodID id = type ? g_env->GetStaticMethodID(type, method, signature) : nullptr;
    if (!id) stop(std::string("no ") + method);
    std::vector<jvalue> values;
    for (const jobject argument : arguments) values.push_back({.l = argument});
    jobject result = nullptr;
    if (std::string_view(signature).ends_with(")V")) g_env->CallStaticVoidMethodA(type, id, values.data());
    else result = g_env->CallStaticObjectMethodA(type, id, values.data());
    if (g_env->ExceptionCheck()) {
        g_env->ExceptionDescribe();
        stop(std::string(method) + " failed");
    }
    return g_env->PopLocalFrame(result);
}

std::string textOf(jobject text) {
    const auto string = static_cast<jstring>(text);
    const char* chars = g_env->GetStringUTFChars(string, nullptr);
    std::string copy = chars;
    g_env->ReleaseStringUTFChars(string, chars);
    g_env->DeleteLocalRef(text);
    return copy;
}

void invoke(const char* method, const std::string& text) {
    const jobject argument = g_env->NewStringUTF(text.c_str());
    invoke(method, "(Ljava/lang/String;)V", {argument});
    g_env->DeleteLocalRef(argument);
}

int flush(int file, long call) {
    char path[4096] = {};
    if (readlink(("/proc/self/fd/" + std::to_string(file)).c_str(), path, sizeof path - 1) < 0) stop("what is flushed here?");
    {
        const std::lock_guard lock(g_mutex);
        g_flushed.emplace_back(path);
        if (g_flushError != 0 && (g_flushPath.empty() || g_flushPath == path)) {
            errno = g_flushError;
            return -1;
        }
    }
    return static_cast<int>(syscall(call, file));
}

}  // namespace

void startJava() {
    // The disks that a test makes belong to this program alone, so none is left behind when it crashes.
    if (unshare(CLONE_NEWNS) != 0 || mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0) {
        stop(std::string("cannot make disks, run it as root: ") + std::strerror(errno));
    }
    std::string classes = "-Djava.class.path=" GDR_STAND_INS;
    std::string checks = "-Xcheck:jni";
    std::string open = "--add-opens=java.base/java.io=ALL-UNNAMED";  // for the stand-in of ParcelFileDescriptor
    std::string memory = "-Xmx64m";
    JavaVMOption options[] = {{classes.data(), nullptr}, {checks.data(), nullptr}, {open.data(), nullptr}, {memory.data(), nullptr}};
    JavaVMInitArgs arguments{JNI_VERSION_1_8, static_cast<jint>(std::size(options)), options, JNI_FALSE};
    if (JNI_CreateJavaVM(&g_vm, reinterpret_cast<void**>(&g_env), &arguments) != JNI_OK) stop("no JVM");
}

JavaVM* vm() { return g_vm; }
JNIEnv* env() { return g_env; }

Phone::Phone(int sdk) {
    char folder[] = "/tmp/gdr-services-XXXXXX";
    if (!mkdtemp(folder)) stop("no folder to work in");
    root = folder;
    gallery = root + kGallery;
    work = root + "/Android/unfinished";
    kept = root + "/Android/videos";
    fs::create_directories(work);
    invoke("reset", root);
    heard();
    flushed();
    failFlush(0);
    setLogSink([](LogLevel level, std::string_view line) {
        const std::lock_guard lock(g_mutex);
        if (level >= LogLevel::warn) g_log += "! ";
        g_log.append(line).append("\n");
    });
    changeSdk(sdk);
}

Phone::~Phone() {
    setLogSink(nullptr);
    java::forget();
    std::error_code ignored;
    fs::remove_all(root, ignored);
}

void Phone::set(const char* field, const std::string& value) {
    const jobject name = g_env->NewStringUTF(field);
    const jobject text = g_env->NewStringUTF(value.c_str());
    invoke("set", "(Ljava/lang/String;Ljava/lang/String;)V", {name, text});
    g_env->DeleteLocalRef(name);
    g_env->DeleteLocalRef(text);
}

std::string Phone::get(const char* field) {
    const jobject name = g_env->NewStringUTF(field);
    std::string value = textOf(invoke("get", "(Ljava/lang/String;)Ljava/lang/String;", {name}));
    g_env->DeleteLocalRef(name);
    return value;
}

void Phone::openWay(const char* way) { invoke("open", way); }
void Phone::addEncoder(const std::string& facts) { invoke("addEncoder", facts); }

std::string Phone::kindOf(jobject context) {
    return textOf(invoke("kindOf", "(Ljava/lang/Object;)Ljava/lang/String;", {context}));
}

void Phone::changeSdk(int sdk) {
    set("android.os.Build$VERSION.SDK_INT", std::to_string(sdk));
    openWay("ActivityThread");
    java::forget();
    if (const Status started = java::start(g_vm); !started) stop(started.error());
}

void Phone::failAt(const std::string& call) { set("android.content.ContentResolver.failAt", call); }

std::vector<std::string> Phone::storeCalls() {
    std::istringstream lines(textOf(invoke("takeCalls", "()Ljava/lang/String;", {})));
    std::vector<std::string> calls;
    for (std::string line; std::getline(lines, line);) calls.push_back(line);
    return calls;
}

std::string Phone::storeWords() {
    std::string words;
    for (const std::string& call : storeCalls()) words += (words.empty() ? "" : " ") + call.substr(0, call.find(' '));
    return words;
}

std::string Phone::heard() {
    const std::lock_guard lock(g_mutex);
    return std::exchange(g_log, {});
}

std::string Phone::write(const std::string& path, const std::string& content) {
    std::ofstream file(path, std::ios::binary);
    file << content;
    file.close();
    if (!file) stop("cannot write " + path);
    return path;
}

std::string Phone::content(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    std::ostringstream all;
    all << file.rdbuf();
    return all.str();
}

bool Phone::exists(const std::string& path) { return fs::exists(fs::symlink_status(path)); }

std::vector<std::string> Phone::names(const std::string& folder) {
    std::vector<std::string> all;
    std::error_code none;
    for (const auto& entry : fs::directory_iterator(folder, none)) all.push_back(entry.path().filename());
    std::ranges::sort(all);
    return all;
}

OtherDisk::OtherDisk(std::string path, const char* options) : path_(std::move(path)) {
    fs::create_directories(path_);
    if (mount("tmpfs", path_.c_str(), "tmpfs", 0, options) != 0) stop("no disk at " + path_ + ": " + std::strerror(errno));
}
OtherDisk::~OtherDisk() { umount2(path_.c_str(), MNT_DETACH); }

std::vector<std::string> flushed() {
    const std::lock_guard lock(g_mutex);
    return std::exchange(g_flushed, {});
}

void failFlush(int error, std::string path) {
    const std::lock_guard lock(g_mutex);
    g_flushError = error;
    g_flushPath = std::move(path);
}

}  // namespace gdr::test

// In place of the C library's, so that a test sees what was flushed and can let it fail like a full disk does.
extern "C" int fsync(int file) { return gdr::test::flush(file, SYS_fsync); }
extern "C" int fdatasync(int file) { return gdr::test::flush(file, SYS_fdatasync); }
