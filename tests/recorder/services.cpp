// The rest of the pretend phone: the two encoders, the list of encoders, the working folder and the gallery, each behind the header of
// the real one.
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <new>
#include <string>
#include <thread>
#include <utility>

#include "android/encoders.hpp"
#include "android/files.hpp"
#include "android/phone.hpp"
#include "android/sound_encoder.hpp"
#include "android/video_encoder.hpp"
#include "core/pacer.hpp"
#include "recorder/phone.hpp"
#include "support/fake_media.hpp"

namespace gdr {

using test::EncoderWindow;
using test::phone;

namespace {

constexpr Nanos kSilence = 3 * kSecond;  // as in the real one

EncoderWindow& windowOf(ANativeWindow* window) { return *reinterpret_cast<EncoderWindow*>(window); }
bool stuck(const std::string& encoder) { return phone().encoderStuck || std::ranges::contains(phone().silentEncoders, encoder); }

}  // namespace

bool videoEncoderPossible() { return true; }

std::vector<EncoderLimits> findEncoders() {
    phone().list.pass();
    std::vector<EncoderLimits> all;
    if (phone().encoderExists) {
        for (const std::string& name : phone().encoderNames) {
            all.push_back({.name = name, .hardware = !std::ranges::contains(phone().softwareEncoders, name), .supports = {}});
        }
    }
    all.push_back({});
    return all;
}

Result<std::unique_ptr<VideoEncoder>> VideoEncoder::open(const Options& options) {
    phone().opening.pass();
    if (!phone().encoderExists || !phone().encoderOpens || phone().encoders >= phone().encodersAtOnce ||
        std::ranges::contains(phone().refusingEncoders, options.name)) {
        return std::unexpected("pretend.avc: refused");
    }
    std::unique_ptr<VideoEncoder> encoder(new VideoEncoder);
    encoder->options_ = options;
    encoder->wish_.emplace(options.fps);
    encoder->window_ = reinterpret_cast<ANativeWindow*>(new EncoderWindow);
    encoder->description_ = options.name.empty() ? "Android's own choice" : options.name;
    phone().opens(options.name);
    phone().opened += 1;
    phone().mostEncoders = std::max(phone().mostEncoders.load(), phone().encoders += 1);
    return encoder;
}

VideoEncoder::~VideoEncoder() {
    EncoderWindow& window = windowOf(window_);
    if (window.surfaces != 0) phone().wrong("the encoder goes away before the EGL surface on its window");
    delete &window;
    phone().encoders -= 1;
}

ANativeWindow* VideoEncoder::window() const { return window_; }
void VideoEncoder::setZero(Nanos zero) { zero_ = zero; }
void VideoEncoder::askForKeyFrame() { windowOf(window_).keyNext = true; }
void VideoEncoder::wantKeyFrame(std::int64_t slot) {
    if (wish_->want(slot, steadyNow())) askForKeyFrame();
}
void VideoEncoder::handedIn(std::int64_t slot) {
    const Nanos time = windowOf(window_).pictures.back().time;
    if (time != zero_ + slotTime(slot, options_.fps)) phone().wrong("a picture has the time of another slot");
    inside_.push_back({slot, steadyNow()});
    if (wish_->handedIn(slot, steadyNow())) askForKeyFrame();
}
int VideoEncoder::inFlight() const { return int(inside_.size()); }

Status VideoEncoder::drain(Nanos wait, const Sink& sink) {
    if (!failed_) return failed_;
    if (phone().encoderBroken && zero_ != 0) return failed_ = std::unexpected("the pretend encoder is broken");
    if (stuck(options_.name) && !ended_) {
        std::this_thread::sleep_for(std::chrono::nanoseconds(wait));
        if (inside_.empty() || steadyNow() - inside_.front().since <= kSilence) return {};
        gaveUp_ = true;
        return failed_ = std::unexpected("the pretend encoder is silent with " + std::to_string(inFlight()) + " pictures inside");
    }
    EncoderWindow& window = windowOf(window_);
    if (inFlight() <= phone().insideEncoder && wait > 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    while (inFlight() > (ended_ ? 0 : phone().insideEncoder.load())) {
        if (steadyNow() - inside_.front().since < phone().encoderNeeds * kMillisecond) return {};
        const std::int64_t slot = inside_.front().slot;
        inside_.pop_front();
        if (!inside_.empty()) inside_.front().since = steadyNow();
        if (phone().encoderFailsAfter == 0) return failed_ = std::unexpected("the pretend encoder has failed");
        if (phone().encoderFailsAfter > 0) phone().encoderFailsAfter -= 1;
        const int number = window.pictures.front().number;
        window.pictures.pop_front();
        const bool key = std::exchange(window.keyNext, false) || window.sinceKey >= options_.fps;
        window.sinceKey = key ? 1 : window.sinceKey + 1;
        if (wish_->cameOut(slot, key, steadyNow())) askForKeyFrame();
        if (!header_) header_ = {.size = options_.size, .fps = options_.fps, .colour = {}, .parameterSets = test::parameterSets()};
        sink({.data = test::fakePicture(number, key), .time = slotTime(slot, options_.fps), .key = key});
    }
    return {};
}

Status VideoEncoder::finish(Nanos atMost, const Sink& sink) {
    phone().ending.pass();
    Nanos last = clock_.now();  // as in the real one, the limit begins again with every picture, and a freeze does not count
    const Sink pass = [&](VideoPacket&& packet) {
        last = clock_.now();
        sink(std::move(packet));
    };
    for (;;) {
        ended_ = ended_ || inside_.empty() || !stuck(options_.name);
        if (ended_) {
            if (Status drained = drain(0, pass); !drained || inside_.empty()) return drained;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (clock_.now() - last < atMost) continue;
        gaveUp_ = true;
        return failed_ = std::unexpected("the pretend encoder does not confirm the end, " + std::to_string(inFlight()) + " pictures are lost");
    }
}
bool VideoEncoder::gaveUp() const { return gaveUp_; }

const std::optional<VideoHeader>& VideoEncoder::header() const { return header_; }
const std::string& VideoEncoder::description() const { return description_; }

namespace {

// What the one sound encoder of a thread was given.
thread_local test::Sound t_sound;

}  // namespace

Result<std::unique_ptr<SoundEncoder>> SoundEncoder::open(int rate) {
    phone().soundOpening.pass();
    if (!phone().soundOpens) return std::unexpected("no sound encoder: refused");
    std::unique_ptr<SoundEncoder> encoder(new SoundEncoder);
    encoder->rate_ = rate;
    encoder->description_ = "pretend.aac";
    t_sound = {};
    phone().soundEncoders += 1;
    return encoder;
}

SoundEncoder::~SoundEncoder() {
    phone().heard(t_sound);
    phone().soundEncoders -= 1;
}

Status SoundEncoder::encode(std::span<const std::int16_t> stereo, const Sink& sink) {
    phone().soundEncoding.pass();
    for (std::size_t i = 0; i < stereo.size(); i += 2) {
        if (std::abs(stereo[i]) > 1000) {
            if (t_sound.firstLoud < 0) t_sound.firstLoud = t_sound.samples;
            else if (t_sound.samples - t_sound.lastLoud > rate_ / 100) t_sound.lastHole = t_sound.samples;
            t_sound.lastLoud = t_sound.samples;
            t_sound.loud += 1;
        }
        t_sound.samples += 1;
    }
    const std::int64_t most = phone().soundFailsAfter;
    if (most >= 0 && t_sound.samples > most) return std::unexpected("sound encoder: the pretend one has failed");
    if (phone().soundSilent) return {};
    if (!header_) header_ = {.config = rate_ == 48000 ? test::kAac48 : test::kAac44, .delay = kAacDelay};
    for (; (samplesIn_ + 1) * 1024 <= t_sound.samples; samplesIn_ += 1) sink(test::fakeSound(int(samplesIn_)));
    return {};
}

Status SoundEncoder::finish(Nanos, const Sink& sink) {
    if (!header_) return {};
    const std::int64_t packets = (t_sound.samples + kFlushSamples) / 1024;
    for (; samplesIn_ < packets; samplesIn_ += 1) sink(test::fakeSound(int(samplesIn_)));
    if (phone().soundEndFails) return std::unexpected("sound encoder: the pretend end was not confirmed");
    return {};
}

const std::optional<SoundHeader>& SoundEncoder::header() const { return header_; }
const std::string& SoundEncoder::description() const { return description_; }

namespace {

class OpenFile final : public File {
public:
    explicit OpenFile(int file) : file_(file) {}
    ~OpenFile() override { ::close(file_); }
    Status append(ByteView data) override { return overwrite(size(), data); }
    Status overwrite(std::int64_t at, ByteView data) override {
        if (!phone().diskStep()) return {};
        return good(::pwrite(file_, data.data(), data.size(), at) == std::ssize(data), "writing");
    }
    Status read(std::int64_t at, std::span<std::uint8_t> into) override {
        return good(::pread(file_, into.data(), into.size(), at) == std::ssize(into), "reading");
    }
    Status truncate(std::int64_t size) override { return good(!phone().diskStep() || ::ftruncate(file_, size) == 0, "cutting"); }
    Status sync() override { return {}; }
    std::int64_t size() const override {
        struct stat info {};
        ::fstat(file_, &info);
        return info.st_size;
    }

private:
    static Status good(bool done, const char* what) { return done ? Status{} : std::unexpected(std::string(what) + " failed"); }
    int file_;
};

Result<std::unique_ptr<File>> fileFrom(int file, const std::string& path) {
    if (file < 0) return std::unexpected("cannot open " + path);
    return std::make_unique<OpenFile>(file);
}

class Folder final : public WorkDisk {
public:
    explicit Folder(std::string path) : path_(std::move(path)) { std::filesystem::create_directories(path_); }
    Result<std::vector<DiskFile>> list() override {
        std::vector<DiskFile> files;
        for (const auto& entry : std::filesystem::directory_iterator(path_)) {
            std::ifstream file(entry.path());
            files.push_back({entry.path().filename(), entry.file_size(), {std::istreambuf_iterator<char>(file), {}}});
        }
        return files;
    }
    Status append(const std::string& name, std::string_view text) override {
        if (phone().notesThrow) throw std::bad_alloc();
        if (phone().notesFull) return std::unexpected("the pretend disk is full");
        if (phone().diskStep()) std::ofstream(path_ + "/" + name, std::ios::app) << text;
        return {};
    }
    Status remove(const std::string& name) override {
        if (phone().diskStep()) std::filesystem::remove(path_ + "/" + name);
        return {};
    }

private:
    const std::string path_;
};

}  // namespace

Result<std::unique_ptr<File>> createFile(const std::string& path) { return fileFrom(::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600), path); }
Result<std::unique_ptr<File>> openFile(const std::string& path) { return fileFrom(::open(path.c_str(), O_RDWR), path); }
std::unique_ptr<WorkDisk> openWorkDisk(const std::string& folder) { return std::make_unique<Folder>(folder); }
std::int64_t freeSpace(const std::string&) { return phone().freeBytes; }

bool storagePermissionMissing() { return false; }
bool savingNeedsCopy() { return false; }

Published publish(const std::string& file, const std::string& name, const std::string& keptFolder, bool) {
    phone().saving.pass();
    const bool open = phone().galleryOpen;
    Published done{.way = open ? Published::Way::moved : Published::Way::kept,
                   .trouble = open ? Published::Trouble::none : Published::Trouble::refused,
                   .name = name,
                   .path = file,
                   .why = open ? "" : "the pretend gallery is shut"};
    const std::string folder = open ? phone().gallery : keptFolder;
    if (std::filesystem::path(file).parent_path() == folder || !phone().diskStep()) return done;
    std::filesystem::create_directories(folder);
    for (int i = 1; std::filesystem::exists(folder + "/" + done.name); i += 1) {
        done.name = name.substr(0, name.rfind('.')) + " (" + std::to_string(i) + ").mp4";
    }
    done.path = folder + "/" + done.name;
    std::filesystem::rename(file, done.path);
    return done;
}

std::int64_t visibleAfter(const std::string&, Nanos) { return 0; }

std::vector<std::string> keptVideos(const std::string& keptFolder) {
    std::vector<std::string> all;
    if (!std::filesystem::exists(keptFolder)) return all;
    for (const auto& entry : std::filesystem::directory_iterator(keptFolder)) all.push_back(entry.path());
    std::ranges::sort(all);
    return all;
}

int rescanGallery(std::int64_t) { return 0; }

std::string describePhone() { return "a pretend phone"; }
std::string androidVersion() { return "14"; }

}  // namespace gdr
