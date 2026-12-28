#include "ClickEditorPopup.hpp"
#include "MainThreadDispatch.hpp"

#include "core/LevelData.hpp"
#include "core/PathProvider.hpp"
#include "core/SessionManager.hpp"
#include "core/StrainEngine.hpp"
#include "core/WindowAnalyzer.hpp"
#include "net/SupabaseClient.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/FLAlertLayer.hpp>
#include <Geode/loader/Loader.hpp>

#include <algorithm>
#include <array>
#include <thread>

using namespace geode::prelude;

namespace gdpp::ui {

    namespace {
        constexpr size_t ROWS_PER_PAGE = 48; // Exact multiple of 6 visible rows -> zero half-cut rows

        struct ReanalyzeTaskResult {
            bool ok = false;
            std::string error;
            std::string levelName;
            gdpp::core::LevelDifficultyProfile profile;
        };

        std::string decompressLevelString(std::string const& rawLevelString) {
            if (rawLevelString.rfind("kS", 0) == 0 ||
                rawLevelString.rfind("kA", 0) == 0 ||
                rawLevelString.find(';') != std::string::npos) {
                return rawLevelString;
            }
            return cocos2d::ZipUtils::decompressString(rawLevelString, true, 0);
        }
    } // namespace

    ClickEditorPopup* ClickEditorPopup::create(
        GJGameLevel* level,
        gdpp::core::LevelDifficultyProfile profile,
        ProfileCallback onReanalyzed,
        WatchBotCallback onWatchBot
    ) {
        auto* ret = new ClickEditorPopup();
        if (ret && ret->init(level, std::move(profile), std::move(onReanalyzed), std::move(onWatchBot))) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    bool ClickEditorPopup::init(
        GJGameLevel* level,
        gdpp::core::LevelDifficultyProfile profile,
        ProfileCallback onReanalyzed,
        WatchBotCallback onWatchBot
    ) {
        if (!Popup::init(424.f, 274.f)) {
            return false;
        }

        m_level = level;
        m_profile = std::move(profile);
        m_inputs = m_profile.scannedInputs;
        m_actions = m_profile.scannedActions;
        m_onReanalyzed = std::move(onReanalyzed);
        m_onWatchBot = std::move(onWatchBot);
        m_cancelFlag = std::make_shared<std::atomic<bool>>(false);

        this->sortInputs();

        std::string title = level
            ? fmt::format("Click Editor: {}", level->m_levelName)
            : "GD-PP Click Editor";
        this->setTitle(title);

        auto size = m_mainLayer->getContentSize();

        m_summaryLabel = CCLabelBMFont::create("", "goldFont.fnt");
        m_summaryLabel->setScale(0.36f);
        m_summaryLabel->setPosition({size.width * 0.5f, size.height - 40.f});
        m_mainLayer->addChild(m_summaryLabel);

        const float scrollX = 16.f;
        const float scrollY = 58.f;
        // Exact 6 * 24.f = 144.f height -> every visible row fits cleanly with zero clipping
        const CCSize scrollSize{size.width - 42.f, 144.f};

        // Column header strip
        auto* hdrBg = CCDrawNode::create();
        hdrBg->m_bUseArea = false;
        std::array<CCPoint, 4> hdr = {
            CCPoint{scrollX, scrollY + scrollSize.height + 1.f},
            CCPoint{scrollX, scrollY + scrollSize.height + 16.f},
            CCPoint{scrollX + scrollSize.width, scrollY + scrollSize.height + 16.f},
            CCPoint{scrollX + scrollSize.width, scrollY + scrollSize.height + 1.f}
        };
        hdrBg->drawPolygon(hdr.data(), hdr.size(), {0.07f, 0.09f, 0.14f, 0.85f}, 0.5f, {0.35f, 0.42f, 0.58f, 0.5f});
        m_mainLayer->addChild(hdrBg);

        auto addCol = [&](char const* text, float x, float anchorX = 0.f) {
            auto* lbl = CCLabelBMFont::create(text, "chatFont.fnt");
            lbl->setScale(0.45f);
            lbl->setColor({185, 200, 225});
            lbl->setAnchorPoint({anchorX, 0.5f});
            lbl->setPosition({scrollX + x, scrollY + scrollSize.height + 8.5f});
            m_mainLayer->addChild(lbl, 2);
        };
        addCol("#", 6.f);
        addCol("Tick (s)", 34.f);
        addCol("Type", 114.f);
        addCol("X-pos", 156.f);
        addCol("Win", 198.f);
        addCol("Edit", 306.f, 0.5f);

        // Backdrop behind scroll area
        auto* listBg = CCDrawNode::create();
        listBg->m_bUseArea = false;
        std::array<CCPoint, 4> lrect = {
            CCPoint{scrollX, scrollY},
            CCPoint{scrollX, scrollY + scrollSize.height},
            CCPoint{scrollX + scrollSize.width, scrollY + scrollSize.height},
            CCPoint{scrollX + scrollSize.width, scrollY}
        };
        listBg->drawPolygon(lrect.data(), lrect.size(), {0.04f, 0.05f, 0.09f, 0.52f}, 0.5f, {0.32f, 0.38f, 0.52f, 0.45f});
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
        m_statusLabel->setScale(0.46f);
        m_statusLabel->setColor({170, 225, 255});
        m_statusLabel->setPosition({size.width * 0.5f, 46.f});
        m_mainLayer->addChild(m_statusLabel, 2);

        // Bottom bar with RowLayout so every control has crisp breathing room
        auto* btnMenu = CCMenu::create();
        btnMenu->setContentSize({size.width - 28.f, 24.f});
        btnMenu->setPosition({size.width * 0.5f, 22.f});
        btnMenu->setLayout(
            RowLayout::create()
                ->setGap(7.f)
                ->setAutoScale(true)
                ->setAxisAlignment(AxisAlignment::Center)
        );

        auto* prevSpr = ButtonSprite::create("<", 20, true, "bigFont.fnt", "GJ_button_05.png", 20.f, 0.40f);
        btnMenu->addChild(CCMenuItemSpriteExtra::create(prevSpr, this, menu_selector(ClickEditorPopup::onPrevPage)));

        m_pageLabel = CCLabelBMFont::create("1 / 1", "chatFont.fnt");
        m_pageLabel->setScale(0.48f);
        btnMenu->addChild(m_pageLabel);

        auto* nextSpr = ButtonSprite::create(">", 20, true, "bigFont.fnt", "GJ_button_05.png", 20.f, 0.40f);
        btnMenu->addChild(CCMenuItemSpriteExtra::create(nextSpr, this, menu_selector(ClickEditorPopup::onNextPage)));

        auto* addSpr = ButtonSprite::create("+ Add", 50, true, "bigFont.fnt", "GJ_button_04.png", 20.f, 0.34f);
        btnMenu->addChild(CCMenuItemSpriteExtra::create(addSpr, this, menu_selector(ClickEditorPopup::onAddClick)));

        auto* reSpr = ButtonSprite::create("Re-analyze", 82, true, "bigFont.fnt", "GJ_button_01.png", 20.f, 0.34f);
        btnMenu->addChild(CCMenuItemSpriteExtra::create(reSpr, this, menu_selector(ClickEditorPopup::onReanalyzePressed)));

        auto* botSpr = ButtonSprite::create("Watch", 50, true, "bigFont.fnt", "GJ_button_05.png", 20.f, 0.34f);
        btnMenu->addChild(CCMenuItemSpriteExtra::create(botSpr, this, menu_selector(ClickEditorPopup::onWatchBotPressed)));

        auto* closeSpr = ButtonSprite::create("Close", 50, true, "bigFont.fnt", "GJ_button_06.png", 20.f, 0.34f);
        btnMenu->addChild(CCMenuItemSpriteExtra::create(closeSpr, this, menu_selector(ClickEditorPopup::onClose)));

        btnMenu->updateLayout();
        m_mainLayer->addChild(btnMenu, 2);

        this->updateHeaderStats();
        this->rebuildRows();
        return true;
    }

    void ClickEditorPopup::onExit() {
        if (m_cancelFlag) {
            m_cancelFlag->store(true, std::memory_order_relaxed);
        }
        if (m_pendingTaskId != 0) {
            MainThreadRegistry<ReanalyzeTaskResult>::get().cancelTask(m_pendingTaskId);
            m_pendingTaskId = 0;
        }
        Popup::onExit();
    }

    void ClickEditorPopup::sortInputs() {
        std::stable_sort(m_inputs.begin(), m_inputs.end(), [](gdpp::core::TickInput const& a, gdpp::core::TickInput const& b) {
            if (a.tick != b.tick) return a.tick < b.tick;
            if (a.isPlayer2 != b.isPlayer2) return !a.isPlayer2 && b.isPlayer2;
            return !a.isPress && b.isPress;
        });
    }

    void ClickEditorPopup::updateHeaderStats() {
        if (!m_summaryLabel) return;
        const bool isRated = m_level && m_level->m_stars.value() > 0;
        if (isRated) {
            m_summaryLabel->setString(fmt::format(
                "{:.2f}*  |  Max PP: {:.1f}  |  Inputs: {}",
                m_profile.starRating, m_profile.maxPP, m_inputs.size()
            ).c_str());
        } else {
            m_summaryLabel->setString(fmt::format(
                "{:.2f}*  |  Unrated (No PP)  |  Inputs: {}",
                m_profile.starRating, m_inputs.size()
            ).c_str());
        }
    }

    void ClickEditorPopup::rebuildRows() {
        if (!m_scroll) return;
        auto* content = m_scroll->m_contentLayer;
        content->removeAllChildren();

        const size_t totalPages = std::max<size_t>(1, (m_inputs.size() + ROWS_PER_PAGE - 1) / ROWS_PER_PAGE);
        if (m_page >= totalPages) {
            m_page = totalPages - 1;
        }
        if (m_pageLabel) {
            m_pageLabel->setString(fmt::format("{} / {}", m_page + 1, totalPages).c_str());
            if (auto* p = m_pageLabel->getParent()) {
                p->updateLayout();
            }
        }

        if (m_inputs.empty()) {
            if (m_statusLabel && !m_analyzing) {
                m_statusLabel->setString("No inputs — click + Add to insert a click.");
            }
            return;
        }

        const size_t startIdx = m_page * ROWS_PER_PAGE;
        const size_t endIdx = std::min(m_inputs.size(), startIdx + ROWS_PER_PAGE);
        const size_t rowCount = endIdx - startIdx;

        const float rowH = 24.f;
        const float scrollW = m_scroll->getContentSize().width;
        const float scrollH = m_scroll->getContentSize().height;
        const float totalH = std::max(scrollH, static_cast<float>(rowCount) * rowH);
        content->ignoreAnchorPointForPosition(false);
        content->setAnchorPoint({0.f, 0.f});
        content->setContentSize({scrollW, totalH});

        auto* menu = CCMenu::create();
        menu->ignoreAnchorPointForPosition(false);
        menu->setAnchorPoint({0.f, 0.f});
        menu->setPosition({0.f, 0.f});
        menu->setContentSize({scrollW, totalH});
        content->addChild(menu, 2);

        for (size_t local = 0; local < rowCount; ++local) {
            const size_t idx = startIdx + local;
            auto const& inp = m_inputs[idx];
            float y = totalH - (static_cast<float>(local) + 0.5f) * rowH;

            auto* rowBg = CCDrawNode::create();
            rowBg->m_bUseArea = false;
            std::array<CCPoint, 4> rect = {
                CCPoint{2.f, y - rowH * 0.45f},
                CCPoint{2.f, y + rowH * 0.45f},
                CCPoint{scrollW - 2.f, y + rowH * 0.45f},
                CCPoint{scrollW - 2.f, y - rowH * 0.45f}
            };
            ccColor4F bgCol = (local % 2 == 0)
                ? ccColor4F{0.08f, 0.10f, 0.15f, 0.65f}
                : ccColor4F{0.05f, 0.07f, 0.11f, 0.65f};
            rowBg->drawPolygon(rect.data(), rect.size(), bgCol, 0.f, {0, 0, 0, 0});
            content->addChild(rowBg, 1);

            auto* numLbl = CCLabelBMFont::create(fmt::format("{}.", idx + 1).c_str(), "chatFont.fnt");
            numLbl->setScale(0.42f);
            numLbl->setAnchorPoint({0.f, 0.5f});
            numLbl->setPosition({6.f, y});
            numLbl->setColor({185, 195, 215});
            content->addChild(numLbl, 2);

            float sec = static_cast<float>(static_cast<double>(inp.tick) / gdpp::core::PHYSICS_TPS);
            auto* tickLbl = CCLabelBMFont::create(fmt::format("{} ({:.2f}s)", inp.tick, sec).c_str(), "chatFont.fnt");
            tickLbl->setScale(0.44f);
            tickLbl->setAnchorPoint({0.f, 0.5f});
            tickLbl->setPosition({34.f, y});
            content->addChild(tickLbl, 2);

            auto* typeLbl = CCLabelBMFont::create(inp.isPress ? "PRESS" : "REL", "chatFont.fnt");
            typeLbl->setScale(0.43f);
            typeLbl->setAnchorPoint({0.f, 0.5f});
            typeLbl->setPosition({114.f, y});
            typeLbl->setColor(inp.isPress ? ccColor3B{115, 245, 150} : ccColor3B{165, 205, 250});
            content->addChild(typeLbl, 2);

            // Lookup matching ActionWindow metadata by tick if available
            std::string xStr = "-";
            std::string wStr = "-";
            ccColor3B wCol = {205, 212, 224};
            for (auto const& aw : m_actions) {
                if (aw.tick == inp.tick && aw.isPress == inp.isPress) {
                    xStr = fmt::format("{:.0f}", aw.xPos);
                    wStr = fmt::format("{}t", aw.windowTicks);
                    if (aw.windowTicks <= 2) wCol = {255, 95, 95};
                    else if (aw.windowTicks <= 5) wCol = {255, 195, 85};
                    else wCol = {145, 235, 165};
                    break;
                }
            }

            auto* xLbl = CCLabelBMFont::create(xStr.c_str(), "chatFont.fnt");
            xLbl->setScale(0.42f);
            xLbl->setAnchorPoint({0.f, 0.5f});
            xLbl->setPosition({156.f, y});
            xLbl->setColor({210, 216, 228});
            content->addChild(xLbl, 2);

            auto* wLbl = CCLabelBMFont::create(wStr.c_str(), "chatFont.fnt");
            wLbl->setScale(0.42f);
            wLbl->setAnchorPoint({0.f, 0.5f});
            wLbl->setPosition({198.f, y});
            wLbl->setColor(wCol);
            content->addChild(wLbl, 2);

            auto addRowBtn = [&](char const* text, float x, char const* tex, SEL_MenuHandler sel) {
                auto* spr = ButtonSprite::create(text, 22, true, "bigFont.fnt", tex, 16.f, 0.30f);
                spr->setScale(0.76f);
                auto* btn = CCMenuItemSpriteExtra::create(spr, this, sel);
                btn->setTag(static_cast<int>(idx));
                btn->setPosition({x, y});
                menu->addChild(btn);
            };

            addRowBtn("-1", 248.f, "GJ_button_05.png", menu_selector(ClickEditorPopup::onNudgeMinus));
            addRowBtn("+1", 282.f, "GJ_button_05.png", menu_selector(ClickEditorPopup::onNudgePlus));
            addRowBtn("P/R", 318.f, "GJ_button_04.png", menu_selector(ClickEditorPopup::onToggleType));
            addRowBtn("X", 356.f, "GJ_button_06.png", menu_selector(ClickEditorPopup::onDeleteRow));
        }

        m_scroll->moveToTop();
    }

    void ClickEditorPopup::onPrevPage(CCObject* /*sender*/) {
        if (m_page > 0) {
            --m_page;
            this->rebuildRows();
        }
    }

    void ClickEditorPopup::onNextPage(CCObject* /*sender*/) {
        const size_t totalPages = std::max<size_t>(1, (m_inputs.size() + ROWS_PER_PAGE - 1) / ROWS_PER_PAGE);
        if (m_page + 1 < totalPages) {
            ++m_page;
            this->rebuildRows();
        }
    }

    void ClickEditorPopup::onNudgeMinus(CCObject* sender) {
        auto* node = typeinfo_cast<CCNode*>(sender);
        if (!node) return;
        const size_t idx = static_cast<size_t>(node->getTag());
        if (idx >= m_inputs.size()) return;
        if (m_inputs[idx].tick > 0) {
            m_inputs[idx].tick -= 1;
        }
        this->sortInputs();
        this->rebuildRows();
    }

    void ClickEditorPopup::onNudgePlus(CCObject* sender) {
        auto* node = typeinfo_cast<CCNode*>(sender);
        if (!node) return;
        const size_t idx = static_cast<size_t>(node->getTag());
        if (idx >= m_inputs.size()) return;
        m_inputs[idx].tick += 1;
        this->sortInputs();
        this->rebuildRows();
    }

    void ClickEditorPopup::onToggleType(CCObject* sender) {
        auto* node = typeinfo_cast<CCNode*>(sender);
        if (!node) return;
        const size_t idx = static_cast<size_t>(node->getTag());
        if (idx >= m_inputs.size()) return;
        m_inputs[idx].isPress = !m_inputs[idx].isPress;
        this->rebuildRows();
    }

    void ClickEditorPopup::onDeleteRow(CCObject* sender) {
        auto* node = typeinfo_cast<CCNode*>(sender);
        if (!node) return;
        const size_t idx = static_cast<size_t>(node->getTag());
        if (idx >= m_inputs.size()) return;
        m_inputs.erase(m_inputs.begin() + static_cast<ptrdiff_t>(idx));
        this->updateHeaderStats();
        this->rebuildRows();
    }

    void ClickEditorPopup::onAddClick(CCObject* /*sender*/) {
        uint32_t nextTick = 24;
        if (!m_inputs.empty()) {
            nextTick = m_inputs.back().tick + 24;
        }
        m_inputs.push_back(gdpp::core::TickInput{
            .tick = nextTick,
            .isPress = true,
            .isPlayer2 = false
        });
        this->sortInputs();
        m_page = (m_inputs.size() - 1) / ROWS_PER_PAGE;
        this->updateHeaderStats();
        this->rebuildRows();
    }

    void ClickEditorPopup::onWatchBotPressed(CCObject* sender) {
        auto sanitized = gdpp::core::sanitizeTickInputs(m_inputs);
        if (sanitized.empty()) {
            FLAlertLayer::create("Watch Bot", "Add or scan some inputs first.", "OK")->show();
            return;
        }
        auto cb = m_onWatchBot;
        this->onClose(sender);
        if (cb) {
            cb(std::move(sanitized));
        }
    }

    void ClickEditorPopup::onReanalyzePressed(CCObject* /*sender*/) {
        if (m_analyzing || !m_level) {
            return;
        }
        std::string rawLevelString = m_level->m_levelString;
        if (rawLevelString.empty()) {
            FLAlertLayer::create("Re-analyze", "Level data is not downloaded.", "OK")->show();
            return;
        }

        std::string decompressed = decompressLevelString(rawLevelString);
        if (decompressed.empty()) {
            FLAlertLayer::create("Re-analyze", "<cr>Failed to decompress level data.</c>", "OK")->show();
            return;
        }

        // Sanitize edited inputs so duplicate ticks / release-before-press never break WindowAnalyzer
        auto sanitizedInputs = gdpp::core::sanitizeTickInputs(m_inputs);
        m_inputs = sanitizedInputs;
        this->updateHeaderStats();
        this->rebuildRows();

        m_analyzing = true;
        if (m_statusLabel) {
            m_statusLabel->setColor({170, 225, 255});
            m_statusLabel->setString("Re-analyzing edited clicks...");
        }

        if (m_pendingTaskId != 0) {
            MainThreadRegistry<ReanalyzeTaskResult>::get().cancelTask(m_pendingTaskId);
        }

        const int32_t levelId = m_level->m_levelID.value();
        const int32_t levelVersion = m_level->m_levelVersion;
        const int32_t starsCount = m_level->m_stars.value();
        std::string levelName = m_level->m_levelName;
        auto cancelFlag = m_cancelFlag;
        WeakRef<ClickEditorPopup> selfRef = this;

        const uint64_t reqId = MainThreadRegistry<ReanalyzeTaskResult>::get().registerTask(
            [selfRef](ReanalyzeTaskResult out) mutable {
                auto self = selfRef.lock();
                if (!self || !self->getParent()) return;
                self->m_analyzing = false;
                self->m_pendingTaskId = 0;

                if (!out.ok) {
                    if (self->m_statusLabel) self->m_statusLabel->setString("");
                    FLAlertLayer::create("Re-analyze Failed", out.error, "OK")->show();
                    return;
                }

                gdpp::core::SessionManager::get().cacheProfile(out.profile);
                if (gdpp::net::SupabaseClient::isConfigured() && out.profile.levelId > 0) {
                    gdpp::net::SupabaseClient::uploadLevelProfile(out.profile, out.levelName);
                }

                self->m_profile = out.profile;
                self->m_inputs = out.profile.scannedInputs;
                self->m_actions = out.profile.scannedActions;
                if (self->m_statusLabel) {
                    self->m_statusLabel->setColor({115, 245, 150});
                    self->m_statusLabel->setString(fmt::format(
                        "Updated: {:.2f}* | {:.1f} PP ({})",
                        out.profile.starRating, out.profile.maxPP, out.profile.solverConfidence
                    ).c_str());
                }
                self->updateHeaderStats();
                self->rebuildRows();
                if (self->m_onReanalyzed) {
                    self->m_onReanalyzed(out.profile);
                }
            }
        );
        m_pendingTaskId = reqId;

        std::thread([reqId, cancelFlag, decompressed = std::move(decompressed),
                     sanitizedInputs = std::move(sanitizedInputs), levelId, levelVersion,
                     starsCount, levelName = std::move(levelName)]() mutable {
            gdpp::core::LevelData levelData;
            auto parseRes = levelData.parseDecompressed(decompressed);
            if (!parseRes.ok) {
                ReanalyzeTaskResult err;
                err.error = parseRes.error;
                MainThreadRegistry<ReanalyzeTaskResult>::get().dispatch(reqId, cancelFlag, std::move(err));
                return;
            }

            gdpp::core::WindowAnalyzer analyzer;
            auto winRes = analyzer.analyze(levelData, sanitizedInputs, nullptr, cancelFlag.get());
            if (winRes.cancelled || cancelFlag->load(std::memory_order_relaxed)) {
                return;
            }

            std::string confidence = winRes.baselineSurvived ? "macro" : "estimated";
            if (!winRes.baselineSurvived) {
                // Trigger-gated levels (like Leyak) stop baseline sim early; keep any exact pre-death
                // windows and map remaining edited clicks onto their true speed-portal corridor gaps.
                float splitX = 0.f;
                size_t exactCount = 0;
                for (auto const& a : winRes.actions) {
                    if (a.xPos > 0.f) {
                        splitX = std::max(splitX, a.xPos);
                        ++exactCount;
                    }
                }
                auto fb = analyzer.analyzeEditedInputsFallback(levelData, sanitizedInputs, exactCount > 0 ? splitX : 0.f);
                if (!fb.actions.empty()) {
                    if (exactCount > 0) {
                        winRes = gdpp::core::WindowAnalyzer::mergeHybridAnalysis(
                            std::move(winRes), std::move(fb), splitX
                        );
                        confidence = "hybrid";
                    } else {
                        winRes = std::move(fb);
                        confidence = "estimated";
                    }
                }
            }

            gdpp::core::StrainEngine strain;
            gdpp::core::StrainProfileMeta meta{
                .levelId = levelId,
                .levelVersion = levelVersion,
                .starsCount = starsCount,
                .levelLengthX = levelData.levelEndX,
                .usedMacroFallback = true,
                .inhumanFlag = false,
                .solverConfidence = confidence,
                .sourceInputs = std::move(sanitizedInputs)
            };
            ReanalyzeTaskResult out;
            out.ok = true;
            out.levelName = std::move(levelName);
            out.profile = strain.computeProfile(std::move(winRes.actions), meta);
            MainThreadRegistry<ReanalyzeTaskResult>::get().dispatch(reqId, cancelFlag, std::move(out));
        }).detach();
    }

} // namespace gdpp::ui
