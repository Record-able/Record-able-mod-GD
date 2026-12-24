// Plays the two encoders with the streams of make_media.sh, and repairs files. check_media.py runs it and looks at the files.
//
//   encoders record <pictures.h264> <sound.aac> <fps> <delay> <first picture, ns> <late, ms> <folder> [<split at picture>...]
//       The first picture has this time, counted from the beginning of the sound. A packet of sound comes out <late> after a
//       picture with the same time. Writes 0.mp4 to <folder>, and one file more for every split. <n>-unfinished.mp4 and
//       <n>-index-added.mp4 are what was on the disk before the two finishing steps.
//   encoders live <pictures.h264> <sound.aac> <file>
//       60 pictures a second and a delay of 2048 samples, as fast as in a real recording. Prints the recording's time in ns for
//       every picture. Made to be killed: the file is never finished.
//   encoders repair <file>...
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "core/segments.hpp"
#include "support/memory_file.hpp"

using namespace gdr;
using namespace gdr::test;

namespace {

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "encoders: %s\n", why.c_str());
    std::exit(1);
}
void check(const Status& status) {
    if (!status) fail(status.error());
}

Bytes readAll(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) fail("cannot read " + path);
    return Bytes(std::istreambuf_iterator<char>(file), {});
}
void write(std::ofstream& file, ByteView data) {
    file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    file.flush();
    if (!file) fail("cannot write");
}
void writeAll(const std::string& path, ByteView data) {
    std::ofstream file(path, std::ios::binary);
    write(file, data);
}
std::int64_t number(std::string_view text) {
    std::int64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc() || end != text.data() + text.size()) fail("not a number: " + std::string(text));
    return value;
}

// Each picture begins with an access unit delimiter, 00 00 00 01 09. The first key frame also holds the parameter sets.
std::vector<Bytes> readPictures(const std::string& path) {
    const Bytes stream = readAll(path);
    const Bytes delimiter{0, 0, 0, 1, 9};
    std::vector<Bytes> pictures;
    auto from = std::search(stream.begin(), stream.end(), delimiter.begin(), delimiter.end());
    while (from != stream.end()) {
        const auto to = std::search(from + 1, stream.end(), delimiter.begin(), delimiter.end());
        pictures.emplace_back(from, to);
        from = to;
    }
    return pictures;
}

struct Sound {
    Bytes config;  // AudioSpecificConfig
    int rate = 0;
    std::vector<Bytes> packets;
};
// ADTS: every packet has a header of 7 bytes with its size and the settings.
Sound readSound(const std::string& path) {
    const Bytes stream = readAll(path);
    Sound sound;
    for (std::size_t at = 0; at < stream.size();) {
        if (at + 7 > stream.size() || stream[at] != 0xff || stream[at + 1] != 0xf1) fail(path + " is not ADTS without checksums");
        const std::size_t size = (stream[at + 3] & 3u) << 11 | stream[at + 4] << 3 | stream[at + 5] >> 5;
        if (size < 7 || at + size > stream.size()) fail(path + " has a broken packet");
        if (sound.packets.empty()) {
            const unsigned kind = (stream[at + 2] >> 6) + 1u, rate = stream[at + 2] >> 2 & 15u;
            const unsigned channels = (stream[at + 2] & 1u) << 2 | stream[at + 3] >> 6;
            const unsigned config = kind << 11 | rate << 7 | channels << 3;
            sound.config = {static_cast<std::uint8_t>(config >> 8), static_cast<std::uint8_t>(config)};
        }
        const auto packet = stream.begin() + static_cast<std::ptrdiff_t>(at);
        sound.packets.emplace_back(packet + 7, packet + static_cast<std::ptrdiff_t>(size));
        at += size;
    }
    const auto config = parseAacConfig(sound.config);
    if (!config) fail(config.error());
    sound.rate = config->rate;
    return sound;
}

constexpr std::string_view kMoov = "moov";

// Writes each file when it has ended, and what it was before the finishing steps.
class Folder : public SegmentStore {
public:
    explicit Folder(std::string path) : path_(std::move(path)) {}

    Result<std::unique_ptr<File>> begin(std::uint64_t tag) override {
        auto file = std::make_unique<MemoryFile>();
        data_ = file->data;
        const std::string name = path_ + "/" + std::to_string(tag);
        file->before = [data = data_, name](Op op, std::int64_t, ByteView bytes) {
            // Only the index is appended as a box of its own that is a moov.
            const bool index = op == Op::append && bytes.size() > 8 && std::equal(kMoov.begin(), kMoov.end(), bytes.begin() + 4);
            if (index) writeAll(name + "-unfinished.mp4", *data);
            if (op == Op::overwrite) writeAll(name + "-index-added.mp4", *data);
        };
        return file;
    }
    bool wanted(std::uint64_t) override { return true; }
    void ended(const SegmentResult& result) override {
        check(result.status);
        writeAll(path_ + "/" + std::to_string(result.tag) + ".mp4", *data_);
    }

private:
    std::string path_;
    std::shared_ptr<Bytes> data_;  // of the file that is being written
};

// Everything that is appended is handed to the system at once, as on the phone. A kill cannot take it back.
class OneFile : public SegmentStore {
public:
    explicit OneFile(const std::string& path) : disk_(path, std::ios::binary) {}

    Result<std::unique_ptr<File>> begin(std::uint64_t) override {
        auto file = std::make_unique<MemoryFile>();
        file->before = [this](Op op, std::int64_t, ByteView bytes) {
            if (op == Op::append) write(disk_, bytes);
        };
        return file;
    }
    bool wanted(std::uint64_t) override { return true; }
    void ended(const SegmentResult&) override {}

private:
    std::ofstream disk_;
};

// Hands over all packets with a time before `until` that are still left.
void addSound(SegmentWriter& writer, const Sound& sound, int delay, std::size_t& next, Nanos until) {
    while (next < sound.packets.size() && aacPacketTime(static_cast<std::int64_t>(next), delay, sound.rate) < until) {
        check(writer.addSound(sound.packets[next]));
        next += 1;
    }
}

void record(const std::vector<std::string>& arguments) {
    if (arguments.size() < 7) fail("record needs 7 arguments");
    const std::vector<Bytes> pictures = readPictures(arguments[0]);
    const Sound sound = readSound(arguments[1]);
    const auto fps = static_cast<int>(number(arguments[2])), delay = static_cast<int>(number(arguments[3]));
    const Nanos firstPicture = number(arguments[4]), late = number(arguments[5]) * kMillisecond;
    std::vector<std::size_t> splits{0};
    for (std::size_t i = 7; i < arguments.size(); ++i) splits.push_back(static_cast<std::size_t>(number(arguments[i])));

    Folder folder(arguments[6]);
    SegmentWriter writer(folder);
    check(writer.startVideo({{1280, 720}, fps, {}, {}}));
    check(writer.startSound({sound.config, delay}));
    std::size_t nextSound = 0, nextSplit = 0;
    for (std::size_t n = 0; n < pictures.size(); ++n) {
        const Nanos time = firstPicture + static_cast<Nanos>(n) * kSecond / fps;
        if (nextSplit < splits.size() && splits[nextSplit] == n) {
            writer.split(time, nextSplit);
            nextSplit += 1;
        }
        addSound(writer, sound, delay, nextSound, time - late);
        check(writer.addPicture({pictures[n], time / 1000 * 1000, false}));  // Android gives whole microseconds
    }
    addSound(writer, sound, delay, nextSound, firstPicture + static_cast<Nanos>(pictures.size()) * kSecond / fps);
    check(writer.finish());
    if (writer.droppedPictures() > 0) fail("pictures were left out");
}

void live(const std::vector<std::string>& arguments) {
    if (arguments.size() != 3) fail("live needs 3 arguments");
    const std::vector<Bytes> pictures = readPictures(arguments[0]);
    const Sound sound = readSound(arguments[1]);
    constexpr int kDelay = 2048;
    constexpr Nanos kInside = 80 * kMillisecond;  // how long a picture stays in the encoder

    OneFile file(arguments[2]);
    SegmentWriter writer(file);
    check(writer.startVideo({{1280, 720}, 60, {}, {}}));
    check(writer.startSound({sound.config, kDelay}));
    writer.split(0, 0);
    std::size_t nextSound = 0;
    const auto begin = std::chrono::steady_clock::now();
    for (std::size_t n = 0; n < pictures.size(); ++n) {
        const Nanos time = static_cast<Nanos>(n) * kSecond / 60;
        std::this_thread::sleep_until(begin + std::chrono::nanoseconds(time + kInside));
        std::printf("%lld\n", static_cast<long long>(time + kInside));
        std::fflush(stdout);
        addSound(writer, sound, kDelay, nextSound, time);
        check(writer.addPicture({pictures[n], time, false}));
    }
}

void repair(const std::vector<std::string>& paths) {
    for (const std::string& path : paths) {
        MemoryFile file;
        *file.data = readAll(path);
        const auto scan = repairMp4(file);
        if (!scan) fail(path + ": " + scan.error());
        if (scan->state != Mp4State::unfinished && scan->state != Mp4State::indexAdded) fail(path + " is not a file to repair");
        writeAll(path, *file.data);
    }
}

}  // namespace

int main(int count, char** words) {
    const std::vector<std::string> arguments(words + std::min(count, 2), words + count);
    const std::string_view what = count > 1 ? words[1] : "";
    if (what == "record") record(arguments);
    else if (what == "live") live(arguments);
    else if (what == "repair") repair(arguments);
    else fail("say record, live or repair");
}
