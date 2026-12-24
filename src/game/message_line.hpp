// The short messages the overlay shows, one after the other, and the popups that wait. Standard library and core only.
#pragma once
#include "game/texts.hpp"
#include <deque>
#include <functional>
#include <optional>

namespace gdr::game {

inline constexpr Nanos kInfoTime = 3 * kSecond;
inline constexpr Nanos kProblemTime = 6 * kSecond;
inline constexpr Nanos kReadTime = kSecond;
inline constexpr Nanos kFadeIn = 150 * kMillisecond;
inline constexpr Nanos kFadeOut = 300 * kMillisecond;
inline constexpr std::size_t kMostWaiting = 3;

struct ShownText {
    Text text;
    float opacity = 1;   // 0 to 1
};

class MessageLine final {
public:
    void add(Text text);   // when kMostWaiting wait already, the oldest info goes, or else the oldest
    void drop(Text const& text);   // it is not true any more: gone from the screen and from the waiting ones
    // What to draw now. hold: messagesHeld(), so nothing is shown and the waiting ones keep waiting.
    // A message that was cut off by hold starts again afterwards when it is a problem or was there for less than kReadTime.
    // Any other was read, and by then it may be wrong: it does not come back.
    std::optional<ShownText> at(Nanos now, bool hold);

private:
    std::deque<Text> m_waiting;
    std::optional<Text> m_current;
    Nanos m_since = 0;
};

struct Popup {
    Text text;
    std::function<void(bool allowed)> answered;   // empty: there is only an OK button
};

// Popups that wait until they may show. Only one of each title waits, the newest: without storage access every video
// stays outside the gallery, and nobody wants to close ten windows that say the same.
class PopupLine final {
public:
    void add(Popup popup);
    void putBack(Popup popup);     // it was shown, but not long enough: it is the next one, unless a newer one of its title waits
    std::optional<Popup> next();   // the one that has waited longest

private:
    std::deque<Popup> m_waiting;
};

} // namespace gdr::game
