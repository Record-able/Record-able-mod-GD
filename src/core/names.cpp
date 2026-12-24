#include "core/names.hpp"

#include <cstdint>
#include <cstdio>

namespace gdr {

namespace {

// The first character of a text. No bytes: the text begins with broken UTF-8.
struct Character {
    char32_t code = 0;
    std::size_t bytes = 0;
};

Character firstCharacter(std::string_view text) {
    const auto byte = [&](std::size_t i) { return static_cast<std::uint8_t>(text[i]); };
    const std::uint8_t lead = byte(0);
    if (lead < 0x80) return {lead, 1};
    std::size_t bytes = 0;
    if (lead >= 0xC2 && lead <= 0xDF) bytes = 2;
    if (lead >= 0xE0 && lead <= 0xEF) bytes = 3;
    if (lead >= 0xF0 && lead <= 0xF4) bytes = 4;
    if (bytes == 0 || text.size() < bytes) return {};
    char32_t code = lead & (0xFF >> (bytes + 1));
    for (std::size_t i = 1; i < bytes; ++i) {
        if ((byte(i) & 0xC0) != 0x80) return {};
        code = (code << 6) | (byte(i) & 0x3F);
    }
    const bool tooLong = (bytes == 3 && code < 0x800) || (bytes == 4 && code < 0x10000);  // fewer bytes would have done
    const bool halfPair = code >= 0xD800 && code <= 0xDFFF;
    if (tooLong || halfPair || code > 0x10FFFF) return {};
    return {code, bytes};
}

// What Android or Windows refuses in a file name, and what nobody can see.
bool refused(char32_t code) {
    if (code < 0x20 || (code >= 0x7F && code <= 0x9F)) return true;
    if (code < 0x80) return std::string_view("\"*/:<>?\\|").contains(static_cast<char>(code));
    return (code >= 0x200B && code <= 0x200F) || (code >= 0x2028 && code <= 0x202E) || (code >= 0x2060 && code <= 0x206F) ||
           code == 0xFEFF;
}

void trimEnd(std::string& text) {
    while (text.ends_with(' ')) text.pop_back();
}

// Windows takes such a name for a device, whatever follows after a dot.
bool isDevice(std::string name) {
    trimEnd(name);
    for (char& c : name) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    if (name == "CON" || name == "PRN" || name == "AUX" || name == "NUL") return true;
    return name.size() == 4 && (name.starts_with("COM") || name.starts_with("LPT")) && name[3] >= '0' && name[3] <= '9';
}

}  // namespace

std::string timeStamp(const LocalTime& time) {
    char text[40];
    std::snprintf(text, sizeof text, "%04d%02d%02d-%02d%02d%02d", time.year, time.month, time.day, time.hour, time.minute, time.second);
    return text;
}

std::optional<LocalTime> readTimeStamp(std::string_view text) {
    if (text.size() != 15 || text[8] != '-') return std::nullopt;
    const auto number = [&](std::size_t from, std::size_t digits) {
        int value = 0;
        for (const char c : text.substr(from, digits)) {
            if (c < '0' || c > '9') return -1;  // in no range below
            value = value * 10 + (c - '0');
        }
        return value;
    };
    const LocalTime time{number(0, 4), number(4, 2), number(6, 2), number(9, 2), number(11, 2), number(13, 2)};
    const auto within = [](int value, int least, int most) { return value >= least && value <= most; };
    const bool good = time.year >= 1970 && within(time.month, 1, 12) && within(time.day, 1, 31) && within(time.hour, 0, 23) &&
                      within(time.minute, 0, 59) && within(time.second, 0, 60);  // 60 is a leap second
    return good ? std::optional(time) : std::nullopt;
}

std::string cleanLevelName(std::string_view raw) {
    std::string out;
    while (!raw.empty()) {
        const Character next = firstCharacter(raw);
        std::string_view bytes = raw.substr(0, next.bytes);
        raw.remove_prefix(next.bytes == 0 ? 1 : next.bytes);
        if (next.bytes == 0) continue;
        if (next.code == ' ' || (next.code >= '\t' && next.code <= '\r')) {
            if (out.empty() || out.ends_with(' ')) continue;
            bytes = " ";
        } else if (refused(next.code)) {
            continue;
        } else if (next.code == '.' && (out.empty() || isDevice(out))) {
            continue;  // a dot at the front would hide the video from the gallery
        }
        if (out.size() + bytes.size() > kMaxLevelNameBytes) break;
        out += bytes;
    }
    trimEnd(out);
    return out;
}

std::string videoFileName(const VideoName& name) {
    std::string out = cleanLevelName(name.level);
    if (out.empty()) out = kAppName;
    if (name.verdict) out += name.verdict->complete() ? " complete" : " " + std::to_string(name.verdict->percent) + "%";
    out += " " + timeStamp(name.started);
    if (name.part > 1) out += " part " + std::to_string(name.part);
    return out + ".mp4";
}

}  // namespace gdr
