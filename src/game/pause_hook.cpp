// The record button in the pause menu, the only way to stop in the middle of a level.
#include "core/log.hpp"
#include "game/controller.hpp"
#include "game/faces.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/utils/general.hpp>

#include <vector>

using namespace geode::prelude;
using namespace gdr::game;

namespace {

Area areaOf(CCRect const& rect) { return {rect.origin.x, rect.origin.y, rect.size.width, rect.size.height}; }

void findButtons(CCNode* node, std::vector<Area>& found) {
    if (!node->isVisible()) return;
    if (typeinfo_cast<CCMenuItem*>(node)) {
        CCRect const own{0, 0, node->getContentSize().width, node->getContentSize().height};
        found.push_back(areaOf(CCRectApplyAffineTransform(own, node->nodeToWorldTransform())));
        return;
    }
    for (auto const child : node->getChildrenExt()) findButtons(child, found);
}

} // namespace

class $modify(GdrPauseLayer, PauseLayer) {
    struct Fields {
        Ref<CCMenuItemSpriteExtra> button;
        ButtonFace shown = ButtonFace::record;
    };

    static void onModify(auto& self) {
        if (!self.setHookPriorityPost("PauseLayer::customSetup", Priority::VeryLate)) {
            log::warn("pause menu: no priority, so buttons of other mods can lie on ours");
        }
    }

    void customSetup() override {
        PauseLayer::customSetup();
        auto const face = Controller::get().face();
        auto const picture = makeFace(face, kSideButton);
        if (!picture) {
            gdr::writeLog(gdr::LogLevel::error, "pause menu: the pictures of the record button are missing");
            return;
        }
        auto const button = CCMenuItemSpriteExtra::create(picture, this, menu_selector(GdrPauseLayer::onRecord));
        button->setID("record-button"_spr);
        m_fields->button = button;
        m_fields->shown = face;
        addRecordButton(button);
        // The floating button and a recording that ends by itself change the face too.
        schedule(schedule_selector(GdrPauseLayer::refreshRecord), 0.1f);
    }

    void addRecordButton(CCMenuItemSpriteExtra* button) {
        // From the Node IDs mod, which most players with other mods have. It keeps the buttons of all mods apart.
        if (auto const menu = getChildByIDRecursive("right-button-menu")) {
            menu->addChild(button);
            menu->updateLayout();
            return;
        }
        auto const parent = m_mainLayer ? m_mainLayer : static_cast<CCLayer*>(this);  // the main layer is what hiding the menu hides
        std::vector<Area> taken;
        findButtons(this, taken);
        auto const window = CCDirector::get()->getWinSize();
        auto const place = freePausePlace({0, 0, window.width, window.height}, areaOf(geode::utils::getSafeAreaRect()), taken);
        auto const menu = CCMenu::create();
        menu->setID("record-menu"_spr);
        menu->setContentSize({0, 0});
        menu->setPosition(parent->convertToNodeSpace({place.x, place.y}));
        menu->addChild(button);
        parent->addChild(menu, 10);
    }

    // The new face comes with refreshRecord(): the button is still in the middle of its own code here.
    void onRecord(CCObject*) { Controller::get().recordPressed(); }

    void refreshRecord(float) {
        auto const face = Controller::get().face();
        if (face == m_fields->shown) return;
        auto const picture = makeFace(face, kSideButton);
        if (!picture) return;
        m_fields->shown = face;
        m_fields->button->setSprite(picture);
    }
};
