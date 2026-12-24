#include "codecs/stand_in.hpp"

#include <android/api-level.h>
#include <android/native_window.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <thread>
#include <utility>

namespace gdr::test {

Codecs& codecs() {
    static Codecs one;
    return one;
}

}  // namespace gdr::test

using namespace gdr;
using gdr::test::codecs;

struct AMediaFormat {
    test::Settings settings;
    std::string text;
};
struct AMediaCodec {
    std::string name;
    test::Settings format;
    Bytes given;                      // the output buffer that is out
    std::vector<std::uint8_t> input;  // the only input buffer
};
struct ANativeWindow {};

namespace {

AMediaCodec* make(const std::string& name) {
    codecs().steps.push_back("made " + name);
    codecs().alive += 1;
    return new AMediaCodec{name, {}, {}, {}};
}

void waitFor(std::int64_t micros) { std::this_thread::sleep_for(std::chrono::microseconds(std::max<std::int64_t>(micros, 0))); }

template <class T>
const T* find(const AMediaFormat* format, const char* name) {
    const auto found = format->settings.find(name);
    return found == format->settings.end() ? nullptr : std::get_if<T>(&found->second);
}

}  // namespace

extern "C" {

int android_get_device_api_level() { return codecs().android; }

void ANativeWindow_release(ANativeWindow* window) {
    codecs().steps.push_back("release window");
    codecs().windows -= 1;
    delete window;
}

AMediaFormat* AMediaFormat_new() { return new AMediaFormat; }
media_status_t AMediaFormat_delete(AMediaFormat* format) {
    delete format;
    return AMEDIA_OK;
}
void AMediaFormat_setInt32(AMediaFormat* format, const char* name, int32_t value) { format->settings[name] = value; }
void AMediaFormat_setString(AMediaFormat* format, const char* name, const char* value) { format->settings[name] = std::string(value); }
bool AMediaFormat_getInt32(AMediaFormat* format, const char* name, int32_t* out) {
    const int* value = find<int>(format, name);
    if (value) *out = *value;
    return value;
}
bool AMediaFormat_getBuffer(AMediaFormat* format, const char* name, void** data, size_t* size) {
    const Bytes* value = find<Bytes>(format, name);
    if (!value) return false;
    *data = const_cast<std::uint8_t*>(value->data());
    *size = value->size();
    return true;
}
const char* AMediaFormat_toString(AMediaFormat* format) {
    format->text.clear();
    for (const auto& [name, value] : format->settings) {
        format->text += (format->text.empty() ? "" : ", ") + name;
        if (const int* number = std::get_if<int>(&value)) format->text += ": " + std::to_string(*number);
    }
    return format->text.c_str();
}

AMediaCodec* AMediaCodec_createCodecByName(const char* name) { return codecs().names.contains(name) ? make(name) : nullptr; }
AMediaCodec* AMediaCodec_createEncoderByType(const char*) { return codecs().typeName.empty() ? nullptr : make(codecs().typeName); }
media_status_t AMediaCodec_getName(AMediaCodec* codec, char** out) {
    *out = strdup(codec->name.c_str());
    return AMEDIA_OK;
}
void AMediaCodec_releaseName(AMediaCodec*, char* name) { free(name); }
media_status_t AMediaCodec_configure(AMediaCodec*, const AMediaFormat* format, ANativeWindow*, AMediaCrypto*, uint32_t flags) {
    codecs().configured.push_back(format->settings);
    if (flags != AMEDIACODEC_CONFIGURE_FLAG_ENCODE) return AMEDIA_ERROR_INVALID_PARAMETER;
    return codecs().configure ? codecs().configure(format->settings) : AMEDIA_OK;
}
media_status_t AMediaCodec_createInputSurface(AMediaCodec*, ANativeWindow** window) {
    if (codecs().surface != AMEDIA_OK) return codecs().surface;
    codecs().windows += 1;
    *window = new ANativeWindow;
    return AMEDIA_OK;
}
media_status_t AMediaCodec_start(AMediaCodec*) { return codecs().start; }
media_status_t AMediaCodec_stop(AMediaCodec*) {
    codecs().steps.push_back("stop");
    return AMEDIA_OK;
}
media_status_t AMediaCodec_delete(AMediaCodec* codec) {
    codecs().steps.push_back("delete");
    codecs().alive -= 1;
    delete codec;
    return AMEDIA_OK;
}
media_status_t AMediaCodec_setParameters(AMediaCodec*, const AMediaFormat* format) {
    const int* wish = find<int>(format, "request-sync");
    if (wish && *wish == 0) codecs().wishes += 1;
    return codecs().wish;
}
media_status_t AMediaCodec_signalEndOfInputStream(AMediaCodec*) {
    codecs().ends += 1;
    if (codecs().end == AMEDIA_OK && codecs().onEnd) codecs().onEnd();
    return codecs().end;
}

ssize_t AMediaCodec_dequeueOutputBuffer(AMediaCodec* codec, AMediaCodecBufferInfo* info, int64_t micros) {
    const Nanos missing = codecs().output.empty() ? kSecond * 1000 : codecs().output.front().notBefore - steadyNow();
    waitFor(std::min<std::int64_t>(micros, missing / 1000 + 1));
    if (codecs().output.empty() || steadyNow() < codecs().output.front().notBefore) return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
    test::Answer answer = std::move(codecs().output.front());
    codecs().output.pop_front();
    if (answer.number == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) codec->format = std::move(answer.format);
    if (answer.number != 0) return answer.number;
    codec->given = std::move(answer.data);
    // The place in a buffer is already in its address. A real one is not always 0, and must not be added a second time.
    *info = {.offset = 7, .size = int32_t(codec->given.size()), .presentationTimeUs = answer.micros, .flags = answer.flags};
    codecs().buffersOut += 1;
    return 3;
}
uint8_t* AMediaCodec_getOutputBuffer(AMediaCodec* codec, size_t, size_t* size) {
    if (size) *size = codec->given.size();
    return codec->given.data();
}
media_status_t AMediaCodec_releaseOutputBuffer(AMediaCodec* codec, size_t index, bool) {
    if (index != 3) return AMEDIA_ERROR_INVALID_PARAMETER;
    codec->given = {};  // so that the address checker sees who still reads it
    codecs().buffersOut -= 1;
    return AMEDIA_OK;
}
AMediaFormat* AMediaCodec_getOutputFormat(AMediaCodec* codec) { return new AMediaFormat{codec->format, {}}; }

ssize_t AMediaCodec_dequeueInputBuffer(AMediaCodec* codec, int64_t micros) {
    if (codecs().inputError != 0) return codecs().inputError;
    if (steadyNow() < codecs().noRoomBefore) {
        waitFor(micros);
        return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
    }
    codec->input.assign(codecs().room, 0xee);
    return 5;
}
uint8_t* AMediaCodec_getInputBuffer(AMediaCodec* codec, size_t, size_t* size) {
    *size = codec->input.size();
    return codec->input.data();
}
media_status_t AMediaCodec_queueInputBuffer(AMediaCodec* codec, size_t index, off_t, size_t size, uint64_t time, uint32_t flags) {
    if (index != 5) return AMEDIA_ERROR_INVALID_PARAMETER;
    const std::size_t before = codecs().samples.size();
    codecs().samples.resize(before + size / 2);
    if (size > 0) std::memcpy(codecs().samples.data() + before, codec->input.data(), size);
    codecs().times.push_back(time);
    codecs().flags.push_back(flags);
    if (codecs().onInput) codecs().onInput();
    if ((flags & test::kEnd) && codecs().onEnd) codecs().onEnd();
    return AMEDIA_OK;
}

}  // extern "C"
