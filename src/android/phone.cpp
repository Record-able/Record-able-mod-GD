#include "android/phone.hpp"

#include <sys/system_properties.h>

#include <format>

namespace gdr {

namespace {

// Empty when the phone does not have it, or does not show it to apps.
std::string property(const char* name) {
    char value[PROP_VALUE_MAX] = "";
    __system_property_get(name, value);
    return value;
}

std::string firstOf(const char* name, const char* otherwise) {
    const std::string value = property(name);
    return value.empty() ? property(otherwise) : value;
}

}  // namespace

std::string describePhone() {
    // The names of the chip exist since Android 12.
    return std::format("{} {}, chip {} {}, Android {} (API {}), {}", property("ro.product.manufacturer"), property("ro.product.model"),
                       property("ro.soc.manufacturer"), firstOf("ro.soc.model", "ro.board.platform"), androidVersion(),
                       property("ro.build.version.sdk"), property("ro.product.cpu.abi"));
}

std::string androidVersion() { return property("ro.build.version.release"); }

}  // namespace gdr
