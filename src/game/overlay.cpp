#include "game/overlay.hpp"

#include "core/log.hpp"
#include "game/faces.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/NineSlice.hpp>
#include <Geode/utils/general.hpp>

#include <array>
#include <format>
#include <optional>
#include <string>

using namespace geode::prelude;

namespace gdr::game {

namespace {

// The parts of the overlay, as tags below the root, and what is inside the badge and the message.
enum Part { kBadge = 1, kRecordFace, kStopFace, kMessage };
enum Piece { kBox = 1, kDot, kLabel };

constexpr float kBadgeFromLeft = 44;  // the back arrow of menus, or the pause button on that side, stands before it
constexpr float kBadgeFromTop = 4;
constexpr float kBadgeTextScale = 0.3f;
constexpr float kDotSize = 6;
constexpr float kPadding = 4;
constexpr float kBadgeHeight = 14;

constexpr float kMessageWidth = 0.8f;    // of the safe area
constexpr float kMessageHeight = 0.25f;  // of the window: the place of Geode's own notifications

constexpr GLubyte opacityOf(float share) { return static_cast<GLubyte>(share * 255); }

NineSlice* makeBox() {
    auto const box = NineSlice::create("square02b_small.png", {0, 0, 40, 40});
    if (!box) return nullptr;
    box->setColor({0, 0, 0});
    box->setAnchorPoint({0, 0});
    box->setTag(kBox);
    return box;
}

CCLabelBMFont* makeLabel() {
    auto const label = CCLabelBMFont::create("", "bigFont.fnt");
    if (label) label->setTag(kLabel);
    return label;
}

CCNode* makeBadge() {
    auto const box = makeBox();
    auto const label = makeLabel();
    if (!box || !label) return nullptr;
    auto const part = CCNode::create();
    part->setAnchorPoint({0, 1});
    box->setOpacity(opacityOf(0.45f));
    part->addChild(box);
    if (auto const dot = CCSprite::createWithSpriteFrameName("rec-dot.png"_spr)) {
        dot->setScale(kDotSize / dot->getContentSize().width);
        dot->setPosition({kPadding + kDotSize / 2, kBadgeHeight / 2});
        dot->setTag(kDot);
        part->addChild(dot);
    }
    label->setScale(kBadgeTextScale);
    label->setAnchorPoint({0, 0.5f});
    label->setPosition({2 * kPadding + kDotSize, kBadgeHeight / 2});
    part->addChild(label);
    return part;
}

CCNode* makeMessage() {
    auto const box = makeBox();
    auto const label = makeLabel();
    if (!box || !label) return nullptr;
    auto const part = CCNode::create();
    part->setAnchorPoint({0.5f, 0.5f});
    part->addChild(box);
    label->setAlignment(kCCTextAlignmentCenter);
    part->addChild(label);
    return part;
}

// A part whose pictures are missing is left out, and the others still work.
void addPart(CCNode* root, CCNode* part, Part tag) {
    if (part) {
        root->addChild(part, 0, tag);
    } else {
        writeLog(LogLevel::error, std::format("part {} of the overlay could not be made", static_cast<int>(tag)));
    }
}

template <class Node>
Node* piece(CCNode* part, Piece tag) {
    return static_cast<Node*>(part->getChildByTag(tag));
}

// Setting a text builds all of its letters anew.
bool setText(CCLabelBMFont* label, std::string const& text) {
    if (text == label->getString()) return false;
    label->setString(text.c_str());
    return true;
}

void placeBadge(CCNode* part, Badge const& badge, CCRect const& safe) {
    part->setVisible(badge.kind != BadgeKind::none);
    if (!part->isVisible()) return;
    auto const label = piece<CCLabelBMFont>(part, kLabel);
    if (setText(label, badge.text)) {
        CCSize const size{3 * kPadding + kDotSize + label->getScaledContentSize().width, kBadgeHeight};
        part->setContentSize(size);
        piece<NineSlice>(part, kBox)->setContentSize(size);
        label->setColor(badge.kind == BadgeKind::byHand ? ccColor3B{255, 0, 0} : ccColor3B{255, 255, 255});
    }
    if (auto const dot = piece<CCSprite>(part, kDot)) dot->setVisible(badge.dotLit);
    part->setPosition({safe.getMinX() + kBadgeFromLeft, safe.getMaxY() - kBadgeFromTop});
}

void placeFace(CCNode* part, bool shown, Overlay::View const& view) {
    part->setVisible(shown);
    if (!shown) return;
    auto const face = static_cast<CCSprite*>(part);
    face->setOpacity(opacityOf(view.buttonPressed ? 1.0f : view.buttonFaint ? 0.4f : 0.6f));
    face->setScale(kButtonSize / face->getContentSize().width * (view.buttonPressed ? 0.92f : 1.0f));
    face->setPosition({view.button.x, view.button.y});
}

void placeMessage(CCNode* part, std::optional<ShownText> const& shown, CCRect const& safe, float windowHeight) {
    part->setVisible(shown.has_value());
    if (!shown) return;
    auto const label = piece<CCLabelBMFont>(part, kLabel);
    auto const box = piece<NineSlice>(part, kBox);
    if (setText(label, shown->text.body)) {
        label->limitLabelWidth(safe.size.width * kMessageWidth, 0.35f, 0.15f);
        auto const size = label->getScaledContentSize() + CCSize{4 * kPadding, 2 * kPadding};
        part->setContentSize(size);
        box->setContentSize(size);
        label->setPosition(size / 2);
        label->setColor(shown->text.look == Text::Look::problem ? ccColor3B{255, 200, 0} : ccColor3B{255, 255, 255});
    }
    label->setOpacity(opacityOf(shown->opacity));
    box->setOpacity(opacityOf(shown->opacity * 0.6f));
    part->setPosition({safe.getMidX(), windowHeight * kMessageHeight});
}

// The picture was copied before this, so drawing starts a second pass over the screen. Inside a small box it stays cheap on the
// graphics chips of phones. What visit() changes in OpenGL should all go through cocos2d's own memory of the state, like with the
// game's own nodes, and must not be put back behind it. GlWatch looks whether that is so. Our scissor does not, so it is put back.
void drawInItsBox(CCNode* part) {
    constexpr float margin = 2;  // the box counts whole units, and the outline of the letters goes beyond their size
    auto const box = part->boundingBox();
    CCEGLView::get()->setScissorInPoints(box.getMinX() - margin, box.getMinY() - margin, box.size.width + 2 * margin,
                                         box.size.height + 2 * margin);
    part->visit();
}

// As bits, for GlWatch: the badge 1, the button 2 or while recording 4, the message 8.
unsigned partsOf(Overlay::View const& view) {
    unsigned const badge = view.badge.kind != BadgeKind::none ? 1 : 0;
    unsigned const button = !view.buttonShown ? 0 : view.face == ButtonFace::record ? 2 : 4;
    unsigned const message = view.text ? 8 : 0;
    return badge | button | message;
}

} // namespace

// Old nodes would keep old pictures and sizes.
void Overlay::texturesLoaded() {
    m_root = nullptr;
    m_watch = {};
    m_ready = true;
}

void Overlay::texturesUnloaded() {
    m_root = nullptr;
    m_ready = false;
}

void Overlay::draw(View const& view) {
    auto const parts = partsOf(view);
    if (!m_ready || parts == 0) return;
    m_watch.before(parts);
    if (!m_root) build();
    place(view);

    bool const scissorOn = glIsEnabled(GL_SCISSOR_TEST);
    std::array<GLint, 4> scissor{};
    glGetIntegerv(GL_SCISSOR_BOX, scissor.data());
    glEnable(GL_SCISSOR_TEST);
    for (auto const part : m_root->getChildrenExt()) {
        if (part->isVisible()) drawInItsBox(part);
    }
    glScissor(scissor[0], scissor[1], scissor[2], scissor[3]);
    if (!scissorOn) glDisable(GL_SCISSOR_TEST);
    m_watch.after();
}

void Overlay::build() {
    m_root = CCNode::create();
    addPart(m_root, makeBadge(), kBadge);
    addPart(m_root, makeFace(ButtonFace::record, kButtonSize), kRecordFace);
    addPart(m_root, makeFace(ButtonFace::stop, kButtonSize), kStopFace);
    addPart(m_root, makeMessage(), kMessage);
}

void Overlay::place(View const& view) {
    auto const safe = geode::utils::getSafeAreaRect();
    if (auto const part = m_root->getChildByTag(kBadge)) placeBadge(part, view.badge, safe);
    if (auto const part = m_root->getChildByTag(kRecordFace)) {
        placeFace(part, view.buttonShown && view.face == ButtonFace::record, view);
    }
    if (auto const part = m_root->getChildByTag(kStopFace)) {
        placeFace(part, view.buttonShown && view.face == ButtonFace::stop, view);
    }
    if (auto const part = m_root->getChildByTag(kMessage)) placeMessage(part, view.text, safe, CCDirector::get()->getWinSize().height);
}

} // namespace gdr::game
