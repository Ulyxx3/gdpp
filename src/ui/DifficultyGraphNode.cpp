#include "DifficultyGraphNode.hpp"

#include <algorithm>
#include <array>
#include <cmath>

using namespace geode::prelude;

namespace gdpp::ui {

    DifficultyGraphNode* DifficultyGraphNode::create(CCSize size, GraphStyle style) {
        auto* ret = new DifficultyGraphNode();
        if (ret && ret->init(size, style)) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    bool DifficultyGraphNode::init(CCSize size, GraphStyle style) {
        if (!CCNode::init()) {
            return false;
        }

        m_graphSize = size;
        m_style = style;
        this->setContentSize(size);
        this->setAnchorPoint({0.5f, 0.5f});

        m_drawNode = CCDrawNode::create();
        m_drawNode->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
        m_drawNode->m_bUseArea = false;
        this->addChild(m_drawNode, 1);

        m_cursorNode = CCDrawNode::create();
        m_cursorNode->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
        m_cursorNode->m_bUseArea = false;
        this->addChild(m_cursorNode, 3);

        m_labelsLayer = CCNode::create();
        m_labelsLayer->setContentSize(size);
        this->addChild(m_labelsLayer, 2);

        m_emptyLabel = CCLabelBMFont::create(
            style == GraphStyle::Full ? "Not scanned yet" : "Unscanned",
            "chatFont.fnt"
        );
        m_emptyLabel->setColor({200, 200, 210});
        m_emptyLabel->setOpacity(185);
        m_emptyLabel->setScale(style == GraphStyle::Full ? 0.65f : 0.36f);
        m_emptyLabel->setPosition({size.width * 0.5f, size.height * 0.5f});
        this->addChild(m_emptyLabel, 4);

        this->redraw();
        return true;
    }

    void DifficultyGraphNode::setProfile(std::optional<gdpp::core::LevelDifficultyProfile> profile) {
        m_profile = std::move(profile);
        this->redraw();
        this->redrawCursor();
    }

    void DifficultyGraphNode::setProgressPct(float pct) {
        m_progressPct = pct;
        this->redrawCursor();
    }

    ccColor3B DifficultyGraphNode::starRatingColor(float starRating) noexcept {
        if (starRating <= 0.f)  return {180, 185, 195}; // Unscanned / Auto
        if (starRating < 2.5f)  return {102, 204, 255}; // Easy (cyan)
        if (starRating < 4.5f)  return {120, 235, 140}; // Normal / Medium (green)
        if (starRating < 6.5f)  return {255, 220, 90};  // Hard (gold)
        if (starRating < 8.5f)  return {255, 130, 80};  // Insane (orange)
        if (starRating < 11.f)  return {255, 72, 120};  // Extreme (crimson/pink)
        return {205, 120, 255};                         // Top / Mythic (violet)
    }

    ccColor4F DifficultyGraphNode::strainIntensityColor(float normalized01, float alpha) noexcept {
        float t = std::clamp(normalized01, 0.f, 1.f);
        // Smooth ramp: cyan -> green -> gold -> orange-red -> magenta-violet
        if (t < 0.25f) {
            float u = t / 0.25f;
            return {0.25f + 0.15f * u, 0.78f + 0.12f * u, 0.95f - 0.35f * u, alpha};
        }
        if (t < 0.50f) {
            float u = (t - 0.25f) / 0.25f;
            return {0.40f + 0.58f * u, 0.90f - 0.08f * u, 0.60f - 0.42f * u, alpha};
        }
        if (t < 0.75f) {
            float u = (t - 0.50f) / 0.25f;
            return {0.98f, 0.82f - 0.48f * u, 0.18f + 0.08f * u, alpha};
        }
        float u = (t - 0.75f) / 0.25f;
        return {0.98f - 0.14f * u, 0.34f - 0.12f * u, 0.26f + 0.62f * u, alpha};
    }

    void DifficultyGraphNode::redraw() {
        if (!m_drawNode || !m_labelsLayer || !m_emptyLabel) {
            return;
        }

        m_drawNode->clear();
        m_labelsLayer->removeAllChildren();

        const float w = m_graphSize.width;
        const float h = m_graphSize.height;
        const float padX = (m_style == GraphStyle::Full) ? 8.f : 2.f;
        const float padBottom = (m_style == GraphStyle::Full) ? 14.f : 2.f;
        const float padTop = (m_style == GraphStyle::Full) ? 10.f : 3.f;
        const float plotW = std::max(1.f, w - padX * 2.f);
        const float plotH = std::max(1.f, h - padBottom - padTop);

        // Dark translucent backdrop & border
        std::array<CCPoint, 4> bgVerts = {
            CCPoint{0.f, 0.f},
            CCPoint{0.f, h},
            CCPoint{w, h},
            CCPoint{w, 0.f}
        };
        m_drawNode->drawPolygon(
            bgVerts.data(),
            bgVerts.size(),
            {0.06f, 0.07f, 0.11f, m_style == GraphStyle::Full ? 0.86f : 0.72f},
            m_style == GraphStyle::Full ? 0.8f : 0.5f,
            {0.35f, 0.40f, 0.55f, 0.65f}
        );

        const bool hasCurve = m_profile.has_value() && !m_profile->curve.empty();
        m_emptyLabel->setVisible(!hasCurve);
        if (!hasCurve) {
            return;
        }

        auto const& curve = m_profile->curve;
        const size_t n = curve.size();
        float maxStrain = 0.f;
        for (auto const& b : curve) {
            maxStrain = std::max(maxStrain, b.strain);
        }
        const float normDenom = (maxStrain > 1e-4f) ? maxStrain : 1.f;

        // Horizontal reference grid lines in Full mode
        if (m_style == GraphStyle::Full) {
            for (int g = 1; g <= 3; ++g) {
                float gy = padBottom + plotH * (static_cast<float>(g) / 4.f);
                m_drawNode->drawSegment(
                    {padX, gy}, {padX + plotW, gy}, 0.35f,
                    {1.f, 1.f, 1.f, 0.10f}
                );
            }
        }

        // Spam-section translucent bands (behind the curve fill)
        if (m_style == GraphStyle::Full) {
            for (size_t i = 0; i < n; ++i) {
                if (!curve[i].isSpamSection) continue;
                float x0 = padX + (static_cast<float>(i) / static_cast<float>(n)) * plotW;
                float x1 = padX + (static_cast<float>(i + 1) / static_cast<float>(n)) * plotW;
                std::array<CCPoint, 4> band = {
                    CCPoint{x0, padBottom},
                    CCPoint{x0, padBottom + plotH},
                    CCPoint{x1, padBottom + plotH},
                    CCPoint{x1, padBottom}
                };
                m_drawNode->drawPolygon(band.data(), band.size(), {0.72f, 0.32f, 0.96f, 0.16f}, 0.f, {0.f, 0.f, 0.f, 0.f});
            }
        }

        // Filled curve segments with intensity color ramp + bright stroke
        auto pointX = [&](size_t i) -> float {
            if (n <= 1) return padX + plotW * 0.5f;
            return padX + (static_cast<float>(i) / static_cast<float>(n - 1)) * plotW;
        };
        auto pointY = [&](size_t i) -> float {
            float norm = std::clamp(curve[i].strain / normDenom, 0.f, 1.f);
            return padBottom + norm * plotH;
        };

        for (size_t i = 0; i + 1 < n; ++i) {
            float x0 = pointX(i);
            float y0 = pointY(i);
            float x1 = pointX(i + 1);
            float y1 = pointY(i + 1);
            float midNorm = 0.5f * (curve[i].strain + curve[i + 1].strain) / normDenom;

            std::array<CCPoint, 4> quad = {
                CCPoint{x0, padBottom},
                CCPoint{x0, y0},
                CCPoint{x1, y1},
                CCPoint{x1, padBottom}
            };
            m_drawNode->drawPolygon(
                quad.data(),
                quad.size(),
                strainIntensityColor(midNorm, m_style == GraphStyle::Full ? 0.55f : 0.45f),
                0.f,
                {0.f, 0.f, 0.f, 0.f}
            );

            m_drawNode->drawSegment(
                {x0, y0}, {x1, y1},
                m_style == GraphStyle::Full ? 1.15f : 0.75f,
                strainIntensityColor(midNorm, 0.95f)
            );
        }

        // Choke-point vertical markers and glowing peak dots
        for (auto const& cp : m_profile->chokePoints) {
            float frac = std::clamp(cp.progressPct / 100.f, 0.f, 1.f);
            float cx = padX + frac * plotW;
            float norm = std::clamp(cp.peakStrain / normDenom, 0.f, 1.f);
            float cy = padBottom + norm * plotH;

            if (m_style == GraphStyle::Full) {
                m_drawNode->drawSegment(
                    {cx, padBottom}, {cx, cy}, 0.5f,
                    {1.f, 0.25f, 0.35f, 0.42f}
                );
                m_drawNode->drawDot({cx, cy}, 2.6f, {1.f, 0.20f, 0.30f, 0.95f});
                m_drawNode->drawDot({cx, cy}, 1.2f, {1.f, 0.92f, 0.92f, 1.f});
            } else {
                m_drawNode->drawDot({cx, cy}, 1.4f, {1.f, 0.25f, 0.35f, 0.9f});
            }
        }

        // Axis labels in Full mode
        if (m_style == GraphStyle::Full) {
            auto addAxisLabel = [&](const char* text, CCPoint pos, CCPoint anchor, ccColor3B color = {195, 200, 215}) {
                auto* lbl = CCLabelBMFont::create(text, "chatFont.fnt");
                lbl->setScale(0.42f);
                lbl->setColor(color);
                lbl->setAnchorPoint(anchor);
                lbl->setPosition(pos);
                m_labelsLayer->addChild(lbl);
            };

            addAxisLabel("0%", {padX, 2.f}, {0.f, 0.f});
            addAxisLabel("50%", {padX + plotW * 0.5f, 2.f}, {0.5f, 0.f});
            addAxisLabel("100%", {padX + plotW, 2.f}, {1.f, 0.f});

            std::string peakStr = fmt::format("Peak {:.1f}", m_profile->peakStrain);
            addAxisLabel(peakStr.c_str(), {padX, h - 2.f}, {0.f, 1.f}, starRatingColor(m_profile->starRating));

            if (m_profile->spamBucketCount > 0) {
                addAxisLabel("Spam", {padX + plotW, h - 2.f}, {1.f, 1.f}, {205, 130, 255});
            }
        }
    }

    void DifficultyGraphNode::redrawCursor() {
        if (!m_cursorNode) {
            return;
        }
        m_cursorNode->clear();
        if (m_progressPct < 0.f) {
            return;
        }

        const float w = m_graphSize.width;
        const float h = m_graphSize.height;
        const float padX = (m_style == GraphStyle::Full) ? 8.f : 2.f;
        const float padBottom = (m_style == GraphStyle::Full) ? 14.f : 2.f;
        const float padTop = (m_style == GraphStyle::Full) ? 10.f : 3.f;
        const float plotW = std::max(1.f, w - padX * 2.f);
        const float plotH = std::max(1.f, h - padBottom - padTop);

        float frac = std::clamp(m_progressPct / 100.f, 0.f, 1.f);
        float cx = padX + frac * plotW;

        m_cursorNode->drawSegment({cx, padBottom}, {cx, padBottom + plotH}, 0.85f, {1.f, 1.f, 1.f, 0.9f});
        m_cursorNode->drawDot({cx, padBottom + plotH}, m_style == GraphStyle::Full ? 2.4f : 1.5f, {1.f, 1.f, 1.f, 1.f});
    }

} // namespace gdpp::ui
