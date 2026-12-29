#include "ClickEditorPopup.hpp"

#include "core/PathProvider.hpp"
#include "core/SessionManager.hpp"
#include "core/TrajectoryPreview.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/FLAlertLayer.hpp>

#include <algorithm>
#include <cmath>

using namespace geode::prelude;

namespace gdpp::ui {

    namespace {
        std::string decompressLevelString(std::string const& rawLevelString) {
            if (rawLevelString.rfind("kS", 0) == 0 ||
                rawLevelString.rfind("kA", 0) == 0 ||
                rawLevelString.find(';') != std::string::npos) {
                return rawLevelString;
            }
            return cocos2d::ZipUtils::decompressString(rawLevelString, true, 0);
        }

        char const* modeName(gdpp::core::PlayerMode m) noexcept {
            switch (m) {
                case gdpp::core::PlayerMode::Ship: return "Ship";
                case gdpp::core::PlayerMode::Ball: return "Ball";
                case gdpp::core::PlayerMode::UFO: return "UFO";
                case gdpp::core::PlayerMode::Wave: return "Wave";
                case gdpp::core::PlayerMode::Robot: return "Robot";
                case gdpp::core::PlayerMode::Spider: return "Spider";
                case gdpp::core::PlayerMode::Swing: return "Swing";
                case gdpp::core::PlayerMode::Cube:
                default: return "Cube";
            }
        }
    } // namespace

    ClickEditorPopup* ClickEditorPopup::create(
        GJGameLevel* level,
        gdpp::core::LevelDifficultyProfile profile,
        ProfileCallback onReanalyzed,
        WatchBotCallback onWatchBot,
        AutoFixCallback onAutoFix,
        RecalcCallback onRecalcInEngine
    ) {
        auto* ret = new ClickEditorPopup();
        if (ret && ret->init(
                level,
                std::move(profile),
                std::move(onReanalyzed),
                std::move(onWatchBot),
                std::move(onAutoFix),
                std::move(onRecalcInEngine))) {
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
        WatchBotCallback onWatchBot,
        AutoFixCallback onAutoFix,
        RecalcCallback onRecalcInEngine
    ) {
        if (!Popup::init(446.f, 292.f)) {
            return false;
        }

        m_level = level;
        m_profile = std::move(profile);
        m_inputs = gdpp::core::sanitizeTickInputs(m_profile.scannedInputs);
        m_actions = m_profile.scannedActions;
        m_onReanalyzed = std::move(onReanalyzed);
        m_onWatchBot = std::move(onWatchBot);
        m_onAutoFix = std::move(onAutoFix);
        m_onRecalcInEngine = std::move(onRecalcInEngine);

        if (level && !level->m_levelString.empty()) {
            std::string raw = decompressLevelString(level->m_levelString);
            if (!raw.empty()) {
                m_hasLevelData = m_levelData.parseDecompressed(raw).ok;
            }
        }

        const int32_t levelId = level ? level->m_levelID.value() : m_profile.levelId;
        const int32_t levelVersion = level ? level->m_levelVersion : m_profile.levelVersion;
        m_snapshot = gdpp::core::SessionManager::get().getCachedVisualSnapshot(levelId, levelVersion);
        if (!m_snapshot.has_value() && m_hasLevelData) {
            m_snapshot = gdpp::core::buildVisualSnapshotFromLevelData(
                m_levelData, m_inputs, levelId, levelVersion
            );
            gdpp::core::SessionManager::get().cacheVisualSnapshot(*m_snapshot);
        }

        if (!m_inputs.empty()) {
            m_selectedIdx = 0;
        }

        std::string title = level
            ? fmt::format("Visual Route Editor: {}", level->m_levelName)
            : "GD-PP Visual Route Editor";
        this->setTitle(title);

        auto size = m_mainLayer->getContentSize();

        m_summaryLabel = CCLabelBMFont::create("", "goldFont.fnt");
        m_summaryLabel->setScale(0.35f);
        m_summaryLabel->setPosition({size.width * 0.5f, size.height - 39.f});
        m_mainLayer->addChild(m_summaryLabel);

        m_inspectorLabel = CCLabelBMFont::create("Tap any yellow marker to select, drag to pan or nudge.", "chatFont.fnt");
        m_inspectorLabel->setScale(0.47f);
        m_inspectorLabel->setColor({210, 224, 245});
        m_inspectorLabel->setPosition({size.width * 0.5f, size.height - 54.f});
        m_mainLayer->addChild(m_inspectorLabel);

        // Center Interactive 2D Viewport (blue/red hitboxes + yellow trajectory + clickable nodes)
        m_canvas = TrajectoryCanvasNode::create({414.f, 146.f});
        m_canvas->setPosition({size.width * 0.5f, size.height - 137.f});
        if (m_snapshot.has_value()) {
            m_canvas->setSnapshot(&*m_snapshot);
        }
        m_canvas->setInputsAndActions(m_inputs, m_actions);
        m_canvas->setSelectedInput(m_selectedIdx);

        WeakRef<ClickEditorPopup> selfRef = this;
        m_canvas->setCallbacks(
            [selfRef](std::optional<size_t> idx) {
                if (auto self = selfRef.lock()) {
                    self->m_selectedIdx = idx;
                    self->updateInspectorLabel();
                }
            },
            [selfRef](size_t idx, uint32_t newTick, bool finished) {
                auto self = selfRef.lock();
                if (!self || idx >= self->m_inputs.size()) return;
                self->m_inputs[idx].tick = newTick;
                if (finished) {
                    auto focus = self->m_inputs[idx];
                    self->sortInputsKeepingSelection(focus);
                }
                self->m_canvas->setInputsAndActions(self->m_inputs, self->m_actions);
                self->m_canvas->setSelectedInput(self->m_selectedIdx);
                self->updateInspectorLabel();
                self->refreshPreviewFrom(newTick > 40u ? newTick - 40u : 0u);
            },
            [selfRef](uint32_t tick) {
                auto self = selfRef.lock();
                if (!self) return;
                bool prevHold = false;
                for (auto const& inp : self->m_inputs) {
                    if (inp.tick > tick) break;
                    if (!inp.isPlayer2) prevHold = inp.isPress;
                }
                gdpp::core::TickInput added{.tick = tick, .isPress = !prevHold, .isPlayer2 = false};
                self->m_inputs.push_back(added);
                self->sortInputsKeepingSelection(added);
                self->updateHeaderStats();
                self->updateInspectorLabel();
                self->refreshPreviewFrom(tick > 40u ? tick - 40u : 0u);
            }
        );
        m_mainLayer->addChild(m_canvas, 2);

        m_statusLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_statusLabel->setScale(0.45f);
        m_statusLabel->setColor({150, 238, 170});
        m_statusLabel->setPosition({size.width * 0.5f, 68.f});
        m_mainLayer->addChild(m_statusLabel, 2);

        // Row 1: Direct edit & navigation tools (cleanly spaced with RowLayout)
        auto* row1 = CCMenu::create();
        row1->setContentSize({size.width - 28.f, 22.f});
        row1->setPosition({size.width * 0.5f, 46.f});
        row1->setLayout(
            RowLayout::create()
                ->setGap(4.5f)
                ->setAutoScale(true)
                ->setAxisAlignment(AxisAlignment::Center)
        );
        auto addBtn1 = [&](char const* text, float width, char const* tex, SEL_MenuHandler sel) {
            auto* spr = ButtonSprite::create(text, static_cast<int>(width), true, "bigFont.fnt", tex, 18.f, 0.30f);
            row1->addChild(CCMenuItemSpriteExtra::create(spr, this, sel));
        };
        addBtn1("-10", 28, "GJ_button_05.png", menu_selector(ClickEditorPopup::onNudgeMinus10));
        addBtn1("-1", 24, "GJ_button_05.png", menu_selector(ClickEditorPopup::onNudgeMinus1));
        addBtn1("+1", 24, "GJ_button_05.png", menu_selector(ClickEditorPopup::onNudgePlus1));
        addBtn1("+10", 28, "GJ_button_05.png", menu_selector(ClickEditorPopup::onNudgePlus10));
        addBtn1("P/R", 30, "GJ_button_04.png", menu_selector(ClickEditorPopup::onToggleType));
        addBtn1("+ Add", 40, "GJ_button_04.png", menu_selector(ClickEditorPopup::onAddClick));
        addBtn1("Del", 30, "GJ_button_06.png", menu_selector(ClickEditorPopup::onDeleteSelected));
        addBtn1("Z-", 24, "GJ_button_05.png", menu_selector(ClickEditorPopup::onZoomOut));
        addBtn1("Z+", 24, "GJ_button_05.png", menu_selector(ClickEditorPopup::onZoomIn));
        addBtn1("< Chk", 42, "GJ_button_04.png", menu_selector(ClickEditorPopup::onPrevChoke));
        addBtn1("Chk >", 42, "GJ_button_04.png", menu_selector(ClickEditorPopup::onNextChoke));
        row1->updateLayout();
        m_mainLayer->addChild(row1, 3);

        // Row 2: Engine pipeline actions
        auto* row2 = CCMenu::create();
        row2->setContentSize({size.width - 28.f, 24.f});
        row2->setPosition({size.width * 0.5f, 20.f});
        row2->setLayout(
            RowLayout::create()
                ->setGap(7.f)
                ->setAutoScale(true)
                ->setAxisAlignment(AxisAlignment::Center)
        );
        auto addBtn2 = [&](char const* text, float width, char const* tex, SEL_MenuHandler sel) {
            auto* spr = ButtonSprite::create(text, static_cast<int>(width), true, "bigFont.fnt", tex, 20.f, 0.31f);
            row2->addChild(CCMenuItemSpriteExtra::create(spr, this, sel));
        };
        addBtn2("Auto-Fix Here", 86, "GJ_button_05.png", menu_selector(ClickEditorPopup::onAutoFixHere));
        addBtn2("Watch 0%", 64, "GJ_button_04.png", menu_selector(ClickEditorPopup::onWatchFromStart));
        addBtn2("Watch Here", 72, "GJ_button_04.png", menu_selector(ClickEditorPopup::onWatchFromHere));
        addBtn2("Recalc & Save", 92, "GJ_button_01.png", menu_selector(ClickEditorPopup::onRecalcAndSave));
        addBtn2("Close", 48, "GJ_button_06.png", menu_selector(ClickEditorPopup::onClose));
        row2->updateLayout();
        m_mainLayer->addChild(row2, 3);

        this->updateHeaderStats();
        this->updateInspectorLabel();
        this->refreshPreviewFrom(0u);

        if (m_selectedIdx.has_value() && m_snapshot.has_value()) {
            const uint32_t t = m_inputs[*m_selectedIdx].tick;
            for (auto const& s : m_snapshot->trajectory) {
                if (s.tick >= t) {
                    m_canvas->scrollToX(s.x);
                    break;
                }
            }
        }
        return true;
    }

    void ClickEditorPopup::onExit() {
        Popup::onExit();
    }

    void ClickEditorPopup::sortInputsKeepingSelection(std::optional<gdpp::core::TickInput> focusTarget) {
        std::stable_sort(m_inputs.begin(), m_inputs.end(), [](gdpp::core::TickInput const& a, gdpp::core::TickInput const& b) {
            if (a.tick != b.tick) return a.tick < b.tick;
            if (a.isPlayer2 != b.isPlayer2) return !a.isPlayer2 && b.isPlayer2;
            return !a.isPress && b.isPress;
        });
        if (focusTarget.has_value()) {
            for (size_t i = 0; i < m_inputs.size(); ++i) {
                if (m_inputs[i].tick == focusTarget->tick &&
                    m_inputs[i].isPress == focusTarget->isPress &&
                    m_inputs[i].isPlayer2 == focusTarget->isPlayer2) {
                    m_selectedIdx = i;
                    break;
                }
            }
        }
    }

    void ClickEditorPopup::updateHeaderStats() {
        if (!m_summaryLabel) return;
        const bool isRated = m_level && m_level->m_stars.value() > 0;
        if (isRated) {
            m_summaryLabel->setString(fmt::format(
                "{:.2f}*  |  Max PP: {:.1f}  |  Inputs: {}  |  Conf: {}",
                m_profile.starRating, m_profile.maxPP, m_inputs.size(), m_profile.solverConfidence
            ).c_str());
        } else {
            m_summaryLabel->setString(fmt::format(
                "{:.2f}*  |  Unrated (No PP)  |  Inputs: {}  |  Conf: {}",
                m_profile.starRating, m_inputs.size(), m_profile.solverConfidence
            ).c_str());
        }
    }

    void ClickEditorPopup::updateInspectorLabel() {
        if (!m_inspectorLabel) return;
        if (!m_selectedIdx.has_value() || *m_selectedIdx >= m_inputs.size()) {
            m_inspectorLabel->setString("Tap a yellow marker to select • Tap empty curve to add • Drag to pan");
            return;
        }
        auto const& inp = m_inputs[*m_selectedIdx];
        const float sec = static_cast<float>(static_cast<double>(inp.tick) / gdpp::core::PHYSICS_TPS);
        std::string meta = "Win: --";
        std::string modeStr = "Cube";
        float xPos = 0.f;
        for (auto const& aw : m_actions) {
            if (aw.tick == inp.tick && aw.isPress == inp.isPress) {
                meta = fmt::format("Win: {}t ({:.1f}ms)", aw.windowTicks, aw.windowMs);
                modeStr = modeName(aw.mode);
                xPos = aw.xPos;
                break;
            }
        }
        if (xPos <= 0.f && m_snapshot.has_value()) {
            for (auto const& s : m_snapshot->trajectory) {
                if (s.tick >= inp.tick) {
                    xPos = s.x;
                    modeStr = modeName(s.mode);
                    break;
                }
            }
        }
        m_inspectorLabel->setString(fmt::format(
            "#{:<2} | Tick {} ({:.2f}s) | {} | X:{:.0f} | {} | {}",
            *m_selectedIdx + 1,
            inp.tick,
            sec,
            inp.isPress ? "PRESS" : "REL",
            xPos,
            modeStr,
            meta
        ).c_str());
    }

    void ClickEditorPopup::refreshPreviewFrom(uint32_t editTick) {
        if (!m_canvas) return;
        auto preview = gdpp::core::simulatePreviewFromEdit(
            m_levelData,
            m_snapshot.has_value() ? &*m_snapshot : nullptr,
            m_inputs,
            editTick,
            m_hasLevelData ? 2400u : 1200u
        );
        m_canvas->setInputsAndActions(m_inputs, m_actions);
        m_canvas->setSelectedInput(m_selectedIdx);
        m_canvas->setPreview(preview);

        if (m_statusLabel) {
            if (preview.died) {
                const float endX = std::max(1.f, m_canvas->levelEndX());
                const float pct = std::clamp((preview.deathX / endX) * 100.f, 0.f, 100.f);
                m_statusLabel->setColor({255, 115, 115});
                m_statusLabel->setString(fmt::format(
                    "Preview CRASH at {:.1f}% (tick {}, X:{:.0f}) — Adjust click or hit Auto-Fix Here!",
                    pct, preview.deathTick, preview.deathX
                ).c_str());
            } else {
                m_statusLabel->setColor({120, 245, 160});
                m_statusLabel->setString("Preview SURVIVES! Hit Recalc & Save for exact GD 2.2 windows.");
            }
        }
    }

    void ClickEditorPopup::nudgeSelected(int32_t deltaTicks) {
        if (!m_selectedIdx.has_value() || *m_selectedIdx >= m_inputs.size()) {
            return;
        }
        auto& inp = m_inputs[*m_selectedIdx];
        const uint32_t newTick = static_cast<uint32_t>(
            std::max<int64_t>(0, static_cast<int64_t>(inp.tick) + deltaTicks)
        );
        inp.tick = newTick;
        auto focus = inp;
        this->sortInputsKeepingSelection(focus);
        this->updateInspectorLabel();
        this->refreshPreviewFrom(newTick > 40u ? newTick - 40u : 0u);
    }

    void ClickEditorPopup::onNudgeMinus10(CCObject*) { this->nudgeSelected(-10); }
    void ClickEditorPopup::onNudgeMinus1(CCObject*) { this->nudgeSelected(-1); }
    void ClickEditorPopup::onNudgePlus1(CCObject*) { this->nudgeSelected(1); }
    void ClickEditorPopup::onNudgePlus10(CCObject*) { this->nudgeSelected(10); }

    void ClickEditorPopup::onToggleType(CCObject*) {
        if (!m_selectedIdx.has_value() || *m_selectedIdx >= m_inputs.size()) return;
        auto& inp = m_inputs[*m_selectedIdx];
        inp.isPress = !inp.isPress;
        const uint32_t t = inp.tick;
        this->updateInspectorLabel();
        this->refreshPreviewFrom(t > 40u ? t - 40u : 0u);
    }

    void ClickEditorPopup::onAddClick(CCObject*) {
        const uint32_t tick = m_canvas ? m_canvas->centerTick() : 24u;
        bool prevHold = false;
        for (auto const& inp : m_inputs) {
            if (inp.tick > tick) break;
            if (!inp.isPlayer2) prevHold = inp.isPress;
        }
        gdpp::core::TickInput added{.tick = tick, .isPress = !prevHold, .isPlayer2 = false};
        m_inputs.push_back(added);
        this->sortInputsKeepingSelection(added);
        this->updateHeaderStats();
        this->updateInspectorLabel();
        this->refreshPreviewFrom(tick > 40u ? tick - 40u : 0u);
    }

    void ClickEditorPopup::onDeleteSelected(CCObject*) {
        if (!m_selectedIdx.has_value() || *m_selectedIdx >= m_inputs.size()) return;
        const uint32_t t = m_inputs[*m_selectedIdx].tick;
        m_inputs.erase(m_inputs.begin() + static_cast<ptrdiff_t>(*m_selectedIdx));
        if (m_inputs.empty()) {
            m_selectedIdx.reset();
        } else if (*m_selectedIdx >= m_inputs.size()) {
            m_selectedIdx = m_inputs.size() - 1;
        }
        this->updateHeaderStats();
        this->updateInspectorLabel();
        this->refreshPreviewFrom(t > 40u ? t - 40u : 0u);
    }

    void ClickEditorPopup::onZoomOut(CCObject*) {
        if (m_canvas) m_canvas->setZoom(m_canvas->zoom() * 0.78f);
    }

    void ClickEditorPopup::onZoomIn(CCObject*) {
        if (m_canvas) m_canvas->setZoom(m_canvas->zoom() * 1.28f);
    }

    void ClickEditorPopup::jumpToChoke(int dir) {
        if (!m_canvas || m_profile.chokePoints.empty()) return;
        const size_t n = m_profile.chokePoints.size();
        if (dir < 0) {
            m_chokeNavIdx = (m_chokeNavIdx == 0) ? (n - 1) : (m_chokeNavIdx - 1);
        } else {
            m_chokeNavIdx = (m_chokeNavIdx + 1) % n;
        }
        m_canvas->scrollToX(m_profile.chokePoints[m_chokeNavIdx].peakX);
    }

    void ClickEditorPopup::onPrevChoke(CCObject*) { this->jumpToChoke(-1); }
    void ClickEditorPopup::onNextChoke(CCObject*) { this->jumpToChoke(1); }

    void ClickEditorPopup::onAutoFixHere(CCObject* sender) {
        if (!m_onAutoFix) {
            FLAlertLayer::create("Auto-Fix", "Auto-Fix is only available from Level Info.", "OK")->show();
            return;
        }
        const uint32_t startTick = m_canvas ? m_canvas->centerTick() : 0u;
        std::vector<gdpp::core::TickInput> prefix;
        for (auto const& inp : gdpp::core::sanitizeTickInputs(m_inputs)) {
            if (inp.tick <= startTick) prefix.push_back(inp);
        }
        auto cb = m_onAutoFix;
        this->onClose(sender);
        cb(std::move(prefix), startTick);
    }

    void ClickEditorPopup::onWatchFromStart(CCObject* sender) {
        auto sanitized = gdpp::core::sanitizeTickInputs(m_inputs);
        if (sanitized.empty()) {
            FLAlertLayer::create("Watch Autoplay", "Add or scan some inputs first.", "OK")->show();
            return;
        }
        auto cb = m_onWatchBot;
        this->onClose(sender);
        if (cb) cb(std::move(sanitized), 0u);
    }

    void ClickEditorPopup::onWatchFromHere(CCObject* sender) {
        auto sanitized = gdpp::core::sanitizeTickInputs(m_inputs);
        if (sanitized.empty()) {
            FLAlertLayer::create("Watch Autoplay", "Add or scan some inputs first.", "OK")->show();
            return;
        }
        const uint32_t startTick = m_canvas ? m_canvas->centerTick() : 0u;
        auto cb = m_onWatchBot;
        this->onClose(sender);
        if (cb) cb(std::move(sanitized), startTick);
    }

    void ClickEditorPopup::onRecalcAndSave(CCObject* sender) {
        auto sanitized = gdpp::core::sanitizeTickInputs(m_inputs);
        if (sanitized.empty()) {
            FLAlertLayer::create("Recalculate", "Add or scan some inputs first.", "OK")->show();
            return;
        }
        if (m_onRecalcInEngine) {
            auto cb = m_onRecalcInEngine;
            this->onClose(sender);
            cb(std::move(sanitized));
            return;
        }
        FLAlertLayer::create("Recalculate", "In-engine analyzer callback not attached.", "OK")->show();
    }

} // namespace gdpp::ui
