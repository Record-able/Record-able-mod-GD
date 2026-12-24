#include "core/workfiles.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <tuple>
#include <utility>

#include "core/log.hpp"

namespace gdr {

namespace {

constexpr std::string_view kVideoEnd = ".mp4.work";
constexpr std::string_view kNoteEnd = ".note";

constexpr std::string_view kFirstLine = "GD Record-able note 1";  // the number is the version of the format
constexpr std::string_view kFile = "file ";
constexpr std::string_view kLevel = "level ";
constexpr std::string_view kVerdict = "verdict ";
constexpr std::string_view kCompleteWord = "complete";
constexpr std::string_view kTry = "try";
constexpr std::string_view kWantedLine = "wanted\n";  // nobody reads it: whatever follows the head says the same
// Ends a line that a crash cut off, before the next one is added. The question mark spoils it, so that the first half of
// "verdict 87" is not taken for "verdict 8".
constexpr std::string_view kCutOff = "?\n";

// A damaged video could crash the game while it is finished or saved, and must not do so at every start.
constexpr int kMaxFinishTries = 2;
constexpr int kMaxSaveTries = 4;

// 1 and more, up to 9 digits
std::optional<int> readNumber(std::string_view text) {
    if (text.empty() || text.size() > 9) return std::nullopt;
    int value = 0;
    const char* const end = text.data() + text.size();
    const auto [stop, error] = std::from_chars(text.data(), end, value);
    if (error != std::errc{} || stop != end || value < 1) return std::nullopt;
    return value;
}

// What the names of a video and of its note have in common.
std::string workStem(const WorkId& id) {
    char tail[48];
    std::snprintf(tail, sizeof tail, "-%c%04d-p%d", id.mode == Mode::byHand ? 'h' : 'a', id.number, id.part);
    return timeStamp(id.started) + tail;
}

// Takes the first line off the text. Nothing when what is left has no line end.
std::optional<std::string_view> takeLine(std::string_view& text) {
    const std::size_t end = text.find('\n');
    if (end == std::string_view::npos) return std::nullopt;
    const std::string_view line = text.substr(0, end);
    text.remove_prefix(end + 1);
    return line;
}

int countTries(std::string_view text) {
    int tries = 0;
    while (const auto line = takeLine(text)) tries += *line == kTry ? 1 : 0;
    return tries;
}

std::optional<Verdict> readVerdict(std::string_view text) {
    if (text == kCompleteWord) return kComplete;
    const auto percent = readNumber(text);
    return percent && *percent < kComplete.percent ? std::optional(Verdict{*percent}) : std::nullopt;
}

// What the folder holds of one video.
struct Found {
    WorkId id{};
    bool video = false;     // the file is there
    bool pictures = false;  // and not empty
    bool noteFile = false;
    std::optional<Note> note{};  // only when it can be read
    int tries = 0;               // counted in a note that cannot be read as well
    bool grown = false;          // the note says more than its head

    // Whether an automatic video has to be saved. Only a verdict or a try is ever added to a note, and both mean yes, also when
    // the line is cut off or damaged. And without a readable note nobody knows: deleting cannot be undone.
    bool wanted() const { return grown || (pictures && !note); }
};

std::vector<Found> sortFiles(const std::vector<DiskFile>& files) {
    std::vector<Found> all;
    for (const DiskFile& file : files) {
        const auto name = readWorkName(file.name);
        if (!name) continue;
        auto found = std::ranges::find(all, name->id, &Found::id);
        if (found == all.end()) found = all.insert(all.end(), Found{.id = name->id});
        if (name->note) {
            found->noteFile = true;
            found->note = readNote(name->id, file.text);
            found->tries = countTries(file.text);
            found->grown = found->note && file.text != noteHead({name->id, found->note->level});
        } else {
            found->video = true;
            found->pictures = file.size > 0;
        }
    }
    std::ranges::sort(all, earlier, &Found::id);
    return all;
}

ReadyVideo ready(const Note& note, Care care) {
    return {note, care, videoFileName({.level = note.level, .verdict = note.verdict, .started = note.id.started, .part = note.id.part})};
}

// Video before note: a video without a note would be saved at the next start. For the same reason the note stays when the
// video cannot be deleted. The next start then tries again.
void removeBoth(WorkDisk& disk, const WorkId& id) {
    if (disk.remove(workVideoFile(id))) (void)disk.remove(workNoteFile(id));
}

// Ends a line that was cut off, and gives the note what only another part of the attempt knows, the verdict or that the attempt is
// wanted: that part may be saved and its note gone when the game crashes again.
Status completeNote(WorkDisk& disk, const std::vector<DiskFile>& files, const Note& note) {
    const std::string name = workNoteFile(note.id);
    const auto file = std::ranges::find(files, name, &DiskFile::name);
    if (file == files.end() || file->text.empty()) return {};  // without a readable note a video is wanted
    std::string more;
    if (!file->text.ends_with('\n')) more += kCutOff;
    if (const auto own = readNote(note.id, file->text)) {
        if (own->verdict < note.verdict) more += noteVerdictLine(*note.verdict);
        const bool onlyHead = more.empty() && file->text == noteHead({note.id, own->level});
        if (onlyHead && note.id.mode == Mode::automatic) more += kWantedLine;
    }
    return more.empty() ? Status{} : disk.append(name, more);
}

}  // namespace

bool sameRecording(const WorkId& a, const WorkId& b) {
    return a.started == b.started && a.mode == b.mode && a.number == b.number;
}

bool earlier(const WorkId& a, const WorkId& b) {
    return std::tie(a.started, a.mode, a.number, a.part) < std::tie(b.started, b.mode, b.number, b.part);
}

std::string workVideoFile(const WorkId& id) { return workStem(id).append(kVideoEnd); }
std::string workNoteFile(const WorkId& id) { return workStem(id).append(kNoteEnd); }

std::optional<WorkName> readWorkName(std::string_view fileName) {
    const bool note = fileName.ends_with(kNoteEnd);
    if (!note && !fileName.ends_with(kVideoEnd)) return std::nullopt;
    const std::string_view stem = fileName.substr(0, fileName.size() - (note ? kNoteEnd : kVideoEnd).size());

    // 20261222-153012-a0007-p1
    constexpr std::size_t kTime = 15;
    constexpr std::size_t kNumber = kTime + 2;
    const std::size_t split = stem.find("-p", kNumber);
    if (split == std::string_view::npos) return std::nullopt;
    const auto started = readTimeStamp(stem.substr(0, kTime));
    const auto number = readNumber(stem.substr(kNumber, split - kNumber));
    const auto part = readNumber(stem.substr(split + 2));
    if (!started || !number || !part) return std::nullopt;
    const WorkId id{*started, stem[kTime + 1] == 'h' ? Mode::byHand : Mode::automatic, *number, *part};
    // Written again it must be the same name. That checks every character that was skipped here, and the zeros.
    return workStem(id) == stem ? std::optional(WorkName{id, note}) : std::nullopt;
}

std::string noteHead(const FileStart& file) {
    std::string head(kFirstLine);
    head.append("\n").append(kFile).append(workStem(file.id));
    head.append("\n").append(kLevel).append(cleanLevelName(file.level)).append("\n");
    return head;
}

std::string noteVerdictLine(Verdict verdict) {
    std::string line(kVerdict);
    return line.append(verdict.complete() ? std::string(kCompleteWord) : std::to_string(verdict.percent)).append("\n");
}

std::string_view noteTryLine() { return "try\n"; }

std::string noteLeaveLines() {
    std::string lines;
    for (int i = 0; i <= kMaxSaveTries; i += 1) lines += noteTryLine();
    return lines;
}

std::optional<Note> readNote(const WorkId& id, std::string_view text) {
    const auto first = takeLine(text);
    const auto file = takeLine(text);
    const auto level = takeLine(text);
    if (!level || *first != kFirstLine || *file != std::string(kFile) + workStem(id) || !level->starts_with(kLevel)) return std::nullopt;
    Note note{.id = id, .level = std::string(level->substr(kLevel.size())), .tries = countTries(text)};
    while (const auto line = takeLine(text)) {
        if (line->starts_with(kVerdict)) note.verdict = std::max(note.verdict, readVerdict(line->substr(kVerdict.size())));
    }
    return note;
}

LeftoverPlan planLeftovers(const std::vector<DiskFile>& files) {
    LeftoverPlan plan;
    const std::vector<Found> all = sortFiles(files);
    for (auto from = all.begin(); from != all.end();) {
        const auto to = std::find_if(from, all.end(), [&](const Found& found) { return !sameRecording(found.id, from->id); });
        // The parts of one recording share one fate, one verdict and one level name.
        bool wanted = from->id.mode == Mode::byHand;
        std::optional<Verdict> verdict;
        std::string level;
        for (auto part = from; part != to; ++part) {
            wanted |= part->wanted();
            if (!part->note) continue;
            verdict = std::max(verdict, part->note->verdict);
            if (level.empty()) level = part->note->level;
        }
        for (auto part = from; part != to; ++part) {
            if (!wanted || !part->pictures) {
                if (part->video) plan.remove.push_back(workVideoFile(part->id));
                if (part->noteFile) plan.remove.push_back(workNoteFile(part->id));
            } else if (part->tries <= kMaxSaveTries) {  // after that the player knows where it is
                const Care care = part->tries < kMaxFinishTries ? Care::finish : part->tries < kMaxSaveTries ? Care::asIs : Care::leave;
                plan.save.push_back({Note{part->id, level, verdict, part->tries}, care});
            } else {
                writeLog(LogLevel::info, "files: " + workVideoFile(part->id) + " is left alone, " + std::to_string(part->tries) +
                                             " lines in its note say that it was tried");
            }
        }
        from = to;
    }
    return plan;
}

Status countTry(WorkDisk& disk, const ReadyVideo& leftover) {
    // Left alone only because its notes could not be completed: nobody tries it, and its note may end in the middle of a line.
    if (leftover.care == Care::leave && !triedTooOften(leftover)) return std::unexpected("it could not be completed");
    return disk.append(workNoteFile(leftover.note.id), noteTryLine());
}

bool triedTooOften(const ReadyVideo& leftover) { return leftover.note.tries >= kMaxSaveTries; }

WorkShelf::WorkShelf(WorkDisk& disk) : m_disk(disk) {}

Result<std::vector<ReadyVideo>> WorkShelf::leftovers() {
    const auto files = m_disk.list();
    if (!files) return std::unexpected(files.error());
    const LeftoverPlan plan = planLeftovers(*files);

    // First every note that stays, then the removing: a note that goes may be the only one that knows the verdict.
    std::vector<ReadyVideo> videos;
    std::vector<WorkId> stuck;
    for (const Leftover& left : plan.save) {
        videos.push_back(ready(left.note, left.care));
        if (!completeNote(m_disk, *files, left.note)) stuck.push_back(left.note.id);
    }
    // A note that lacks something could cost a wanted video after the next crash. So this start leaves the whole recording as it is.
    const auto isStuck = [&](const WorkId& id) {
        return std::ranges::any_of(stuck, [&](const WorkId& other) { return sameRecording(id, other); });
    };
    for (ReadyVideo& video : videos) {
        if (isStuck(video.note.id)) video.care = Care::leave;
    }
    for (const std::string& name : plan.remove) {
        // A video and its note go together, so the second name of a pair finds nothing left to do.
        if (const auto file = readWorkName(name); file && !isStuck(file->id)) removeBoth(m_disk, file->id);
    }
    return videos;
}

Status WorkShelf::open(const FileStart& file) {
    if (auto written = m_disk.append(workNoteFile(file.id), noteHead(file)); !written) {
        (void)m_disk.remove(workNoteFile(file.id));  // half a note may be there
        return written;
    }
    m_parts.push_back({.note = {.id = file.id, .level = cleanLevelName(file.level)}});
    return {};
}

Status WorkShelf::addLine(const WorkId& id, std::string_view line) {
    Status written = m_disk.append(workNoteFile(id), line);
    // Without the line the note would tell the next start to delete the video. Without a note it is saved, and removing works on a
    // full disk too.
    if (!written) (void)m_disk.remove(workNoteFile(id));
    return written;
}

Status WorkShelf::mark(const WorkId& id, Verdict verdict) {
    // Into the note of every part: after a crash in the middle of saving, the parts that are left must still know it.
    Status result;
    for (auto& [note, silent] : m_parts) {
        if (!sameRecording(note.id, id)) continue;
        note.verdict = std::max(note.verdict, std::optional(verdict));
        if (auto written = addLine(note.id, noteVerdictLine(verdict)); !written) result = std::move(written);
    }
    return result;
}

Status WorkShelf::want(const WorkId& id) { return addLine(id, noteTryLine()); }

void WorkShelf::dropOthers(const WorkId& id) {
    std::erase_if(m_parts, [&](const Part& part) {
        if (!sameRecording(part.note.id, id) || part.note.id == id) return false;
        removeBoth(m_disk, part.note.id);
        return true;
    });
}

std::vector<ReadyVideo> WorkShelf::close(const WorkId& id, FileEnd how, bool written, bool silent) {
    if (!written) {
        removeBoth(m_disk, id);
        std::erase_if(m_parts, [&](const Part& part) { return part.note.id == id; });
    }
    for (Part& part : m_parts) part.silent |= silent && part.note.id == id;  // one that was on hold has had its mark since then
    if (how == FileEnd::hold) return {};
    std::vector<ReadyVideo> videos;
    for (const Part& part : m_parts) {
        if (!sameRecording(part.note.id, id)) continue;
        if (how == FileEnd::keep) {
            videos.push_back(ready(part.note, Care::finish));
            videos.back().silent = part.silent;
        } else {
            removeBoth(m_disk, part.note.id);
        }
    }
    std::erase_if(m_parts, [&](const Part& part) { return sameRecording(part.note.id, id); });
    return videos;
}

}  // namespace gdr
