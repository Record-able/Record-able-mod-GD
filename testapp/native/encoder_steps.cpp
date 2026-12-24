#include "encoder_steps.hpp"

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <android/api-level.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "android/capture.hpp"
#include "android/encoders.hpp"
#include "android/files.hpp"
#include "android/gl.hpp"
#include "android/sound_encoder.hpp"
#include "android/video_encoder.hpp"
#include "core/pacer.hpp"
#include "core/quality.hpp"
#include "core/segments.hpp"

namespace gdr::testapp {

namespace {

constexpr Size kSize{1280, 720};
constexpr int kFps = 60;
constexpr Nanos kLength = 10 * kSecond;
constexpr Nanos kSlack = 250 * kMillisecond;         // how much longer or shorter the video may be
constexpr Nanos kMostBetweenKeys = 2 * kSecond;      // an emulator leaves out many pictures
constexpr std::int64_t kWishedSlots[] = {200, 370};  // here a new file would begin, far from the regular key frames
constexpr int kMostSlotsLate = 30;                   // for a key frame that was asked for
constexpr int kRate = 48'000;

// What the game is on a phone: a context like the launcher's and a back buffer, which here is not on the screen.
class PretendGame {
public:
    PretendGame() {
        display_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        eglInitialize(display_, nullptr, nullptr);
        const EGLint wanted[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                                 EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, 16, EGL_STENCIL_SIZE, 8, EGL_NONE};
        EGLConfig config = nullptr;
        EGLint count = 0;
        eglChooseConfig(display_, wanted, &config, 1, &count);
        const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
        const EGLint size[] = {EGL_WIDTH, kSize.width, EGL_HEIGHT, kSize.height, EGL_NONE};
        context_ = eglCreateContext(display_, config, EGL_NO_CONTEXT, version);
        surface_ = eglCreatePbufferSurface(display_, config, size);
        good_ = eglMakeCurrent(display_, surface_, surface_, context_);
    }
    ~PretendGame() {  // the display stays: an app around this one uses it too
        eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(display_, surface_);
        eglDestroyContext(display_, context_);
        eglReleaseThread();
    }
    PretendGame(const PretendGame&) = delete;
    PretendGame& operator=(const PretendGame&) = delete;

    bool good() const { return good_; }

    // The test picture of check_video.py: `number` and the time in white and black cells, a flash in the first 100 ms of every
    // second, eight colours at the bottom, and a box whose place follows the number.
    void draw(int number, std::int64_t milliseconds) const {
        glViewport(0, 0, kSize.width, kSize.height);
        box(0, 0, 1, 1, 0.5f, 0.5f, 0.5f);
        const float moving = float(number % 60) / 80;
        box(moving, 0.65f, moving + 0.1f, 0.8f, 1, 1, 1);
        for (int cell = 0; cell < 16; cell += 1) {
            const float left = 0.1f + 0.05f * float(cell);
            const float upper = number >> (15 - cell) & 1 ? 1.0f : 0.0f;
            const float lower = milliseconds >> (15 - cell) & 1 ? 1.0f : 0.0f;
            box(left, 0.4f, left + 0.05f, 0.5f, upper, upper, upper);
            box(left, 0.5f, left + 0.05f, 0.6f, lower, lower, lower);
        }
        const float flash = milliseconds % 1000 < 100 ? 1.0f : 0.0f;
        box(0.92f, 0.4f, 1, 0.6f, flash, flash, flash);
        constexpr float kBars[8][3] = {{1, 1, 1}, {1, 1, 0}, {0, 1, 1}, {0, 1, 0}, {1, 0, 1}, {1, 0, 0}, {0, 0, 1}, {0, 0, 0}};
        for (int bar = 0; bar < 8; bar += 1) {
            box(float(bar) / 8, 0.85f, float(bar + 1) / 8, 1, kBars[bar][0], kBars[bar][1], kBars[bar][2]);
        }
    }

private:
    // In parts of the picture, counted from its upper left corner.
    static void box(float left, float top, float right, float bottom, float red, float green, float blue) {
        const auto across = [](float part) { return GLint(std::lround(part * float(kSize.width))); };
        const auto up = [](float part) { return GLint(std::lround((1 - part) * float(kSize.height))); };
        glEnable(GL_SCISSOR_TEST);
        glScissor(across(left), up(bottom), across(right) - across(left), up(top) - up(bottom));
        glClearColor(red, green, blue, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
    }

    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLContext context_ = EGL_NO_CONTEXT;
    EGLSurface surface_ = EGL_NO_SURFACE;
    bool good_ = false;
};

// One file in the folder.
class OneFile : public SegmentStore {
public:
    explicit OneFile(std::string path) : path_(std::move(path)) { std::remove(path_.c_str()); }
    Result<std::unique_ptr<File>> begin(std::uint64_t) override { return createFile(path_); }
    bool wanted(std::uint64_t) override { return true; }
    void ended(const SegmentResult& result) override { result_ = result; }
    const std::optional<SegmentResult>& result() const { return result_; }

private:
    std::string path_;
    std::optional<SegmentResult> result_;
};

struct Sound {
    std::optional<SoundHeader> header;
    std::vector<Bytes> packets;
    std::string description;
};

// Everything through the encoder at once, in the uneven portions of a mixer.
Result<Sound> encodeSound(std::span<const std::int16_t> stereo, int rate) {
    auto encoder = SoundEncoder::open(rate);
    if (!encoder) return std::unexpected(encoder.error());
    Sound sound;
    const SoundEncoder::Sink sink = [&](Bytes&& packet) { sound.packets.push_back(std::move(packet)); };
    while (!stereo.empty()) {
        const std::size_t part = std::min<std::size_t>(stereo.size(), 441 * 2);
        if (Status encoded = (*encoder)->encode(stereo.first(part), sink); !encoded) return std::unexpected(encoded.error());
        stereo = stereo.subspan(part);
    }
    if (Status finished = (*encoder)->finish(kSecond, sink); !finished) return std::unexpected(finished.error());
    sound.header = (*encoder)->header();
    sound.description = (*encoder)->description();
    return sound;
}

// A beep of 100 ms at the beginning of every second, as loud as check_video.py wants it.
std::vector<std::int16_t> beeps() {
    std::vector<std::int16_t> stereo(std::size_t(kLength / kSecond * kRate) * 2);
    for (std::size_t i = 0; i < stereo.size() / 2; i += 1) {
        const std::size_t inSecond = i % kRate;
        if (inSecond >= kRate / 10) continue;
        const double wave = std::sin(2 * std::numbers::pi * 1000 * double(inSecond) / kRate);
        stereo[i * 2] = stereo[i * 2 + 1] = std::int16_t(std::lround(wave * 16'384));
    }
    return stereo;
}

// One recording. The thread that makes it plays the game, a second one has the encoder.
class TestRecording {
public:
    TestRecording(const Egl& egl, const Gl& gl, const GameGraphics& game, const Sound& sound, const std::string& path)
        : egl_(egl), gl_(gl), game_(game), sound_(sound), file_(path), writer_(file_) {}

    // The game's side, until the video is finished.
    void play(const PretendGame& game);
    // What went wrong, and the numbers.
    bool report(const Print& print) const;

private:
    void encode();
    Status openEncoder();
    Status record();
    Status show(std::int64_t slot);
    Status fill(const SlotFiller::Fill& fill);
    VideoEncoder::Sink sink();

    const Egl& egl_;
    const Gl& gl_;
    const GameGraphics& game_;
    const Sound& sound_;
    PictureQueue queue_;
    std::atomic<Nanos> zero_{0};   // of the first picture
    std::atomic<Nanos> until_{0};  // the end, once it is known
    std::atomic<bool> over_{false};
    int taken_ = 0, busy_ = 0;
    std::string copyFailure_;

    // The encoder's thread, and afterwards report().
    OneFile file_;
    SegmentWriter writer_;
    std::unique_ptr<VideoEncoder> encoder_;
    std::unique_ptr<EncoderCanvas> canvas_;
    std::optional<SlotFiller> filler_;
    Status status_;
    Status written_;
    std::string description_, canvasDescription_;
    Nanos opened_ = 0, finished_ = 0;  // how long both took
    int mostInside_ = 0;
    std::vector<std::pair<std::int64_t, bool>> packets_;  // slot, and whether it is a key frame
    std::vector<std::int64_t> wished_;  // the slots for which a key frame was asked
    std::optional<VideoHeader> header_;
    bool offGrid_ = false;
    bool wrongMarks_ = false;  // a key frame where no file can begin, or the other way round
};

void TestRecording::play(const PretendGame& game) {
    std::thread encoder([this] { encode(); });
    FramePacer pacer(kFps);
    std::optional<FrameGrabber> grabber;
    Nanos next = steadyNow();
    for (int number = 0; !over_; number += 1) {
        next = std::max(next + kSecond / kFps, steadyNow());
        std::this_thread::sleep_until(std::chrono::steady_clock::time_point(std::chrono::nanoseconds(next)));
        const Nanos now = steadyNow();
        const bool begins = !grabber && queue_.ready();
        if (begins) {
            grabber.emplace(egl_, gl_, game_, ContextMark(egl_, gl_), queue_);
            zero_ = now;
            pacer.begin(now, kFps);
        }
        if (grabber && now >= zero_ + kLength) break;
        game.draw(number, grabber ? (now - zero_) / kMillisecond : 0);
        const Pick pick = begins ? Pick{.take = true, .slot = 0} : pacer.gameFrame(now);
        if (!grabber || !pick.take) continue;
        const FrameGrabber::Outcome outcome = grabber->grab(pick.slot, 0);
        if (outcome == FrameGrabber::Outcome::failed) {
            copyFailure_ = grabber->failure();
            break;
        }
        (outcome == FrameGrabber::Outcome::taken ? taken_ : busy_) += 1;
    }
    until_ = zero_ + kLength;
    queue_.wake();
    encoder.join();
    if (grabber) grabber->release();
}

void TestRecording::encode() {
    status_ = record();
    if (encoder_) {
        const Nanos before = steadyNow();
        const Status ended = encoder_->finish(2 * kSecond, sink());
        finished_ = steadyNow() - before;
        if (status_) status_ = ended;
        description_ = encoder_->description();
    }
    canvas_.reset();  // its surface has to go before the encoder's window
    encoder_.reset();
    if (Status finished = writer_.finish(); written_) written_ = finished;
    over_ = true;
}

Status TestRecording::openEncoder() {
    const Nanos before = steadyNow();
    std::string answers;
    for (const EncoderLimits& limits : findEncoders()) {
        for (const Size size : sizesToTry(kSize, {.shortSide = 720}, limits)) {
            auto encoder = VideoEncoder::open({.name = limits.name,
                                               .size = size,
                                               .fps = kFps,
                                               .bitrate = videoBitrate(size, kFps, Quality::balanced, kPhoneFactors, limits.maxBitrate),
                                               .high = limits.high,
                                               .vbr = limits.vbr});
            if (!encoder) {
                answers += encoder.error() + "; ";
                continue;
            }
            encoder_ = std::move(*encoder);
            auto canvas = EncoderCanvas::open(egl_, gl_, game_, encoder_->window(), size, queue_);
            if (!canvas) return std::unexpected(canvas.error());
            canvas_ = std::move(*canvas);
            canvasDescription_ = canvas_->description();
            opened_ = steadyNow() - before;
            return {};
        }
    }
    return std::unexpected(answers);
}

Status TestRecording::record() {
    if (Status opened = openEncoder(); !opened) return opened;
    writer_.split(0, 1);
    while (true) {
        const std::optional<SharedPicture> picture = queue_.receive(steadyNow() + 20 * kMillisecond);
        if (picture) {
            if (!filler_) {
                filler_.emplace(zero_, kFps);
                encoder_->setZero(zero_);
            }
            const SlotFiller::Fill before = filler_->picture(picture->slot, picture->afterBusy);
            if (Status filled = fill(before); !filled) return filled;
            canvas_->show(*picture);
            if (before.show) {
                if (Status shown = show(picture->slot); !shown) return shown;
            }
        } else if (until_ != 0) {
            return filler_ ? fill(filler_->until(until_)) : Status(std::unexpected("no picture came"));
        } else if (filler_) {
            if (Status filled = fill(filler_->quiet(steadyNow())); !filled) return filled;
        }
        if (Status drained = encoder_->drain(0, sink()); !drained) return drained;
    }
}

Status TestRecording::fill(const SlotFiller::Fill& fill) {
    for (int i = 0; i < fill.repeats; i += 1) {
        if (Status shown = show(fill.first + i); !shown) return shown;
    }
    return {};
}

Status TestRecording::show(std::int64_t slot) {
    if (Status drained = encoder_->drain(0, sink()); !drained) return drained;
    for (int i = 0; i < 20 && encoder_->inFlight() >= VideoEncoder::kMostInFlight; i += 1) {
        if (Status drained = encoder_->drain(5 * kMillisecond, sink()); !drained) return drained;
    }
    if (wished_.size() < std::size(kWishedSlots) && slot >= kWishedSlots[wished_.size()]) {
        encoder_->wantKeyFrame(slot);
        wished_.push_back(slot);
    }
    if (Status drawn = canvas_->draw(filler_->timeOf(slot)); !drawn) return drawn;
    encoder_->handedIn(slot);
    mostInside_ = std::max(mostInside_, encoder_->inFlight());
    return {};
}

VideoEncoder::Sink TestRecording::sink() {
    return [this](VideoPacket&& packet) {
        if (!header_) {
            header_ = encoder_->header();
            written_ = writer_.startVideo(*header_);
            if (written_ && sound_.header) written_ = writer_.startSound(*sound_.header);
            for (const Bytes& sound : sound_.packets) {
                if (written_) written_ = writer_.addSound(sound);
            }
        }
        const std::int64_t slot = (packet.time * kFps + kSecond / 2) / kSecond;
        offGrid_ = offGrid_ || packet.time != slotTime(slot, kFps);
        const Result<AvcPicture> picture = parseAvcPicture(packet.data);
        wrongMarks_ = wrongMarks_ || !picture || picture->key != packet.key;
        packets_.emplace_back(slot, packet.key);
        if (written_) written_ = writer_.addPicture(std::move(packet));
    };
}

bool TestRecording::report(const Print& print) const {
    std::string problems;
    const auto problem = [&](const std::string& what) { problems += (problems.empty() ? "" : "; ") + what; };
    if (!copyFailure_.empty()) problem(copyFailure_);
    if (!status_) problem(status_.error());
    if (!written_) problem("file: " + written_.error());
    print("encoder: " + description_ + "; surface: " + canvasDescription_);
    if (packets_.empty()) problem("no packets");
    bool rising = true;
    std::int64_t lastKey = 0;
    std::int64_t mostBetween = 0;
    for (std::size_t i = 0; i < packets_.size(); i += 1) {
        if (i > 0) rising = rising && packets_[i].first > packets_[i - 1].first;
        if (!packets_[i].second) continue;
        mostBetween = std::max(mostBetween, packets_[i].first - lastKey);
        lastKey = packets_[i].first;
    }
    if (!packets_.empty() && packets_.front() != std::pair<std::int64_t, bool>{0, true}) problem("it does not begin with a key frame in slot 0");
    if (!rising) problem("pictures out of order");
    if (offGrid_) problem("times off the grid");
    if (wrongMarks_) problem("the encoder's marks for key frames do not fit the data");
    if (slotTime(mostBetween, kFps) > kMostBetweenKeys) problem("key frames too far apart");
    std::string late;
    for (const std::int64_t wished : wished_) {
        const auto key = std::ranges::find_if(packets_, [&](const auto& packet) { return packet.second && packet.first >= wished; });
        if (key == packets_.end() || key->first - wished > kMostSlotsLate) problem(std::format("no key frame soon after slot {}", wished));
        else late += std::format(" {}", key->first - wished);
    }
    if (wished_.size() != std::size(kWishedSlots)) problem("not every key frame was asked for");
    const Nanos length = file_.result() ? file_.result()->length : 0;
    if (std::abs(length - kLength) > kSlack) problem(std::format("{} ms long", length / kMillisecond));
    print(std::format("{} ready after {} ms, {} pictures taken, {} left out, {} packets, {} slots empty, at most {} inside, key frames at most {} "
                      "slots apart, wished ones late by{} slots, end confirmed after {} ms, {} ms and {} bytes",
                      problems.empty() ? "good:" : "BAD:", opened_ / kMillisecond, taken_, busy_, packets_.size(),
                      filler_ ? filler_->leftEmpty() : 0, mostInside_, mostBetween, late, finished_ / kMillisecond, length / kMillisecond,
                      file_.result() ? file_.result()->bytes : 0));
    if (!problems.empty()) print("problems: " + problems);
    return problems.empty();
}

bool encodeVideo(const std::string& path, bool byCopy, const Print& print) {
    const auto fail = [&](const std::string& why) {
        print("BAD: " + why);
        return false;
    };
    const Result<Sound> sound = encodeSound(beeps(), kRate);
    if (!sound) return fail(sound.error());
    const PretendGame pretend;
    if (!pretend.good()) return fail("no OpenGL for the pretend game");
    const Result<Egl> egl = Egl::load();
    if (!egl) return fail(egl.error());
    const Result<Gl> gl = Gl::load(*egl);
    if (!gl) return fail(gl.error());
    Result<GameGraphics> graphics = GameGraphics::read(*egl, *gl);
    if (!graphics) return fail(graphics.error());
    if (byCopy) graphics->path = CapturePath::copy;
    print("game: " + graphics->describe(*egl, *gl));

    TestRecording recording(*egl, *gl, *graphics, *sound, path);
    recording.play(pretend);
    return recording.report(print);
}

// The packets one after the other, each with the head that lets ffmpeg read them without a container.
bool writeAdts(const std::string& path, const Sound& sound) {
    std::FILE* const file = std::fopen(path.c_str(), "wb");
    if (!file) return false;
    const unsigned rateIndex = (sound.header->config[0] & 7u) << 1 | sound.header->config[1] >> 7;
    bool good = true;
    for (const Bytes& packet : sound.packets) {
        const std::size_t size = packet.size() + 7;
        const std::uint8_t head[7] = {0xff, 0xf1, std::uint8_t(1u << 6 | rateIndex << 2), std::uint8_t(2u << 6 | size >> 11),
                                      std::uint8_t(size >> 3), std::uint8_t((size & 7) << 5 | 0x1f), 0xfc};
        good = std::fwrite(head, 1, sizeof head, file) == sizeof head && good;
        good = std::fwrite(packet.data(), 1, packet.size(), file) == packet.size() && good;
    }
    return std::fclose(file) == 0 && good;
}

}  // namespace

bool encodeTenSeconds(const std::string& folder, const Print& print) { return encodeVideo(folder + "/encode.mp4", false, print); }

bool encodeTenSecondsByCopy(const std::string& folder, const Print& print) { return encodeVideo(folder + "/encode-copy.mp4", true, print); }

bool openWithRefusedProfile(const std::string&, const Print& print) {
    const bool android8 = android_get_device_api_level() == 26;
    const auto encoder = VideoEncoder::open({.name = android8 ? "OMX.google.h264.encoder" : "c2.android.avc.encoder",
                                             .size = kSize,
                                             .fps = kFps,
                                             .bitrate = videoBitrate(kSize, kFps, Quality::balanced, kPhoneFactors),
                                             .high = true,
                                             .vbr = true});
    if (!encoder) {
        print("BAD: " + encoder.error());
        return false;
    }
    const std::string& description = (*encoder)->description();
    // The description begins with what was refused. Only for Android 8.0 it is certain that the profile is.
    const bool good = !android8 || (description.contains("all keys: refused") && description.ends_with("without profile"));
    print((good ? "good: " : "BAD: ") + description);
    return good;
}

bool encodeClicks(const std::string& folder, const Print& print) {
    struct Case {
        const char* file;
        int rate;
        std::size_t samples;
        std::vector<std::size_t> clicks;
        std::uint8_t config[2];
    };
    const auto threeSeconds = [](std::size_t rate) { return std::vector<std::size_t>{rate / 2 + 137, rate + 301, 2 * rate + 11}; };
    const Case cases[] = {{"clicks-48000.aac", 48'000, 144'000, threeSeconds(48'000), {0x11, 0x90}},
                          {"clicks-44100.aac", 44'100, 132'300, threeSeconds(44'100), {0x12, 0x10}},
                          {"second-48000.aac", 48'000, 48'000, {47'900}, {0x11, 0x90}}};  // nearly at the end
    const std::string google = android_get_device_api_level() >= 29 ? "c2.android.aac.encoder" : "OMX.google.aac.encoder";
    bool allGood = true;
    for (const Case& one : cases) {
        std::vector<std::int16_t> stereo(one.samples * 2);
        for (const std::size_t click : one.clicks) stereo[click * 2] = stereo[click * 2 + 1] = 30'000;
        const Result<Sound> sound = encodeSound(stereo, one.rate);
        if (!sound || !sound->header) {
            print(std::format("BAD: {}: {}", one.file, sound ? "no header" : sound.error()));
            allGood = false;
            continue;
        }
        const std::size_t needed = (one.samples + kAacDelay + 1023) / 1024;
        const bool good = std::ranges::equal(sound->header->config, one.config) && sound->header->delay == kAacDelay &&
                          sound->packets.size() >= needed && sound->description.contains(google + ", ") && writeAdts(folder + "/" + one.file, *sound);
        print(std::format("{} {}: {} samples gave {} packets, at least {} needed, settings {} bytes; {}", good ? "good:" : "BAD:", one.file,
                          one.samples, sound->packets.size(), needed, sound->header->config.size(), sound->description));
        allGood = allGood && good;
    }
    return allGood;
}

}  // namespace gdr::testapp
