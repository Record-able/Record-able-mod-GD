#include "game/rules.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace gdr::game {

namespace {

constexpr float kFromSafeEdge = kSideButton / 2 + 6;  // from the edge of the safe area to the middle of a pause menu button

// Saved values can be damaged, and std::clamp hands on what is not a number.
float share(float value) { return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : 0.0f; }

float distance(Point a, Point b) { return std::hypot(a.x - b.x, a.y - b.y); }

bool overlap(Area const& a, Area const& b) {
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
}

} // namespace

bool tapsAreJumps(Scene const& scene) {
    if (scene.inLevel) return !scene.levelPaused && !scene.levelOver;
    return scene.editorPlaying;
}

bool messagesHeld(Scene const& scene) { return scene.noTextures || tapsAreJumps(scene); }

bool popupsAllowed(Scene const& scene, bool recording) { return !recording && !scene.changing && !tapsAreJumps(scene); }

bool floatingButtonShown(Scene const& scene, bool popupOpen, ButtonWishes wishes, ButtonFace face) {
    if (popupOpen) return false;
    if (tapsAreJumps(scene)) return wishes.on && wishes.whilePlaying && scene.inLevel;
    bool const inPauseMenu = scene.inLevel && scene.levelPaused;
    return wishes.on || (face == ButtonFace::stop && !inPauseMenu);
}

bool pressAllowed(bool recording, bool popupOpen) { return recording || !popupOpen; }

std::string badgeText(BadgeKind kind, Nanos elapsed) {
    if (kind == BadgeKind::none) return {};
    auto const label = kind == BadgeKind::byHand ? "REC" : "AUTO";
    auto const seconds = std::max<Nanos>(elapsed, 0) / kSecond;
    if (seconds < 3600) return std::format("{} {}:{:02}", label, seconds / 60, seconds % 60);
    return std::format("{} {}:{:02}:{:02}", label, seconds / 3600, seconds / 60 % 60, seconds % 60);
}

bool badgeDotLit(Nanos elapsed) { return std::max<Nanos>(elapsed, 0) % kSecond < kSecond / 2; }

Area buttonRange(Area safe) {
    constexpr float gap = kButtonSize / 2 + kEdgeGap;
    return {safe.x + gap, safe.y + gap, std::max(0.0f, safe.width - 2 * gap), std::max(0.0f, safe.height - 2 * gap)};
}

Point pointOf(Place place, Area range) { return {range.x + share(place.x) * range.width, range.y + share(place.y) * range.height}; }

// Without any room this divides by zero, and share() pulls in the result.
Place placeOf(Point middle, Area range) { return {share((middle.x - range.x) / range.width), share((middle.y - range.y) / range.height)}; }

bool ButtonGesture::begin(Point finger, Point middle) {
    if (m_active || distance(finger, middle) > kTouchRadius) return false;
    m_active = true;
    m_dragging = false;
    m_start = finger;
    m_middle = middle;
    m_offset = {middle.x - finger.x, middle.y - finger.y};
    return true;
}

Point ButtonGesture::move(Point finger, Area range) {
    if (!m_active) return m_middle;
    if (distance(finger, m_start) >= kDragStart) m_dragging = true;  // and it stays a drag when the finger comes back
    if (m_dragging) {
        m_middle.x = std::clamp(finger.x + m_offset.x, range.x, range.x + range.width);
        m_middle.y = std::clamp(finger.y + m_offset.y, range.y, range.y + range.height);
    }
    return m_middle;
}

ButtonGesture::End ButtonGesture::end() {
    if (!m_active) return End::none;
    m_active = false;
    return m_dragging ? End::dropped : End::tap;
}

void ButtonGesture::cancel() { m_active = false; }

bool ButtonGesture::active() const { return m_active; }

Point freePausePlace(Area window, Area safe, std::span<Area const> taken) {
    float const right = std::min(window.x + window.width - kSideColumn, safe.x + safe.width - kFromSafeEdge);
    float const left = std::max(window.x + kSideColumn, safe.x + kFromSafeEdge);
    float const lowest = window.y + kSideColumn;
    float const highest = window.y + window.height - kSideColumn;
    for (float const x : {right, left}) {
        for (float y = lowest; y <= highest; y += kSideStep) {
            Area const button{x - kSideButton / 2, y - kSideButton / 2, kSideButton, kSideButton};
            if (std::ranges::none_of(taken, [&](Area const& other) { return overlap(button, other); })) return {x, y};
        }
    }
    return {right, lowest};  // everything is taken: better on top of another button than nowhere
}

Quality qualityFrom(std::string_view choice) {
    if (choice == "High") return Quality::high;
    if (choice == "Performance") return Quality::performance;
    return Quality::balanced;
}

int shortSideFrom(std::string_view choice) { return choice == "720p" ? 720 : 1080; }

int framesPerSecondFrom(std::string_view choice) { return choice == "30 FPS" ? 30 : 60; }

Nanos soundOffsetFrom(std::int64_t milliseconds) { return std::clamp<std::int64_t>(milliseconds, -500, 500) * kMillisecond; }

std::string launcherFolder(std::string_view path) {
    for (std::string_view const parent : {"/Android/media/", "/Android/data/"}) {
        auto const at = path.find(parent);
        if (at == path.npos) continue;
        auto const afterApp = path.find('/', at + parent.size());
        if (afterApp == path.npos) continue;
        path.remove_prefix(afterApp + 1);
        break;
    }
    std::string steps;
    for (char const c : path) {
        if (c == '/') steps += " > ";
        else steps += c;
    }
    return steps;
}

} // namespace gdr::game
