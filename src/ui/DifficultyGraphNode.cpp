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
        const bool isFull = (m_style == GraphStyle::Full);
        const float padX = isFull ? 8.f : 3.f;
        const float padBottom = isFull ? 14.f : 3.f;
        const float padTop = isFull ? 12.f : 4.f;
        const float plotW = std::max(1.f, w - padX * 2.f);
        const float plotH = std::max(1.f, h - padBottom - padTop);
        const float yMin = padBottom;
        const float yMax = padBottom + plotH;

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
            {0.06f, 0.07f, 0.11f, isFull ? 0.86f : 0.74f},
            isFull ? 0.8f : 0.5f,
            {0.35f, 0.40f, 0.55f, 0.65f}
        );

        const bool hasCurve = m_profile.has_value() && !m_profile->curve.empty();
        m_emptyLabel->setVisible(!hasCurve);
        if (!hasCurve) {
            return;
        }

        auto const& curve = m_profile->curve;
        float maxStrain = 0.f;
        for (auto const& b : curve) {
            maxStrain = std::max(maxStrain, b.strain);
        }
        const float normDenom = (maxStrain > 1e-4f) ? maxStrain : 1.f;

        // Horizontal reference grid lines in Full mode
        if (isFull) {
            for (int g = 1; g <= 3; ++g) {
                float gy = padBottom + plotH * (static_cast<float>(g) / 4.f);
                m_drawNode->drawSegment(
                    {padX, gy}, {padX + plotW, gy}, 0.35f,
                    {1.f, 1.f, 1.f, 0.10f}
                );
            }
        }

        // Build display samples:
        // - Compact mode downsamples to 28 smoothed bins so the mini curve stays crisp and low-noise.
        // - Full mode plots all buckets directly.
        std::vector<float> samples;
        if (!isFull && curve.size() > 28u) {
            constexpr size_t BINS = 28u;
            samples.assign(BINS, 0.f);
            for (size_t bin = 0; bin < BINS; ++bin) {
                size_t lo = (bin * curve.size()) / BINS;
                size_t hi = std::max(lo + 1u, ((bin + 1u) * curve.size()) / BINS);
                hi = std::min(hi, curve.size());
                float sum = 0.f;
                float peak = 0.f;
                for (size_t k = lo; k < hi; ++k) {
                    sum += curve[k].strain;
                    peak = std::max(peak, curve[k].strain);
                }
                float avg = sum / static_cast<float>(std::max<size_t>(1u, hi - lo));
                samples[bin] = 0.65f * avg + 0.35f * peak;
            }
            // Gentle [0.25, 0.5, 0.25] smoothing pass for clean silhouette
            std::vector<float> smoothed = samples;
            for (size_t i = 1; i + 1 < BINS; ++i) {
                smoothed[i] = 0.25f * samples[i - 1] + 0.50f * samples[i] + 0.25f * samples[i + 1];
            }
            samples = std::move(smoothed);
        } else {
            samples.reserve(curve.size());
            for (auto const& b : curve) {
                samples.push_back(b.strain);
            }
        }

        const size_t n = samples.size();
        const float maxBarTop = yMax - (isFull ? 3.5f : 1.5f);
        const float strokePad = isFull ? 1.5f : 1.0f;

        auto sampleX = [&](size_t i) -> float {
            if (n <= 1) return padX + plotW * 0.5f;
            return padX + (static_cast<float>(i) / static_cast<float>(n - 1)) * plotW;
        };
        auto sampleY = [&](float val) -> float {
            float norm = std::clamp(val / normDenom, 0.f, 1.f);
            return std::clamp(yMin + norm * (maxBarTop - yMin), yMin, maxBarTop);
        };

        // Strictly axis-aligned vertical bars (zero acute-angle polygon miter extrusion outside box!)
        const float barW = plotW / static_cast<float>(std::max<size_t>(1u, n));
        for (size_t i = 0; i < n; ++i) {
            float x0 = padX + static_cast<float>(i) * barW;
            float x1 = std::min(padX + plotW, x0 + barW);
            float yt = sampleY(samples[i]);
            if (yt <= yMin + 0.3f) continue;

            float norm = std::clamp(samples[i] / normDenom, 0.f, 1.f);
            std::array<CCPoint, 4> bar = {
                CCPoint{x0, yMin},
                CCPoint{x0, yt},
                CCPoint{x1, yt},
                CCPoint{x1, yMin}
            };
            m_drawNode->drawPolygon(
                bar.data(),
                bar.size(),
                strainIntensityColor(norm, isFull ? 0.52f : 0.48f),
                0.f,
                {0.f, 0.f, 0.f, 0.f}
            );
        }

        // Clamped top stroke polyline (stays strictly inside [yMin, maxBarTop])
        for (size_t i = 0; i + 1 < n; ++i) {
            float x0 = sampleX(i);
            float y0 = std::clamp(sampleY(samples[i]), yMin + strokePad * 0.5f, maxBarTop);
            float x1 = sampleX(i + 1);
            float y1 = std::clamp(sampleY(samples[i + 1]), yMin + strokePad * 0.5f, maxBarTop);
            float midNorm = std::clamp(0.5f * (samples[i] + samples[i + 1]) / normDenom, 0.f, 1.f);

            m_drawNode->drawSegment(
                {x0, y0}, {x1, y1},
                isFull ? 1.0f : 0.72f,
                strainIntensityColor(midNorm, 0.96f)
            );
        }

        // Choke-point dots strictly clamped inside inner plot bounds (Full mode only for clean mini graph)
        if (isFull) {
            for (auto const& cp : m_profile->chokePoints) {
                float frac = std::clamp(cp.progressPct / 100.f, 0.f, 1.f);
                float cx = std::clamp(padX + frac * plotW, padX + 2.5f, padX + plotW - 2.5f);
                float cy = std::clamp(sampleY(cp.peakStrain), yMin + 2.5f, maxBarTop - 0.5f);

                m_drawNode->drawSegment(
                    {cx, yMin}, {cx, cy}, 0.45f,
                    {1.f, 0.28f, 0.36f, 0.35f}
                );
                m_drawNode->drawDot({cx, cy}, 2.3f, {1.f, 0.22f, 0.32f, 0.95f});
                m_drawNode->drawDot({cx, cy}, 1.0f, {1.f, 0.92f, 0.92f, 1.f});
            }

            // Axis labels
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
            addAxisLabel("Gap-Only", {padX + plotW, h - 2.f}, {1.f, 1.f}, {175, 200, 230});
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
