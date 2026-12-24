#include "android/files.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <jni.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <expected>
#include <filesystem>
#include <format>
#include <span>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>

#include "android/java.hpp"
#include "core/log.hpp"
#include "core/names.hpp"

// Everything with a size or a place in a file uses the functions with 64 in their name. The plain ones end at 2 GB on a 32 bit
// phone.

namespace gdr {

namespace {

using java::Calls;

constexpr std::size_t kMostOfNote = 4096;
constexpr std::string_view kNoteEnd = ".note";
constexpr std::string_view kVideoEnd = ".mp4";

constexpr int kAndroid10 = 29;
constexpr const char* kSaveThread = "gdr-save";    // the publish thread
constexpr int kMostNumber = 99;                    // as in "name (99).mp4"
constexpr std::size_t kCopyBlock = 1 << 20;
constexpr std::int64_t kFreeAfterCopy = 50 << 20;  // Android itself needs room while there are two copies of the video
constexpr const char* kVideoType = "video/mp4";
constexpr Nanos kLookEvery = 50 * kMillisecond;

constinit std::atomic<bool> g_moveFailed = false;

std::string failure(std::string_view doing, std::string_view path, int error) {
    return std::format("{} {}: {} ({})", doing, path, std::strerror(error), error);
}

// Closes itself.
class Descriptor {
public:
    explicit Descriptor(int number) : number_(number) {}
    ~Descriptor() {
        if (number_ >= 0) close(number_);
    }
    Descriptor(Descriptor&& other) noexcept : number_(std::exchange(other.number_, -1)) {}
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
    explicit operator bool() const { return number_ >= 0; }
    int get() const { return number_; }

private:
    int number_;
};

// Calls it again when a signal came in between.
template <class Call>
auto untilDone(Call call) {
    for (;;) {
        const auto result = call();
        if (result >= 0 || errno != EINTR) return result;
    }
}

// `write` puts some of the bytes somewhere and gives back how many. False: errno says why.
template <class Write>
bool writeAll(ByteView data, Write write) {
    while (!data.empty()) {
        const ssize_t written = untilDone([&] { return write(data); });
        if (written == 0) errno = EIO;  // a full disk is reported as an error, so this must never be
        if (written <= 0) return false;
        data = data.subspan(static_cast<std::size_t>(written));
    }
    return true;
}

Status makeFolder(const std::string& folder) {
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    if (error) return std::unexpected(failure("making", folder, error.value()));
    return {};
}

struct Entry {
    std::string name;
    std::int64_t size = 0;
    timespec changed{};
};
// The files of a folder, without what else is in there. Empty when there is no such folder. A file that cannot be looked at is an
// error: taken for an empty one, it would be deleted.
Result<std::vector<Entry>> filesIn(const std::string& folder) {
    std::vector<Entry> files;
    DIR* const listing = opendir(folder.c_str());
    if (!listing) {
        if (errno == ENOENT) return files;
        return std::unexpected(failure("listing", folder, errno));
    }
    int error = 0;
    for (;;) {
        errno = 0;
        const dirent* const entry = readdir(listing);
        if (!entry) {
            error = errno;
            break;
        }
        struct stat64 info {};
        if (fstatat64(dirfd(listing), entry->d_name, &info, AT_SYMLINK_NOFOLLOW) != 0) {
            if (errno == ENOENT) continue;  // gone in the meantime
            error = errno;
            break;
        }
        if (S_ISREG(info.st_mode)) files.push_back({entry->d_name, info.st_size, info.st_mtim});
    }
    closedir(listing);
    if (error != 0) return std::unexpected(failure("listing", folder, error));
    return files;
}

class PosixFile final : public File {
public:
    PosixFile(Descriptor file, std::int64_t size, std::string path) : file_(std::move(file)), size_(size), path_(std::move(path)) {}

    Status append(ByteView data) override {
        Status written = write(size_, data);
        if (written) {
            size_ += static_cast<std::int64_t>(data.size());
        } else if (struct stat64 info {}; fstat64(file_.get(), &info) == 0) {
            size_ = info.st_size;
        }
        return written;
    }

    Status overwrite(std::int64_t at, ByteView data) override {
        if (at < 0 || at > size_ || static_cast<std::int64_t>(data.size()) > size_ - at) {
            return std::unexpected(std::format("overwriting {}: {} bytes at {} are outside of it", path_, data.size(), at));
        }
        return write(at, data);
    }

    Status read(std::int64_t at, std::span<std::uint8_t> into) override {
        while (!into.empty()) {
            const ssize_t got = untilDone([&] { return pread64(file_.get(), into.data(), into.size(), at); });
            if (got < 0) return std::unexpected(failure("reading", path_, errno));
            if (got == 0) return std::unexpected(std::format("reading {}: it ends at {}", path_, size_));
            into = into.subspan(static_cast<std::size_t>(got));
            at += got;
        }
        return {};
    }

    Status truncate(std::int64_t size) override {
        if (untilDone([&] { return ftruncate64(file_.get(), size); }) != 0) return std::unexpected(failure("shortening", path_, errno));
        size_ = size;
        return {};
    }

    Status sync() override {
        if (untilDone([&] { return fdatasync(file_.get()); }) != 0) return std::unexpected(failure("flushing", path_, errno));
        return {};
    }

    std::int64_t size() const override { return size_; }

private:
    Status write(std::int64_t at, ByteView data) {
        const bool all = writeAll(data, [&](ByteView rest) {
            const ssize_t written = pwrite64(file_.get(), rest.data(), rest.size(), at);
            if (written > 0) at += written;
            return written;
        });
        if (!all) return std::unexpected(failure("writing", path_, errno));
        return {};
    }

    Descriptor file_;
    std::int64_t size_;
    std::string path_;
};

// Has no state but the folder's name and one flag, so two threads may use it at once.
class PosixWorkDisk final : public WorkDisk {
public:
    explicit PosixWorkDisk(std::string folder) : folder_(std::move(folder)) { (void)logged(makeFolder(folder_)); }

    Result<std::vector<DiskFile>> list() override {
        const auto entries = filesIn(folder_);
        if (!entries) return std::unexpected(entries.error());
        std::vector<DiskFile> files;
        for (const Entry& entry : *entries) {
            files.push_back({entry.name, static_cast<std::uint64_t>(entry.size), entry.name.ends_with(kNoteEnd) ? note(entry.name) : ""});
        }
        return files;
    }

    Status append(const std::string& name, std::string_view text) override { return logged(add(pathOf(name), text)); }
    Status remove(const std::string& name) override { return logged(unlinkFile(pathOf(name))); }

private:
    static Status logged(Status status) {
        if (!status) writeLog(LogLevel::error, "working folder: " + status.error());
        return status;
    }

    std::string pathOf(const std::string& name) const { return folder_ + "/" + name; }

    Status add(const std::string& path, std::string_view text) {
        const auto openNote = [&] { return Descriptor(open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0660)); };
        Descriptor file = openNote();
        if (!file && errno == ENOENT) {  // the player can delete the folder while the game runs
            if (Status made = makeFolder(folder_); !made) return made;
            return addTo(openNote(), path, text);
        }
        return addTo(std::move(file), path, text);
    }

    Status addTo(Descriptor file, const std::string& path, std::string_view text) {
        struct stat64 before {};
        if (!file || fstat64(file.get(), &before) != 0) return std::unexpected(failure("opening", path, errno));
        const ByteView data(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
        if (!writeAll(data, [&](ByteView rest) { return ::write(file.get(), rest.data(), rest.size()); })) {
            return std::unexpected(failure("writing", path, errno));
        }
        if (untilDone([&] { return fsync(file.get()); }) != 0) return std::unexpected(failure("flushing", path, errno));
        // A new file can be on the disk while its name in the folder is not yet.
        if (before.st_size == 0) flushFolder();
        return {};
    }

    Status unlinkFile(const std::string& path) {
        if (unlink(path.c_str()) == 0) flushFolder();
        else if (errno != ENOENT) return std::unexpected(failure("removing", path, errno));
        return {};
    }

    // Never an error. A power cut right afterwards could cost a name in the folder, but with an error here a phone whose storage
    // answers something odd would never record at all.
    void flushFolder() {
        const Descriptor folder(open(folder_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (folder && untilDone([&] { return fsync(folder.get()); }) == 0) return;
        const int error = errno;
        if (error == EINVAL || error == ENOSYS || error == ENOTSUP) return;  // this file system cannot do it
        if (!told_.exchange(true)) writeLog(LogLevel::warn, "working folder: " + failure("flushing", folder_, error));
    }

    // Empty when it cannot be read: a video beside a note without content is saved, but one beside half a note could be deleted.
    std::string note(const std::string& name) {
        const std::string path = pathOf(name);
        const Descriptor file(open(path.c_str(), O_RDONLY | O_CLOEXEC));
        if (!file) {
            (void)logged(std::unexpected(failure("opening", path, errno)));
            return {};
        }
        std::string text(kMostOfNote, '\0');
        std::size_t length = 0;
        while (length < text.size()) {
            const ssize_t got = untilDone([&] { return ::read(file.get(), text.data() + length, text.size() - length); });
            if (got < 0) {
                (void)logged(std::unexpected(failure("reading", path, errno)));
                return {};
            }
            if (got == 0) break;
            length += static_cast<std::size_t>(got);
        }
        text.resize(length);
        return text;
    }

    std::string folder_;
    std::atomic<bool> told_ = false;  // that the folder cannot be flushed. It would be the same line for every note
};

Result<std::unique_ptr<File>> fileFrom(Descriptor file, std::string_view doing, const std::string& path) {
    struct stat64 info {};
    if (!file || fstat64(file.get(), &info) != 0) return std::unexpected(failure(doing, path, errno));
    return std::make_unique<PosixFile>(std::move(file), info.st_size, path);
}

void warn(const std::string& what) { writeLog(LogLevel::warn, "gallery: " + what); }

std::string lastPart(const std::string& path) { return path.substr(path.rfind('/') + 1); }
std::string folderOf(const std::string& path) { return path.substr(0, path.rfind('/')); }
std::string withoutSlash(std::string folder) {
    while (folder.ends_with('/')) folder.pop_back();
    return folder;
}

std::string insideStorage() { return std::format("Movies/{}", kAppName); }

Result<std::string> galleryFolder(JNIEnv* env) {
    Calls java(env);
    const jobject movies = java.callStatic(
        "android/os/Environment.getExternalStoragePublicDirectory(Ljava/lang/String;)Ljava/io/File;", java.text("Movies"));
    const std::string path = java.read(java.call(movies, "java/io/File.getAbsolutePath()Ljava/lang/String;"));
    if (!java.ok()) return std::unexpected(java.error());
    return std::format("{}/{}", path, kAppName);
}

// Moves a file into a folder under the first name that is free: "a.mp4", "a (1).mp4", "a (2).mp4". rename() replaces what is there
// without a word, and Android 11 refuses every flag of renameat2(), so the name has to be looked for before.
Result<std::string> moveInto(const std::string& folder, const std::string& file, const std::string& name) {
    if (Status made = makeFolder(folder); !made) return std::unexpected(made.error());
    const std::size_t dot = std::min(name.rfind('.'), name.size());
    for (int number = 0; number <= kMostNumber; number += 1) {
        const std::string addition = number == 0 ? "" : std::format(" ({})", number);
        const std::string path = folder + "/" + name.substr(0, dot) + addition + name.substr(dot);
        struct stat64 info {};
        if (lstat64(path.c_str(), &info) == 0) continue;
        if (errno != ENOENT) return std::unexpected(failure("looking at", path, errno));
        if (rename(file.c_str(), path.c_str()) != 0) return std::unexpected(failure("moving to", path, errno));
        return path;
    }
    return std::unexpected(std::format("no free name for {} in {}", name, folder));
}

// Calls::texts() is for a number that is known beforehand. A path never holds a zero, so that one can stand between two of them.
jobjectArray listOf(Calls& java, const std::vector<std::string>& paths) {
    const std::string_view between("\0", 1);
    std::string all;
    for (const std::string& path : paths) all.append(all.empty() ? "" : between).append(path);
    return java.call<jobjectArray>(java.text(all), "java/lang/String.split(Ljava/lang/String;)[Ljava/lang/String;", java.text(between));
}

// Returns at once. Without it no other app sees a moved video: Android marks files made by path as pending until it looked at them.
// One call for all of them, because each one makes a connection to Android's scanner.
bool askForScan(JNIEnv* env, const std::vector<std::string>& videos) {
    Calls java(env);
    java.callStatic<void>(
        "android/media/MediaScannerConnection.scanFile(Landroid/content/Context;[Ljava/lang/String;[Ljava/lang/String;Landroid/media/MediaScannerConnection$OnScanCompletedListener;)V",
        java::context(), listOf(java, videos), listOf(java, std::vector<std::string>(videos.size(), kVideoType)), nullptr);
    if (!java.ok()) warn(java.error());
    return java.ok();
}

// The way through MediaStore, which needs no permission from Android 10 on.

jobject contentResolver(Calls& java) {
    return java.call(java::context(), "android/content/Context.getContentResolver()Landroid/content/ContentResolver;");
}

jobject allVideos(Calls& java) {
    const char* const volume = java::sdk() >= kAndroid10 ? "external_primary" : "external";
    return java.callStatic("android/provider/MediaStore$Video$Media.getContentUri(Ljava/lang/String;)Landroid/net/Uri;", java.text(volume));
}

void put(Calls& java, jobject values, std::string_view key, std::string_view text) {
    java.call<void>(values, "android/content/ContentValues.put(Ljava/lang/String;Ljava/lang/String;)V", java.text(key), java.text(text));
}

void putPending(Calls& java, jobject values, bool pending) {
    const jobject number = java.callStatic("java/lang/Integer.valueOf(I)Ljava/lang/Integer;", jint(pending));
    java.call<void>(values, "android/content/ContentValues.put(Ljava/lang/String;Ljava/lang/Integer;)V", java.text("is_pending"), number);
}

jobject query(Calls& java, jobject from, jobjectArray columns, jobject where, jobject arguments) {
    return java.call(
        contentResolver(java),
        "android/content/ContentResolver.query(Landroid/net/Uri;[Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;Ljava/lang/String;)Landroid/database/Cursor;",
        from, columns, where, arguments, nullptr);
}

// With a Calls of its own, so that it is closed after a failure too.
void closeCursor(JNIEnv* env, jobject cursor) {
    if (!cursor) return;
    Calls java(env);
    java.call<void>(cursor, "android/database/Cursor.close()V");
}

struct NotCopied {
    Published::Trouble trouble = Published::Trouble::refused;
    std::string why;
};

NotCopied diskTrouble(std::string_view doing, std::string_view path, int error) {
    const bool full = error == ENOSPC || error == EDQUOT;
    return {full ? Published::Trouble::noSpace : Published::Trouble::refused, failure(doing, path, error)};
}

// Returns when all of it is on the disk.
std::expected<void, NotCopied> copyBytes(const std::string& from, std::int64_t size, int to) {
    const Descriptor source(open(from.c_str(), O_RDONLY | O_CLOEXEC));
    if (!source) return std::unexpected(diskTrouble("opening", from, errno));
    Bytes block(kCopyBlock);
    for (std::int64_t done = 0; done < size;) {
        const ssize_t got = untilDone([&] { return ::read(source.get(), block.data(), block.size()); });
        if (got < 0) return std::unexpected(diskTrouble("reading", from, errno));
        if (got == 0) return std::unexpected(NotCopied{.why = std::format("reading {}: it ends at {} of {}", from, done, size)});
        const ByteView data(block.data(), static_cast<std::size_t>(got));
        if (!writeAll(data, [&](ByteView rest) { return ::write(to, rest.data(), rest.size()); })) {
            return std::unexpected(diskTrouble("writing the copy of", from, errno));
        }
        done += got;
    }
    if (untilDone([&] { return fsync(to); }) != 0) return std::unexpected(diskTrouble("flushing the copy of", from, errno));
    return {};
}

// Fills the new item and shows it to other apps.
std::expected<void, NotCopied> fillItem(JNIEnv* env, jobject resolver, jobject item, const std::string& from, std::int64_t size) {
    Calls java(env);
    const jobject opened = java.need(
        java.call(resolver, "android/content/ContentResolver.openFileDescriptor(Landroid/net/Uri;Ljava/lang/String;)Landroid/os/ParcelFileDescriptor;",
                  item, java.text("w")),
        "ContentResolver.openFileDescriptor");
    const jint number = java.call<jint>(opened, "android/os/ParcelFileDescriptor.detachFd()I");
    if (!java.ok()) return std::unexpected(NotCopied{.why = java.error()});
    {
        const Descriptor target(number);  // ours from now on, Java does not close it any more
        if (auto copied = copyBytes(from, size, target.get()); !copied) return copied;
    }
    const jobject done = java.make("android/content/ContentValues.<init>()V");
    putPending(java, done, false);
    const jint changed = java.call<jint>(
        resolver, "android/content/ContentResolver.update(Landroid/net/Uri;Landroid/content/ContentValues;Ljava/lang/String;[Ljava/lang/String;)I",
        item, done, nullptr, nullptr);
    if (java.ok() && changed != 1) java.fail(std::format("ContentResolver.update: {} rows changed", changed));
    if (!java.ok()) return std::unexpected(NotCopied{.why = java.error()});
    return {};
}

// The name that MediaStore gave it, which has a number when the wanted one was taken. Empty when it does not say.
std::string nameOf(JNIEnv* env, jobject item) {
    Calls java(env);
    const jobject row = java.need(query(java, item, java.texts({"_display_name"}), nullptr, nullptr), "ContentResolver.query");
    if (!java.call<bool>(row, "android/database/Cursor.moveToFirst()Z")) java.fail("Cursor.moveToFirst: no row");
    const std::string name = java.read(java.call(row, "android/database/Cursor.getString(I)Ljava/lang/String;", jint(0)));
    closeCursor(env, row);
    if (name.empty()) warn("the copy's own name is not known: " + (java.ok() ? "it is empty" : java.error()));
    return name;
}

// Gives back the name in the gallery. The file itself stays.
std::expected<std::string, NotCopied> copyIntoGallery(JNIEnv* env, const std::string& file, std::int64_t size, const std::string& name) {
    Calls java(env);
    const jobject resolver = contentResolver(java);
    const jobject values = java.make("android/content/ContentValues.<init>()V");
    put(java, values, "_display_name", name);
    put(java, values, "mime_type", kVideoType);
    put(java, values, "relative_path", insideStorage());
    putPending(java, values, true);
    const jobject item = java.need(
        java.call(resolver, "android/content/ContentResolver.insert(Landroid/net/Uri;Landroid/content/ContentValues;)Landroid/net/Uri;",
                  allVideos(java), values),
        "ContentResolver.insert");
    if (!item) return std::unexpected(NotCopied{.why = java.error()});
    if (auto filled = fillItem(env, resolver, item, file, size); !filled) {
        Calls undo(env);
        undo.call<jint>(resolver, "android/content/ContentResolver.delete(Landroid/net/Uri;Ljava/lang/String;[Ljava/lang/String;)I", item,
                        nullptr, nullptr);
        if (!undo.ok()) warn(undo.error() + ", so half a copy stays hidden until Android removes it");
        return std::unexpected(filled.error());
    }
    const std::string given = nameOf(env, item);
    return given.empty() ? name : given;
}

// Whether other apps see the video at this path. An error when Android does not answer.
Result<bool> isVisible(JNIEnv* env, const std::string& path) {
    Calls java(env);
    const bool marksPending = java::sdk() >= kAndroid10;
    const jobjectArray columns = marksPending ? java.texts({"_id", "is_pending"}) : java.texts({"_id"});
    const jobject row = query(java, allVideos(java), columns, java.text("_data=?"), java.texts({path}));
    bool visible = row && java.call<bool>(row, "android/database/Cursor.moveToFirst()Z");
    if (visible && marksPending) visible = java.call<jint>(row, "android/database/Cursor.getInt(I)I", jint(1)) == 0;
    closeCursor(env, row);
    if (!java.ok()) return std::unexpected(java.error());
    return visible;
}

std::string tookSince(Nanos start) { return std::format("took {:.1f} ms", static_cast<double>(steadyNow() - start) / kMillisecond); }

}  // namespace

Result<std::unique_ptr<File>> createFile(const std::string& path) {
    return fileFrom(Descriptor(open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0660)), "creating", path);
}

Result<std::unique_ptr<File>> openFile(const std::string& path) {
    return fileFrom(Descriptor(open(path.c_str(), O_RDWR | O_CLOEXEC)), "opening", path);
}

std::unique_ptr<WorkDisk> openWorkDisk(const std::string& folder) { return std::make_unique<PosixWorkDisk>(withoutSlash(folder)); }

std::int64_t freeSpace(const std::string& path) {
    struct statvfs info {};
    if (statvfs(path.c_str(), &info) != 0) return -1;
    return static_cast<std::int64_t>(info.f_bavail) * static_cast<std::int64_t>(info.f_frsize);
}

bool storagePermissionMissing() {
    if (java::sdk() == 0 || java::sdk() >= kAndroid10) return false;
    const java::Attached thread(nullptr);  // known to Java already, and keeps its name
    Calls java(thread.env());
    const jint answer = java.call<jint>(java::context(), "android/content/Context.checkSelfPermission(Ljava/lang/String;)I",
                                        java.text("android.permission.WRITE_EXTERNAL_STORAGE"));
    if (!java.ok()) warn(java.error());
    return java.ok() && answer != 0;  // 0 is PERMISSION_GRANTED
}

bool savingNeedsCopy() { return java::sdk() == kAndroid10 || (java::sdk() > kAndroid10 && g_moveFailed); }

Published publish(const std::string& file, const std::string& name, const std::string& keptFolder, bool mayMove) {
    const java::Attached thread(kSaveThread);
    JNIEnv* const env = thread.env();
    const Nanos start = steadyNow();
    Published result;
    result.name = lastPart(file);
    result.path = file;
    struct stat64 info {};
    if (stat64(file.c_str(), &info) != 0) {
        result.trouble = Published::Trouble::refused;
        result.why = failure("looking at", file, errno);
        return result;
    }

    if (mayMove) {
        const auto folder = galleryFolder(env);
        const auto moved = folder ? moveInto(*folder, file, name) : folder;
        if (moved) {
            writeLog(LogLevel::info, std::format("gallery: moving {} {}", lastPart(*moved), tookSince(start)));
            askForScan(env, {*moved});
            result.way = Published::Way::moved;
            result.path = *moved;
            result.name = lastPart(*moved);
            return result;
        }
        g_moveFailed = true;
        result.why = moved.error();
    } else {
        result.why = "told not to move";
    }

    result.trouble = storagePermissionMissing() ? Published::Trouble::noPermission : Published::Trouble::refused;
    if (java::sdk() >= kAndroid10) {
        const std::int64_t room = freeSpace(file);
        if (room >= 0 && room < info.st_size + kFreeAfterCopy) {
            result.trouble = Published::Trouble::noSpace;
            result.why += std::format("; a copy needs {} bytes, free are {}", info.st_size, room);
        } else if (const auto given = copyIntoGallery(env, file, info.st_size, name)) {
            writeLog(LogLevel::info, std::format("gallery: copying the {} bytes of {} {}", info.st_size, *given, tookSince(start)));
            // The copy is on the disk and in the gallery, so ours may go. Should it stay, there will be a second copy, but no loss.
            if (unlink(file.c_str()) != 0) warn(failure("removing", file, errno));
            result.way = Published::Way::copied;
            result.trouble = Published::Trouble::none;
            result.path = insideStorage() + "/" + *given;
            result.name = *given;
            return result;
        } else {
            result.trouble = given.error().trouble;
            result.why += "; " + given.error().why;
        }
    }

    const std::string waiting = withoutSlash(keptFolder);
    if (folderOf(file) == waiting) return result;
    if (const auto kept = moveInto(waiting, file, name)) {
        result.path = *kept;
        result.name = lastPart(*kept);
    } else {
        result.why += "; " + kept.error();
    }
    return result;
}

std::int64_t visibleAfter(const std::string& path, Nanos atMost) {
    const java::Attached thread(kSaveThread);
    const Nanos start = steadyNow();
    for (;;) {
        const auto visible = isVisible(thread.env(), path);
        const Nanos passed = steadyNow() - start;
        if (!visible) {
            warn(visible.error());
            return -1;
        }
        if (*visible) return passed / kMillisecond;
        if (passed >= atMost) return -1;
        std::this_thread::sleep_for(std::chrono::nanoseconds(std::min(kLookEvery, atMost - passed)));
    }
}

std::vector<std::string> keptVideos(const std::string& keptFolder) {
    const std::string folder = withoutSlash(keptFolder);
    auto files = filesIn(folder);
    if (!files) {
        warn(files.error());
        return {};
    }
    std::ranges::sort(*files, {}, [](const Entry& file) { return std::tie(file.changed.tv_sec, file.changed.tv_nsec, file.name); });
    std::vector<std::string> videos;
    for (const Entry& file : *files) {
        if (file.name.ends_with(kVideoEnd)) videos.push_back(folder + "/" + file.name);
    }
    return videos;
}

int rescanGallery(std::int64_t notOlderThanSeconds) {
    const java::Attached thread(kSaveThread);
    const auto folder = galleryFolder(thread.env());
    const auto files = folder ? filesIn(*folder) : std::unexpected(folder.error());
    if (!files) {
        warn(files.error());
        return 0;
    }
    const std::int64_t now = std::time(nullptr);
    std::vector<std::string> videos;
    for (const Entry& file : *files) {
        const bool hidden = file.name.starts_with('.');  // MediaStore's own, still being written
        if (hidden || !file.name.ends_with(kVideoEnd) || now - file.changed.tv_sec > notOlderThanSeconds) continue;
        videos.push_back(*folder + "/" + file.name);
    }
    return !videos.empty() && askForScan(thread.env(), videos) ? static_cast<int>(videos.size()) : 0;
}

}  // namespace gdr
