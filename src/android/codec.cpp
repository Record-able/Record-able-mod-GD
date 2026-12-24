#include "android/codec.hpp"

#include <dlfcn.h>

#include <algorithm>
#include <format>

namespace gdr {

namespace {

NewerCodecCalls findNewerCodecCalls() {
    NewerCodecCalls calls;
    void* const library = dlopen("libmediandk.so", RTLD_NOW);
    if (!library) return calls;
    const auto find = [&]<class F>(F*& call, const char* name) { call = reinterpret_cast<F*>(dlsym(library, name)); };
    find(calls.createInputSurface, "AMediaCodec_createInputSurface");
    find(calls.signalEndOfInputStream, "AMediaCodec_signalEndOfInputStream");
    find(calls.setParameters, "AMediaCodec_setParameters");
    find(calls.getName, "AMediaCodec_getName");
    find(calls.releaseName, "AMediaCodec_releaseName");
    return calls;
}

}  // namespace

const NewerCodecCalls& newerCodecCalls() {
    static const NewerCodecCalls calls = findNewerCodecCalls();
    return calls;
}

Bytes bytesOf(AMediaFormat* format, const char* key) {
    void* data = nullptr;
    std::size_t size = 0;
    if (!AMediaFormat_getBuffer(format, key, &data, &size) || !data) return {};
    const auto* const bytes = static_cast<const std::uint8_t*>(data);
    return Bytes(bytes, bytes + size);
}

std::string codecName(AMediaCodec* codec) {
    const NewerCodecCalls& calls = newerCodecCalls();
    char* found = nullptr;
    if (!calls.getName || !calls.releaseName || calls.getName(codec, &found) != AMEDIA_OK || !found) return "unknown name";
    std::string name = found;
    calls.releaseName(codec, found);
    return name;
}

Result<CodecOutput> nextOutput(AMediaCodec* codec, Nanos wait) {
    AMediaCodecBufferInfo info{};
    // A negative number would mean to wait for ever.
    ssize_t number = AMediaCodec_dequeueOutputBuffer(codec, &info, std::max<Nanos>(wait, 0) / 1000);
    while (number == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) number = AMediaCodec_dequeueOutputBuffer(codec, &info, 0);
    if (number == AMEDIACODEC_INFO_TRY_AGAIN_LATER) return CodecOutput{};
    if (number == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) return CodecOutput{.kind = CodecOutput::Kind::format};
    if (!isBuffer(number)) return std::unexpected(std::format("it stopped with {} instead of output", number));

    CodecOutput output{.kind = CodecOutput::Kind::buffer,
                       .micros = info.presentationTimeUs,
                       .key = (info.flags & AMEDIACODEC_BUFFER_FLAG_KEY_FRAME) != 0,
                       .config = (info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) != 0,
                       .last = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0};
    if (info.size > 0) {
        // The address already includes info.offset.
        const std::uint8_t* const data = AMediaCodec_getOutputBuffer(codec, std::size_t(number), nullptr);
        if (!data) return std::unexpected("it gave a buffer without an address");
        output.data.assign(data, data + info.size);
    }
    AMediaCodec_releaseOutputBuffer(codec, std::size_t(number), false);
    return output;
}

}  // namespace gdr
