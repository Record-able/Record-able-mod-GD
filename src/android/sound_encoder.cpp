#include "android/sound_encoder.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <format>
#include <utility>
#include <vector>

#include "android/codec.hpp"
#include "core/log.hpp"

namespace gdr {

namespace {

constexpr const char* kType = "audio/mp4a-latm";
constexpr const char* kGoogles[] = {"c2.android.aac.encoder", "OMX.google.aac.encoder"};  // from Android 10 on, and before
constexpr std::int32_t kAacLc = 2;          // CodecProfileLevel.AACObjectLC
constexpr Nanos kStep = 10 * kMillisecond;  // one wait for the encoder
constexpr std::size_t kSampleBytes = 4;     // two channels with 16 bits
constexpr std::int64_t kPacketSamples = 1024;

// How long somebody still waits, without the time in which the process was frozen.
class Patience {
public:
    Patience(AwakeClock& clock, Nanos length) : clock_(clock), length_(length) { renew(); }
    void renew() {
        until_ = clock_.now() + length_;
        skipped_ = clock_.skipped();
    }
    bool over() {
        const Nanos now = clock_.now();
        if (clock_.skipped() != skipped_) {
            skipped_ = clock_.skipped();
            until_ = std::max(until_, now + kAfterFreeze);
        }
        return now >= until_;
    }

private:
    AwakeClock& clock_;
    const Nanos length_;
    Nanos until_ = 0, skipped_ = 0;
};

}  // namespace

Result<std::unique_ptr<SoundEncoder>> SoundEncoder::open(int rate) {
    std::string answers;
    for (const char* const wanted : {kGoogles[0], kGoogles[1], static_cast<const char*>(nullptr)}) {
        std::unique_ptr<SoundEncoder> encoder(new SoundEncoder);
        encoder->rate_ = rate;
        encoder->codec_ = wanted ? AMediaCodec_createCodecByName(wanted) : AMediaCodec_createEncoderByType(kType);
        const std::string name = wanted ? wanted : "any other";
        if (!encoder->codec_) {
            answers += name + ": does not exist; ";
            continue;
        }
        const CodecFormat format(AMediaFormat_new());
        AMediaFormat_setString(format.get(), "mime", kType);
        AMediaFormat_setInt32(format.get(), "sample-rate", rate);
        AMediaFormat_setInt32(format.get(), "channel-count", 2);
        AMediaFormat_setInt32(format.get(), "bitrate", kSoundBitrate);
        AMediaFormat_setInt32(format.get(), "aac-profile", kAacLc);
        media_status_t status = AMediaCodec_configure(encoder->codec_, format.get(), nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
        if (status == AMEDIA_OK) status = AMediaCodec_start(encoder->codec_);
        if (status != AMEDIA_OK) {
            answers += std::format("{}: refused ({}); ", name, int(status));
            continue;
        }
        const std::string found = wanted ? name : codecName(encoder->codec_);
        encoder->description_ = std::format("{}{}, {} Hz, {} bits per second", answers, found, rate, kSoundBitrate);
        if (!wanted) {
            writeLog(LogLevel::warn, std::format("sound encoder {}: a start delay of {} samples is only assumed", found, kAacDelay));
        }
        return encoder;
    }
    return std::unexpected("no sound encoder: " + answers.substr(0, answers.size() - 2));
}

SoundEncoder::~SoundEncoder() {
    if (!codec_) return;
    AMediaCodec_stop(codec_);
    AMediaCodec_delete(codec_);
}

std::unexpected<std::string> SoundEncoder::over(std::string why) {
    failed_ = std::unexpected("sound encoder: " + std::move(why));
    return std::unexpected(failed_.error());
}

Status SoundEncoder::encode(std::span<const std::int16_t> stereo, const Sink& sink) {
    if (!failed_) return failed_;
    if (ended_) return over("samples after the end");
    Patience patience(clock_, kSoundPatience);
    const Sink watched = [&](Bytes&& packet) {
        patience.renew();
        sink(std::move(packet));
    };
    while (stereo.size() >= 2) {
        const Result<bool> fed = feed(stereo, false, watched);
        if (!fed) return failed_;
        if (*fed) patience.renew();
        else if (patience.over()) return over(std::format("no progress for {} ms", kSoundPatience / kMillisecond));
    }
    return drain(0, sink);
}

Status SoundEncoder::finish(Nanos atMost, const Sink& sink) {
    if (!failed_) return failed_;
    if (ended_) return {};
    Patience patience(clock_, atMost);
    const std::vector<std::int16_t> silence(std::size_t(kFlushSamples) * 2);
    std::span<const std::int16_t> rest = silence;
    while (!ended_) {
        if (!askedToEnd_) {
            if (!feed(rest, rest.empty(), sink)) return failed_;
        } else if (Status drained = drain(kStep, sink); !drained) {
            return drained;
        }
        if (!ended_ && patience.over()) return over(std::format("the end was not confirmed within {} ms", atMost / kMillisecond));
    }
    return {};
}

Result<bool> SoundEncoder::feed(std::span<const std::int16_t>& stereo, bool last, const Sink& sink) {
    const ssize_t number = AMediaCodec_dequeueInputBuffer(codec_, kStep / 1000);
    // Also without room: it may be waiting for its output to be taken.
    if (Status drained = drain(0, sink); !drained) return std::unexpected(drained.error());
    if (number == AMEDIACODEC_INFO_TRY_AGAIN_LATER) return false;
    if (!isBuffer(number)) return over(std::format("it stopped with {} instead of room for samples", number));
    std::size_t room = 0;
    std::uint8_t* const buffer = AMediaCodec_getInputBuffer(codec_, std::size_t(number), &room);
    if (!buffer || room < kSampleBytes) return over(std::format("it gave a buffer with room for {} bytes", room));

    const std::size_t samples = std::min(stereo.size() / 2, room / kSampleBytes);
    if (samples > 0) std::memcpy(buffer, stereo.data(), samples * kSampleBytes);
    const auto micros = std::uint64_t(samplesIn_ * 1'000'000 / rate_);
    const media_status_t status = AMediaCodec_queueInputBuffer(codec_, std::size_t(number), 0, samples * kSampleBytes, micros,
                                                               last ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0);
    if (status != AMEDIA_OK) return over(std::format("it refused samples ({})", int(status)));
    askedToEnd_ = last;
    samplesIn_ += std::int64_t(samples);
    stereo = stereo.subspan(samples * 2);
    return true;
}

Status SoundEncoder::drain(Nanos wait, const Sink& sink) {
    while (!ended_) {
        Result<CodecOutput> output = nextOutput(codec_, wait);
        if (!output) return over(std::move(output.error()));
        wait = 0;
        if (output->kind == CodecOutput::Kind::nothing) return {};
        if (output->kind == CodecOutput::Kind::format) {
            const CodecFormat format(AMediaCodec_getOutputFormat(codec_));
            Bytes config = format ? bytesOf(format.get(), "csd-0") : Bytes{};
            if (!header_ && !config.empty()) header_ = {.config = std::move(config), .delay = kAacDelay};
        } else if (output->config) {
            if (!header_ && !output->data.empty()) header_ = {.config = std::move(output->data), .delay = kAacDelay};
        } else if (!output->data.empty()) {
            if (!header_) return over("a packet came before the settings");
            packetsOut_ += 1;
            sink(std::move(output->data));
        }
        if (output->last && !askedToEnd_) {
            const std::int64_t samplesOut = std::max<std::int64_t>(packetsOut_ * kPacketSamples - kAacDelay, 0);
            const auto error = over(std::format("it ended by itself with {} samples inside", std::max<std::int64_t>(samplesIn_ - samplesOut, 0)));
            writeLog(LogLevel::error, error.error());
            return error;
        }
        if (output->last) ended_ = true;
    }
    return {};
}

const std::optional<SoundHeader>& SoundEncoder::header() const { return header_; }

const std::string& SoundEncoder::description() const { return description_; }

}  // namespace gdr
