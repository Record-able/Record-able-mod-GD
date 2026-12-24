#pragma once
// Pictures and packets that no decoder would take, but whose place in a file is easy to check: each carries its number.
#include <cstdint>
#include <initializer_list>

#include "core/mp4.hpp"

namespace gdr::test {

inline const Bytes kSps{0x67, 0x64, 0x00, 0x20, 0xaa}, kPps{0x68, 0xee, 0x3c, 0x80};
inline const Bytes kAac48{0x11, 0x90}, kAac44{0x12, 0x10};

inline Bytes withStartCodes(std::initializer_list<Bytes> units) {
    Bytes stream;
    for (const Bytes& unit : units) {
        stream.insert(stream.end(), {0, 0, 0, 1});
        stream.insert(stream.end(), unit.begin(), unit.end());
    }
    return stream;
}
inline Bytes parameterSets() { return withStartCodes({kSps, kPps}); }

// The number in four bytes of 7 bits, none of them zero.
inline Bytes numberBytes(int n) {
    Bytes bytes;
    for (int shift : {21, 14, 7, 0}) bytes.push_back(static_cast<std::uint8_t>(0x80 | (n >> shift & 0x7f)));
    return bytes;
}

// 5 bytes: the unit type and the number. In the file it becomes 9 bytes.
inline Bytes fakeUnit(int n, bool key) {
    Bytes unit = numberBytes(n);
    unit.insert(unit.begin(), key ? 0x65 : 0x41);
    return unit;
}
inline Bytes fakePicture(int n, bool key) { return withStartCodes({fakeUnit(n, key)}); }

// 7 bytes.
inline Bytes fakeSound(int n) {
    Bytes packet = numberBytes(n);
    packet.insert(packet.begin(), 0x21);
    packet.insert(packet.end(), {0xff, 0x01});
    return packet;
}

// The number of the picture or packet that lies here, or -1.
inline int fakeNumber(File& file, std::int64_t at, bool picture) {
    std::uint8_t bytes[4] = {};
    if (!file.read(at + (picture ? 5 : 1), bytes)) return -1;
    int n = 0;
    for (std::uint8_t b : bytes) n = n << 7 | (b & 0x7f);
    return n;
}

}  // namespace gdr::test
