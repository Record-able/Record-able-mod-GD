// One MP4 file with H.264 pictures and stereo AAC LC sound.
//
// While recording:  ftyp (40 bytes) | free (16 bytes) | moov with mvex | moof mdat | moof mdat | ...
// Finished:         ftyp (40 bytes) | mdat with a 64 bit size, up to | moov with the whole index
//
// Finishing adds the index at the end and then turns the free box into the mdat header. Nothing is copied, and the file
// plays before, between and after the two steps. This header knows ticks and samples, not clocks: see segments.hpp.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "core/common.hpp"

namespace gdr {

// What the writer needs from a file. One thread at a time. Memory for tests, POSIX on Android.
class File {
public:
    virtual ~File() = default;
    // Adds all of it at the end. After an error a part may be there.
    virtual Status append(ByteView data) = 0;
    // Replaces bytes that already exist.
    virtual Status overwrite(std::int64_t at, ByteView data) = 0;
    // Fills all of `into` or returns an error.
    virtual Status read(std::int64_t at, std::span<std::uint8_t> into) = 0;
    virtual Status truncate(std::int64_t size) = 0;
    // Returns once everything written so far is on the disk.
    virtual Status sync() = 0;
    virtual std::int64_t size() const = 0;
};

// SPS and PPS without start codes.
struct AvcConfig {
    Bytes sps;
    Bytes pps;
};
// From a stream with start codes: csd-0 and csd-1 one after the other, or a whole key frame.
Result<AvcConfig> parseAvcConfig(ByteView withStartCodes);

// One picture the way MP4 stores it: 4 byte lengths instead of start codes, without SPS, PPS, delimiters and filler.
struct AvcPicture {
    Bytes data;
    bool key = false;  // has an IDR slice (unit type 5), so a file can start here
};
Result<AvcPicture> parseAvcPicture(ByteView withStartCodes);

struct AacConfig {
    Bytes data;  // the AudioSpecificConfig, csd-0 of the encoder
    int rate = 0;
};
// Refuses everything but stereo AAC LC.
Result<AacConfig> parseAacConfig(ByteView audioSpecificConfig);

inline constexpr std::uint32_t kTicksPerFrame = 1000;  // the picture track counts frames per second * 1000
inline constexpr std::uint32_t kAacSamples = 1024;     // samples in one AAC packet, the sound track counts samples

struct Mp4Format {
    Size size;
    int fps = 60;
    Colour colour;  // goes into the colr box
    AvcConfig video;
    std::optional<AacConfig> sound;
    std::int64_t created = 0;  // Unix seconds. The gallery sorts by it
};

struct Mp4Picture {
    std::uint32_t bytes = 0;
    std::uint32_t ticks = 0;  // how long it is shown
    bool key = false;
};

// What is written at once, about a second. Starts with a key frame when the encoder allows it.
struct Mp4Fragment {
    std::vector<Mp4Picture> pictures;   // at least one
    Bytes pictureData;                  // all pictures one after the other
    std::vector<std::uint32_t> sounds;  // the size of every packet, may be empty
    Bytes soundData;
};

// Everything the index says about the samples. About 3 MB for two hours at 60 pictures a second.
struct Mp4Index {
    struct Run {
        std::uint32_t count = 0, ticks = 0;
    };
    struct Piece {
        std::int64_t start = 0, data = 0;  // where the fragment and its first picture are in the file
        std::uint32_t pictures = 0, pictureBytes = 0, sounds = 0;
    };
    std::vector<std::uint32_t> pictureSizes, soundSizes;
    std::vector<std::uint32_t> keys;  // numbers of the key frames, the first picture is 1
    std::vector<Run> runs;            // how long the pictures are shown
    std::vector<Piece> pieces;
    std::uint64_t ticks = 0;
};

// What the index needs besides the samples. A file left by a crash gives it back.
struct Mp4Header {
    struct Track {
        std::uint32_t scale = 0;  // ticks per second, 0 when there is no such track
        Bytes stsd;               // the whole box
    };
    Size size;
    std::uint64_t created = 0;  // seconds since 1904
    Track video, sound;
};

class Mp4Writer {
public:
    // Writes the start of the file.
    static Result<Mp4Writer> create(std::unique_ptr<File> file, const Mp4Format& format);

    // Writes one fragment and syncs. After an error only finish() is left to do: it cuts off what was half written.
    Status add(const Mp4Fragment& fragment);

    // Adds the index and changes the header. After an error, also when the disk has no room for the index, the file is
    // unfinished but whole: repairMp4 can finish it later.
    Status finish();

    std::int64_t bytes() const;  // without the final index
    Nanos length() const;        // of the pictures
    int fragments() const;
    int pictures() const;
    int sounds() const;

private:
    Mp4Writer() = default;
    std::unique_ptr<File> file_;
    Mp4Header header_;
    Mp4Index index_;
    std::int64_t gap_ = 0;  // where the free box is
    std::int64_t end_ = 0;  // where the last whole fragment ends
};

enum class Mp4State {
    notOurs,     // another kind of file, or one of ours that is too damaged to read. Leave it alone
    empty,       // it is certain that there is not even one whole fragment. Can be deleted
    unfinished,  // whole fragments, perhaps a broken end
    indexAdded,  // it stopped between the two finishing steps, or the index is damaged
    finished,
};

struct Mp4Scan {
    Mp4State state = Mp4State::notOurs;
    std::int64_t end = 0;  // where the last whole fragment ends
    int fragments = 0, pictures = 0, sounds = 0;  // not counted for finished
    Nanos length = 0;                             // of the pictures
};

// Looks at a file and changes nothing.
Result<Mp4Scan> scanMp4(File& file);

// Finishes a file that was left behind: cuts off a broken end, adds the index, changes the header. Returns what was there
// before. Harmless on a finished file, and can itself be stopped at any moment and run again.
Result<Mp4Scan> repairMp4(File& file);

}  // namespace gdr
