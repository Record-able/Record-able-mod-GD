#include "core/segments.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iterator>
#include <utility>

#include "core/log.hpp"

namespace gdr {
namespace {

// A fragment is what is written and synced at once, so it is also what a crash can cost.
constexpr Nanos kFragmentMin = kSecond / 2;      // a key frame earlier than this does not start a new one
constexpr Nanos kFragmentMax = kSecond * 3 / 2;  // without a key frame it ends here
constexpr Nanos kSoundWait = 5 * kSecond;        // how long the pictures of a new file wait for late sound
constexpr Nanos kSoundSlack = 500'000;           // Android gives picture times in whole microseconds, rounded down

std::int64_t roundedDivision(std::int64_t a, std::int64_t b) { return (a >= 0 ? a + b / 2 : a - b / 2) / b; }

std::int64_t unixSeconds() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::seconds>(now).count();
}

// "12 bytes: 00 00 00 05 41 80 80 80", enough to see how an encoder writes its packets
std::string lookOf(ByteView packet) {
    std::string look = std::to_string(packet.size()) + " bytes:";
    for (std::uint8_t byte : packet.first(std::min<std::size_t>(packet.size(), 8))) {
        char hex[4];
        std::snprintf(hex, sizeof hex, " %02x", byte);
        look += hex;
    }
    return look;
}

}  // namespace

Nanos aacPacketTime(std::int64_t n, int delay, int rate) {
    const std::int64_t samples = n * kAacSamples - delay;
    // Whole seconds first, so that hours of samples do not overflow.
    return samples / rate * kSecond + samples % rate * kSecond / rate;
}

SegmentWriter::SegmentWriter(SegmentStore& store) : store_(store) {}

Status SegmentWriter::startVideo(const VideoHeader& header) {
    header_ = header;
    if (header.parameterSets.empty()) return {};
    auto config = parseAvcConfig(header.parameterSets);
    if (!config) return std::unexpected(config.error());
    video_ = std::move(*config);
    return {};
}

Status SegmentWriter::startSound(const SoundHeader& header) {
    auto config = parseAacConfig(header.config);
    if (!config) {
        soundOver_ = true;
        return std::unexpected(config.error());
    }
    aac_ = std::move(*config);
    delay_ = header.delay;
    return {};
}

void SegmentWriter::endSound() { soundOver_ = true; }

Status SegmentWriter::addPicture(VideoPacket packet) {
    if (!failed_) return failed_;
    if (!video_) {
        if (auto config = parseAvcConfig(packet.data)) video_ = std::move(*config);
    }
    auto avc = parseAvcPicture(packet.data);
    if (!avc) {
        if (parseAvcConfig(packet.data)) return {};  // some encoders send the parameter sets by themselves
        if (withoutPicture_ == 0) firstWithoutPicture_ = lookOf(packet.data);
        withoutPicture_ += 1;
        return {};
    }
    pictures_.push_back({std::move(*avc), packet.time});
    return failed_ = pump(false);
}

Status SegmentWriter::addSound(Bytes packet) {
    if (!failed_) return failed_;
    if (!aac_) return {};
    sounds_.push_back(std::move(packet));
    return failed_ = pump(false);
}

void SegmentWriter::split(Nanos at, std::uint64_t tag) { splits_.push_back({at, tag}); }

Status SegmentWriter::finish() {
    Status status = failed_;
    if (status) status = pump(true);
    if (open_) {
        const std::int64_t next = open_->frame + 1;
        const Status closed = close(open_->start + next * kSecond / header_.fps, next);
        if (status) status = closed;
    }
    pictures_.clear();
    sounds_.clear();
    if (withoutPicture_ > 0) {
        writeLog(LogLevel::warn, std::to_string(withoutPicture_) + " packets of the video encoder held no picture, the first one had " +
                                     firstWithoutPicture_);
        withoutPicture_ = 0;
    }
    return status;
}

std::int64_t SegmentWriter::bytes() const {
    return open_ ? open_->writer.bytes() + std::ssize(open_->fragment.pictureData) : 0;
}

int SegmentWriter::droppedPictures() const { return dropped_; }

// Where the next picture goes, in frames after the file's first one. Always counted from there, so that errors cannot add up.
std::int64_t SegmentWriter::place(Nanos time) const {
    return std::max(roundedDivision((time - open_->start) * header_.fps, kSecond), open_->frame + 1);
}

Nanos SegmentWriter::soundTime(std::int64_t n) const { return aacPacketTime(n, delay_, aac_->rate); }

// Moves the waiting pictures into fragments and files, as far as the sound has come. At the end nothing waits any more.
Status SegmentWriter::pump(bool end) {
    while (!pictures_.empty()) {
        const Picture& picture = pictures_.front();
        const Nanos halfPicture = kSecond / 2 / header_.fps;
        const auto due = [&] { return !splits_.empty() && splits_.front().at <= picture.time + halfPicture; };
        if (picture.avc.key && (!open_ || due())) {
            // The old file still needs all sound from before the cut. The first one needs to know whether there is sound.
            const Nanos soundUntil = aac_ ? soundTime(firstSound_ + std::ssize(sounds_)) : 0;
            const bool soundMissing = open_ ? open_->sound && soundUntil < picture.time : !aac_;
            const bool patient = !end && !soundOver_ && pictures_.back().time - picture.time < kSoundWait;
            if (soundMissing && patient) return {};
            // A file that begins before the sound would need a hole there, which a plain MP4 cannot describe.
            const bool beforeSound = aac_ && soundTime(0) > picture.time + kSoundSlack;
            if (!beforeSound) {
                if (open_) {
                    if (Status closed = close(picture.time, place(picture.time)); !closed) return closed;
                }
                for (; due(); splits_.pop_front()) tag_ = splits_.front().tag;
                if (Status opened = open(picture); !opened) return opened;
            }
        }
        if (!open_) {
            dropped_ += 1;
            pictures_.pop_front();
            continue;
        }

        // How long a picture is shown is only known when the next one comes.
        Mp4Fragment& fragment = open_->fragment;
        const std::int64_t at = place(picture.time);
        if (!fragment.pictures.empty()) {
            const Nanos length = (at - open_->fragmentFrame) * kSecond / header_.fps;
            if (length >= kFragmentMax || (picture.avc.key && length >= kFragmentMin)) {
                if (Status written = flush(picture.time, at); !written) return written;
            } else {
                fragment.pictures.back().ticks += static_cast<std::uint32_t>(at - open_->frame) * kTicksPerFrame;
            }
        }
        if (fragment.pictures.empty()) open_->fragmentFrame = at;
        // The file's first picture is also shown during the lead.
        const std::int64_t extra = at == 0 ? roundedDivision(open_->lead * header_.fps * kTicksPerFrame, kSecond) : 0;
        const Bytes& data = picture.avc.data;
        fragment.pictures.push_back({.bytes = static_cast<std::uint32_t>(data.size()),
                                     .ticks = static_cast<std::uint32_t>(extra),
                                     .key = picture.avc.key});
        fragment.pictureData.insert(fragment.pictureData.end(), data.begin(), data.end());
        open_->frame = at;
        pictures_.pop_front();
    }
    return {};
}

Status SegmentWriter::open(const Picture& first) {
    if (!video_) return std::unexpected("no SPS and PPS from the video encoder");
    if (!tag_) return std::unexpected("no split came before the first picture");
    Mp4Format format{header_.size, header_.fps, header_.colour, *video_, std::nullopt, unixSeconds()};
    std::int64_t firstSound = 0;
    Nanos lead = 0;
    if (aac_) {
        // The last packet that starts at or before the first picture. Everything here is rounded down, so the division gives
        // that one or the one before it. In microseconds, so that hours do not overflow.
        firstSound = (first.time - soundTime(0)) / 1000 * aac_->rate / (kAacSamples * 1'000'000LL);
        while (soundTime(firstSound + 1) <= first.time + kSoundSlack) firstSound += 1;
        // After the end of the sound there may still be packets for this file.
        if (!soundOver_ || firstSound < firstSound_ + std::ssize(sounds_)) {
            format.sound = aac_;
            lead = std::max<Nanos>(0, first.time - soundTime(firstSound));
        }
        // flush() does this too, but a file that nobody wants may end without a single flush.
        for (; !sounds_.empty() && firstSound_ < firstSound; ++firstSound_) sounds_.pop_front();
    }
    auto file = store_.begin(*tag_);
    if (!file) return std::unexpected(file.error());
    auto writer = Mp4Writer::create(std::move(*file), format);
    if (!writer) {
        store_.ended({.tag = *tag_, .status = std::unexpected(writer.error()), .start = first.time});
        return std::unexpected(writer.error());
    }
    open_.emplace(Open{.writer = std::move(*writer),
                       .tag = *tag_,
                       .start = first.time,
                       .lead = lead,
                       .sound = format.sound.has_value(),
                       .nextSound = firstSound,
                       .frame = -1,  // the first picture gets place 0
                       .fragmentFrame = 0,
                       .fragment = {}});
    return {};
}

// Writes the pictures collected so far and all sound that starts before `until`. The last picture lasts to `nextFrame`.
Status SegmentWriter::flush(Nanos until, std::int64_t nextFrame) {
    Mp4Fragment& fragment = open_->fragment;
    fragment.pictures.back().ticks += static_cast<std::uint32_t>(nextFrame - open_->frame) * kTicksPerFrame;
    const std::int64_t arrived = firstSound_ + std::ssize(sounds_);
    std::int64_t& n = open_->nextSound;
    for (; aac_ && n < arrived && soundTime(n) < until; ++n) {
        if (!open_->sound) continue;
        const Bytes& packet = sounds_[static_cast<std::size_t>(n - firstSound_)];
        fragment.sounds.push_back(static_cast<std::uint32_t>(packet.size()));
        fragment.soundData.insert(fragment.soundData.end(), packet.begin(), packet.end());
    }
    // The last written packet stays: the next file may start while it plays.
    for (; !sounds_.empty() && firstSound_ + 1 < n; ++firstSound_) sounds_.pop_front();
    const Status written = open_->writer.add(fragment);
    fragment = {};
    return written;
}

Status SegmentWriter::close(Nanos until, std::int64_t nextFrame) {
    Status written, finished;
    // Otherwise it will be deleted, and all that is still in memory with it.
    if (store_.wanted(open_->tag)) {
        if (!open_->fragment.pictures.empty()) written = flush(until, nextFrame);
        finished = open_->writer.finish();
    }
    const Mp4Writer& writer = open_->writer;
    const SegmentResult result{.tag = open_->tag,
                               .status = finished,
                               .start = open_->start,
                               .length = writer.pictures() > 0 ? writer.length() - open_->lead : 0,
                               .bytes = writer.bytes(),
                               .pictures = writer.pictures(),
                               .sounds = writer.sounds()};
    open_.reset();  // closes the file, so that the store can move or delete it
    store_.ended(result);
    return written ? finished : written;
}

}  // namespace gdr
