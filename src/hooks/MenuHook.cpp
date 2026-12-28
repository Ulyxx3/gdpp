#include "ui/LeaderboardPopup.hpp"

#include <Geode/modify/MenuLayer.hpp>
#include <Geode/ui/BasedButtonSprite.hpp>

using namespace geode::prelude;

class $modify(GDPPMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) {
            return false;
        }

        if (auto* bottomMenu = this->getChildByID("bottom-menu")) {
            auto* label = CCLabelBMFont::create("PP", "goldFont.fnt");
            label->setScale(0.76f);
            auto* spr = CircleButtonSprite::create(
                label,
                CircleBaseColor::Green,
                CircleBaseSize::MediumAlt
            );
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
