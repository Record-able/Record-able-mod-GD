#pragma once
// The working folder: the names of unfinished files, the note beside each video, and what happens
// to the files a crash left behind. The bytes of a video are the business of mp4.hpp and segments.hpp.
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/common.hpp"
#include "core/names.hpp"

namespace gdr {

enum class Mode : std::uint8_t { byHand, automatic };

// One video in the working folder. The parts of one attempt differ only in `part`.
struct WorkId {
    LocalTime started{};       // when the recording or the whole attempt began, the same for every part
    Mode mode = Mode::byHand;
    int number = 1;            // counts up for every recording or attempt while the game runs
    int part = 1;              // 2 and more: went on after the app was in the background
    bool operator==(const WorkId&) const = default;
};
bool sameRecording(const WorkId& a, const WorkId& b);  // equal but for the part
bool earlier(const WorkId& a, const WorkId& b);        // by time, mode, number, part

std::string workVideoFile(const WorkId& id);  // "20261222-153012-a0007-p1.mp4.work"
std::string workNoteFile(const WorkId& id);   // "20261222-153012-a0007-p1.note"

struct WorkName {
    WorkId id{};
    bool note = false;  // false: it is the video
};
// Nothing for files that are not ours. Those are never touched.
std::optional<WorkName> readWorkName(std::string_view fileName);

// Orders from the game part to the recorder.
struct FileStart {
    WorkId id{};
    std::string level{};  // as the game gives it, empty in menus
    bool operator==(const FileStart&) const = default;
};
enum class FileEnd : std::uint8_t {
    keep,  // the recording is over and wanted: save all its parts
    drop,  // the recording is over and not wanted: delete all its parts without a message
    hold,  // only this part is over: it waits in the working folder for the fate of the attempt
};
// Carried out from top to bottom. When no file runs afterwards, the recorder closes its encoder.
struct FileOrder {
    struct Mark {
        WorkId id{};  // the newest part
        Verdict verdict{};
        bool operator==(const Mark&) const = default;
    };
    struct End {
        WorkId id{};  // the newest part
        FileEnd how = FileEnd::keep;
        bool operator==(const End&) const = default;
    };
    std::optional<Mark> mark{};        // the game counted this attempt: into its note, on the disk, now
    std::optional<End> end{};          // its last picture is the last one copied before this order
    std::optional<FileStart> start{};  // its first picture is the next one copied after this order
    bool operator==(const FileOrder&) const = default;
    bool empty() const { return !mark && !end && !start; }  // nothing to tell the recorder
};

// The note beside a video.
struct Note {
    WorkId id{};
    std::string level{};               // already through cleanLevelName, so it never holds a line end
    std::optional<Verdict> verdict{};  // only for automatic files
    int tries = 0;                     // how many starts of the game have already tried to save the file
    bool operator==(const Note&) const = default;
};
// A note only grows. Every change is one whole line at its end, so a crash can cost the last line
// but never an earlier one.
std::string noteHead(const FileStart& file);  // the first three lines, written before the video exists
std::string noteVerdictLine(Verdict verdict);
std::string_view noteTryLine();
// For a video that no start can save, once the player has been told where it is: with these lines, after that of countTry(), the next
// starts leave it alone.
std::string noteLeaveLines();
// Nothing when the head is broken or belongs to another file. A last line without its line end does
// not count, unknown lines are skipped, and of several verdicts the highest counts.
std::optional<Note> readNote(const WorkId& id, std::string_view text);

// The next start of the game.
struct DiskFile {
    std::string name{};
    std::uint64_t size = 0;
    std::string text{};  // the whole content, only for names that end in ".note"
};
enum class Care : std::uint8_t {
    finish,  // finish the file in place, then save it
    asIs,    // two starts did not get through finishing: save it unfinished, it plays without its index. If nobody can read it: leave
    leave,   // two more did not get through saving: do not touch it, tell the player once where it is
};
struct Leftover {
    Note note{};  // every part of an attempt carries the verdict and the level name of the whole attempt
    Care care = Care::finish;
    bool operator==(const Leftover&) const = default;
};
struct LeftoverPlan {
    std::vector<Leftover> save{};       // oldest first
    std::vector<std::string> remove{};  // file names in this order, a video always before its note
};
LeftoverPlan planLeftovers(const std::vector<DiskFile>& files);

// The disk as far as the notes need it. The system part implements it for its working folder, the
// tests use one in memory. Safe to use from two threads for two different names.
class WorkDisk {
public:
    virtual ~WorkDisk() = default;
    virtual Result<std::vector<DiskFile>> list() = 0;  // an empty list when there is no folder yet
    // Adds the text at the end, makes the file if needed, and returns when it is safely on the disk.
    virtual Status append(const std::string& name, std::string_view text) = 0;
    virtual Status remove(const std::string& name) = 0;  // a file that is not there is no error
};

struct ReadyVideo {
    Note note{};  // note.id says which files these are
    Care care = Care::finish;
    std::string name{};  // for the gallery: "Stereo Madness 87% 20261222-153012.mp4"
    bool silent = false;  // it should have sound and has none. Not in the note, so not known of a leftover
};

// Whoever saves the leftovers calls this for each of them, right before anything else is done with it: a start of the game that ends
// before its turn has not tried it. On an error nothing may be done with the video at this start, as with Care::leave: without the line
// it is not safe from the next crash, nor the game from the video. It is an error as well when the notes of the recording could not be
// completed at this start, and then nothing is written.
Status countTry(WorkDisk& disk, const ReadyVideo& leftover);
// Whether it is left alone for good. Otherwise Care::leave is only for this start.
bool triedTooOften(const ReadyVideo& leftover);

// Writes the notes at the right moment and knows which closed parts still wait for their fate.
// Belongs to the file thread. Whoever saves a ReadyVideo removes its note after the video has left
// the working folder.
class WorkShelf {
public:
    explicit WorkShelf(WorkDisk& disk);

    // The first thing the file thread does after the game started, before any order. Afterwards every note that stays can be added to
    // and says by itself that its video is wanted. When that cannot be written, the whole recording is left alone at this start.
    Result<std::vector<ReadyVideo>> leftovers();

    // For FileOrder::start, as soon as the order arrives and before the video file is made.
    // On an error no video file may be made.
    Status open(const FileStart& file);
    // For FileOrder::mark. The verdict is on the disk when this returns.
    Status mark(const WorkId& id, Verdict verdict);
    // For a video that is wanted without a verdict of its own, before it is handed on: the next start must not delete it.
    // Like a verdict that cannot be written, an error costs the note but not the video.
    Status want(const WorkId& id);
    // For a recording that is not wanted, when this part of it may still be: deletes the other parts, which were closed before.
    void dropOthers(const WorkId& id);
    // After the video file was closed. `written` is false when it never got a picture, `silent` as in ReadyVideo.
    // Deletes what is not wanted, video before note, and returns what can be saved now, first part first.
    std::vector<ReadyVideo> close(const WorkId& id, FileEnd how, bool written, bool silent = false);

private:
    struct Part {
        Note note{};
        bool silent = false;
    };
    Status addLine(const WorkId& id, std::string_view line);

    WorkDisk& m_disk;
    std::vector<Part> m_parts;  // every file of this run that has no fate yet
};

}  // namespace gdr
