#pragma once
// What the phone says about its H.264 encoders, through MediaCodecList. Everything beyond EncoderLimits goes into the log.
#include <vector>

#include "core/quality.hpp"

namespace gdr {

// All H.264 encoders, best first: hardware before software, then those that list surface input, then the phone's own order.
// Aliases and names with .secure are left out. Impossible numbers become "not known". EncoderLimits::supports asks
// areSizeAndRateSupported and attaches its thread to Java by itself; it is empty when the phone's answers make no sense.
// high is false on Android 8.0 (API 26). The last entry always has an empty name: Android's own choice. So the list is never
// empty, even without Java. Writes one line for each encoder to the log. Can take half a second: publish thread only.
std::vector<EncoderLimits> findEncoders();

}  // namespace gdr
