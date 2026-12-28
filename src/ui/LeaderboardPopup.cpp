#include "LeaderboardPopup.hpp"
#include "net/ArgonAuth.hpp"
#include "ui/PlayerProfilePopup.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/FLAlertLayer.hpp>
#include <Geode/binding/GJAccountManager.hpp>

#include <algorithm>
#include <array>
#include <cctype>

using namespace geode::prelude;

namespace gdpp::ui {

    LeaderboardPopup* LeaderboardPopup::createGlobal() {
        auto* ret = new LeaderboardPopup();
        if (ret && ret->init(Tab::Global, 0, {})) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    LeaderboardPopup* LeaderboardPopup::createForLevel(int32_t levelId, std::string levelName) {
        auto* ret = new LeaderboardPopup();
        if (ret && ret->init(Tab::Level, levelId, std::move(levelName))) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    bool LeaderboardPopup::init(Tab initialTab, int32_t levelId, std::string levelName) {
        if (!Popup::init(410.f, 268.f)) {
            return false;
        }

        m_tab = initialTab;
        m_levelId = levelId;
        m_levelName = std::move(levelName);
        if (auto* am = GJAccountManager::sharedState()) {
            m_selfAccountId = am->m_accountID;
            std::string lower = am->m_username;
            for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (lower == "ulyxx3") {
                m_isModerator = true;
            }
        }

        this->setTitle("GD-PP Rankings");

        auto size = m_mainLayer->getContentSize();

        // Top tab bar
        auto* tabMenu = CCMenu::create();
        tabMenu->setPosition({size.width * 0.5f, size.height - 44.f});

        auto* globalSpr = ButtonSprite::create("Global PP", 88, true, "bigFont.fnt", "GJ_button_01.png", 22.f, 0.42f);
        m_globalTabBtn = CCMenuItemSpriteExtra::create(globalSpr, this, menu_selector(LeaderboardPopup::onGlobalTab));
        m_globalTabBtn->setPosition({m_levelId > 0 ? -62.f : -24.f, 0.f});
        tabMenu->addChild(m_globalTabBtn);

        if (m_levelId > 0) {
            auto* levelSpr = ButtonSprite::create("Level PP", 88, true, "bigFont.fnt", "GJ_button_04.png", 22.f, 0.42f);
            m_levelTabBtn = CCMenuItemSpriteExtra::create(levelSpr, this, menu_selector(LeaderboardPopup::onLevelTab));
            m_levelTabBtn->setPosition({36.f, 0.f});
            tabMenu->addChild(m_levelTabBtn);
        }

        auto* refreshSpr = ButtonSprite::create("Refresh", 64, true, "bigFont.fnt", "GJ_button_05.png", 22.f, 0.38f);
        auto* refreshBtn = CCMenuItemSpriteExtra::create(refreshSpr, this, menu_selector(LeaderboardPopup::onRefreshPressed));
        refreshBtn->setPosition({m_levelId > 0 ? 128.f : 72.f, 0.f});
        tabMenu->addChild(refreshBtn);

        m_mainLayer->addChild(tabMenu);

        // Column header strip
        const float scrollX = 16.f;
        const float scrollY = 38.f;
        const CCSize scrollSize{size.width - 42.f, size.height - 114.f};

        auto* hdrBg = CCDrawNode::create();
        hdrBg->m_bUseArea = false;
        std::array<CCPoint, 4> hdr = {
            CCPoint{scrollX, size.height - 74.f},
            CCPoint{scrollX, size.height - 59.f},
            CCPoint{scrollX + scrollSize.width, size.height - 59.f},
            CCPoint{scrollX + scrollSize.width, size.height - 74.f}
        };
        hdrBg->drawPolygon(hdr.data(), hdr.size(), {0.07f, 0.09f, 0.14f, 0.85f}, 0.5f, {0.35f, 0.42f, 0.58f, 0.5f});
        m_mainLayer->addChild(hdrBg);

        m_headerRow = CCNode::create();
        m_headerRow->setPosition({scrollX, size.height - 66.5f});
        m_mainLayer->addChild(m_headerRow, 2);

        // Subtle framed backdrop behind ScrollLayer so list boundaries are clear
        auto* listBg = CCDrawNode::create();
        listBg->m_bUseArea = false;
        std::array<CCPoint, 4> lrect = {
            CCPoint{scrollX, scrollY},
            CCPoint{scrollX, scrollY + scrollSize.height},
            CCPoint{scrollX + scrollSize.width, scrollY + scrollSize.height},
            CCPoint{scrollX + scrollSize.width, scrollY}
        };
        listBg->drawPolygon(lrect.data(), lrect.size(), {0.04f, 0.05f, 0.09f, 0.50f}, 0.5f, {0.32f, 0.38f, 0.52f, 0.45f});
        m_mainLayer->addChild(listBg, 0);

        // Scrollable rows (anchor at bottom-left so setPosition aligns inside the list box)
        m_scroll = ScrollLayer::create(scrollSize);
        m_scroll->ignoreAnchorPointForPosition(false);
        m_scroll->setAnchorPoint({0.f, 0.f});
        m_scroll->setPosition({scrollX, scrollY});
        m_scroll->m_contentLayer->ignoreAnchorPointForPosition(false);
        m_scroll->m_contentLayer->setAnchorPoint({0.f, 0.f});
        m_scroll->m_contentLayer->setPosition({0.f, 0.f});
        m_mainLayer->addChild(m_scroll, 1);

        m_scrollbar = Scrollbar::create(m_scroll);
        m_scrollbar->setAnchorPoint({0.5f, 0.f});
        m_scrollbar->setPosition({scrollX + scrollSize.width + 8.f, scrollY});
        m_mainLayer->addChild(m_scrollbar, 2);

        m_statusLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_statusLabel->setScale(0.55f);
        m_statusLabel->setColor({210, 215, 225});
        m_statusLabel->setPosition({scrollX + scrollSize.width * 0.5f, scrollY + scrollSize.height * 0.5f});
        m_mainLayer->addChild(m_statusLabel, 3);

        // Pinned bottom bar for logged-in player's own rank/PP
        auto* selfBg = CCDrawNode::create();
        selfBg->m_bUseArea = false;
        std::array<CCPoint, 4> srect = {
            CCPoint{16.f, 10.f},
            CCPoint{16.f, 32.f},
            CCPoint{size.width - 16.f, 32.f},
            CCPoint{size.width - 16.f, 10.f}
        };
        selfBg->drawPolygon(srect.data(), srect.size(), {0.09f, 0.12f, 0.19f, 0.90f}, 0.6f, {0.42f, 0.58f, 0.85f, 0.7f});
        m_mainLayer->addChild(selfBg);

        m_selfBarLabel = CCLabelBMFont::create(
            m_selfAccountId > 0 ? "Your Profile: Loading..." : "Log into GD to view your global rank",
            "goldFont.fnt"
        );
        m_selfBarLabel->setScale(0.36f);
        auto* selfBtn = CCMenuItemSpriteExtra::create(
            m_selfBarLabel, this, menu_selector(LeaderboardPopup::onOpenSelf)
        );
        auto* selfMenu = CCMenu::create();
        selfMenu->setPosition({size.width * 0.5f, 21.f});
        selfMenu->addChild(selfBtn);
        m_mainLayer->addChild(selfMenu);

        this->switchTab(m_tab);

        if (m_selfAccountId > 0 && gdpp::net::SupabaseClient::isConfigured()) {
            WeakRef<LeaderboardPopup> selfRef = this;
            gdpp::net::SupabaseClient::checkModeratorStatus(
                m_selfAccountId,
                [selfRef](Result<bool> res) {
                    auto self = selfRef.lock();
                    if (!self || !self->getParent() || !res) return;
                    bool isMod = res.unwrap();
                    if (isMod && !self->m_isModerator) {
                        self->m_isModerator = true;
                        self->rebuildColumnHeaders();
                        if (self->m_tab == Tab::Global && self->m_lastGlobal.has_value()) {
                            self->populateGlobal(*self->m_lastGlobal);
                        } else if (self->m_tab == Tab::Level && !self->m_lastLevel.empty()) {
                            self->populateLevel(self->m_lastLevel);
                        }
                    }
                }
            );
        }
        return true;
    }

    void LeaderboardPopup::onExit() {
        Popup::onExit();
    }

    void LeaderboardPopup::rebuildColumnHeaders() {
        if (!m_headerRow || !m_scroll) return;
        m_headerRow->removeAllChildren();
        const float scrollW = m_scroll->getContentSize().width;

        auto addCol = [&](char const* text, float x, float anchorX) {
            auto* lbl = CCLabelBMFont::create(text, "chatFont.fnt");
            lbl->setScale(0.48f);
            lbl->setColor({185, 200, 225});
            lbl->setAnchorPoint({anchorX, 0.5f});
            lbl->setPosition({x, 0.f});
            m_headerRow->addChild(lbl);
        };

        const float modPad = m_isModerator ? 22.f : 0.f;
        if (m_tab == Tab::Global) {
            addCol("Rank", 8.f, 0.f);
            addCol("Player", 48.f, 0.f);
            addCol("Total PP", scrollW - 68.f - modPad, 1.f);
            addCol("Plays", scrollW - 8.f - modPad, 1.f);
        } else {
            addCol("Rank", 8.f, 0.f);
            addCol("Player", 44.f, 0.f);
            addCol("PP", scrollW - 130.f - modPad, 1.f);
            addCol("Chokes", scrollW - 64.f - modPad, 1.f);
            addCol("Miss / %", scrollW - 8.f - modPad, 1.f);
        }
    }

    void LeaderboardPopup::updateTabButtons() {
        if (m_globalTabBtn) {
            m_globalTabBtn->setOpacity(m_tab == Tab::Global ? 255 : 155);
        }
        if (m_levelTabBtn) {
            m_levelTabBtn->setOpacity(m_tab == Tab::Level ? 255 : 155);
        }
        this->rebuildColumnHeaders();
    }

    void LeaderboardPopup::switchTab(Tab tab) {
        if (tab == Tab::Level && m_levelId <= 0) {
            tab = Tab::Global;
        }
        m_tab = tab;
        this->updateTabButtons();

        if (m_scroll) {
            m_scroll->m_contentLayer->removeAllChildren();
        }

        if (!gdpp::net::SupabaseClient::isConfigured()) {
            if (m_statusLabel) {
                m_statusLabel->setString("Offline mode — set Supabase URL & Anon Key in GD-PP settings.");
            }
            return;
        }

        if (m_statusLabel) {
            m_statusLabel->setString("Loading leaderboard...");
        }

        WeakRef<LeaderboardPopup> selfRef = this;
        if (m_tab == Tab::Global) {
            this->setTitle("GD-PP Global Leaderboard");
            gdpp::net::SupabaseClient::fetchGlobalLeaderboard(
                50,
                m_selfAccountId,
                [selfRef](Result<gdpp::net::GlobalLeaderboardResult> res) {
                    auto self = selfRef.lock();
                    if (!self || self->m_tab != Tab::Global) return;
                    if (!res) {
                        if (self->m_statusLabel) self->m_statusLabel->setString(res.unwrapErr().c_str());
                        return;
                    }
                    self->populateGlobal(res.unwrap());
                }
            );
        } else {
            this->setTitle(m_levelName.empty()
                ? fmt::format("Level {} PP Board", m_levelId)
                : fmt::format("{} — PP Board", m_levelName));
            gdpp::net::SupabaseClient::fetchLevelLeaderboard(
                m_levelId,
                50,
                [selfRef](Result<std::vector<gdpp::core::PlayerPPScore>> res) {
                    auto self = selfRef.lock();
                    if (!self || self->m_tab != Tab::Level) return;
                    if (!res) {
                        if (self->m_statusLabel) self->m_statusLabel->setString(res.unwrapErr().c_str());
                        return;
                    }
                    self->populateLevel(res.unwrap());
                }
            );
        }
    }

    void LeaderboardPopup::populateGlobal(gdpp::net::GlobalLeaderboardResult const& data) {
        m_lastGlobal = data;
        if (m_selfBarLabel && m_selfAccountId > 0) {
            if (data.selfEntry.has_value()) {
                auto const& me = *data.selfEntry;
                std::string playsTxt = (me.playCount == 1)
                    ? "1 play"
                    : fmt::format("{} plays", me.playCount);
                m_selfBarLabel->setString(fmt::format(
                    "You: Rank {} {}  -  {:.1f} PP  ({})  [Tap Profile]",
                    me.globalRank, me.username, me.totalPP, playsTxt
                ).c_str());
            } else {
                m_selfBarLabel->setString("You: Unranked - submit a ranked PP run!  [Tap Profile]");
            }
        }

        if (!m_scroll) return;
        auto* content = m_scroll->m_contentLayer;
        content->removeAllChildren();

        if (data.entries.empty()) {
            if (m_statusLabel) m_statusLabel->setString("No ranked players yet — be the first!");
            return;
        }
        if (m_statusLabel) m_statusLabel->setString("");

        const float rowH = 24.f;
        const float scrollW = m_scroll->getContentSize().width;
        const float scrollH = m_scroll->getContentSize().height;
        const float totalH = std::max(scrollH, static_cast<float>(data.entries.size()) * rowH + 4.f);
        content->ignoreAnchorPointForPosition(false);
        content->setAnchorPoint({0.f, 0.f});
        content->setContentSize({scrollW, totalH});

        auto* menu = CCMenu::create();
        menu->ignoreAnchorPointForPosition(false);
        menu->setAnchorPoint({0.f, 0.f});
        menu->setPosition({0.f, 0.f});
        menu->setContentSize({scrollW, totalH});
        content->addChild(menu, 2);

        for (size_t i = 0; i < data.entries.size(); ++i) {
            auto const& p = data.entries[i];
            float y = totalH - (static_cast<float>(i) + 0.5f) * rowH - 2.f;

            auto* rowBg = CCDrawNode::create();
            rowBg->m_bUseArea = false;
            std::array<CCPoint, 4> rect = {
                CCPoint{2.f, y - rowH * 0.44f},
                CCPoint{2.f, y + rowH * 0.44f},
                CCPoint{scrollW - 2.f, y + rowH * 0.44f},
                CCPoint{scrollW - 2.f, y - rowH * 0.44f}
            };
            bool isSelf = (m_selfAccountId > 0 && p.accountId == m_selfAccountId);
            ccColor4F bgCol = isSelf
                ? ccColor4F{0.14f, 0.22f, 0.36f, 0.85f}
                : ((i % 2 == 0) ? ccColor4F{0.08f, 0.10f, 0.15f, 0.65f} : ccColor4F{0.05f, 0.07f, 0.11f, 0.65f});
            rowBg->drawPolygon(rect.data(), rect.size(), bgCol, 0.f, {0, 0, 0, 0});
            content->addChild(rowBg, 1);

            auto* rankLbl = CCLabelBMFont::create(fmt::format("{}.", p.globalRank).c_str(), "bigFont.fnt");
            rankLbl->setScale(0.32f);
            rankLbl->setAnchorPoint({0.f, 0.5f});
            rankLbl->setPosition({8.f, y});
            if (p.globalRank == 1) rankLbl->setColor({255, 220, 75});
            else if (p.globalRank == 2) rankLbl->setColor({210, 220, 235});
            else if (p.globalRank == 3) rankLbl->setColor({225, 160, 100});
            content->addChild(rankLbl, 2);

            auto* nameLbl = CCLabelBMFont::create(p.username.c_str(), "chatFont.fnt");
            nameLbl->setScale(0.56f);
            auto* nameBtn = CCMenuItemSpriteExtra::create(nameLbl, this, menu_selector(LeaderboardPopup::onOpenPlayer));
            nameBtn->setTag(p.accountId);
            nameBtn->setAnchorPoint({0.f, 0.5f});
            nameBtn->setPosition({48.f, y});
            menu->addChild(nameBtn);

            const float modPad = m_isModerator ? 22.f : 0.f;
            auto* ppLbl = CCLabelBMFont::create(fmt::format("{:.1f} PP", p.totalPP).c_str(), "goldFont.fnt");
            ppLbl->setScale(0.34f);
            ppLbl->setAnchorPoint({1.f, 0.5f});
            ppLbl->setPosition({scrollW - 68.f - modPad, y});
            content->addChild(ppLbl, 2);

            std::string playsTxt = (p.playCount == 1)
                ? "1 play"
                : fmt::format("{} plays", p.playCount);
            auto* playsLbl = CCLabelBMFont::create(playsTxt.c_str(), "chatFont.fnt");
            playsLbl->setScale(0.44f);
            playsLbl->setAnchorPoint({1.f, 0.5f});
            playsLbl->setPosition({scrollW - 8.f - modPad, y});
            playsLbl->setColor({185, 198, 218});
            content->addChild(playsLbl, 2);

            if (m_isModerator) {
                auto* delSpr = ButtonSprite::create("X", 18, true, "bigFont.fnt", "GJ_button_06.png", 16.f, 0.30f);
                delSpr->setScale(0.70f);
                auto* delBtn = CCMenuItemSpriteExtra::create(
                    delSpr, this, menu_selector(LeaderboardPopup::onDeleteRow)
                );
                delBtn->setTag(p.accountId);
                delBtn->setPosition({scrollW - 13.f, y});
                menu->addChild(delBtn);
            }
        }

        m_scroll->moveToTop();
    }

    void LeaderboardPopup::populateLevel(std::vector<gdpp::core::PlayerPPScore> const& rows) {
        m_lastLevel = rows;
        if (!m_scroll) return;
        auto* content = m_scroll->m_contentLayer;
        content->removeAllChildren();

        if (rows.empty()) {
            if (m_statusLabel) m_statusLabel->setString("No PP runs submitted for this level yet.");
            return;
        }
        if (m_statusLabel) m_statusLabel->setString("");

        const float rowH = 24.f;
        const float scrollW = m_scroll->getContentSize().width;
        const float scrollH = m_scroll->getContentSize().height;
        const float totalH = std::max(scrollH, static_cast<float>(rows.size()) * rowH + 4.f);
        content->ignoreAnchorPointForPosition(false);
        content->setAnchorPoint({0.f, 0.f});
        content->setContentSize({scrollW, totalH});

        auto* menu = CCMenu::create();
        menu->ignoreAnchorPointForPosition(false);
        menu->setAnchorPoint({0.f, 0.f});
        menu->setPosition({0.f, 0.f});
        menu->setContentSize({scrollW, totalH});
        content->addChild(menu, 2);

        for (size_t i = 0; i < rows.size(); ++i) {
            auto const& s = rows[i];
            float y = totalH - (static_cast<float>(i) + 0.5f) * rowH - 2.f;

            auto* rowBg = CCDrawNode::create();
            rowBg->m_bUseArea = false;
            std::array<CCPoint, 4> rect = {
                CCPoint{2.f, y - rowH * 0.44f},
                CCPoint{2.f, y + rowH * 0.44f},
                CCPoint{scrollW - 2.f, y + rowH * 0.44f},
                CCPoint{scrollW - 2.f, y - rowH * 0.44f}
            };
            ccColor4F bgCol = (i % 2 == 0)
                ? ccColor4F{0.08f, 0.10f, 0.15f, 0.65f}
                : ccColor4F{0.05f, 0.07f, 0.11f, 0.65f};
            rowBg->drawPolygon(rect.data(), rect.size(), bgCol, 0.f, {0, 0, 0, 0});
            content->addChild(rowBg, 1);

            auto* rankLbl = CCLabelBMFont::create(fmt::format("{}.", i + 1).c_str(), "bigFont.fnt");
            rankLbl->setScale(0.32f);
            rankLbl->setAnchorPoint({0.f, 0.5f});
            rankLbl->setPosition({8.f, y});
            content->addChild(rankLbl, 2);

            auto* nameLbl = CCLabelBMFont::create(s.playerName.c_str(), "chatFont.fnt");
            nameLbl->setScale(0.54f);
            auto* nameBtn = CCMenuItemSpriteExtra::create(nameLbl, this, menu_selector(LeaderboardPopup::onOpenPlayer));
            nameBtn->setTag(s.playerAccountId);
            nameBtn->setAnchorPoint({0.f, 0.5f});
            nameBtn->setPosition({44.f, y});
            menu->addChild(nameBtn);

            const float modPad = m_isModerator ? 22.f : 0.f;
            auto* ppLbl = CCLabelBMFont::create(fmt::format("{:.1f} PP", s.earnedPP).c_str(), "goldFont.fnt");
            ppLbl->setScale(0.33f);
            ppLbl->setAnchorPoint({1.f, 0.5f});
            ppLbl->setPosition({scrollW - 130.f - modPad, y});
            content->addChild(ppLbl, 2);

            auto* chokeLbl = CCLabelBMFont::create(
                fmt::format("{}/{} chokes", s.cleanChokes, s.totalChokes).c_str(), "chatFont.fnt"
            );
            chokeLbl->setScale(0.42f);
            chokeLbl->setAnchorPoint({1.f, 0.5f});
            chokeLbl->setPosition({scrollW - 64.f - modPad, y});
            chokeLbl->setColor({145, 240, 175});
            content->addChild(chokeLbl, 2);

            auto* missLbl = CCLabelBMFont::create(
                fmt::format("{:.1f}m {:.0f}%", s.noclipMisses, s.progressPct).c_str(), "chatFont.fnt"
            );
            missLbl->setScale(0.42f);
            missLbl->setAnchorPoint({1.f, 0.5f});
            missLbl->setPosition({scrollW - 8.f - modPad, y});
            missLbl->setColor({210, 218, 230});
            content->addChild(missLbl, 2);

            if (m_isModerator) {
                auto* delSpr = ButtonSprite::create("X", 18, true, "bigFont.fnt", "GJ_button_06.png", 16.f, 0.30f);
                delSpr->setScale(0.70f);
                auto* delBtn = CCMenuItemSpriteExtra::create(
                    delSpr, this, menu_selector(LeaderboardPopup::onDeleteRow)
                );
                delBtn->setTag(s.playerAccountId);
                delBtn->setPosition({scrollW - 13.f, y});
                menu->addChild(delBtn);
            }
        }

        m_scroll->moveToTop();
    }

    void LeaderboardPopup::onGlobalTab(CCObject* /*sender*/) {
        this->switchTab(Tab::Global);
    }

    void LeaderboardPopup::onLevelTab(CCObject* /*sender*/) {
        this->switchTab(Tab::Level);
    }

    void LeaderboardPopup::onRefreshPressed(CCObject* /*sender*/) {
        this->switchTab(m_tab);
    }

    void LeaderboardPopup::onOpenPlayer(CCObject* sender) {
        auto* node = typeinfo_cast<CCNode*>(sender);
        if (!node) return;
        int32_t accId = static_cast<int32_t>(node->getTag());
        if (accId > 0) {
            PlayerProfilePopup::create(accId)->show();
        }
    }

    void LeaderboardPopup::onOpenSelf(CCObject* /*sender*/) {
        if (m_selfAccountId > 0) {
            std::string name;
            if (auto* am = GJAccountManager::sharedState()) {
                name = am->m_username;
            }
            PlayerProfilePopup::create(m_selfAccountId, std::move(name))->show();
        }
    }

    void LeaderboardPopup::onDeleteRow(CCObject* sender) {
        if (!m_isModerator) return;
        auto* node = typeinfo_cast<CCNode*>(sender);
        if (!node) return;
        const int32_t targetId = static_cast<int32_t>(node->getTag());
        if (targetId <= 0) return;

        const bool deleteAll = (m_tab == Tab::Global);
        const int32_t levelId = deleteAll ? 0 : m_levelId;
        std::string msg = deleteAll
            ? fmt::format("Delete <cr>ALL scores & profile</c> for account {}?", targetId)
            : fmt::format("Delete level {} score for account {}?", levelId, targetId);

        WeakRef<LeaderboardPopup> selfRef = this;
        geode::createQuickPopup(
            "Moderator Delete",
            msg,
            "Cancel",
            "Delete",
            [selfRef, targetId, levelId, deleteAll](auto, bool confirmed) {
                if (!confirmed) return;
                if (auto self = selfRef.lock(); self && self->getParent() && self->m_statusLabel) {
                    self->m_statusLabel->setString("Authenticating via Argon...");
                }
                gdpp::net::ArgonAuth::requestToken([selfRef, targetId, levelId, deleteAll](Result<std::string> tokRes) {
                    if (!tokRes) {
                        FLAlertLayer::create("Argon Auth Required", tokRes.unwrapErr(), "OK")->show();
                        return;
                    }
                    gdpp::net::SupabaseClient::deleteScore(
                        tokRes.unwrap(),
                        targetId,
                        levelId,
                        deleteAll,
                        [selfRef](Result<void> delRes) {
                            if (!delRes) {
                                FLAlertLayer::create("Delete Failed", delRes.unwrapErr(), "OK")->show();
                                return;
                            }
                            if (auto self = selfRef.lock(); self && self->getParent()) {
                                self->switchTab(self->m_tab);
                            }
                        }
                    );
                });
            }
        );
    }

} // namespace gdpp::ui
