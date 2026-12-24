#pragma once
// Tests of the two encoders with the codecs of a real Android. They bring their own picture and their own sound and know nothing
// about the app: each one needs only a thread without an OpenGL context and a folder for its files. A step takes up to 30 s,
// writes its measured numbers with `print` and gives back whether everything that can be checked here was good.
// Looking at the files is left to Ubuntu.
#include <functional>
#include <string>

namespace gdr::testapp {

using Print = std::function<void(const std::string& line)>;

// "encoder: ten seconds" and "the same with the Copy path": 1280 by 720 at 60, with sound, into encode.mp4 and encode-copy.mp4.
// The picture and the beeps are the ones that check_video.py looks for.
bool encodeTenSeconds(const std::string& folder, const Print& print);
bool encodeTenSecondsByCopy(const std::string& folder, const Print& print);

// "a refused profile falls back": asks Google's encoder for the High profile, which it does not have on Android 8.0.
bool openWithRefusedProfile(const std::string& folder, const Print& print);

// "sound encoder: start delay and length": clicks-48000.aac, clicks-44100.aac and second-48000.aac for tools/check_clicks.py.
bool encodeClicks(const std::string& folder, const Print& print);

}  // namespace gdr::testapp
