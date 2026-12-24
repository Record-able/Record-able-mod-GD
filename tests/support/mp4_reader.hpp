#pragma once
// A second reader for finished files, written without looking at mp4.cpp's helpers, so that a mistake there shows up.
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "core/mp4.hpp"

namespace gdr::test {

struct ReadSample {
    std::int64_t at = 0;
    std::uint32_t bytes = 0, ticks = 0;
    std::uint64_t time = 0;
    bool key = false;
    bool operator==(const ReadSample&) const = default;
};
struct ReadTrack {
    std::uint32_t scale = 0;
    std::uint64_t length = 0;
    int version = 0;               // of the mdhd box
    std::optional<Colour> colour;  // from the colr box, only pictures have one
    std::vector<ReadSample> samples;
};
struct ReadMp4 {
    std::uint32_t scale = 0;
    std::uint64_t length = 0, created = 0;
    std::optional<ReadTrack> video, sound;
};

class Mp4Reader {
public:
    explicit Mp4Reader(File& file) : file_(file) {}

    // Throws when the file is not ftyp, mdat, moov, or when the tables do not fit together.
    ReadMp4 read() {
        const auto top = boxes(0, file_.size());
        require(top.size() == 3 && top[0].type == "ftyp" && top[1].type == "mdat" && top[2].type == "moov");
        dataEnd_ = top[1].to;
        ReadMp4 movie;
        for (const Box& box : boxes(top[2].from, top[2].to)) {
            if (box.type == "mvhd") {
                const bool wide = number(box.from, 1) == 1;
                movie.created = number(box.from + 4, wide ? 8 : 4);
                movie.scale = u32(box.from + (wide ? 20 : 12));
                movie.length = number(box.from + (wide ? 24 : 16), wide ? 8 : 4);
            }
            if (box.type == "trak") {
                const bool video = readTrack(box);
                (video ? movie.video : movie.sound) = std::move(track_);
            }
        }
        return movie;
    }

private:
    struct Box {
        std::string type;
        std::int64_t from = 0, to = 0;  // its inside
    };

    static void require(bool good) {
        if (!good) throw std::runtime_error("not a finished file");
    }
    std::uint64_t number(std::int64_t at, int n) {
        std::uint8_t bytes[8] = {};
        require(file_.read(at, std::span(bytes).first(static_cast<std::size_t>(n))).has_value());
        std::uint64_t value = 0;
        for (int i = 0; i < n; ++i) value = value << 8 | bytes[i];
        return value;
    }
    std::uint32_t u32(std::int64_t at) { return static_cast<std::uint32_t>(number(at, 4)); }
    std::string text(std::int64_t at) {
        std::string four;
        for (int i = 0; i < 4; ++i) four += static_cast<char>(number(at + i, 1));
        return four;
    }

    std::vector<Box> boxes(std::int64_t from, std::int64_t to) {
        std::vector<Box> found;
        while (from < to) {
            auto size = static_cast<std::int64_t>(number(from, 4));
            const std::int64_t head = size == 1 ? 16 : 8;
            if (size == 1) size = static_cast<std::int64_t>(number(from + 8, 8));
            require(size >= head && size <= to - from);
            found.push_back({text(from + 4), from + head, from + size});
            from += size;
        }
        return found;
    }

    // Fills track_. Returns whether it is the pictures' track.
    bool readTrack(const Box& trak) {
        track_ = {};
        inside_.clear();
        collect(trak);
        readLength();
        readSizes();
        readDurations();
        readKeys();
        readPlaces();
        const bool video = text(table("hdlr") + 8) == "vide";
        if (video) readColour();
        return video;
    }
    void collect(const Box& outer) {
        for (const Box& box : boxes(outer.from, outer.to)) {
            if (box.type == "mdia" || box.type == "minf" || box.type == "stbl") collect(box);
            else inside_[box.type] = box;
        }
    }
    std::int64_t table(const char* type) { return inside_.at(type).from; }

    void readLength() {
        const std::int64_t mdhd = table("mdhd");
        track_.version = static_cast<int>(number(mdhd, 1));
        const bool wide = track_.version == 1;
        track_.scale = u32(mdhd + (wide ? 20 : 12));
        track_.length = number(mdhd + (wide ? 24 : 16), wide ? 8 : 4);
    }
    void readSizes() {
        const std::int64_t stsz = table("stsz");
        track_.samples.resize(u32(stsz + 8));
        for (std::size_t i = 0; i < track_.samples.size(); ++i) {
            track_.samples[i].bytes = u32(stsz + 12 + static_cast<std::int64_t>(i) * 4);
        }
    }
    void readDurations() {
        const std::int64_t stts = table("stts");
        std::size_t next = 0;
        std::uint64_t time = 0;
        for (std::uint32_t run = 0; run < u32(stts + 4); ++run) {
            const std::int64_t entry = stts + 8 + std::int64_t{run} * 8;
            for (std::uint32_t i = 0; i < u32(entry); ++i) {
                ReadSample& sample = track_.samples.at(next);
                sample.ticks = u32(entry + 4);
                sample.time = time;
                time += sample.ticks;
                next += 1;
            }
        }
        require(next == track_.samples.size() && time == track_.length);
    }
    void readKeys() {
        const bool all = !inside_.contains("stss");
        for (ReadSample& sample : track_.samples) sample.key = all;
        if (all) return;
        const std::int64_t stss = table("stss");
        for (std::uint32_t i = 0; i < u32(stss + 4); ++i) track_.samples.at(u32(stss + 8 + std::int64_t{i} * 4) - 1).key = true;
    }
    void readPlaces() {
        const std::int64_t stsc = table("stsc"), co64 = table("co64");
        const std::uint32_t runs = u32(stsc + 4), chunks = u32(co64 + 4);
        std::size_t next = 0;
        std::int64_t run = 0;
        for (std::uint32_t chunk = 1; chunk <= chunks; ++chunk) {
            while (run + 1 < runs && u32(stsc + 8 + (run + 1) * 12) <= chunk) run += 1;
            auto at = static_cast<std::int64_t>(number(co64 + 8 + std::int64_t{chunk - 1} * 8, 8));
            for (std::uint32_t i = 0; i < u32(stsc + 12 + run * 12); ++i) {
                ReadSample& sample = track_.samples.at(next);
                sample.at = at;
                at += sample.bytes;
                require(at <= dataEnd_);
                next += 1;
            }
        }
        require(next == track_.samples.size());
    }
    void readColour() {
        const Box& stsd = inside_.at("stsd");
        const auto entries = boxes(stsd.from + 8, stsd.to);
        require(entries.size() == 1 && entries[0].type == "avc1");
        for (const Box& box : boxes(entries[0].from + 78, entries[0].to)) {
            if (box.type != "colr" || text(box.from) != "nclx") continue;
            const auto part = [&](int n) { return static_cast<int>(number(box.from + 4 + n * 2, 2)); };
            track_.colour = Colour{part(0), part(1), part(2), (number(box.from + 10, 1) & 0x80) != 0};
        }
    }

    File& file_;
    std::int64_t dataEnd_ = 0;
    ReadTrack track_;                    // the one that is being read
    std::map<std::string, Box> inside_;  // its boxes
};

// Nothing when it is not a finished file.
inline std::optional<ReadMp4> readFinished(File& file) {
    try {
        return Mp4Reader(file).read();
    } catch (const std::exception&) {
        return {};
    }
}

}  // namespace gdr::test
