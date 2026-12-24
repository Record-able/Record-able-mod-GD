#pragma once
// The working folder in memory, with its notes and videos. Every step on it goes through before(), where a test can watch it, hold
// it up, let it fail, or end the game there.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/mp4.hpp"
#include "core/workfiles.hpp"
#include "support/fake_media.hpp"
#include "support/mp4_reader.hpp"

namespace gdr::test {

enum class Step { list, note, remove, create, append, overwrite, truncate, sync };
enum class Luck {
    good,
    fails,    // with an error. Half of what is added still arrives, as on a full disk
    refuses,  // with an error, and nothing arrives
    dies,     // the game ends here. Half of what is added still arrives, and nothing that comes later
};

class MemoryFolder : public WorkDisk {
public:
    struct Content {
        Bytes bytes;
        std::size_t synced = 0;  // so many of them are certain to survive a power cut
        bool open = false;       // for writing
    };
    std::map<std::string, std::shared_ptr<Content>> files;
    std::function<Luck(Step step, const std::string& name)> before;
    bool dead = false;  // the game has ended. What its threads still do changes nothing and gives no errors

    Result<std::vector<DiskFile>> list() override {
        if (!take(Step::list, "", 1).works) return std::unexpected("the folder cannot be read");
        std::vector<DiskFile> found;
        for (const auto& [name, content] : files) {
            const Bytes& bytes = content->bytes;
            found.push_back({name, bytes.size(), name.ends_with(".note") ? std::string(bytes.begin(), bytes.end()) : ""});
        }
        return found;
    }
    Status append(const std::string& name, std::string_view text) override {
        const Taken taken = take(Step::note, name, text.size());
        if (!dead || taken.size > 0) {
            Content& note = *files.try_emplace(name, std::make_shared<Content>()).first->second;
            note.bytes.insert(note.bytes.end(), text.begin(), text.begin() + static_cast<std::ptrdiff_t>(taken.size));
            note.synced = note.bytes.size();
        }
        return taken.status();
    }
    Status remove(const std::string& name) override {
        if (!files.contains(name)) return {};
        const Taken taken = take(Step::remove, name, 1);
        if (taken.size > 0) files.erase(name);
        return taken.status();
    }

    // A new video.
    Result<std::unique_ptr<File>> create(const std::string& name) {
        if (files.contains(name)) return std::unexpected("the name is taken");
        const Taken taken = take(Step::create, name, 1);
        if (!taken.works) return std::unexpected("the file cannot be made");
        auto content = std::make_shared<Content>();
        if (taken.size > 0) files[name] = content;
        return std::make_unique<Video>(*this, name, std::move(content));
    }
    // One that is there already.
    std::unique_ptr<File> open(const std::string& name) { return std::make_unique<Video>(*this, name, files.at(name)); }

    std::string text(const std::string& name) const {
        const Bytes& bytes = files.at(name)->bytes;
        return std::string(bytes.begin(), bytes.end());
    }
    // The same files for the next start of the game, because the threads of this one may still hold its own.
    std::unique_ptr<MemoryFolder> copy() const {
        auto next = std::make_unique<MemoryFolder>();
        for (const auto& [name, content] : files) {
            next->files[name] = std::make_shared<Content>(Content{content->bytes, content->bytes.size(), false});
        }
        return next;
    }

private:
    struct Taken {
        std::size_t size = 0;  // so much of it is done
        bool works = true;     // or it says that it failed
        Status status() const { return works ? Status() : Status(std::unexpected("no space left on the device")); }
    };
    // `size` is 1 for a step that is done as a whole or not at all.
    Taken take(Step step, const std::string& name, std::size_t size) {
        if (dead) return {0, true};
        const Luck luck = before ? before(step, name) : Luck::good;
        dead = luck == Luck::dies;
        const std::size_t half = luck == Luck::refuses ? 0 : size / 2;
        return {luck == Luck::good ? size : half, luck != Luck::fails && luck != Luck::refuses};
    }

    class Video : public File {
    public:
        Video(MemoryFolder& folder, std::string name, std::shared_ptr<Content> content)
            : folder_(folder), name_(std::move(name)), content_(std::move(content)) {
            content_->open = true;
        }
        ~Video() override { content_->open = false; }

        Status append(ByteView data) override {
            const Taken taken = folder_.take(Step::append, name_, data.size());
            Bytes& bytes = content_->bytes;
            bytes.insert(bytes.end(), data.begin(), data.begin() + static_cast<std::ptrdiff_t>(taken.size));
            return taken.status();
        }
        Status overwrite(std::int64_t at, ByteView data) override {
            const Taken taken = folder_.take(Step::overwrite, name_, 1);
            if (taken.size > 0) std::ranges::copy(data, content_->bytes.begin() + at);
            return taken.status();
        }
        Status read(std::int64_t at, std::span<std::uint8_t> into) override {
            if (at < 0 || at + std::ssize(into) > size()) return std::unexpected("read past the end");
            std::copy_n(content_->bytes.begin() + at, into.size(), into.begin());
            return {};
        }
        Status truncate(std::int64_t size) override {
            const Taken taken = folder_.take(Step::truncate, name_, 1);
            if (taken.size > 0) {
                content_->bytes.resize(static_cast<std::size_t>(size));
                content_->synced = std::min(content_->synced, content_->bytes.size());
            }
            return taken.status();
        }
        Status sync() override {
            const Taken taken = folder_.take(Step::sync, name_, 1);
            if (taken.size > 0) content_->synced = content_->bytes.size();
            return taken.status();
        }
        std::int64_t size() const override { return std::ssize(content_->bytes); }

    private:
        MemoryFolder& folder_;
        std::string name_;
        std::shared_ptr<Content> content_;
    };
};

// What a finished video shows.
struct Watched {
    std::vector<int> pictures;  // their numbers
    bool startsWithKey = false;
    int sounds = 0;
};
// Nothing when it cannot be played.
inline std::optional<Watched> watch(File& file) {
    const auto movie = readFinished(file);
    if (!movie || !movie->video || movie->video->samples.empty()) return std::nullopt;
    Watched seen{{}, movie->video->samples.front().key, movie->sound ? static_cast<int>(movie->sound->samples.size()) : 0};
    for (const ReadSample& sample : movie->video->samples) seen.pictures.push_back(fakeNumber(file, sample.at, true));
    return seen;
}

// Where the videos go: does what the saving side of the recorder does with everything that the file thread hands on.
struct Gallery {
    struct Saved {
        std::string name;
        WorkId id{};
        Watched seen;
    };
    std::vector<Saved> videos;
    std::vector<WorkId> damaged;     // too much to be read. These are never deleted
    std::vector<std::string> wrong;  // what must never happen

    void publish(MemoryFolder& folder, const ReadyVideo& ready, bool leftover) {
        const std::string video = workVideoFile(ready.note.id), note = workNoteFile(ready.note.id);
        if (folder.dead || (leftover && !countTry(folder, ready)) || ready.care == Care::leave || folder.dead) return;
        const auto found = folder.files.find(video);
        if (found == folder.files.end()) {
            wrong.push_back(ready.name + " is not in the folder");
            return;
        }
        if (found->second->open) wrong.push_back(ready.name + " is still being written");
        const auto file = folder.open(video);
        const auto scan = repairMp4(*file);
        if (!scan || folder.dead) return;  // the next start tries again
        if (scan->state == Mp4State::empty) {
            if (folder.remove(video)) (void)folder.remove(note);
            return;
        }
        if (scan->state == Mp4State::notOurs) {
            damaged.push_back(ready.note.id);
            return;
        }
        auto seen = watch(*file);
        if (!seen) {
            wrong.push_back(ready.name + " cannot be played");
            return;
        }
        if (!folder.remove(video) || folder.dead) return;  // it did not get into the gallery
        videos.push_back({ready.name, ready.note.id, std::move(*seen)});
        (void)folder.remove(note);
    }
    const Saved* find(const WorkId& id) const {
        const auto found = std::ranges::find(videos, id, &Saved::id);
        return found == videos.end() ? nullptr : &*found;
    }
};

}  // namespace gdr::test
