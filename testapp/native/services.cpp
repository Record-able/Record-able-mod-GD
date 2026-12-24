#include "services.hpp"

#include <sys/prctl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include "android/encoders.hpp"
#include "android/files.hpp"
#include "android/java.hpp"
#include "core/log.hpp"
#include "core/names.hpp"
#include "core/workfiles.hpp"

namespace gdrtest {

namespace {

using gdr::Result;
using gdr::Status;
using gdr::java::Calls;
using Way = gdr::Published::Way;
using Trouble = gdr::Published::Trouble;

constexpr const char* kPackage = "com.capablecreations.gdrtest";
constexpr int kAndroid10 = 29;
constexpr gdr::Nanos kScanLimit = 20 * gdr::kSecond;  // the emulator is slow

std::unexpected<std::string> no(std::string why) { return std::unexpected(std::move(why)); }

void setThreadName(const char* name) { prctl(PR_SET_NAME, name); }
std::string threadName() {
    char name[16] = {};
    prctl(PR_GET_NAME, name);
    return name;
}

std::string packageName(Calls& java) {
    return java.read(java.call(gdr::java::context(), "android/content/Context.getPackageName()Ljava/lang/String;"));
}

// How many threads Java knows.
Result<int> javaThreads() {
    const gdr::java::Attached thread(nullptr);
    Calls java(thread.env());
    const jobject all = java.callStatic("java/lang/Thread.getAllStackTraces()Ljava/util/Map;");
    const int count = java.call<jint>(all, "java/util/Map.size()I");
    if (!java.ok()) return no(java.error());
    return count;
}

const char* nameOf(Way way) {
    switch (way) {
        case Way::moved: return "moved";
        case Way::copied: return "copied";
        case Way::kept: return "kept";
    }
    return "?";
}
const char* nameOf(Trouble trouble) {
    switch (trouble) {
        case Trouble::none: return "none";
        case Trouble::noPermission: return "noPermission";
        case Trouble::noSpace: return "noSpace";
        case Trouble::refused: return "refused";
    }
    return "?";
}

std::string readFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

// What MediaStore, and with it every gallery, knows about the video at this path.
struct Row {
    std::string name, owner;
    std::int64_t size = 0, milliseconds = 0;
    int pending = 0;
};
Result<Row> askMediaStore(const std::string& path) {
    const gdr::java::Attached thread(nullptr);
    Calls java(thread.env());
    const bool android10 = gdr::java::sdk() >= kAndroid10;
    const jobject resolver = java.call(gdr::java::context(), "android/content/Context.getContentResolver()Landroid/content/ContentResolver;");
    const jobject videos = java.callStatic("android/provider/MediaStore$Video$Media.getContentUri(Ljava/lang/String;)Landroid/net/Uri;",
                                           java.text("external"));
    const jobjectArray columns = android10 ? java.texts({"_display_name", "_size", "duration", "is_pending", "owner_package_name"})
                                           : java.texts({"_display_name", "_size", "duration"});
    const jobject row = java.need(
        java.call(resolver,
                  "android/content/ContentResolver.query(Landroid/net/Uri;[Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;Ljava/lang/String;)Landroid/database/Cursor;",
                  videos, columns, java.text("_data=?"), java.texts({path}), nullptr),
        "ContentResolver.query");
    if (!java.call<bool>(row, "android/database/Cursor.moveToFirst()Z")) java.fail("MediaStore does not know " + path);
    const auto text = [&](int column) {
        return java.read(java.call(row, "android/database/Cursor.getString(I)Ljava/lang/String;", jint(column)));
    };
    const auto number = [&](int column) { return java.call<jlong>(row, "android/database/Cursor.getLong(I)J", jint(column)); };
    Row found;
    found.name = text(0);
    found.size = number(1);
    found.milliseconds = number(2);
    if (android10) {
        found.pending = static_cast<int>(number(3));
        found.owner = text(4);
    }
    java.call<void>(row, "android/database/Cursor.close()V");
    if (!java.ok()) return no(java.error());
    return found;
}

std::string sharedStorage() {
    const gdr::java::Attached thread(nullptr);
    Calls java(thread.env());
    const jobject folder = java.callStatic("android/os/Environment.getExternalStorageDirectory()Ljava/io/File;");
    return java.read(java.call(folder, "java/io/File.getAbsolutePath()Ljava/lang/String;"));
}

// Does with the sample video what the recorder does with a finished recording: a note and a working file, then the gallery.
class GalleryTest {
public:
    GalleryTest(const std::string& what, const Folders& folders, Results& results)
        : results_(results), work_(folders.shared + "/unfinished"), kept_(folders.shared + "/videos"),
          sample_(readFile(folders.shared + "/sample.mp4")), disk_(gdr::openWorkDisk(work_)),
          name_(gdr::videoFileName({.level = "Test " + what, .started = localTime()})) {}

    // A name that is taken gets a number: `addition` is " (1)" for the first of these.
    Status save(Way wanted, bool mayMove, const std::string& addition = "") {
        if (sample_.empty()) return no("there is no sample video");
        const gdr::FileStart start{.id = {.started = localTime(), .number = saved_ += 1}, .level = "Test"};
        const std::string file = work_ + "/" + gdr::workVideoFile(start.id);
        if (Status noted = disk_->append(gdr::workNoteFile(start.id), gdr::noteHead(start)); !noted) return noted;
        if (Status written = write(file); !written) return written;
        std::string name = name_;
        name.insert(name.rfind('.'), addition);
        if (Status done = check(gdr::publish(file, name_, kept_, mayMove), wanted, name); !done) return done;
        if (Status removed = disk_->remove(gdr::workNoteFile(start.id)); !removed) return removed;
        const auto left = disk_->list();
        if (!left) return no(left.error());
        for (const gdr::DiskFile& other : *left) {
            if (file.ends_with(other.name) || other.name == gdr::workNoteFile(start.id)) return no("still in the working folder: " + other.name);
        }
        return {};
    }

    // Every video that had to be kept goes into the gallery now.
    Status saveKept() {
        const auto waiting = gdr::keptVideos(kept_);
        if (waiting.empty()) return no("nothing was kept");
        for (const std::string& file : waiting) {
            const std::string name = file.substr(file.rfind('/') + 1);
            if (Status done = check(gdr::publish(file, name, kept_), Way::moved, name); !done) return done;
        }
        if (!gdr::keptVideos(kept_).empty()) return no("a kept video is still there");
        return {};
    }

private:
    Status write(const std::string& path) const {
        auto file = gdr::createFile(path);
        if (!file) return no(file.error());
        const gdr::ByteView bytes(reinterpret_cast<const std::uint8_t*>(sample_.data()), sample_.size());
        if (Status added = (*file)->append(bytes); !added) return added;
        return (*file)->sync();
    }

    Status check(const gdr::Published& done, Way wanted, const std::string& name) {
        const std::string path = done.path.starts_with('/') ? done.path : sharedStorage() + "/" + done.path;
        gdr::writeLog(gdr::LogLevel::info, std::format("video way={} trouble={} file={}", nameOf(done.way), nameOf(done.trouble), path));
        if (!done.why.empty()) results_.line("why: " + done.why);
        if (done.way != wanted) return no(std::format("the video was {}, not {}", nameOf(done.way), nameOf(wanted)));
        if (done.name != name || !path.ends_with("/" + name)) return no("the name is " + done.name + ", not " + name);
        if (threadName() != "gdr-save") return no("saving has renamed the thread to " + threadName());
        if (readFile(path) != sample_) return no("there is something else in " + path);
        if (wanted == Way::kept) {
            if (done.trouble != Trouble::noPermission || !gdr::storagePermissionMissing()) return no("kept, but not for the missing permission");
            if (path != kept_ + "/" + name) return no("not kept where it should be: " + path);
            return {};
        }
        if (done.trouble != Trouble::none) return no(std::string("in the gallery, and still there was ") + nameOf(done.trouble));
        const std::int64_t waited = gdr::visibleAfter(path, kScanLimit);
        if (waited < 0) return no("other apps cannot see " + path);
        const auto row = askMediaStore(path);
        if (!row) return no(row.error());
        results_.line(std::format("in MediaStore after {} ms: name={} size={} duration={} pending={} owner={}", waited, row->name, row->size,
                                  row->milliseconds, row->pending, row->owner));
        const bool right = row->name == name && row->size == static_cast<std::int64_t>(sample_.size()) && row->pending == 0 &&
                           row->milliseconds >= 5900 && row->milliseconds <= 6100 &&  // the sample has 6 s
                           (gdr::java::sdk() < kAndroid10 || row->owner == kPackage);
        return right ? Status{} : no("MediaStore says something else about " + name);
    }

    Results& results_;
    const std::string work_, kept_, sample_;
    const std::unique_ptr<gdr::WorkDisk> disk_;
    const std::string name_;
    int saved_ = 0;
};

}  // namespace

gdr::LocalTime localTime() {
    const std::time_t now = std::time(nullptr);
    std::tm parts{};
    localtime_r(&now, &parts);
    return {parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday, parts.tm_hour, parts.tm_min, parts.tm_sec};
}

Status tryContext(JavaVM* vm) {
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) return no("the GL thread is not known to Java");
    // Leaves only this way open, or all of them for an empty text.
    const auto open = [&](const char* way) -> Status {
        gdr::java::forget();
        Calls java(env);
        java.callStatic<void>("com/capablecreations/gdrtest/TestActivity.openWay(Ljava/lang/String;)V", java.text(way));
        if (!java.ok()) return no(java.error());
        return gdr::java::start(vm);
    };
    for (const char* way : {"launcher activity", "FMOD", "ActivityThread"}) {
        if (Status started = open(way); !started) return no(std::format("{}: {}", way, started.error()));
        if (std::string_view(gdr::java::contextFrom()) != way) return no(std::format("{}: found by {}", way, gdr::java::contextFrom()));
        Calls java(env);
        const std::string package = packageName(java);
        if (!java.ok() || package != kPackage) return no(std::format("{}: the package is {} {}", way, package, java.error()));
    }
    return open("");
}

Status tryEncoders(const Step& step) {
    const auto encoders = gdr::findEncoders();
    if (encoders.empty() || !encoders.back().name.empty()) return no("the last entry is not Android's own choice");
    std::vector<std::string> names;
    for (const auto& encoder : encoders) names.push_back(encoder.name);
    std::ranges::sort(names);
    if (std::ranges::adjacent_find(names) != names.end()) return no("an encoder is listed twice");

    const std::string wanted = step.value("name", encoders.front().name);
    const auto found = std::ranges::find(encoders, wanted, &gdr::EncoderLimits::name);
    if (wanted.empty() || found == encoders.end()) return no("no encoder " + wanted);
    if (!found->supports) return no(wanted + " cannot be asked about sizes");
    for (const std::string& value : step.values) {
        const bool yes = value.starts_with("yes=");
        if (!yes && !value.starts_with("no=")) continue;
        gdr::Size size;
        int fps = 0;
        std::sscanf(value.c_str() + value.find('=') + 1, "%dx%dx%d", &size.width, &size.height, &fps);
        // As in the recorder: from a thread that Java does not know yet, and that wants to keep its name.
        bool answer = false;
        std::string name;
        std::thread([&] {
            setThreadName("gdr-encoder");
            answer = found->supports(size, fps);
            name = threadName();
        }).join();
        if (answer != yes) return no(std::format("{} says {} to {}", wanted, answer ? "yes" : "no", value));
        if (name != "gdr-encoder") return no("asking an encoder has renamed the thread to " + name);
    }
    return {};
}

Status tryThreads() {
    constexpr int kThreads = 200;
    constexpr const char* kName = "gdr-test";
    const auto before = javaThreads();
    if (!before) return no(before.error());
    std::atomic<int> without = 0, renamed = 0;
    std::vector<std::thread> threads;
    for (int i = 0; i < kThreads; i += 1) {
        threads.emplace_back([&, given = i % 2 == 0 ? kName : nullptr] {
            setThreadName(kName);
            {
                const gdr::java::Attached thread(given);
                Calls java(thread.env());
                if (packageName(java) != kPackage || !java.ok()) without += 1;
                if (threadName() != kName) renamed += 1;
            }
            if (threadName() != kName) renamed += 1;
        });
    }
    for (std::thread& thread : threads) thread.join();
    if (without != 0) return no(std::format("{} threads could not use Java", without.load()));
    if (renamed != 0) return no(std::format("{} times a thread lost its name", renamed.load()));
    // Android's own threads come and go, a few of them. Ours are gone before join() returns, or Java still counts them.
    const auto after = javaThreads();
    if (!after) return no(after.error());
    gdr::writeLog(gdr::LogLevel::info, std::format("threads that Java knows: {} before, {} after", *before, *after));
    if (*after > *before + kThreads / 10) return no(std::format("Java knew {} threads before and {} after", *before, *after));
    return {};
}

Status tryGallery(const std::string& what, const Folders& folders, Results& results) {
    setThreadName("gdr-save");
    const int troubles = results.troubles();
    GalleryTest test(what, folders, results);
    const auto steps = [&]() -> Status {
        if (what == "move") return test.save(Way::moved, true);
        if (what == "copy") return test.save(Way::copied, false);
        if (what == "kept") return test.save(Way::kept, true);
        if (what == "again") return test.saveKept();
        // twice: the same name for all of them, on Android 10 and later in both ways
        if (Status first = test.save(Way::moved, true); !first) return first;
        if (Status second = test.save(Way::moved, true, " (1)"); !second) return second;
        const bool copies = gdr::java::sdk() >= kAndroid10;
        if (copies) {
            if (Status third = test.save(Way::copied, false, " (2)"); !third) return third;
        }
        const int asked = gdr::rescanGallery(3600);
        if (asked < (copies ? 3 : 2)) return no(std::format("only {} videos were scanned again", asked));
        return {};
    };
    if (Status done = steps(); !done) return done;
    // Such as a working folder that cannot be flushed. Nothing here may give a warning.
    if (results.troubles() != troubles) return no("there were warnings");
    return {};
}

}  // namespace gdrtest
