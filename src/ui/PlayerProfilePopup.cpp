#include "PlayerProfilePopup.hpp"
#include "net/ArgonAuth.hpp"
#include "ui/DifficultyGraphNode.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/FLAlertLayer.hpp>
#include <Geode/binding/GJAccountManager.hpp>

#include <algorithm>
#include <array>
#include <cctype>

using namespace geode::prelude;

namespace gdpp::ui {

    PlayerProfilePopup* PlayerProfilePopup::create(int32_t accountId, std::string fallbackName) {
        auto* ret = new PlayerProfilePopup();
        if (ret && ret->init(accountId, std::move(fallbackName))) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    bool PlayerProfilePopup::init(int32_t accountId, std::string fallbackName) {
        if (!Popup::init(388.f, 256.f)) {
            return false;
        }

        m_accountId = accountId;
        m_fallbackName = std::move(fallbackName);
        if (auto* am = GJAccountManager::sharedState()) {
            m_selfAccountId = am->m_accountID;
            std::string lower = am->m_username;
            for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (lower == "ulyxx3") {
                m_isModerator = true;
            }
        }

        std::string title = m_fallbackName.empty()
            ? fmt::format("GD-PP Profile {}", m_accountId)
            : fmt::format("{} — GD-PP Profile", m_fallbackName);
        this->setTitle(title);

        auto size = m_mainLayer->getContentSize();

        m_summaryLabel = CCLabelBMFont::create("Loading profile...", "goldFont.fnt");
        m_summaryLabel->setScale(0.40f);
        m_summaryLabel->setPosition({size.width * 0.5f, size.height - 42.f});
        m_mainLayer->addChild(m_summaryLabel);

        const float scrollX = 16.f;
        const float scrollY = 18.f;
        const CCSize scrollSize{size.width - 42.f, size.height - 92.f};

        auto* headerBg = CCDrawNode::create();
        headerBg->m_bUseArea = false;
        std::array<CCPoint, 4> hdr = {
            CCPoint{scrollX, size.height - 68.f},
            CCPoint{scrollX, size.height - 54.f},
            CCPoint{scrollX + scrollSize.width, size.height - 54.f},
            CCPoint{scrollX + scrollSize.width, size.height - 68.f}
        };
        headerBg->drawPolygon(hdr.data(), hdr.size(), {0.07f, 0.09f, 0.14f, 0.85f}, 0.5f, {0.35f, 0.42f, 0.58f, 0.5f});
        m_mainLayer->addChild(headerBg);

        auto addCol = [&](char const* text, float x, float anchorX) {
            auto* lbl = CCLabelBMFont::create(text, "chatFont.fnt");
            lbl->setScale(0.46f);
            lbl->setColor({185, 200, 225});
            lbl->setAnchorPoint({anchorX, 0.5f});
            lbl->setPosition({scrollX + x, size.height - 61.f});
            m_mainLayer->addChild(lbl, 2);
        };
        addCol("Rank", 8.f, 0.f);
        addCol("Level", 34.f, 0.f);
        addCol("Raw PP", scrollSize.width - 102.f, 1.f);
        addCol("Weighted", scrollSize.width - 56.f, 1.f);
        addCol("Chk / Miss", scrollSize.width - 6.f, 1.f);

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

        this->loadProfile();
        if (m_selfAccountId > 0 && gdpp::net::SupabaseClient::isConfigured()) {
            WeakRef<PlayerProfilePopup> selfRef = this;
            gdpp::net::SupabaseClient::checkModeratorStatus(
                m_selfAccountId,
                [selfRef](Result<bool> res) {
                    auto self = selfRef.lock();
                    if (!self || !self->getParent() || !res) return;
                    if (res.unwrap() && !self->m_isModerator) {
                        self->m_isModerator = true;
                        if (self->m_lastData.has_value()) {
                            self->populate(*self->m_lastData);
                        }
                    }
                }
            );
        }
        return true;
    }

    void PlayerProfilePopup::onExit() {
        Popup::onExit();
    }

    void PlayerProfilePopup::loadProfile() {
        if (!gdpp::net::SupabaseClient::isConfigured()) {
            if (m_summaryLabel) m_summaryLabel->setString("Offline Mode");
            if (m_statusLabel) m_statusLabel->setString("Set Supabase URL & Anon Key in mod settings.");
            return;
        }
        if (m_accountId <= 0) {
            if (m_summaryLabel) m_summaryLabel->setString("Not Logged In");
            if (m_statusLabel) m_statusLabel->setString("Log into a Geometry Dash account to view your profile.");
            return;
        }

        if (m_statusLabel) m_statusLabel->setString("Fetching top plays...");

        WeakRef<PlayerProfilePopup> selfRef = this;
        gdpp::net::SupabaseClient::fetchPlayerProfile(
            m_accountId,
            [selfRef](Result<gdpp::net::PlayerProfileResult> res) {
                auto self = selfRef.lock();
                if (!self) return;

                if (!res) {
                    if (self->m_summaryLabel) self->m_summaryLabel->setString("Failed to load profile");
                    if (self->m_statusLabel) self->m_statusLabel->setString(res.unwrapErr().c_str());
                    return;
                }
                self->populate(res.unwrap());
            }
        );
    }

    void PlayerProfilePopup::populate(gdpp::net::PlayerProfileResult const& data) {
        m_lastData = data;
        auto const& p = data.profile;
        this->setTitle(fmt::format("{} — GD-PP Profile", p.username.empty() ? fmt::format("#{}", m_accountId) : p.username));

        if (m_summaryLabel) {
            std::string rankStr = p.globalRank > 0 ? fmt::format("Rank {}", p.globalRank) : "Unranked";
            std::string playsTxt = (p.playCount == 1)
                ? "1 play"
                : fmt::format("{} plays", p.playCount);
            m_summaryLabel->setString(fmt::format(
                "{}  |  {:.1f} PP  |  {}  |  Best: {:.1f} PP",
                rankStr, p.totalPP, playsTxt, p.bestPlayPP
            ).c_str());
        }

        if (!m_scroll) return;
        auto* content = m_scroll->m_contentLayer;
        content->removeAllChildren();

        if (data.topPlays.empty()) {
            if (m_statusLabel) m_statusLabel->setString("No ranked PP scores submitted yet.");
            return;
        }
        if (m_statusLabel) m_statusLabel->setString("");

        const float rowH = 26.f;
        const float scrollW = m_scroll->getContentSize().width;
        const float scrollH = m_scroll->getContentSize().height;
        const float totalH = std::max(scrollH, static_cast<float>(data.topPlays.size()) * rowH + 4.f);
        content->ignoreAnchorPointForPosition(false);
        content->setAnchorPoint({0.f, 0.f});
        content->setContentSize({scrollW, totalH});

        auto* menu = CCMenu::create();
        menu->ignoreAnchorPointForPosition(false);
        menu->setAnchorPoint({0.f, 0.f});
        menu->setPosition({0.f, 0.f});
        menu->setContentSize({scrollW, totalH});
        content->addChild(menu, 2);

        const float modPad = m_isModerator ? 22.f : 0.f;

        for (size_t i = 0; i < data.topPlays.size(); ++i) {
            auto const& s = data.topPlays[i];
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
            content->addChild(rowBg);

            auto* idxLbl = CCLabelBMFont::create(fmt::format("{}.", i + 1).c_str(), "chatFont.fnt");
            idxLbl->setScale(0.48f);
            idxLbl->setAnchorPoint({0.f, 0.5f});
            idxLbl->setPosition({8.f, y});
            idxLbl->setColor({180, 190, 210});
            content->addChild(idxLbl);

            std::string lvlName = s.levelName.empty() ? fmt::format("Level {}", s.levelId) : s.levelName;
            if (lvlName.size() > 20) lvlName = lvlName.substr(0, 19) + "...";
            auto* lvlLbl = CCLabelBMFont::create(lvlName.c_str(), "chatFont.fnt");
            lvlLbl->setScale(0.50f);
            lvlLbl->setAnchorPoint({0.f, 0.5f});
            lvlLbl->setPosition({34.f, y + 4.f});
            content->addChild(lvlLbl);

            auto* starLbl = CCLabelBMFont::create(fmt::format("{:.1f}*", s.starRating).c_str(), "chatFont.fnt");
            starLbl->setScale(0.42f);
            starLbl->setAnchorPoint({0.f, 0.5f});
            starLbl->setPosition({34.f, y - 5.f});
            starLbl->setColor(DifficultyGraphNode::starRatingColor(s.starRating));
            content->addChild(starLbl);

            auto* ppLbl = CCLabelBMFont::create(
                fmt::format("{:.1f} PP", s.earnedPP).c_str(), "goldFont.fnt"
            );
            ppLbl->setScale(0.32f);
            ppLbl->setAnchorPoint({1.f, 0.5f});
            ppLbl->setPosition({scrollW - 102.f - modPad, y});
            content->addChild(ppLbl);

            auto* wLbl = CCLabelBMFont::create(
                fmt::format("({:.1f}w)", s.weightedPP).c_str(), "chatFont.fnt"
            );
            wLbl->setScale(0.44f);
            wLbl->setAnchorPoint({1.f, 0.5f});
            wLbl->setPosition({scrollW - 56.f - modPad, y});
            wLbl->setColor({150, 225, 255});
            content->addChild(wLbl);

            auto* cmLbl = CCLabelBMFont::create(
                fmt::format("{}/{} {:.1f}m", s.cleanChokes, s.totalChokes, s.noclipMisses).c_str(),
                "chatFont.fnt"
            );
            cmLbl->setScale(0.40f);
            cmLbl->setAnchorPoint({1.f, 0.5f});
            cmLbl->setPosition({scrollW - 6.f - modPad, y});
            cmLbl->setColor({205, 210, 222});
            content->addChild(cmLbl);

            if (m_isModerator) {
                auto* delSpr = ButtonSprite::create("X", 18, true, "bigFont.fnt", "GJ_button_06.png", 16.f, 0.30f);
                delSpr->setScale(0.70f);
                auto* delBtn = CCMenuItemSpriteExtra::create(
                    delSpr, this, menu_selector(PlayerProfilePopup::onDeletePlay)
                );
                delBtn->setTag(s.levelId);
                delBtn->setPosition({scrollW - 13.f, y});
                menu->addChild(delBtn);
            }
        }

        m_scroll->moveToTop();
    }

    void PlayerProfilePopup::onDeletePlay(CCObject* sender) {
        if (!m_isModerator) return;
        auto* node = typeinfo_cast<CCNode*>(sender);
        if (!node) return;
        const int32_t levelId = static_cast<int32_t>(node->getTag());
        if (levelId <= 0) return;

        const int32_t targetId = m_accountId;
        WeakRef<PlayerProfilePopup> selfRef = this;
        geode::createQuickPopup(
            "Moderator Delete",
            fmt::format("Remove score for level {} from account {}?", levelId, targetId),
            "Cancel",
            "Delete",
            [selfRef, targetId, levelId](auto, bool confirmed) {
                if (!confirmed) return;
                gdpp::net::ArgonAuth::requestToken([selfRef, targetId, levelId](Result<std::string> tokRes) {
                    if (!tokRes) {
                        FLAlertLayer::create("Argon Auth Required", tokRes.unwrapErr(), "OK")->show();
                        return;
                    }
                    gdpp::net::SupabaseClient::deleteScore(
                        tokRes.unwrap(),
                        targetId,
                        levelId,
                        false,
                        [selfRef](Result<void> delRes) {
                            if (!delRes) {
                                FLAlertLayer::create("Delete Failed", delRes.unwrapErr(), "OK")->show();
                                return;
                            }
                            if (auto self = selfRef.lock(); self && self->getParent()) {
                                self->loadProfile();
                            }
                        }
                    );
                });
            }
        );
    }

} // namespace gdpp::ui
