#include "ui/LeaderboardPopup.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/modify/MenuLayer.hpp>

using namespace geode::prelude;

class $modify(GDPPMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) {
            return false;
        }

        if (auto* bottomMenu = this->getChildByID("bottom-menu")) {
            auto* spr = ButtonSprite::create("PP", 32, true, "goldFont.fnt", "GJ_button_05.png", 32.f, 0.55f);
            spr->setScale(0.82f);
            auto* btn = CCMenuItemSpriteExtra::create(
                spr,
                this,
                menu_selector(GDPPMenuLayer::onGDPPRanks)
            );
            btn->setID("gdpp-ranks-btn"_spr);
            bottomMenu->addChild(btn);
            bottomMenu->updateLayout();
        }

        return true;
    }

    void onGDPPRanks(CCObject* /*sender*/) {
        gdpp::ui::LeaderboardPopup::createGlobal()->show();
    }
};
