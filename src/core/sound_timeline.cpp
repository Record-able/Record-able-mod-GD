#include "core/sound_timeline.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <iterator>
#include <limits>
#include <numeric>

namespace gdr {

namespace {

constexpr int kSteersPerSecond = 4;          // often enough for corrections that take kCorrectIn
constexpr std::size_t kLeastToSteer = 4;     // fewer blocks say nothing about the typical lateness
constexpr float kLoudest = 8;                // the largest real mix is about 3
constexpr std::int64_t kForgetAfter = 8192;  // input frames that nobody needs any more are removed in portions of this

constexpr double toFrames(Nanos time, int rate) { return double(time) * rate / double(kSecond); }

constexpr double toMs(double frames, int rate) { return frames * 1000 / rate; }

double nominalStep(const SoundTimeline::Config& config) { return double(config.inputRate) / config.outputRate; }

// One bad number would spoil everything under the filter.
float usable(float value) { return std::isnan(value) ? 0 : std::clamp(value, -kLoudest, kLoudest); }

void fadeOut(std::vector<float>& stereo) {
    const std::size_t frames = std::min(stereo.size() / 2, std::size_t(SoundTimeline::kFadeFrames));
    float* last = stereo.data() + stereo.size();
    for (std::size_t left = 0; left < frames; left++) {  // backwards, the last frame is 0
        last -= 2;
        const float gain = float(left) / float(frames);
        last[0] *= gain;
        last[1] *= gain;
    }
}

// Moves everything but the last `keep` frames.
void handOut(std::vector<float>& stereo, std::size_t keep, std::int16_t (*toPcm)(float) noexcept, std::vector<std::int16_t>& pcm) {
    if (stereo.size() <= keep * 2) return;
    const auto end = stereo.end() - std::ptrdiff_t(keep * 2);
    std::transform(stereo.begin(), end, std::back_inserter(pcm), toPcm);
    stereo.erase(stereo.begin(), end);
}

}  // namespace

int soundOutputRate(int mixerRate) noexcept {
    return mixerRate == 11025 || mixerRate == 22050 || mixerRate % 44100 == 0 ? 44100 : 48000;
}

std::string describe(const SoundStats& stats, int inputRate, int outputRate) {
    char line[320];
    std::snprintf(line, sizeof line,
                  "sound: %.0f ms at %d Hz in, %.0f ms at %d Hz out, %.0f ms silent, %d gaps, %d skips with %.0f ms cut, "
                  "%lld frames lost, clock %+.0f ppm, blocks %.1f ms late, at worst %.1f ms",
                  toMs(double(stats.framesIn), inputRate), inputRate, toMs(double(stats.framesOut), outputRate), outputRate,
                  toMs(double(stats.silentFrames), outputRate), stats.gaps, stats.skips,
                  toMs(double(stats.skippedFrames), inputRate), static_cast<long long>(stats.lostFrames), stats.clockPpm, stats.latenessMs, stats.worstLatenessMs);
    return line;
}

SoundTimeline::SoundTimeline(const Config& config)
    : config_(config), filter_(config.inputRate, config.outputRate), step_(nominalStep(config)) {}

void SoundTimeline::add(const SoundBlock& block) {
    const auto frames = std::int64_t(block.frames());
    inputEnd_ += block.lostBefore;
    const double at = toFrames(block.arrival + config_.offset - config_.start, config_.outputRate);
    waiting_.push_back({at, inputEnd_, block.lostBefore, block.stereo});
    inputEnd_ += frames;
    stats_.framesIn += frames;
    stats_.lostFrames += block.lostBefore;
}

void SoundTimeline::take(Nanos now, std::vector<std::int16_t>& pcm) {
    // With an offset below 0, blocks that have yet to arrive belong up to that much before now.
    const Nanos known = std::min(now, now + config_.offset) - kHold;
    run(std::int64_t(std::floor(toFrames(known - config_.start, config_.outputRate))), pcm);
}

void SoundTimeline::finish(Nanos end, std::vector<std::int16_t>& pcm) {
    run(std::llround(toFrames(end - config_.start, config_.outputRate)), pcm);
    fadeOut(held_);
    handOut(held_, 0, toPcm, pcm);
}

std::int64_t SoundTimeline::framesOut() const noexcept { return outputEnd_ - std::int64_t(held_.size() / 2); }

SoundStats SoundTimeline::stats() const noexcept {
    SoundStats stats = stats_;
    stats.framesOut = framesOut();
    stats.clockPpm = (step_ / nominalStep(config_) - 1) * 1e6;
    return stats;
}

void SoundTimeline::run(std::int64_t limit, std::vector<std::int16_t>& pcm) {
    const int half = filter_.taps() / 2;
    const std::int64_t steerEvery = config_.outputRate / kSteersPerSecond;
    const auto joinedEnd = [this] { return base_ + std::int64_t(left_.size()); };

    while (outputEnd_ < limit) {
        if (!playing_) {
            // Worked out again at every call, because more blocks may have come.
            const double place = waiting_.empty() ? double(limit) : placeOfNext();
            const std::int64_t silence = std::min(limit, std::int64_t(std::ceil(place))) - outputEnd_;
            if (silence > 0) {
                held_.resize(held_.size() + std::size_t(silence) * 2);
                outputEnd_ += silence;
                position_ += double(silence) * step_;
                stats_.silentFrames += silence;
                continue;
            }

            // The sound begins. When its place has passed, what belongs before the output's end is cut.
            Waiting& next = waiting_.front();
            const double cut = (double(outputEnd_) - place) * nominalStep(config_);
            if (!left_.empty()) {  // not for the first time
                if (position_ > double(joinedEnd())) stats_.gaps += 1;  // there was silence
                else stats_.skips += 1;
                stats_.skippedFrames += std::min(std::int64_t(cut), inputEnd_ - next.first);
            }
            next.lostBefore = 0;  // it follows on silence anyway
            left_.assign(std::size_t(half), 0);
            right_.assign(std::size_t(half), 0);
            base_ = next.first - half;
            position_ = double(next.first) + cut;
            marks_.clear();
            nextSteer_ = outputEnd_ + steerEvery;
            handOut(held_, 0, toPcm, pcm);  // silence, or faded out. From here on held_ shows how far the fade in is
            playing_ = true;
            joinNext();
            continue;
        }

        if (outputEnd_ >= nextSteer_) {
            steer();
            nextSteer_ = outputEnd_ + steerEvery;
        }

        // How far the position may still move while the filter finds input on both sides.
        const auto spare = [&] { return double(joinedEnd() - half - 1) - position_; };
        while (spare() < 0 && !waiting_.empty() && nextContinues()) joinNext();
        const bool last = spare() < 0;
        const std::int64_t end = joinedEnd();
        std::int64_t frames = std::int64_t(std::floor(spare() / step_)) + 1;
        if (last) {
            frames = std::int64_t(std::ceil((double(end) - position_) / step_));
            if (frames <= 0) {
                playing_ = false;
                position_ = double(end);  // moves on with the silence, if there is any before the next sound
                fadeOut(held_);
                continue;
            }
            left_.resize(left_.size() + std::size_t(half) + 1);
            right_.resize(left_.size());
        }
        frames = std::min({frames, limit - outputEnd_, nextSteer_ - outputEnd_});
        for (std::int64_t i = 0; i < frames; i++) {
            const double whole = std::floor(position_);
            const std::ptrdiff_t at = std::ptrdiff_t(whole) - half + 1 - std::ptrdiff_t(base_);
            const StereoFrame frame = filter_.at(left_.data() + at, right_.data() + at, position_ - whole);
            const float gain = std::min(1.0f, float(held_.size() / 2) / kFadeFrames);
            held_.push_back(frame.left * gain);
            held_.push_back(frame.right * gain);
            position_ += step_;
        }
        outputEnd_ += frames;
        if (last) {  // the next block may still come in time
            left_.resize(std::size_t(end - base_));
            right_.resize(left_.size());
        }

        const std::int64_t past = std::int64_t(std::floor(position_)) - half - base_;
        if (past > kForgetAfter) {
            left_.erase(left_.begin(), left_.begin() + std::ptrdiff_t(past));
            right_.erase(right_.begin(), right_.begin() + std::ptrdiff_t(past));
            base_ += past;
        }
    }
    handOut(held_, kFadeFrames, toPcm, pcm);
}

double SoundTimeline::placeOfNext() {
    const Waiting& next = waiting_.front();
    const double hold = toFrames(kHold, config_.outputRate);
    const double jump = toFrames(kJump, config_.outputRate);
    const auto end = std::ranges::find_if(waiting_, [&](const Waiting& block) { return block.at > next.at + hold; });
    const auto placeBy = [&](const Waiting& block) { return block.at - double(block.first - next.first) / nominalStep(config_); };
    double place = 0;
    scratch_.clear();
    for (auto block = waiting_.begin(); block != end; ++block) {
        // What comes after one more break says nothing about this place. Only later blocks count as a break: the burst that fills the
        // mixer's ring after a break looks as if the blocks behind it were early.
        const auto isLater = [&](const Waiting& other) { return placeBy(other) > place + jump; };
        if (!scratch_.empty() && std::all_of(block, end, isLater)) break;
        scratch_.push_back(placeBy(*block));
        place = typical(scratch_);
    }
    return place;
}

bool SoundTimeline::nextContinues() const {
    double least = std::numeric_limits<double>::infinity();
    double most = -least;
    for (const Waiting& block : waiting_) {
        const double lateness = block.at - (double(outputEnd_) + (double(block.first) - position_) / step_);
        least = std::min(least, lateness);
        most = std::max(most, lateness);
    }
    // A normal burst always brings some block back to its place, a real break never does. A few blocks alone prove little: they can
    // be one half of a burst. But when the mixer made nothing for a while before them, that was a break.
    const Waiting& next = waiting_.front();
    const double span = waiting_.back().at - next.at;
    const double pause = marks_.empty() ? 0 : next.at - marks_.back().at - double(next.lostBefore) / step_;
    const bool sure = std::max(span, pause) >= toFrames(kSure, config_.outputRate);
    const double limit = toFrames(sure ? kJump : kJumpUnsure, config_.outputRate);
    return least <= limit && most >= -limit;
}

void SoundTimeline::joinNext() {
    const Waiting& next = waiting_.front();
    const double fadeLength = kFadeFrames * step_;  // in input frames
    if (next.lostBefore > 0) {
        // Silence follows. The filter has already passed some of the last frames, so the fade begins in the output, which is still in
        // held_, and goes on in the input.
        const double end = double(base_) + double(left_.size());
        const auto gain = [&](double frame) { return float(std::clamp((end - frame) / fadeLength, 0.0, 1.0)); };
        double frame = position_ - step_;
        for (std::size_t i = held_.size(); i >= 2 && gain(frame) < 1; i -= 2, frame -= step_) {
            held_[i - 2] *= gain(frame);
            held_[i - 1] *= gain(frame);
        }
        for (std::size_t i = left_.size(); i > 0 && gain(double(base_) + double(i - 1)) < 1; i -= 1) {
            left_[i - 1] *= gain(double(base_) + double(i - 1));
            right_[i - 1] *= gain(double(base_) + double(i - 1));
        }
    }
    const std::size_t from = left_.size() + next.lostBefore;
    const std::size_t frames = next.stereo.size() / 2;
    const double fadeIn = next.lostBefore > 0 ? std::min(double(frames), fadeLength) : 0;
    left_.resize(from + frames);
    right_.resize(from + frames);
    for (std::size_t i = 0; i < frames; i++) {
        const float gain = double(i) < fadeIn ? float(double(i) / fadeIn) : 1;
        left_[from + i] = usable(next.stereo[2 * i]) * gain;
        right_[from + i] = usable(next.stereo[2 * i + 1]) * gain;
    }
    marks_.push_back({next.at, next.first});
    waiting_.pop_front();
}

void SoundTimeline::steer() {
    const double lookBack = toFrames(kLookBack, config_.outputRate);
    while (!marks_.empty() && marks_.front().at < double(outputEnd_) - lookBack) marks_.pop_front();
    const auto lateness = [this](const auto& block) {
        return block.at - (double(outputEnd_) + (double(block.first) - position_) / step_);
    };
    scratch_.clear();
    for (const Mark& mark : marks_) scratch_.push_back(lateness(mark));
    for (const Waiting& block : waiting_) scratch_.push_back(lateness(block));
    if (scratch_.size() < kLeastToSteer) return;

    const double late = typical(scratch_);
    stats_.latenessMs = toMs(late, config_.outputRate);
    stats_.worstLatenessMs = std::max(stats_.worstLatenessMs, std::abs(stats_.latenessMs));
    const double correction = std::clamp(late / toFrames(kCorrectIn, config_.outputRate), -kMaxCorrection, kMaxCorrection);
    step_ = nominalStep(config_) * (1 - correction);
}

double SoundTimeline::typical(std::vector<double>& values) {
    std::ranges::sort(values);
    const auto quarter = std::ptrdiff_t(values.size() / 4);
    const auto first = values.begin() + quarter;
    const auto last = values.end() - quarter;
    return std::accumulate(first, last, 0.0) / double(last - first);
}

std::int16_t SoundTimeline::toPcm(float value) noexcept {
    return std::int16_t(std::lrint(std::clamp(value, -1.0f, 1.0f) * 32767));
}

}  // namespace gdr
