#include "core/mp4.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>
#include <utility>

namespace gdr {
namespace {

constexpr std::uint32_t kMovieScale = 1000;               // the movie's own times are in milliseconds
constexpr std::uint64_t kFrom1904To1970 = 2'082'844'800;  // seconds. MP4 counts from 1904
constexpr std::int64_t kGapSize = 16;                     // the free box, as large as an mdat header with a 64 bit size
constexpr std::uint64_t kLargestBox = 16 * 1024 * 1024;   // of the boxes that are read into memory, against damaged sizes
constexpr std::uint32_t kSoundBitRate = 192'000;
constexpr std::int64_t kReadSize = 64 * 1024;             // what is read at once of data that is only looked through
constexpr int kDiskBlock = 512;                           // the least that a disk can lose in a power cut

// The only kinds of fragments the writer makes and the repair takes. They must stay the same in later versions of the mod,
// because those have to repair the files that this one left behind.
constexpr std::uint32_t kBaseIsMoof = 0x020000, kDefaultTicks = 0x000008;  // tfhd
constexpr std::uint32_t kPictureRun = 0x000701;  // trun with the place of the data, then length, size and kind of every picture
constexpr std::uint32_t kSoundRun = 0x000201;    // trun with the place of the data, then the size of every packet
constexpr std::uint32_t kKeyFlags = 0x02000000, kOtherFlags = 0x01010000;  // kinds: stands alone, needs others

// Writing boxes. All numbers begin with their highest byte.

void put(Bytes& out, std::uint64_t value, int bytes) {
    for (int shift = 8 * (bytes - 1); shift >= 0; shift -= 8) out.push_back(static_cast<std::uint8_t>(value >> shift));
}
void put8(Bytes& out, std::uint64_t value) { put(out, value, 1); }
void put16(Bytes& out, std::uint64_t value) { put(out, value, 2); }
void put32(Bytes& out, std::uint64_t value) { put(out, value, 4); }
void put64(Bytes& out, std::uint64_t value) { put(out, value, 8); }
void putZeros(Bytes& out, std::size_t n) { out.insert(out.end(), n, 0); }
void putBytes(Bytes& out, ByteView bytes) { out.insert(out.end(), bytes.begin(), bytes.end()); }
void putText(Bytes& out, std::string_view text) { out.insert(out.end(), text.begin(), text.end()); }

// For numbers that are only known later.
void patch32(Bytes& out, std::size_t at, std::uint64_t value) {
    Bytes number;
    put32(number, value);
    std::ranges::copy(number, out.begin() + static_cast<std::ptrdiff_t>(at));
}

// Everything that is written while it exists is inside the box. It writes the size at its end, so a function must not return
// `out` by value while one of its boxes still exists.
class Box {
public:
    Box(Bytes& out, std::string_view type) : out_(out), at_(out.size()) {
        put32(out, 0);
        putText(out, type);
    }
    Box(Bytes& out, std::string_view type, std::uint32_t version, std::uint32_t flags) : Box(out, type) {
        put32(out, version << 24 | flags);
    }
    ~Box() { patch32(out_, at_, out_.size() - at_); }
    Box(const Box&) = delete;
    Box& operator=(const Box&) = delete;

private:
    Bytes& out_;
    std::size_t at_;
};

// No turning and no scaling.
void putMatrix(Bytes& out) {
    for (std::uint32_t value : {0x10000u, 0u, 0u, 0u, 0x10000u, 0u, 0u, 0u, 0x40000000u}) put32(out, value);
}

constexpr bool isWide(std::uint64_t length) { return length > 0xffffffff; }

// The times in mvhd, tkhd and mdhd: created, changed, what stands between in that box, the length. 64 bits only when needed.
void putTimes(Bytes& out, std::uint64_t created, ByteView between, std::uint64_t length) {
    const int bytes = isWide(length) ? 8 : 4;
    put(out, created, bytes);
    put(out, created, bytes);
    putBytes(out, between);
    put(out, length, bytes);
}

void putAvcC(Bytes& out, const AvcConfig& video) {
    const Bytes &sps = video.sps, &pps = video.pps;
    const std::uint8_t profile = sps[1];
    Box avcC(out, "avcC");
    putBytes(out, Bytes{1, profile, sps[2], sps[3], 0xff, 0xe1});  // 4 byte lengths in front of the units, one SPS
    put16(out, sps.size());
    putBytes(out, sps);
    put8(out, 1);  // one PPS
    put16(out, pps.size());
    putBytes(out, pps);
    const bool high = profile == 100 || profile == 110 || profile == 122 || profile == 144;
    if (high) putBytes(out, Bytes{0xfd, 0xf8, 0xf8, 0});  // 4:2:0 with 8 bits, the only kind the encoders are asked for
}

// Always written, because some encoders say nothing about colours in the SPS.
void putColr(Bytes& out, const Colour& colour) {
    Box colr(out, "colr");
    putText(out, "nclx");
    put16(out, static_cast<std::uint64_t>(colour.primaries));
    put16(out, static_cast<std::uint64_t>(colour.transfer));
    put16(out, static_cast<std::uint64_t>(colour.matrix));
    put8(out, colour.fullRange ? 0x80 : 0);
}

void putPictureStsd(Bytes& out, const Mp4Format& format) {
    Box stsd(out, "stsd", 0, 0);
    put32(out, 1);
    Box avc1(out, "avc1");
    putZeros(out, 6);
    put16(out, 1);  // the data is in this file, see dref
    putZeros(out, 16);
    put16(out, static_cast<std::uint64_t>(format.size.width));
    put16(out, static_cast<std::uint64_t>(format.size.height));
    put32(out, 0x480000);  // 72 dots per inch, both ways
    put32(out, 0x480000);
    put32(out, 0);
    put16(out, 1);      // one picture in each sample
    putZeros(out, 32);  // the encoder's name
    put16(out, 24);     // bits per pixel
    put16(out, 0xffff);
    putAvcC(out, format.video);
    putColr(out, format.colour);
}

// The size takes one byte, which is enough for 127. parseAacConfig lets no more than 64 bytes in.
void putDescriptor(Bytes& out, std::uint8_t tag, ByteView body) {
    put8(out, tag);
    put8(out, body.size());
    putBytes(out, body);
}

void putSoundStsd(Bytes& out, const AacConfig& sound) {
    Box stsd(out, "stsd", 0, 0);
    put32(out, 1);
    Box mp4a(out, "mp4a");
    putZeros(out, 6);
    put16(out, 1);  // the data is in this file, see dref
    putZeros(out, 8);
    put16(out, 2);   // channels
    put16(out, 16);  // bits in a sample
    put32(out, 0);
    put32(out, static_cast<std::uint64_t>(sound.rate) << 16);
    Box esds(out, "esds", 0, 0);
    Bytes decoder{0x40, 0x15, 0, 0, 0};  // AAC, a sound stream, no word about the buffer
    put32(decoder, kSoundBitRate);       // largest and average
    put32(decoder, kSoundBitRate);
    putDescriptor(decoder, 5, sound.data);
    Bytes stream{0, 0, 0};
    putDescriptor(stream, 4, decoder);
    putDescriptor(stream, 6, Bytes{2});
    putDescriptor(out, 3, stream);
}

// How the two tracks differ, in one place.
struct TrackView {
    const Mp4Header::Track& track;
    const Mp4Index& index;
    bool video;

    const std::vector<std::uint32_t>& sizes() const { return video ? index.pictureSizes : index.soundSizes; }
    std::uint64_t length() const { return video ? index.ticks : std::uint64_t{index.soundSizes.size()} * kAacSamples; }
    std::uint64_t movieLength() const { return (length() * kMovieScale + track.scale - 1) / track.scale; }  // rounded up
    std::uint32_t samples(const Mp4Index::Piece& piece) const { return video ? piece.pictures : piece.sounds; }
    std::int64_t place(const Mp4Index::Piece& piece) const { return video ? piece.data : piece.data + piece.pictureBytes; }
};

// How long the samples last.
void putStts(Bytes& out, const TrackView& view) {
    Box stts(out, "stts", 0, 0);
    if (view.video) {
        put32(out, view.index.runs.size());
        for (const Mp4Index::Run& run : view.index.runs) {
            put32(out, run.count);
            put32(out, run.ticks);
        }
    } else if (view.sizes().empty()) {
        put32(out, 0);
    } else {
        put32(out, 1);
        put32(out, view.sizes().size());
        put32(out, kAacSamples);
    }
}

// How many samples each chunk has. A fragment is one chunk of pictures and one of sound. Only changes are listed.
void putStsc(Bytes& out, const TrackView& view) {
    Box stsc(out, "stsc", 0, 0);
    const std::size_t countAt = out.size();
    put32(out, 0);
    std::uint32_t entries = 0, chunk = 0, last = 0;
    for (const Mp4Index::Piece& piece : view.index.pieces) {
        const std::uint32_t samples = view.samples(piece);
        if (samples == 0) continue;
        chunk += 1;
        if (samples == last) continue;
        put32(out, chunk);
        put32(out, samples);
        put32(out, 1);  // described by the first entry of stsd
        entries += 1;
        last = samples;
    }
    patch32(out, countAt, entries);
}

// Where the chunks are. With 64 bits also in small files, so that every test covers what files over 4 GB need.
void putCo64(Bytes& out, const TrackView& view) {
    Box co64(out, "co64", 0, 0);
    const std::size_t countAt = out.size();
    put32(out, 0);
    std::uint32_t chunks = 0;
    for (const Mp4Index::Piece& piece : view.index.pieces) {
        if (view.samples(piece) == 0) continue;
        put64(out, static_cast<std::uint64_t>(view.place(piece)));
        chunks += 1;
    }
    patch32(out, countAt, chunks);
}

void putStbl(Bytes& out, const TrackView& view) {
    Box stbl(out, "stbl");
    putBytes(out, view.track.stsd);
    putStts(out, view);
    if (view.video && !view.sizes().empty()) {  // a track without this box has only key frames
        Box stss(out, "stss", 0, 0);
        put32(out, view.index.keys.size());
        for (std::uint32_t key : view.index.keys) put32(out, key);
    }
    putStsc(out, view);
    {
        Box stsz(out, "stsz", 0, 0);
        put32(out, 0);  // the sizes differ
        put32(out, view.sizes().size());
        for (std::uint32_t size : view.sizes()) put32(out, size);
    }
    putCo64(out, view);
}

void putMinf(Bytes& out, const TrackView& view) {
    Box minf(out, "minf");
    if (view.video) {
        Box vmhd(out, "vmhd", 0, 1);
        putZeros(out, 8);
    } else {
        Box smhd(out, "smhd", 0, 0);
        putZeros(out, 4);
    }
    {
        Box dinf(out, "dinf");
        Box dref(out, "dref", 0, 0);
        put32(out, 1);
        Box url(out, "url ", 0, 1);  // the data is in this file
    }
    putStbl(out, view);
}

void putTrak(Bytes& out, const Mp4Header& header, const TrackView& view) {
    Box trak(out, "trak");
    {
        Box tkhd(out, "tkhd", isWide(view.movieLength()), 3);  // 3: switched on, part of the movie
        Bytes number;
        put32(number, view.video ? 1 : 2);
        put32(number, 0);
        putTimes(out, header.created, number, view.movieLength());
        putZeros(out, 12);
        put16(out, view.video ? 0 : 0x100);  // volume
        put16(out, 0);
        putMatrix(out);
        put32(out, view.video ? static_cast<std::uint64_t>(header.size.width) << 16 : 0);
        put32(out, view.video ? static_cast<std::uint64_t>(header.size.height) << 16 : 0);
    }
    Box mdia(out, "mdia");
    {
        Box mdhd(out, "mdhd", isWide(view.length()), 0);
        Bytes scale;
        put32(scale, view.track.scale);
        putTimes(out, header.created, scale, view.length());
        put32(out, 0x55c40000);  // no language
    }
    {
        Box hdlr(out, "hdlr", 0, 0);
        put32(out, 0);
        putText(out, view.video ? "vide" : "soun");
        putZeros(out, 12);
        putText(out, view.video ? "VideoHandler" : "SoundHandler");
        putZeros(out, 1);
    }
    putMinf(out, view);
}

void putTrex(Bytes& out, std::uint32_t track, std::uint32_t ticks, std::uint32_t flags) {
    Box trex(out, "trex", 0, 0);
    put32(out, track);
    put32(out, 1);  // described by the first entry of stsd
    put32(out, ticks);
    put32(out, 0);
    put32(out, flags);
}

// With an empty index it is the header of a file that is being recorded, which says that fragments follow.
void putMoov(Bytes& out, const Mp4Header& header, const Mp4Index& index) {
    const bool recording = index.pieces.empty();
    const TrackView video{header.video, index, true}, sound{header.sound, index, false};
    // A finished file gets no empty track. At the start nobody knows yet whether any sound will come.
    const bool withSound = header.sound.scale > 0 && (recording || !index.soundSizes.empty());
    const std::uint64_t length = std::max(video.movieLength(), withSound ? sound.movieLength() : 0);

    Box moov(out, "moov");
    {
        Box mvhd(out, "mvhd", isWide(length), 0);
        Bytes scale;
        put32(scale, kMovieScale);
        putTimes(out, header.created, scale, length);
        put32(out, 0x10000);  // normal speed
        put16(out, 0x100);    // full volume
        putZeros(out, 10);
        putMatrix(out);
        putZeros(out, 24);
        put32(out, 3);  // the next free track number
    }
    putTrak(out, header, video);
    if (withSound) putTrak(out, header, sound);
    if (recording) {
        Box mvex(out, "mvex");
        putTrex(out, 1, kTicksPerFrame, kOtherFlags);
        if (withSound) putTrex(out, 2, kAacSamples, kKeyFlags);
    }
}

// When the fragment's first sample begins, in ticks of its track.
void putTfdt(Bytes& out, std::uint64_t start) {
    Box tfdt(out, "tfdt", 1, 0);
    put64(out, start);
}

// The moof box and the header of the mdat box after it.
Bytes fragmentHead(const Mp4Fragment& fragment, const Mp4Index& index) {
    Bytes out;
    std::size_t picturesAt = 0, soundsAt = 0;
    {
        Box moof(out, "moof");
        {
            Box mfhd(out, "mfhd", 0, 0);
            put32(out, index.pieces.size() + 1);
        }
        {
            Box traf(out, "traf");
            {
                Box tfhd(out, "tfhd", 0, kBaseIsMoof);
                put32(out, 1);
            }
            putTfdt(out, index.ticks);
            Box trun(out, "trun", 0, kPictureRun);
            put32(out, fragment.pictures.size());
            picturesAt = out.size();
            put32(out, 0);
            for (const Mp4Picture& picture : fragment.pictures) {
                put32(out, picture.ticks);
                put32(out, picture.bytes);
                put32(out, picture.key ? kKeyFlags : kOtherFlags);
            }
        }
        if (!fragment.sounds.empty()) {
            Box traf(out, "traf");
            {
                Box tfhd(out, "tfhd", 0, kBaseIsMoof | kDefaultTicks);
                put32(out, 2);
                put32(out, kAacSamples);
            }
            putTfdt(out, std::uint64_t{index.soundSizes.size()} * kAacSamples);
            Box trun(out, "trun", 0, kSoundRun);
            put32(out, fragment.sounds.size());
            soundsAt = out.size();
            put32(out, 0);
            for (std::uint32_t size : fragment.sounds) put32(out, size);
        }
    }
    const std::size_t data = out.size() + 8;
    patch32(out, picturesAt, data);
    if (!fragment.sounds.empty()) patch32(out, soundsAt, data + fragment.pictureData.size());
    put32(out, 8 + fragment.pictureData.size() + fragment.soundData.size());
    putText(out, "mdat");
    return out;
}

void addToIndex(Mp4Index& index, const std::vector<Mp4Picture>& pictures, const std::vector<std::uint32_t>& sounds,
                std::int64_t start, std::int64_t data) {
    Mp4Index::Piece piece{start, data, static_cast<std::uint32_t>(pictures.size()), 0, static_cast<std::uint32_t>(sounds.size())};
    for (const Mp4Picture& picture : pictures) {
        index.pictureSizes.push_back(picture.bytes);
        if (picture.key) index.keys.push_back(static_cast<std::uint32_t>(index.pictureSizes.size()));
        if (index.runs.empty() || index.runs.back().ticks != picture.ticks) index.runs.push_back({0, picture.ticks});
        index.runs.back().count += 1;
        index.ticks += picture.ticks;
        piece.pictureBytes += picture.bytes;
    }
    index.soundSizes.insert(index.soundSizes.end(), sounds.begin(), sounds.end());
    index.pieces.push_back(piece);
}

// Whole seconds first: all ticks as nanoseconds would leave 64 bits after three and a half days.
Nanos lengthOf(const Mp4Header& header, const Mp4Index& index) {
    const std::uint64_t scale = header.video.scale, second = kSecond;
    return static_cast<Nanos>(index.ticks / scale * second + index.ticks % scale * second / scale);
}

// Reading. Everything here may be damaged.

constexpr std::uint32_t typeOf(std::string_view name) {
    std::uint32_t type = 0;
    for (char c : name) type = type << 8 | static_cast<std::uint8_t>(c);
    return type;
}

// Never reads past the end. After an attempt `ok` stays false and all numbers are 0.
class Reader {
public:
    explicit Reader(ByteView data) : data_(data) {}
    void skip(std::size_t n) {
        if (n > data_.size()) ok = false;
        data_ = data_.subspan(std::min(n, data_.size()));
    }
    std::uint64_t number(std::size_t n) {
        const ByteView bytes = data_;
        skip(n);
        std::uint64_t value = 0;
        if (ok) {
            for (std::uint8_t byte : bytes.first(n)) value = value << 8 | byte;
        }
        return value;
    }
    std::uint32_t u32() { return static_cast<std::uint32_t>(number(4)); }
    std::size_t left() const { return data_.size(); }

    bool ok = true;

private:
    ByteView data_;
};

struct BoxView {
    std::uint32_t type = 0;
    ByteView whole, body;
};

// Calls visit(box) for every box inside another one. False when the sizes do not add up.
template <class Visit>
bool eachBox(ByteView inside, Visit&& visit) {
    while (!inside.empty()) {
        Reader head(inside);
        const std::uint32_t size = head.u32(), type = head.u32();
        if (!head.ok || size < 8 || size > inside.size()) return false;
        visit(BoxView{type, inside.first(size), inside.first(size).subspan(8)});
        inside = inside.subspan(size);
    }
    return true;
}

// The first box of this type, or one without anything in it.
BoxView findBox(ByteView inside, std::string_view type) {
    BoxView found;
    eachBox(inside, [&](const BoxView& box) {
        if (found.whole.empty() && box.type == typeOf(type)) found = box;
    });
    return found;
}

// The moov box that is read is the one from the start of a recording. Its lengths are 0, so its times always have 32 bits, see
// putTimes.
bool parseTrak(ByteView trak, Mp4Header& header) {
    const ByteView mdia = findBox(trak, "mdia").body;
    const ByteView stbl = findBox(findBox(mdia, "minf").body, "stbl").body;
    const ByteView stsd = findBox(stbl, "stsd").whole;

    Reader hdlr(findBox(mdia, "hdlr").body);
    hdlr.skip(8);
    const std::uint32_t kind = hdlr.u32();
    Reader mdhd(findBox(mdia, "mdhd").body);
    mdhd.skip(12);  // version and flags, created, changed
    const Mp4Header::Track track{mdhd.u32(), Bytes(stsd.begin(), stsd.end())};
    if (!hdlr.ok || !mdhd.ok || track.scale == 0 || track.stsd.empty()) return false;
    if (kind == typeOf("soun")) header.sound = track;
    if (kind != typeOf("vide")) return true;

    Reader tkhd(findBox(trak, "tkhd").body);
    tkhd.skip(12 + 12 + 16 + 36);  // as in mdhd, then number and length, volume and what is around it, matrix
    header.size.width = static_cast<int>(tkhd.u32() >> 16);
    header.size.height = static_cast<int>(tkhd.u32() >> 16);
    header.video = track;
    return tkhd.ok;
}

// Boxes it does not know are skipped, so that files of other versions of the mod can be read.
std::optional<Mp4Header> parseMoov(ByteView body) {
    Mp4Header header;
    bool ok = true;
    const bool whole = eachBox(body, [&](const BoxView& box) {
        if (box.type == typeOf("trak") && !parseTrak(box.body, header)) ok = false;
    });
    Reader mvhd(findBox(body, "mvhd").body);
    mvhd.skip(4);  // version and flags
    header.created = mvhd.u32();
    if (!whole || !ok || !mvhd.ok || header.video.scale == 0) return std::nullopt;
    return header;
}

// What a moof box says.
struct FragmentInfo {
    std::vector<Mp4Picture> pictures;
    std::vector<std::uint32_t> sounds;
    std::uint64_t pictureBytes = 0, soundBytes = 0;
    std::uint32_t picturesAt = 0, soundsAt = 0;  // places of the data, from the start of the moof box
};

bool parseTrun(std::uint32_t track, std::uint32_t flags, Reader& trun, FragmentInfo& info) {
    const std::uint32_t samples = trun.u32(), at = trun.u32();
    if (track == 1 && flags == kPictureRun && info.pictures.empty()) {
        info.picturesAt = at;
        for (std::uint32_t i = 0; i < samples && trun.ok; ++i) {
            const std::uint32_t ticks = trun.u32(), bytes = trun.u32(), kind = trun.u32();
            info.pictures.push_back({bytes, ticks, kind == kKeyFlags});
            info.pictureBytes += bytes;
        }
    } else if (track == 2 && flags == kSoundRun && info.sounds.empty()) {
        info.soundsAt = at;
        for (std::uint32_t i = 0; i < samples && trun.ok; ++i) {
            info.sounds.push_back(trun.u32());
            info.soundBytes += info.sounds.back();
        }
    } else {
        return false;
    }
    return trun.ok;
}

bool parseTraf(ByteView traf, const Mp4Index& index, FragmentInfo& info) {
    bool ok = true;
    std::uint32_t track = 0;
    const bool whole = eachBox(traf, [&](const BoxView& box) {
        Reader body(box.body);
        const std::uint32_t flags = body.u32() & 0xffffff;
        if (box.type == typeOf("tfhd")) {
            track = body.u32();
        } else if (box.type == typeOf("tfdt")) {
            const std::uint64_t expected = track == 1 ? index.ticks : std::uint64_t{index.soundSizes.size()} * kAacSamples;
            if (body.number(8) != expected) ok = false;
        } else if (box.type == typeOf("trun")) {
            if (!parseTrun(track, flags, body, info)) ok = false;
        }
        if (!body.ok) ok = false;
    });
    return whole && ok;
}

// Nothing unless it is one of ours and goes on exactly where the index ends. `moof` is the whole box.
std::optional<FragmentInfo> parseMoof(ByteView moof, const Mp4Index& index) {
    FragmentInfo info;
    bool ok = true;
    const bool whole = eachBox(moof.subspan(8), [&](const BoxView& box) {
        if (box.type == typeOf("traf") && !parseTraf(box.body, index, info)) ok = false;
    });
    const std::uint64_t data = moof.size() + 8;
    if (!whole || !ok || info.pictures.empty() || info.picturesAt != data) return std::nullopt;
    if (!info.sounds.empty() && info.soundsAt != data + info.pictureBytes) return std::nullopt;
    return info;
}

// What the file says about one box. The size may reach past the end of the file.
struct BoxHead {
    std::uint64_t size = 0;
    std::uint32_t type = 0;
    bool wide = false;  // the size has 64 bits

    bool is(std::string_view name) const { return type == typeOf(name); }
};

// Nothing when there is no sensible box at this place.
Result<std::optional<BoxHead>> boxAt(File& file, std::int64_t at) {
    const std::int64_t left = file.size() - at;
    if (left < 8) return std::nullopt;
    std::array<std::uint8_t, 16> buffer{};
    const auto bytes = std::span(buffer).first(left < 16 ? 8 : 16);
    if (Status read = file.read(at, bytes); !read) return std::unexpected(read.error());
    Reader reader(bytes);
    BoxHead head;
    head.size = reader.u32();
    head.type = reader.u32();
    head.wide = head.size == 1;
    if (head.wide) head.size = reader.number(8);
    if (!reader.ok || head.size < (head.wide ? 16 : 8)) return std::nullopt;
    return head;
}

struct Contents {
    Mp4Scan scan;
    std::int64_t gap = 0;  // where the free box is, or the mdat header after finishing
    Mp4Header header;
    Mp4Index index;
};

// A part of a file, byte by byte. After an error all bytes are 0, and `status` says what went wrong.
class ByteStream {
public:
    ByteStream(File& file, std::int64_t from, std::int64_t to) : file_(file), at_(from), to_(to) {}
    std::uint8_t next() {
        if (place_ == block_.size() && !readBlock()) return 0;
        const std::uint8_t byte = block_[place_];
        place_ += 1;
        return byte;
    }

    Status status;

private:
    bool readBlock() {
        if (!status || at_ >= to_) return false;
        block_.resize(static_cast<std::size_t>(std::min(kReadSize, to_ - at_)));
        status = file_.read(at_, block_);
        at_ += std::ssize(block_);
        place_ = 0;
        if (!status) block_.clear();
        return status.has_value();
    }

    File& file_;
    std::int64_t at_, to_;
    Bytes block_;
    std::size_t place_ = 0;
};

// Whether the next picture is all there. The lengths of its units have to add up. No unit has three zeros in a row, because
// H.264 puts a 3 behind every second one, and none ends in a zero.
bool pictureArrived(ByteStream& data, std::uint32_t left) {
    while (left > 0) {
        if (left < 4) return false;
        std::uint32_t unit = 0;
        for (int i = 0; i < 4; ++i) unit = unit << 8 | data.next();
        left -= 4;
        if (unit == 0 || unit > left) return false;
        left -= unit;
        int zeros = 0;
        for (; unit > 0; unit -= 1) {
            zeros = data.next() == 0 ? zeros + 1 : 0;
            if (zeros == 3) return false;
        }
        if (zeros > 0) return false;
    }
    return true;
}

// Whether the next packet of sound is all there. AAC may fill a packet up with zeros, but it has other bits between them at
// least every 270 bytes, and a 1 bit in the last byte.
bool soundArrived(ByteStream& data, std::uint32_t left) {
    int zeros = 0;
    for (; left > 0; left -= 1) {
        zeros = data.next() == 0 ? zeros + 1 : 0;
        if (zeros == kDiskBlock) return false;
    }
    return zeros == 0;
}

// Whether all data of a fragment reached the disk. Each fragment was synced before the next one was written, so only the last
// one can have its full size and still have holes after a power cut, anywhere. They read as zeros.
Result<bool> dataArrived(File& file, const FragmentInfo& info, std::int64_t data, std::int64_t end) {
    const auto next = boxAt(file, end);
    if (!next) return std::unexpected(next.error());
    if (*next && (*next)->is("moof")) return true;
    ByteStream stream(file, data, end);
    const bool arrived =
        std::ranges::all_of(info.pictures, [&](const Mp4Picture& picture) { return pictureArrived(stream, picture.bytes); }) &&
        std::ranges::all_of(info.sounds, [&](std::uint32_t bytes) { return soundArrived(stream, bytes); });
    if (!stream.status) return std::unexpected(stream.status.error());
    return arrived;
}

// Takes the fragment at scan.end into the index and moves scan.end behind it. False when there is no whole one.
Result<bool> readFragment(File& file, Contents& contents) {
    const std::int64_t start = contents.scan.end;
    const auto left = static_cast<std::uint64_t>(file.size() - start);
    const auto head = boxAt(file, start);
    if (!head) return std::unexpected(head.error());
    if (!*head || !(*head)->is("moof") || (*head)->size > kLargestBox || (*head)->size + 8 > left) return false;

    const auto moofSize = static_cast<std::size_t>((*head)->size);
    Bytes buffer(moofSize + 8);  // with the header of the mdat box
    if (Status read = file.read(start, buffer); !read) return std::unexpected(read.error());
    const auto info = parseMoof(ByteView(buffer).first(moofSize), contents.index);
    if (!info) return false;
    Reader mdat(ByteView(buffer).subspan(moofSize));
    const std::uint32_t mdatSize = mdat.u32(), mdatType = mdat.u32();
    const std::uint64_t dataSize = info->pictureBytes + info->soundBytes;
    if (mdatType != typeOf("mdat") || mdatSize != dataSize + 8 || dataSize > left - buffer.size()) return false;

    const std::int64_t data = start + static_cast<std::int64_t>(buffer.size());
    const std::int64_t end = data + static_cast<std::int64_t>(dataSize);
    const auto arrived = dataArrived(file, *info, data, end);
    if (!arrived || !*arrived) return arrived;
    addToIndex(contents.index, info->pictures, info->sounds, start, data);
    contents.scan.end = end;
    return true;
}

// One of the tables in stbl.
struct Table {
    std::uint32_t count = 0;
    Reader entries;
    bool ok = false;  // the box is there and as large as its number of entries says
};

Table readTable(ByteView stbl, std::string_view type, std::size_t entrySize) {
    Reader body(findBox(stbl, type).body);
    body.skip(type == "stsz" ? 8 : 4);  // version and flags. stsz also has a size for all samples, which is 0
    const std::uint32_t count = body.u32();
    return {count, body, body.ok && body.left() == std::uint64_t{count} * entrySize};
}

struct Chunk {
    std::uint64_t at = 0, end = 0;
};

// The chunks of a track, in the order of the file. Nothing when its tables do not fit together.
std::optional<std::vector<Chunk>> readChunks(ByteView stbl, bool isVideo) {
    Table stts = readTable(stbl, "stts", 8), stsc = readTable(stbl, "stsc", 12);
    Table stsz = readTable(stbl, "stsz", 4), co64 = readTable(stbl, "co64", 8);
    if (findBox(stbl, "stsd").body.empty() || !stts.ok || !stsc.ok || !stsz.ok || !co64.ok) return std::nullopt;

    std::uint64_t timed = 0;
    for (std::uint32_t i = 0; i < stts.count; ++i) {
        timed += stts.entries.u32();
        stts.entries.skip(4);
    }
    if (timed != stsz.count) return std::nullopt;

    if (isVideo) {
        Table stss = readTable(stbl, "stss", 4);
        std::uint32_t last = 0;
        for (std::uint32_t i = 0; i < stss.count && stss.ok; ++i) {
            const std::uint32_t key = stss.entries.u32();
            if (key <= last || key > stsz.count) stss.ok = false;
            last = key;
        }
        if (!stss.ok) return std::nullopt;
    }

    std::vector<Chunk> chunks;
    std::uint32_t runs = 0, nextRun = stsc.entries.u32(), samples = 0, used = 0;  // nextRun is the chunk where it begins
    for (std::uint32_t chunk = 1; chunk <= co64.count; ++chunk) {
        if (runs < stsc.count && nextRun == chunk) {
            samples = stsc.entries.u32();
            stsc.entries.skip(4);
            runs += 1;
            if (runs < stsc.count) nextRun = stsc.entries.u32();
        }
        used += samples;
        const std::uint64_t at = co64.entries.number(8);
        if (!chunks.empty() && at < chunks.back().end) return std::nullopt;
        std::uint64_t to = at;
        for (std::uint32_t i = 0; i < samples; ++i) {
            const std::uint32_t size = stsz.entries.u32();
            if (size == 0) return std::nullopt;  // a hole, or behind the end of the table
            to += size;
        }
        chunks.push_back({at, to});
    }
    if (runs != stsc.count || used != stsz.count) return std::nullopt;
    return chunks;
}

// Whether an index is all there and names the data that ends at `end`. It is judged by itself: when it differs from what the
// start of the file and the fragments say, they can be the damaged ones, and a file that plays must not be changed.
bool indexFits(ByteView moov, std::uint64_t end) {
    std::vector<Chunk> video, sound;
    bool ok = true;
    const bool whole = eachBox(moov, [&](const BoxView& box) {
        if (box.type != typeOf("trak")) return;
        const ByteView mdia = findBox(box.body, "mdia").body;
        Reader hdlr(findBox(mdia, "hdlr").body);
        hdlr.skip(8);
        const std::uint32_t kind = hdlr.u32();
        const bool isVideo = kind == typeOf("vide");
        auto chunks = readChunks(findBox(findBox(mdia, "minf").body, "stbl").body, isVideo);
        if (chunks && (isVideo || kind == typeOf("soun"))) (isVideo ? video : sound) = std::move(*chunks);
        else ok = false;
    });
    if (!whole || !ok || video.empty()) return false;
    // The sound of a fragment begins where its pictures end, and the last fragment ends with the data.
    auto pictures = video.begin();
    for (const Chunk& chunk : sound) {
        while (pictures != video.end() && pictures->end < chunk.at) ++pictures;
        if (pictures == video.end() || pictures->end != chunk.at) return false;
    }
    return std::max(video.back().end, sound.empty() ? 0 : sound.back().end) == end;
}

// Whether a whole index begins here and ends with the file.
Result<bool> endsWithIndex(File& file, std::int64_t at) {
    const auto head = boxAt(file, at);
    if (!head) return std::unexpected(head.error());
    const std::int64_t size = file.size() - at;
    if (!*head || !(*head)->is("moov") || (*head)->size != static_cast<std::uint64_t>(size)) return false;
    Bytes buffer(static_cast<std::size_t>(size));
    if (Status read = file.read(at, buffer); !read) return std::unexpected(read.error());
    return indexFits(ByteView(buffer).subspan(8), static_cast<std::uint64_t>(at));
}

// Where the zeros at the end of the file begin, but not before `from`.
Result<std::int64_t> writtenEnd(File& file, std::int64_t from) {
    Bytes block;
    for (std::int64_t end = file.size(); end > from;) {
        block.resize(static_cast<std::size_t>(std::min(kReadSize, end - from)));
        end -= std::ssize(block);
        if (Status read = file.read(end, block); !read) return std::unexpected(read.error());
        const auto last = std::ranges::find_if(block.rbegin(), block.rend(), [](std::uint8_t byte) { return byte != 0; });
        if (last != block.rend()) return end + (block.rend() - last);
    }
    return from;
}

// Whether there can be a moof box in this part of the file. Our first ones are never far away, so it does not look through
// gigabytes: a part that is too long counts as yes.
Result<bool> mayHoldFragment(File& file, std::int64_t from, std::int64_t to) {
    if (to - from > static_cast<std::int64_t>(kLargestBox)) return true;
    ByteStream stream(file, from, to);
    std::uint32_t type = 0;
    for (std::int64_t at = from; at < to; ++at) {
        type = type << 8 | stream.next();
        if (type == typeOf("moof")) return true;
    }
    if (!stream.status) return std::unexpected(stream.status.error());
    return false;
}

// For a file without a readable fragment: whether it is certain that nothing is lost with it. What a crash leaves then ends
// inside the start or the first fragment, or has only zeros from there on. Anything else is a file of others, or one of ours with
// damage in front of pictures that are still there. `startEnd` is where the start ends, or 0 when its moov cannot be read.
Result<bool> holdsNothing(File& file, std::int64_t gapAt, std::int64_t startEnd) {
    const auto written = writtenEnd(file, gapAt);
    if (!written) return std::unexpected(written.error());
    const auto stopsInHeadAt = [&](std::int64_t at) { return *written < at + 8; };  // no type of a box ends in a zero

    if (stopsInHeadAt(gapAt)) return true;
    const auto gap = boxAt(file, gapAt);
    if (!gap) return std::unexpected(gap.error());
    if (!*gap || !(*gap)->is("free") || (*gap)->size != kGapSize) return false;  // the header changes only after a fragment

    const std::int64_t moovAt = gapAt + kGapSize;
    if (stopsInHeadAt(moovAt)) return true;
    const auto moov = boxAt(file, moovAt);
    if (!moov) return std::unexpected(moov.error());
    if (!*moov || !(*moov)->is("moov")) return false;
    std::int64_t fragmentsFrom = moovAt + 8;
    if (startEnd > 0) {
        if (stopsInHeadAt(startEnd)) return true;
        const auto first = boxAt(file, startEnd);
        if (!first) return std::unexpected(first.error());
        if (!*first || !(*first)->is("moof")) return false;
        fragmentsFrom = startEnd + 8;  // a second one was only written after the first one was safe
    } else {
        const std::uint64_t inFile = static_cast<std::uint64_t>(file.size() - moovAt);
        const std::uint64_t beforeZeros = static_cast<std::uint64_t>(*written - moovAt);
        // Complete, because its own last number is not 0, and still it cannot be read.
        if ((*moov)->size <= inFile && (*moov)->size < beforeZeros + 4) return false;
    }
    const auto more = mayHoldFragment(file, fragmentsFrom, *written);
    if (!more) return std::unexpected(more.error());
    return !*more;
}

// Reads the moov box at the start into contents.header, and moves scan.end behind it. False when that is not possible.
Result<bool> readStart(File& file, Contents& contents) {
    const std::int64_t at = contents.gap + kGapSize;
    const auto moov = boxAt(file, at);
    if (!moov) return std::unexpected(moov.error());
    if (!*moov || !(*moov)->is("moov") || (*moov)->size > kLargestBox) return false;
    if ((*moov)->size > static_cast<std::uint64_t>(file.size() - at)) return false;
    Bytes buffer(static_cast<std::size_t>((*moov)->size));
    if (Status read = file.read(at, buffer); !read) return std::unexpected(read.error());
    auto header = parseMoov(ByteView(buffer).subspan(8));
    if (!header) return false;
    contents.header = std::move(*header);
    contents.scan.end = at + std::ssize(buffer);
    return true;
}

Result<Contents> readContents(File& file) {
    Contents contents;
    Mp4Scan& scan = contents.scan;
    const std::int64_t size = file.size();
    const auto fits = [&](const BoxHead& head, std::int64_t at) { return head.size <= static_cast<std::uint64_t>(size - at); };

    const auto ftyp = boxAt(file, 0);
    if (!ftyp) return std::unexpected(ftyp.error());
    if (size < 8) scan.state = Mp4State::empty;
    if (!*ftyp || !(*ftyp)->is("ftyp") || (*ftyp)->size > 1024) return contents;
    if (!fits(**ftyp, 0)) {
        scan.state = Mp4State::empty;  // it stopped inside the very first write
        return contents;
    }
    contents.gap = static_cast<std::int64_t>((*ftyp)->size);

    const auto gap = boxAt(file, contents.gap);
    if (!gap) return std::unexpected(gap.error());
    const bool finished = *gap && (*gap)->is("mdat") && (*gap)->wide;
    const bool recording = *gap && (*gap)->is("free") && (*gap)->size == kGapSize;
    if (finished && fits(**gap, contents.gap)) {
        const std::int64_t end = contents.gap + static_cast<std::int64_t>((*gap)->size);
        const auto indexed = endsWithIndex(file, end);
        if (!indexed) return std::unexpected(indexed.error());
        if (*indexed) {
            scan.state = Mp4State::finished;
            scan.end = end;
            return contents;
        }
        // The index is damaged. The fragments are still there.
    }

    // No box at all is possible when the header was changed only in part.
    const auto started = finished || recording || !*gap ? readStart(file, contents) : Result<bool>(false);
    if (!started) return std::unexpected(started.error());
    while (*started) {
        const auto more = readFragment(file, contents);
        if (!more) return std::unexpected(more.error());
        if (!*more) break;
    }
    if (contents.index.pieces.empty()) {
        const auto nothing = holdsNothing(file, contents.gap, scan.end);
        if (!nothing) return std::unexpected(nothing.error());
        if (*nothing) scan.state = Mp4State::empty;
        return contents;
    }
    // The damage in the start has hidden the sound track. Left alone, because a repair would lose all sound.
    if (contents.header.sound.scale == 0 && !contents.index.soundSizes.empty()) return contents;
    scan.fragments = static_cast<int>(contents.index.pieces.size());
    scan.pictures = static_cast<int>(contents.index.pictureSizes.size());
    scan.sounds = static_cast<int>(contents.index.soundSizes.size());
    scan.length = lengthOf(contents.header, contents.index);
    const auto next = boxAt(file, scan.end);
    if (!next) return std::unexpected(next.error());
    scan.state = *next && (*next)->is("moov") ? Mp4State::indexAdded : Mp4State::unfinished;
    return contents;
}

// Cuts off everything after the last whole fragment and takes the two finishing steps. Wherever it stops, the fragments stay
// as they are, and it can be done again.
Status finishFile(File& file, const Mp4Header& header, const Mp4Index& index, std::int64_t gap, std::int64_t end) {
    if (file.size() != end) {
        if (Status cut = file.truncate(end); !cut) return cut;
    }
    if (index.pieces.empty()) return std::unexpected("nothing was recorded");

    Bytes moov;
    putMoov(moov, header, index);
    Status added = file.append(moov);
    // The index has to be on the disk before the header points at it.
    if (added) added = file.sync();
    if (!added) {
        (void)file.truncate(end);  // when this fails too, the repair finds the end by itself
        return added;
    }

    // All 16 bytes are in the first sector of the disk, so a power cut leaves either the old ones or the new ones.
    Bytes mdat;
    put32(mdat, 1);  // the size follows, with 64 bits
    putText(mdat, "mdat");
    put64(mdat, static_cast<std::uint64_t>(end - gap));
    if (Status changed = file.overwrite(gap, mdat); !changed) return changed;
    // No reason for an error: the index is safe, and with the old header the file plays as well and can be repaired.
    (void)file.sync();
    return {};
}

// Calls visit(unit) for everything between start codes.
template <class Visit>
void eachUnit(ByteView stream, Visit&& visit) {
    std::optional<std::size_t> start;  // of the unit that is being looked at
    const auto unitEnds = [&](std::size_t end) {
        if (!start) return;
        while (end > *start && stream[end - 1] == 0) end -= 1;  // zeros before the next start code belong to it
        if (end > *start) visit(stream.subspan(*start, end - *start));
    };
    std::size_t i = 0;
    while (i + 2 < stream.size()) {
        if (stream[i + 2] > 1) {
            i += 3;  // no start code can lie over this byte
        } else if (stream[i] == 0 && stream[i + 1] == 0 && stream[i + 2] == 1) {
            unitEnds(i);
            i += 3;
            start = i;
        } else {
            i += 1;
        }
    }
    unitEnds(stream.size());
}

constexpr int kIdrSlice = 5, kSpsUnit = 7, kPpsUnit = 8, kDelimiter = 9, kFiller = 12;
int unitType(ByteView unit) { return unit[0] & 31; }

// The rates that an AudioSpecificConfig names with a number.
constexpr std::array kAacRates{96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};

}  // namespace

Result<AvcConfig> parseAvcConfig(ByteView withStartCodes) {
    AvcConfig config;
    eachUnit(withStartCodes, [&](ByteView unit) {
        if (unitType(unit) == kSpsUnit && config.sps.empty()) config.sps.assign(unit.begin(), unit.end());
        if (unitType(unit) == kPpsUnit && config.pps.empty()) config.pps.assign(unit.begin(), unit.end());
    });
    // avcC repeats three bytes of the SPS and has 16 bits for each size.
    if (config.sps.size() < 4 || config.sps.size() > 0xffff || config.pps.empty() || config.pps.size() > 0xffff) {
        return std::unexpected("no usable SPS and PPS from the video encoder");
    }
    return config;
}

Result<AvcPicture> parseAvcPicture(ByteView withStartCodes) {
    AvcPicture picture;
    picture.data.reserve(withStartCodes.size() + 16);  // a length can be one byte longer than the start code it replaces
    eachUnit(withStartCodes, [&](ByteView unit) {
        const int type = unitType(unit);
        if (type == kSpsUnit || type == kPpsUnit || type == kDelimiter || type == kFiller) return;
        if (type == kIdrSlice) picture.key = true;
        put32(picture.data, unit.size());
        putBytes(picture.data, unit);
    });
    if (picture.data.empty()) return std::unexpected("a video packet without a picture");
    return picture;
}

Result<AacConfig> parseAacConfig(ByteView audioSpecificConfig) {
    const ByteView config = audioSpecificConfig;
    if (config.size() < 2 || config.size() > 64) return std::unexpected("no usable settings from the sound encoder");
    // 5 bits for the kind of AAC, 4 for the rate, 4 for the channels.
    const unsigned bits = static_cast<unsigned>(config[0]) << 8 | config[1];
    const unsigned kind = bits >> 11, rate = bits >> 7 & 15, channels = bits >> 3 & 15;
    if (kind != 2 || channels != 2 || rate >= kAacRates.size()) {
        return std::unexpected("the sound encoder does not make stereo AAC LC");
    }
    return AacConfig{Bytes(config.begin(), config.end()), kAacRates[rate]};
}

Result<Mp4Writer> Mp4Writer::create(std::unique_ptr<File> file, const Mp4Format& format) {
    Mp4Writer writer;
    Mp4Header& header = writer.header_;
    header.size = format.size;
    header.created = format.created > 0 ? static_cast<std::uint64_t>(format.created) + kFrom1904To1970 : 0;
    header.video.scale = static_cast<std::uint32_t>(format.fps) * kTicksPerFrame;
    putPictureStsd(header.video.stsd, format);
    if (format.sound) {
        header.sound.scale = static_cast<std::uint32_t>(format.sound->rate);
        putSoundStsd(header.sound.stsd, *format.sound);
    }

    Bytes start;
    {
        Box ftyp(start, "ftyp");
        putText(start, "isom");
        put32(start, 512);
        putText(start, "isomiso2iso5iso6avc1mp41");
    }
    writer.gap_ = static_cast<std::int64_t>(start.size());
    {
        Box gap(start, "free");
        putZeros(start, kGapSize - 8);
    }
    putMoov(start, header, writer.index_);
    if (Status written = file->append(start); !written) return std::unexpected(written.error());
    writer.end_ = static_cast<std::int64_t>(start.size());
    writer.file_ = std::move(file);
    return writer;
}

Status Mp4Writer::add(const Mp4Fragment& fragment) {
    const Bytes head = fragmentHead(fragment, index_);
    for (ByteView part : {ByteView(head), ByteView(fragment.pictureData), ByteView(fragment.soundData)}) {
        if (part.empty()) continue;
        if (Status written = file_->append(part); !written) return written;
    }
    // Android's shared storage may take the bytes and only find out here that the disk is full. The index must never name
    // data that is not on the disk, so the fragment counts only after this.
    if (Status synced = file_->sync(); !synced) return synced;
    const std::int64_t data = end_ + static_cast<std::int64_t>(head.size());
    addToIndex(index_, fragment.pictures, fragment.sounds, end_, data);
    end_ = data + static_cast<std::int64_t>(fragment.pictureData.size() + fragment.soundData.size());
    return {};
}

Status Mp4Writer::finish() { return finishFile(*file_, header_, index_, gap_, end_); }

std::int64_t Mp4Writer::bytes() const { return end_; }
Nanos Mp4Writer::length() const { return lengthOf(header_, index_); }
int Mp4Writer::fragments() const { return static_cast<int>(index_.pieces.size()); }
int Mp4Writer::pictures() const { return static_cast<int>(index_.pictureSizes.size()); }
int Mp4Writer::sounds() const { return static_cast<int>(index_.soundSizes.size()); }

Result<Mp4Scan> scanMp4(File& file) {
    const auto contents = readContents(file);
    if (!contents) return std::unexpected(contents.error());
    return contents->scan;
}

Result<Mp4Scan> repairMp4(File& file) {
    const auto contents = readContents(file);
    if (!contents) return std::unexpected(contents.error());
    const Mp4Scan& scan = contents->scan;
    if (scan.state != Mp4State::unfinished && scan.state != Mp4State::indexAdded) return scan;
    if (Status done = finishFile(file, contents->header, contents->index, contents->gap, scan.end); !done) {
        return std::unexpected(done.error());
    }
    return scan;
}

}  // namespace gdr
