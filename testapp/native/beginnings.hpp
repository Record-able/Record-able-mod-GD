#pragma once
// How long after its attempt each saved video begins, for the step begun. While the encoder is behind, no picture is taken. Then a new
// file needs a key frame, and until that comes the pictures of an attempt are at the end of the video before it: all of them when it
// never comes. Of the first video after the encoder was opened only the wait for the key frame counts, because opening takes its time.
#include <map>
#include <set>
#include <string>
#include <string_view>

namespace gdrtest {

class Beginnings {
public:
    void heard(std::string_view line);  // every line of the recorder's log about its files
    void forget();
    // What is wrong when each of the videos that are saved may begin so many ms late at most, or nothing. No video at all is wrong too,
    // and so is an attempt that is at the end of a saved video and has none of its own.
    std::string later(int most) const;

private:
    std::map<std::string, int> untilPicture_;  // ms, from the order to the first picture, of every file that a running encoder began
    std::map<std::string, int> untilKey_;      // ms, from there to the key frame, of every file that is closed
    std::set<std::string> saved_;              // those of them that nobody has thrown away
    std::string without_;                      // the first attempt without a video of its own, in words
};

}  // namespace gdrtest
