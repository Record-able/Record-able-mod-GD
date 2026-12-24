#include "android/video_encoder.hpp"

#include <android/api-level.h>
#include <android/native_window.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

#include "android/codec.hpp"
#include "core/log.hpp"
#include "core/mp4.hpp"
#include "core/pacer.hpp"

namespace gdr {

namespace {

constexpr const char* kType = "video/avc";
constexpr Nanos kSilence = 3 * kSecond;         // no encoder is that slow
constexpr Nanos kStep = 10 * kMillisecond;      // while waiting for the end
constexpr int kAndroid8 = 26;
constexpr std::int32_t kSurfaceInput = 0x7F000789;  // CodecCapabilities.COLOR_FormatSurface
constexpr std::int32_t kVariableBitrate = 1;        // EncoderCapabilities.BITRATE_MODE_VBR
constexpr std::int32_t kHighProfile = 8;            // CodecProfileLevel.AVCProfileHigh
constexpr std::int32_t kBt709 = 1, kBt601Pal = 2, kBt601Ntsc = 4;  // MediaFormat.COLOR_STANDARD_
constexpr std::int32_t kFullRange = 1, kLimitedRange = 2;          // MediaFormat.COLOR_RANGE_
constexpr std::int32_t kSdrVideo = 3;                              // MediaFormat.COLOR_TRANSFER_SDR_VIDEO

// How much is asked of an encoder. It may refuse any single setting without saying which.
enum class Keys { all, withoutProfile, bare };

const char* nameOf(Keys keys) {
    switch (keys) {
        case Keys::all: return "all keys";
        case Keys::withoutProfile: return "without profile";
        case Keys::bare: return "bare minimum";
    }
    return "";
}

// CodecProfileLevel has one bit for each level.
std::int32_t androidLevel(int level) {
    switch (level) {
        case 30: return 0x100;
        case 31: return 0x200;
        case 32: return 0x400;
        case 40: return 0x800;
        case 41: return 0x1000;
        case 42: return 0x2000;
        case 50: return 0x4000;
        case 51: return 0x8000;
        case 52: return 0x10000;
        case 60: return 0x20000;
        case 61: return 0x40000;
        default: return 0x80000;  // 62, the highest that h264Level() gives
    }
}

CodecFormat formatFor(const VideoEncoder::Options& options, Keys keys) {
    CodecFormat format(AMediaFormat_new());
    // Texts instead of the names from NdkMediaFormat.h: several of those do not exist on older phones.
    const auto set = [&](const char* key, std::int32_t value) { AMediaFormat_setInt32(format.get(), key, value); };
    AMediaFormat_setString(format.get(), "mime", kType);
    set("width", options.size.width);
    set("height", options.size.height);
    set("color-format", kSurfaceInput);
    set("bitrate", std::int32_t(options.bitrate));
    set("frame-rate", options.fps);
    set("i-frame-interval", 1);
    if (keys == Keys::bare) return format;
    if (options.vbr) set("bitrate-mode", kVariableBitrate);
    set("color-standard", kBt709);
    set("color-range", kLimitedRange);
    set("color-transfer", kSdrVideo);
    set("priority", 0);  // real time
    set("max-bframes", 0);
    if (keys == Keys::all && options.high) {
        set("profile", kHighProfile);  // some phones refuse a profile without a level
        set("level", androidLevel(h264Level(options.size, options.fps, options.bitrate, true)));
    }
    return format;
}

Colour colourOf(AMediaFormat* format) {
    if (android_get_device_api_level() <= kAndroid8) return {};  // it only repeats what it was asked for
    Colour colour;
    std::int32_t standard = kBt709;
    std::int32_t range = kLimitedRange;
    AMediaFormat_getInt32(format, "color-standard", &standard);
    AMediaFormat_getInt32(format, "color-range", &range);
    if (standard == kBt601Pal) colour = {.primaries = 5, .transfer = 6, .matrix = 5};
    if (standard == kBt601Ntsc) colour = {.primaries = 6, .transfer = 6, .matrix = 6};
    colour.fullRange = range == kFullRange;
    return colour;
}

Bytes withStartCodes(const AvcConfig& sets) {
    Bytes stream;
    for (const Bytes* unit : {&sets.sps, &sets.pps}) {
        stream.insert(stream.end(), {0, 0, 0, 1});
        stream.insert(stream.end(), unit->begin(), unit->end());
    }
    return stream;
}

std::string hex(const AvcConfig& sets) {
    std::string text = "SPS ";
    for (const std::uint8_t byte : sets.sps) text += std::format("{:02x}", byte);
    text += " PPS ";
    for (const std::uint8_t byte : sets.pps) text += std::format("{:02x}", byte);
    return text;
}

// The encoder gives a picture's time back in whole microseconds. In floating point, so that no nonsense can overflow.
std::int64_t slotAt(std::int64_t micros, Nanos zero, int fps) {
    return std::llround((double(micros) - double(zero) / 1000) * fps / 1e6);
}

}  // namespace

bool videoEncoderPossible() {
    const NewerCodecCalls& calls = newerCodecCalls();
    return android_get_device_api_level() >= kAndroid8 && calls.createInputSurface && calls.signalEndOfInputStream && calls.setParameters;
}

Result<std::unique_ptr<VideoEncoder>> VideoEncoder::open(const Options& options) {
    if (!videoEncoderPossible()) return std::unexpected("video needs Android 8");
    const std::string name = options.name.empty() ? "Android's own choice" : options.name;
    std::string answers;
    for (const Keys keys : {Keys::all, Keys::withoutProfile, Keys::bare}) {
        if (keys == Keys::all && !options.high) continue;  // the next ones are the same then
        // A refused codec cannot be used again. This one goes away before the next is made, because a phone may have only one.
        std::unique_ptr<VideoEncoder> encoder(new VideoEncoder);
        encoder->options_ = options;
        encoder->wish_.emplace(options.fps);
        encoder->codec_ = options.name.empty() ? AMediaCodec_createEncoderByType(kType) : AMediaCodec_createCodecByName(options.name.c_str());
        if (!encoder->codec_) return std::unexpected(std::format("{}{}: there is no such encoder", answers, name));

        const char* step = "configure";
        media_status_t status = AMediaCodec_configure(encoder->codec_, formatFor(options, keys).get(), nullptr, nullptr,
                                                      AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
        if (status == AMEDIA_OK) {
            step = "input surface";
            status = newerCodecCalls().createInputSurface(encoder->codec_, &encoder->window_);
        }
        if (status == AMEDIA_OK) {
            step = "start";
            status = AMediaCodec_start(encoder->codec_);
        }
        if (status == AMEDIA_OK) {
            encoder->description_ = std::format("{}{}, {}x{}, {} FPS, {} bits per second, {}", answers,
                                                options.name.empty() ? codecName(encoder->codec_) : name, options.size.width,
                                                options.size.height, options.fps, options.bitrate, nameOf(keys));
            return encoder;
        }
        const std::string answer = std::format("{}, {}x{}, {}: refused at {} ({})", name, options.size.width, options.size.height,
                                               nameOf(keys), step, int(status));
        writeLog(LogLevel::warn, "video encoder " + answer);
        answers += answer + "; ";
    }
    return std::unexpected(answers.substr(0, answers.size() - 2));
}

VideoEncoder::~VideoEncoder() {
    if (codec_) {
        AMediaCodec_stop(codec_);
        AMediaCodec_delete(codec_);
    }
    if (window_) ANativeWindow_release(window_);
}

ANativeWindow* VideoEncoder::window() const { return window_; }

void VideoEncoder::setZero(Nanos zero) { zero_ = zero; }

void VideoEncoder::askForKeyFrame() {
    const CodecFormat wish(AMediaFormat_new());
    AMediaFormat_setInt32(wish.get(), "request-sync", 0);
    const media_status_t status = newerCodecCalls().setParameters(codec_, wish.get());
    if (status == AMEDIA_OK || toldRefusedWish_) return;
    toldRefusedWish_ = true;
    writeLog(LogLevel::warn, std::format("the video encoder refuses to be asked for a key frame ({})", int(status)));
}

void VideoEncoder::wantKeyFrame(std::int64_t slot) {
    if (wish_->want(slot, steadyNow())) askForKeyFrame();
}

void VideoEncoder::handedIn(std::int64_t slot) {
    const Nanos now = steadyNow();
    inside_.push_back({slot, clock_.now()});
    newestIn_ = std::max(newestIn_, slot);
    if (wish_->handedIn(slot, now)) askForKeyFrame();
}

int VideoEncoder::inFlight() const { return int(inside_.size()); }

std::unexpected<std::string> VideoEncoder::over(std::string why) {
    failed_ = std::unexpected("video encoder: " + std::move(why));
    return std::unexpected(failed_.error());
}

Status VideoEncoder::drain(Nanos wait, const Sink& sink) {
    if (!failed_) return failed_;
    if (ended_ && !inside_.empty()) return over("pictures after the end");
    while (!ended_) {
        Result<CodecOutput> output = nextOutput(codec_, wait);
        if (!output) return over(std::move(output.error()));
        wait = 0;
        const Nanos now = clock_.now();
        if (output->kind == CodecOutput::Kind::nothing) {
            if (inside_.empty() || now - inside_.front().since <= kSilence) return {};
            gaveUp_ = true;
            return over(std::format("silent for {} ms with {} pictures inside", (now - inside_.front().since) / kMillisecond, inside_.size()));
        }
        if (output->kind == CodecOutput::Kind::format || (!header_ && !output->data.empty())) {
            if (Status read = readFormat(); !read) return read;
        }
        if (output->config) {
            if (header_) {
                compareParameterSets(output->data);
                // SPS and PPS may come in buffers of their own. Until both are there, the pieces are kept, the newest first.
                Bytes& sets = header_->parameterSets;
                if (!parseAvcConfig(sets)) sets.insert(sets.begin(), output->data.begin(), output->data.end());
            }
        } else if (!output->data.empty()) {
            const std::int64_t slot = slotAt(output->micros, zero_, options_.fps);
            if (slot <= lastSlot_) {
                return over(std::format("pictures out of order, slot {} after {} (time {} us, zero {} ns)", slot, lastSlot_, output->micros, zero_));
            }
            if (slot > newestIn_) return over(std::format("a picture in slot {}, and the last one handed in was {}", slot, newestIn_));
            lastSlot_ = slot;
            while (!inside_.empty() && inside_.front().slot <= slot) inside_.pop_front();
            if (!inside_.empty()) inside_.front().since = now;
            if (output->key) compareParameterSets(output->data);
            if (wish_->cameOut(slot, output->key, steadyNow())) askForKeyFrame();
            sink({.data = std::move(output->data), .time = slotTime(slot, options_.fps), .key = output->key});
        }
        if (output->last && !askedToEnd_) {
            const auto error = over(std::format("it ended by itself with {} pictures inside", inside_.size()));
            writeLog(LogLevel::error, error.error());
            return error;
        }
        if (output->last) {
            ended_ = true;
            inside_.clear();  // whatever has not come out by now was dropped
        }
    }
    return {};
}

Status VideoEncoder::finish(Nanos atMost, const Sink& sink) {
    if (!failed_) return failed_;
    if (ended_ || (lastSlot_ < 0 && inside_.empty())) return {};  // without any picture some encoders never answer
    Nanos last = clock_.now();  // the question, and then every picture
    // What is ready belongs to the time before the question: also an end that came by itself.
    if (Status drained = drain(0, sink); !drained) return drained;
    if (const media_status_t status = newerCodecCalls().signalEndOfInputStream(codec_); status != AMEDIA_OK) {
        return over(std::format("does not take the end ({})", int(status)));
    }
    askedToEnd_ = true;
    Nanos skipped = clock_.skipped();
    while (!ended_) {
        const Nanos looked = clock_.now();  // before the look, so that nothing is lost that was there in time
        const std::int64_t before = lastSlot_;
        if (Status drained = drain(kStep, sink); !drained) return drained;
        if (clock_.skipped() != skipped) {
            skipped = clock_.skipped();
            last = std::max(last, clock_.now() + kAfterFreeze - atMost);
        }
        if (lastSlot_ != before) {
            last = clock_.now();
        } else if (!ended_ && looked - last >= atMost) {
            gaveUp_ = true;
            return over(std::format("the end was not confirmed, and nothing came for {} ms, {} pictures are lost", atMost / kMillisecond, inside_.size()));
        }
    }
    return {};
}

Status VideoEncoder::readFormat() {
    const CodecFormat format(AMediaCodec_getOutputFormat(codec_));
    if (!format) return over("no output format");
    Size size = options_.size;
    AMediaFormat_getInt32(format.get(), "width", &size.width);
    AMediaFormat_getInt32(format.get(), "height", &size.height);
    if (size != options_.size) {
        return over(std::format("its pictures are {}x{} instead of {}x{}", size.width, size.height, options_.size.width, options_.size.height));
    }
    Bytes sets = bytesOf(format.get(), "csd-0");
    const Bytes more = bytesOf(format.get(), "csd-1");
    sets.insert(sets.end(), more.begin(), more.end());
    if (lastSlot_ >= 0) {  // the files have begun with the first header, so it stays
        compareParameterSets(sets);
        return {};
    }
    if (!header_) header_ = {.size = size, .fps = options_.fps, .colour = {}, .parameterSets = {}};
    header_->colour = colourOf(format.get());
    if (!sets.empty()) header_->parameterSets = std::move(sets);
    const char* const text = AMediaFormat_toString(format.get());
    description_ += std::format("; output {}", text ? text : "without a description");
    return {};
}

// All files of a recording get the parameter sets that the encoder gave at the start. If its pictures need others later, a player
// cannot decode them, and only the log can show why.
void VideoEncoder::compareParameterSets(ByteView data) {
    if (toldOtherSets_) return;
    Bytes& first = header_->parameterSets;
    // The first SPS and the first PPS count, so what is missing in the new data is taken from the old.
    Bytes both(data.begin(), data.end());
    both.insert(both.end(), first.begin(), first.end());
    const Result<AvcConfig> now = parseAvcConfig(both);
    if (!now) return;
    const Result<AvcConfig> before = parseAvcConfig(first);
    if (!before) {
        first = withStartCodes(*now);
        return;
    }
    if (now->sps == before->sps && now->pps == before->pps) return;
    toldOtherSets_ = true;
    writeLog(LogLevel::warn, std::format("the video encoder changed its parameter sets from {} to {}", hex(*before), hex(*now)));
}

bool VideoEncoder::gaveUp() const { return gaveUp_; }

const std::optional<VideoHeader>& VideoEncoder::header() const { return header_; }

const std::string& VideoEncoder::description() const { return description_; }

}  // namespace gdr
