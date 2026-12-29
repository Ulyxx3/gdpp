#include "PPHudLayer.hpp"
#include "core/SessionManager.hpp"

#include <algorithm>
#include <array>
#include <cmath>

using namespace geode::prelude;

namespace gdpp::ui {

    namespace {
        constexpr float HUD_W = 160.f;
        constexpr float HUD_H = 66.f;
        constexpr float DELTA_POP_DURATION = 0.90f;
    } // namespace

    PPHudLayer* PPHudLayer::create(std::optional<gdpp::core::LevelDifficultyProfile> profile) {
        auto* ret = new PPHudLayer();
        if (ret && ret->init(std::move(profile))) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    bool PPHudLayer::init(std::optional<gdpp::core::LevelDifficultyProfile> profile) {
        if (!CCNode::init()) {
            return false;
        }

        this->setContentSize({HUD_W, HUD_H});
        this->setAnchorPoint({0.f, 1.f});

        // Translucent rounded-feel dark backdrop
        auto* bg = CCDrawNode::create();
        bg->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
        bg->m_bUseArea = false;
        std::array<CCPoint, 4> verts = {
            CCPoint{0.f, 0.f},
            CCPoint{0.f, HUD_H},
            CCPoint{HUD_W, HUD_H},
            CCPoint{HUD_W, 0.f}
        };
        bg->drawPolygon(verts.data(), verts.size(), {0.05f, 0.06f, 0.10f, 0.72f}, 0.7f, {0.38f, 0.45f, 0.62f, 0.65f});
        this->addChild(bg, 0);

        // Live PP / Max PP readout
        m_ppLabel = CCLabelBMFont::create("0.0 / 0.0 PP", "goldFont.fnt");
        m_ppLabel->setScale(0.38f);
        m_ppLabel->setAnchorPoint({0.f, 0.5f});
        m_ppLabel->setPosition({7.f, HUD_H - 11.f});
        this->addChild(m_ppLabel, 2);

        // Animated +PP / -PP delta pop
        m_deltaLabel = CCLabelBMFont::create("", "bigFont.fnt");
        m_deltaLabel->setScale(0.28f);
        m_deltaLabel->setAnchorPoint({1.f, 0.5f});
        m_deltaLabel->setPosition({HUD_W - 6.f, HUD_H - 11.f});
        m_deltaLabel->setOpacity(0);
        this->addChild(m_deltaLabel, 3);

        // Misses + Chokes summary
        m_metaLabel = CCLabelBMFont::create("Miss: 0  |  Chokes: 0/0", "chatFont.fnt");
        m_metaLabel->setScale(0.46f);
        m_metaLabel->setAnchorPoint({0.f, 0.5f});
        m_metaLabel->setPosition({7.f, HUD_H - 25.f});
        m_metaLabel->setColor({215, 224, 238});
        this->addChild(m_metaLabel, 2);

        // Active choke-point status pill
        m_statusPill = CCLabelBMFont::create("CLEAN", "bigFont.fnt");
        m_statusPill->setScale(0.23f);
        m_statusPill->setAnchorPoint({1.f, 0.5f});
        m_statusPill->setPosition({HUD_W - 6.f, HUD_H - 25.f});
        m_statusPill->setColor({110, 240, 145});
        this->addChild(m_statusPill, 2);

        // Autoplay live hitbox toggle button (only visible in Autoplay mode)
        auto* hbMenu = CCMenu::create();
        hbMenu->setPosition({0.f, 0.f});
        m_hbToggleLabel = CCLabelBMFont::create("HB:ON", "bigFont.fnt");
        m_hbToggleLabel->setScale(0.21f);
        m_hbToggleBtn = CCMenuItemSpriteExtra::create(
            m_hbToggleLabel, this, menu_selector(PPHudLayer::onToggleAutoplayHitboxes)
        );
        m_hbToggleBtn->setPosition({HUD_W - 21.f, HUD_H - 11.f});
        m_hbToggleBtn->setVisible(false);
        hbMenu->addChild(m_hbToggleBtn);
        this->addChild(hbMenu, 4);
        this->updateHitboxToggleLabel();

        // Mini Difficulty Curve with live progress cursor
        m_miniGraph = DifficultyGraphNode::create({HUD_W - 12.f, 24.f}, GraphStyle::Compact);
        m_miniGraph->setPosition({HUD_W * 0.5f, 16.f});
        m_miniGraph->setProfile(std::move(profile));
        m_miniGraph->setProgressPct(0.f);
        this->addChild(m_miniGraph, 2);

        this->resetDisplay();
        return true;
    }

    void PPHudLayer::showDeltaPop(float deltaPP, bool isChokeClear) {
        if (!m_deltaLabel) {
            return;
        }
        if (std::fabs(deltaPP) < 0.05f && !isChokeClear) {
            return;
        }

        if (deltaPP >= 0.f) {
            m_deltaLabel->setString(fmt::format("+{:.1f}", deltaPP).c_str());
            m_deltaLabel->setColor(isChokeClear ? ccColor3B{95, 255, 145} : ccColor3B{165, 240, 185});
        } else {
            m_deltaLabel->setString(fmt::format("{:.1f}", deltaPP).c_str());
            m_deltaLabel->setColor({255, 95, 105});
        }
        m_deltaLabel->setOpacity(255);
        m_deltaTimer = 0.f;
        m_deltaActive = true;
    }

    void PPHudLayer::onToggleAutoplayHitboxes(CCObject* /*sender*/) {
        bool cur = Mod::get()->getSettingValue<bool>("autoplay-show-hitboxes");
        Mod::get()->setSettingValue<bool>("autoplay-show-hitboxes", !cur);
        this->updateHitboxToggleLabel();
    }

    void PPHudLayer::updateHitboxToggleLabel() {
        if (!m_hbToggleLabel) return;
        bool on = Mod::get()->getSettingValue<bool>("autoplay-show-hitboxes");
        m_hbToggleLabel->setString(on ? "HB:ON" : "HB:OFF");
        m_hbToggleLabel->setColor(on ? ccColor3B{110, 245, 165} : ccColor3B{195, 195, 205});
    }

    void PPHudLayer::resetDisplay() {
        m_lastPPText.clear();
        m_lastMetaText.clear();
        m_lastStatus = static_cast<gdpp::core::ChokeHudStatus>(255);
        m_lastCursorPct = -10.f;
        m_deltaActive = false;
        m_deltaTimer = 0.f;
        m_clickFlashTimer = 0.f;
        m_lastAutoplayHolding = false;

        if (m_deltaLabel) {
            m_deltaLabel->setOpacity(0);
            m_deltaLabel->setString("");
        }
        if (m_miniGraph) {
            m_miniGraph->setProgressPct(0.f);
        }
    }

    void PPHudLayer::updateFromSession(float dt) {
        auto& session = gdpp::core::SessionManager::get();
        if (!session.isActive()) {
            return;
        }

        // Drain PP events for animated +PP / -PP pops.
        auto events = session.drainEvents();
        for (auto const& ev : events) {
            if (ev.type == gdpp::core::PPEventType::CleanChokePassed) {
                this->showDeltaPop(ev.deltaPP, true);
            } else if (ev.type == gdpp::core::PPEventType::MissPenaltyApplied) {
                this->showDeltaPop(ev.deltaPP, false);
            }
        }

        // Fade out active delta pop label.
        if (m_deltaActive && m_deltaLabel) {
            m_deltaTimer += dt;
            float t = m_deltaTimer / DELTA_POP_DURATION;
            if (t >= 1.f) {
                m_deltaLabel->setOpacity(0);
                m_deltaActive = false;
            } else {
                m_deltaLabel->setOpacity(static_cast<GLubyte>(255.f * (1.f - t)));
            }
        }

        auto const& st = session.state();
        const bool isAutoplay = (st.mode == gdpp::core::SessionMode::Autoplay);
        const bool isRecBot = (st.mode == gdpp::core::SessionMode::RecordBot);

        if (m_hbToggleBtn) {
            m_hbToggleBtn->setVisible(isAutoplay);
            if (isAutoplay) {
                this->updateHitboxToggleLabel();
            }
        }
        if (isAutoplay) {
            if (st.autoplayHolding && !m_lastAutoplayHolding) {
                m_clickFlashTimer = 0.14f;
            }
            m_lastAutoplayHolding = st.autoplayHolding;
            if (m_clickFlashTimer > 0.f) {
                m_clickFlashTimer = std::max(0.f, m_clickFlashTimer - dt);
            }
        }

        // Update PP / mode text only when displayed string changes.
        if (m_ppLabel) {
            std::string ppText = isAutoplay
                ? "AUTOPLAY (UNRANKED)"
                : (isRecBot
                    ? "REC BOT (SAFE MODE)"
                    : (st.isRated
                        ? fmt::format("{:.1f} / {:.1f} PP", st.currentPP, st.maxPossiblePP)
                        : "UNRATED (0 PP)"));
            if (ppText != m_lastPPText) {
                m_lastPPText = std::move(ppText);
                m_ppLabel->setString(m_lastPPText.c_str());
                if (isAutoplay) m_ppLabel->setColor({145, 225, 255});
                else if (isRecBot) m_ppLabel->setColor({255, 165, 110});
                else m_ppLabel->setColor(st.isRated ? ccColor3B{255, 255, 255} : ccColor3B{200, 206, 218});
            }
        }

        // Update misses + chokes / bot click indicator only when changed.
        if (m_metaLabel) {
            std::string metaText;
            ccColor3B metaColor{215, 224, 238};
            if (isAutoplay) {
                const bool flash = m_clickFlashTimer > 0.f;
                metaText = fmt::format(
                    "BOT: {} | {:.1f}%",
                    flash ? "CLICK!" : (st.autoplayHolding ? "HOLD" : "IDLE"),
                    st.progressPct
                );
                metaColor = flash
                    ? ccColor3B{255, 235, 95}
                    : (st.autoplayHolding ? ccColor3B{115, 255, 160} : ccColor3B{195, 215, 240});
            } else if (isRecBot) {
                metaText = fmt::format(
                    "Clicks: {} | {:.1f}%",
                    st.recordedInputCount,
                    st.progressPct
                );
                metaColor = {255, 220, 185};
            } else if (!st.isRated) {
                metaText = fmt::format("Sim: {:.1f} | Miss: {}", st.currentPP, st.totalNoclipMisses);
                metaColor = {205, 212, 225};
            } else if (st.integrity.isRanked) {
                metaText = fmt::format("Miss: {} | Chokes: {}/{}", st.totalNoclipMisses, st.cleanChokes, st.totalChokes);
            } else {
                metaText = fmt::format("Miss: {} | UNRANKED", st.totalNoclipMisses);
                metaColor = {255, 145, 145};
            }
            if (metaText != m_lastMetaText) {
                m_lastMetaText = std::move(metaText);
                m_metaLabel->setString(m_lastMetaText.c_str());
                m_metaLabel->setColor(metaColor);
            }
        }

        // Update status pill
        if (isAutoplay && m_statusPill) {
            if (m_lastStatus != static_cast<gdpp::core::ChokeHudStatus>(200)) {
                m_lastStatus = static_cast<gdpp::core::ChokeHudStatus>(200);
                m_statusPill->setString("BOT");
                m_statusPill->setColor({145, 225, 255});
            }
        } else if (isRecBot && m_statusPill) {
            if (m_lastStatus != static_cast<gdpp::core::ChokeHudStatus>(201)) {
                m_lastStatus = static_cast<gdpp::core::ChokeHudStatus>(201);
                m_statusPill->setString("REC");
                m_statusPill->setColor({255, 125, 115});
            }
        } else if (m_statusPill && st.chokeHudStatus != m_lastStatus) {
            m_lastStatus = st.chokeHudStatus;
            switch (st.chokeHudStatus) {
                case gdpp::core::ChokeHudStatus::Approaching:
                    m_statusPill->setString("CHOKE AHEAD");
                    m_statusPill->setColor({255, 220, 90});
                    break;
                case gdpp::core::ChokeHudStatus::Cleared:
                    m_statusPill->setString("CLEARED!");
                    m_statusPill->setColor({95, 255, 145});
                    break;
                case gdpp::core::ChokeHudStatus::Missed:
                    m_statusPill->setString("MISSED");
                    m_statusPill->setColor({255, 95, 105});
                    break;
                case gdpp::core::ChokeHudStatus::Clean:
                default:
                    m_statusPill->setString("CLEAN");
                    m_statusPill->setColor({110, 240, 145});
                    break;
            }
        }

        // Throttle cursor redraw to >= 0.25% change for minimal GPU cost at 240+ FPS.
        if (m_miniGraph && std::fabs(st.progressPct - m_lastCursorPct) >= 0.25f) {
            m_lastCursorPct = st.progressPct;
            m_miniGraph->setProgressPct(st.progressPct);
        }
    }

} // namespace gdpp::ui
