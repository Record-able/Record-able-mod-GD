#include "game/sound_hook.hpp"

#include "core/log.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/FMODAudioEngine.hpp>
#include <Geode/fmod/fmod_errors.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <optional>
#include <type_traits>
#include <utility>

namespace gdr::game {

namespace {

constexpr Nanos kSilenceIsStrange = 2 * kSecond;
constexpr std::size_t kMostChannels = 8;  // more are counted as 8

// Written on the mixer thread, read on the game thread. Only for the log, so nothing has to fit together exactly.
// 32 bits, because both phone types can do that without a lock. Microseconds that wrap are enough for the time between two blocks.
struct Counters {
    std::array<std::atomic<std::uint32_t>, kMostChannels + 1> blocks{};  // by channel count
    std::atomic<std::uint32_t> smallest{0};                              // frames, 0: no block yet
    std::atomic<std::uint32_t> largest{0};
    std::atomic<std::uint32_t> lastArrival{0};
    std::atomic<std::uint32_t> longestWait{0};
};

// For the game thread.
struct Hook {
    FMOD::System* system = nullptr;  // to which the DSP belongs
    FMOD::DSP* dsp = nullptr;
    bool wanted = false;
    bool refused = false;            // by FMOD in tick(), after start() had promised sound
    Nanos lastAwake = 0;             // the last tick(), 0 when FMOD was asleep then
    std::optional<MixerFormat> format;
    FMOD::System* formatSystem = nullptr;  // from which the format was read
    std::uint32_t blocksSeen = 0;
    Nanos lastBlock = 0;
    bool silenceLogged = false;
    Nanos addTime = 0;               // how long FMOD held up the game
    Nanos removeTime = 0;
};

// The mixer can still be in our callback after the DSP is gone, and also while the process ends. So these live until the very end:
// without destructors there is nothing that could take them away.
std::atomic<SoundTap*> g_gate{nullptr};  // null: the blocks go nowhere
Counters g_counters;
Hook g_hook;
static_assert(std::is_trivially_destructible_v<Counters> && std::is_trivially_destructible_v<Hook>);

double inMilliseconds(Nanos time) { return static_cast<double>(time) / kMillisecond; }

std::uint32_t allBlocks() {
    std::uint32_t all = 0;
    for (auto const& blocks : g_counters.blocks) all += blocks.load(std::memory_order_relaxed);
    return all;
}

void clearCounters() {
    for (auto& blocks : g_counters.blocks) blocks.store(0, std::memory_order_relaxed);
    g_counters.smallest.store(0, std::memory_order_relaxed);
    g_counters.largest.store(0, std::memory_order_relaxed);
    g_counters.lastArrival.store(0, std::memory_order_relaxed);
    g_counters.longestWait.store(0, std::memory_order_relaxed);
}

void count(std::uint32_t frames, int channels, Nanos arrival) noexcept {
    auto constexpr relaxed = std::memory_order_relaxed;
    auto const now = static_cast<std::uint32_t>(arrival / 1000) | 1u;  // never 0, which says that there was none
    auto const last = g_counters.lastArrival.exchange(now, relaxed);
    if (last != 0) g_counters.longestWait.store(std::max(g_counters.longestWait.load(relaxed), now - last), relaxed);
    auto const smallest = g_counters.smallest.load(relaxed);
    if (smallest == 0 || frames < smallest) g_counters.smallest.store(frames, relaxed);
    if (frames > g_counters.largest.load(relaxed)) g_counters.largest.store(frames, relaxed);
    g_counters.blocks[static_cast<std::size_t>(std::clamp(channels, 0, int{kMostChannels}))].fetch_add(1, relaxed);
}

// On the mixer thread. Whatever comes in has to go out unchanged, or the game falls silent.
FMOD_RESULT F_CALLBACK onRead(FMOD_DSP_STATE*, float* in, float* out, unsigned int length, int inChannels, int* outChannels) {
    Nanos const arrival = steadyNow();
    int const outs = outChannels ? *outChannels : inChannels;
    if (out && outs > 0) {
        auto const ins = in ? std::max(inChannels, 0) : 0;
        if (ins == outs) {
            std::memcpy(out, in, sizeof(float) * length * static_cast<std::size_t>(outs));
        } else {
            for (std::size_t frame = 0; frame < length; frame += 1) {
                float const* const from = in + frame * static_cast<std::size_t>(ins);
                for (int channel = 0; channel < outs; channel += 1) *out++ = channel < ins ? from[channel] : 0.0f;
            }
        }
    }
    count(length, inChannels, arrival);
    if (auto* const tap = g_gate.load(std::memory_order_acquire)) tap->push(in, length, inChannels, arrival);
    return FMOD_OK;
}

// Without this FMOD leaves the DSP out while nothing sounds, and then no blocks come.
FMOD_RESULT F_CALLBACK onShouldProcess(FMOD_DSP_STATE*, FMOD_BOOL, unsigned int, FMOD_CHANNELMASK, int, FMOD_SPEAKERMODE) { return FMOD_OK; }

// FMOD keeps using the description, so it has to stay.
FMOD_DSP_DESCRIPTION const& description() {
    static FMOD_DSP_DESCRIPTION const made = [] {
        FMOD_DSP_DESCRIPTION dsp{};
        dsp.pluginsdkversion = FMOD_PLUGIN_SDK_VERSION;
        std::strncpy(dsp.name, "GD Record-able tap", sizeof(dsp.name) - 1);
        dsp.version = 0x00010000;
        dsp.numinputbuffers = 1;
        dsp.numoutputbuffers = 1;
        dsp.read = onRead;
        dsp.shouldiprocess = onShouldProcess;
        return dsp;
    }();
    return made;
}

// Null while the game has its mixer suspended, in the background and during ads. FMOD can hang in any call then.
FMODAudioEngine* awakeEngine() {
    auto* const engine = FMODAudioEngine::sharedEngine();
    return engine && engine->m_system && !engine->m_stopped ? engine : nullptr;
}

// While a level is paused the game does not call this itself, and most recordings start in the pause menu.
void takeUpChanges(FMODAudioEngine* engine) {
    if (engine->m_allAudioPaused) engine->m_system->update();
}

MixerFormat readFormat(FMODAudioEngine* engine) {
    MixerFormat format;
    FMOD_SPEAKERMODE mode = FMOD_SPEAKERMODE_DEFAULT;
    FMOD_OUTPUTTYPE output = FMOD_OUTPUTTYPE_UNKNOWN;
    engine->m_system->getSoftwareFormat(&format.rate, &mode, nullptr);
    engine->m_system->getDSPBufferSize(&format.blockFrames, &format.blocks);
    engine->m_system->getOutput(&output);
    engine->m_system->getVersion(&format.version);
    format.speakerMode = mode;
    format.outputType = output;
    format.reducedQuality = engine->m_reducedQuality;
    format.musicOffsetMs = engine->m_musicOffset;
    return format;
}

// Another mod could close FMOD and start it again. The DSP went with the old system, and its pointer must not be used any more.
void forgetLostDsp(FMODAudioEngine* engine) {
    if (!g_hook.dsp || g_hook.system == engine->m_system) return;
    writeLog(LogLevel::warn, "sound hook: the game has a new mixer");
    g_hook.dsp = nullptr;
}

Status add(FMODAudioEngine* engine) {
    Nanos const before = steadyNow();
    FMOD::DSP* dsp = nullptr;
    FMOD::ChannelGroup* master = nullptr;
    auto result = engine->m_system->createDSP(&description(), &dsp);
    if (result == FMOD_OK) result = engine->m_system->getMasterChannelGroup(&master);
    if (result == FMOD_OK) result = master->addDSP(FMOD_CHANNELCONTROL_DSP_HEAD, dsp);
    if (result != FMOD_OK) {
        if (dsp) dsp->release();
        return std::unexpected(std::format("FMOD refused the DSP: {}", FMOD_ErrorString(result)));
    }
    g_hook.system = engine->m_system;
    g_hook.dsp = dsp;
    takeUpChanges(engine);
    g_hook.lastBlock = steadyNow();
    g_hook.addTime = g_hook.lastBlock - before;
    return {};
}

void remove(FMODAudioEngine* engine) {
    Nanos const before = steadyNow();
    FMOD::ChannelGroup* master = nullptr;
    auto result = engine->m_system->getMasterChannelGroup(&master);
    if (result == FMOD_OK) result = master->removeDSP(g_hook.dsp);
    if (auto const released = g_hook.dsp->release(); result == FMOD_OK) result = released;
    if (result != FMOD_OK) writeLog(LogLevel::warn, std::format("sound hook: taking out the DSP: {}", FMOD_ErrorString(result)));
    g_hook.dsp = nullptr;
    takeUpChanges(engine);
    g_hook.removeTime = steadyNow() - before;
}

void watchForSilence(Nanos now) {
    auto const blocks = allBlocks();
    if (blocks != g_hook.blocksSeen) {
        if (g_hook.blocksSeen == 0) {
            writeLog(LogLevel::info, std::format("sound hook: the first block after {:.0f} ms", inMilliseconds(now - g_hook.lastBlock)));
        }
        g_hook.blocksSeen = blocks;
        g_hook.lastBlock = now;
        g_hook.silenceLogged = false;
    } else if (now - g_hook.lastBlock > kSilenceIsStrange && !g_hook.silenceLogged) {
        g_hook.silenceLogged = true;
        writeLog(LogLevel::warn, "sound hook: no block for 2 seconds, although the game's sound runs");
    }
}

} // namespace

std::string MixerFormat::text() const {
    return std::format("mixer: {} Hz, {} blocks of {}, speaker mode {}, output {}, FMOD {:08x}, reduced quality {:d}, music offset {} ms", rate,
                       blocks, blockFrames, speakerMode, outputType, version, reducedQuality, musicOffsetMs);
}

SoundHook::SoundHook() = default;

SoundHook& SoundHook::get() {
    static SoundHook* const one = new SoundHook;
    return *one;
}

Result<MixerFormat> SoundHook::format() const {
    if (!g_hook.format) return std::unexpected("the game's sound was never awake");
    if (g_hook.format->rate < 8000 || g_hook.format->rate > 192000) {
        return std::unexpected(std::format("the mixer runs at {} Hz", g_hook.format->rate));
    }
    return *g_hook.format;
}

SoundTap& SoundHook::tap() noexcept {
    static SoundTap* const one = new SoundTap;
    return *one;
}

Status SoundHook::start() {
    clearCounters();
    g_hook.addTime = 0;
    g_hook.removeTime = 0;
    g_hook.blocksSeen = 0;
    g_hook.lastBlock = steadyNow();
    g_hook.silenceLogged = false;
    g_hook.wanted = true;
    g_hook.refused = false;
    g_gate.store(&tap(), std::memory_order_release);
    auto* const engine = awakeEngine();
    if (!engine) return {};  // tick() does it
    forgetLostDsp(engine);
    if (g_hook.dsp) return {};
    auto const added = add(engine);
    if (!added) stop();
    return added;
}

void SoundHook::stop() {
    g_hook.wanted = false;
    g_gate.store(nullptr, std::memory_order_release);
    auto* const engine = awakeEngine();
    if (!engine) return;  // tick() does it
    forgetLostDsp(engine);
    if (g_hook.dsp) remove(engine);
}

void SoundHook::tick(Nanos now) {
    auto* const engine = awakeEngine();
    if (!engine) {
        g_hook.lastAwake = 0;
        g_hook.lastBlock = now;
        return;
    }
    // Nothing is drawn in the background, so a long time without a tick is all that is seen of it.
    bool const wokeUp = now - std::exchange(g_hook.lastAwake, now) > kSecond;
    if (wokeUp || g_hook.formatSystem != engine->m_system) {  // another mod can start FMOD anew, with another rate
        g_hook.format = readFormat(engine);
        g_hook.formatSystem = engine->m_system;
        writeLog(LogLevel::info, g_hook.format->text());
    }
    forgetLostDsp(engine);
    if (g_hook.wanted && !g_hook.dsp) {
        if (auto const added = add(engine); !added) {
            writeLog(LogLevel::error, std::format("sound hook: {}. The rest of the recording has no sound", added.error()));
            g_hook.refused = true;
            stop();
        }
    } else if (!g_hook.wanted && g_hook.dsp) {
        remove(engine);
    }
    if (g_hook.dsp) watchForSilence(now);
}

bool SoundHook::attached() const noexcept { return g_hook.dsp != nullptr; }

bool SoundHook::heard() const noexcept { return !g_hook.refused && allBlocks() > 0; }

std::string SoundHook::report() const {
    auto constexpr relaxed = std::memory_order_relaxed;
    std::string channels;
    for (std::size_t i = 0; i < g_counters.blocks.size(); i += 1) {
        if (auto const blocks = g_counters.blocks[i].load(relaxed)) channels += std::format("{} with {} channels, ", blocks, i);
    }
    return std::format("sound hook: {} blocks, {}{} to {} frames, longest wait {:.1f} ms, adding took {:.2f} ms, taking out {:.2f} ms", allBlocks(),
                       channels, g_counters.smallest.load(relaxed), g_counters.largest.load(relaxed),
                       g_counters.longestWait.load(relaxed) / 1000.0, inMilliseconds(g_hook.addTime), inMilliseconds(g_hook.removeTime));
}

} // namespace gdr::game
