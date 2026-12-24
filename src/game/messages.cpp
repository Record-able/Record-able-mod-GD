#include "game/messages.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/PopupManager.hpp>

#include <utility>

using namespace geode::prelude;

namespace gdr::game {

namespace {

FLAlertLayer* show(Popup const& popup) {
    auto const& [text, answered] = popup;
    // Shown at once and not through Geode's queue, which takes the end screen of a level for play and would wait there.
    auto window = answered ? PopupManager::get().quickPopup(text.title, text.body, texts::kNotNow, texts::kAllow,
                                                            [answered](FLAlertLayer*, bool allowed) { answered(allowed); })
                           : PopupManager::get().alert(text.title, text.body, texts::kOk);
    if (!window.getInner()) return nullptr;
    window.showInstant();
    return window.getInner();
}

} // namespace

void Messages::tell(Text text) {
    if (text.way == Text::Way::line) {
        m_line.add(std::move(text));
    } else {
        m_popups.add({std::move(text), {}});
    }
}

void Messages::ask(Text text, std::function<void(bool allowed)> answered) { m_popups.add({std::move(text), std::move(answered)}); }

std::optional<ShownText> Messages::frame(Nanos now, Scene const& scene, bool recording) {
    if (popupOpen() && scene.changing) {
        // In the first frame of a change it still stands in the old scene. In the next one Geode takes it out, and afterwards shows
        // it again without a word to us or throws it away. Taking it out is no answer: only its buttons give one.
        m_open->removeFromParentAndCleanup(true);
        m_popups.putBack(std::move(m_shown));
    }
    if (!popupOpen()) m_open = nullptr;
    if (!m_open && popupsAllowed(scene, recording)) {
        if (auto popup = m_popups.next()) {
            m_shown = std::move(*popup);
            m_open = show(m_shown);
        }
    }
    if (!recording) m_line.drop(texts::started());
    return m_line.at(now, messagesHeld(scene));
}

// It stops running when the player closes it, or when it goes together with its scene.
bool Messages::popupOpen() const { return m_open && m_open->isRunning(); }

} // namespace gdr::game
