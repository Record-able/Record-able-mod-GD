#pragma once
// Working files, notes, free space, and the way of a finished video into the gallery.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/common.hpp"
#include "core/mp4.hpp"
#include "core/workfiles.hpp"

namespace gdr {

// Working files. File thread, and the publish thread for files that were closed.

// A new, empty file for reading and writing. Fails when the name is taken. Without O_APPEND: Linux would then send every
// overwrite() to the end of the file. After a failed append size() is what fstat64 says, so a part that fitted counts.
Result<std::unique_ptr<File>> createFile(const std::string& path);
Result<std::unique_ptr<File>> openFile(const std::string& path);
// The notes and the list of one folder. Makes the folder. append() opens with O_APPEND, writes all of it and calls fsync;
// list() reads at most 4096 bytes of a note.
std::unique_ptr<WorkDisk> openWorkDisk(const std::string& folder);
// Bytes an app may still write on the disk that holds this path, less than 0 when it cannot be found out.
std::int64_t freeSpace(const std::string& path);

// The gallery. Publish thread.

// Android 8 and 9 without WRITE_EXTERNAL_STORAGE. Any thread that Java knows.
bool storagePermissionMissing();
// Whether a finished video still has to be copied, so that room for a second copy must stay free. True on Android 10, and on
// Android 11 and later after a move has failed in this run of the game. Any thread.
bool savingNeedsCopy();

struct Published {
    enum class Way { moved, copied, kept } way = Way::kept;
    enum class Trouble { none, noPermission, noSpace, refused } trouble = Trouble::none;
    std::string name;                    // as it was saved, perhaps with " (1)"
    std::string path;                    // full path; for copied the folder inside shared storage
    std::string why;                     // for the log
};
// Puts a finished, closed video into Movies/GD Record-able: by rename(), else through MediaStore on Android 10 and later.
// When neither works it goes into keptFolder under its name. A name that is taken gets " (1)", " (2)" and so on, here and
// nowhere else. Never deletes a video that is not safely in its new place, and never replaces another one. Returns as soon as
// the video is in its place and Android was asked to look at it: a few milliseconds for a move.
Published publish(const std::string& file, const std::string& name, const std::string& keptFolder, bool mayMove = true);
// Waits until other apps can see a moved video, for the log only. After the saved event was sent, never while closing.
// Milliseconds, less than 0 when it was not seen in time.
std::int64_t visibleAfter(const std::string& path, Nanos atMost);
// The videos in keptFolder, full paths, oldest first. They are published again at every start of the game.
std::vector<std::string> keptVideos(const std::string& keptFolder);
// Asks Android to look at the newer videos in Movies/GD Record-able again. At every start of the game. Returns how many.
int rescanGallery(std::int64_t notOlderThanSeconds);

}  // namespace gdr
