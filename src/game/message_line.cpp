#include "game/message_line.hpp"

#include <algorithm>
#include <utility>

namespace gdr::game {

namespace {

Nanos timeFor(Text const& text) { return text.look == Text::Look::problem ? kProblemTime : kInfoTime; }

std::string const& titleOf(Popup const& popup) { return popup.text.title; }

} // namespace

void MessageLine::add(Text text) {
    if (m_waiting.size() >= kMostWaiting) {
        auto const oldestInfo = std::ranges::find(m_waiting, Text::Look::info, &Text::look);
        m_waiting.erase(oldestInfo == m_waiting.end() ? m_waiting.begin() : oldestInfo);
    }
    m_waiting.push_back(std::move(text));
}

void MessageLine::drop(Text const& text) {
    std::erase(m_waiting, text);
    if (m_current == text) m_current.reset();
}

std::optional<ShownText> MessageLine::at(Nanos now, bool hold) {
    if (hold) {
        if (m_current && (m_current->look == Text::Look::problem || now - m_since < kReadTime)) m_waiting.push_front(std::move(*m_current));
        m_current.reset();
        return std::nullopt;
    }
    if (m_current && now - m_since >= timeFor(*m_current)) m_current.reset();
    if (!m_current) {
        if (m_waiting.empty()) return std::nullopt;
        m_current = std::move(m_waiting.front());
        m_waiting.pop_front();
        m_since = now;
    }
    auto const shown = static_cast<float>(now - m_since);
    auto const left = static_cast<float>(timeFor(*m_current)) - shown;
    return ShownText{*m_current, std::min({1.0f, shown / static_cast<float>(kFadeIn), left / static_cast<float>(kFadeOut)})};
}

void PopupLine::add(Popup popup) {
    auto const same = std::ranges::find(m_waiting, popup.text.title, titleOf);
    if (same == m_waiting.end()) {
        m_waiting.push_back(std::move(popup));
    } else {
        *same = std::move(popup);
    }
}

void PopupLine::putBack(Popup popup) {
    if (!std::ranges::contains(m_waiting, popup.text.title, titleOf)) m_waiting.push_front(std::move(popup));
}

std::optional<Popup> PopupLine::next() {
    if (m_waiting.empty()) return std::nullopt;
    auto popup = std::move(m_waiting.front());
    m_waiting.pop_front();
    return popup;
}

} // namespace gdr::game
