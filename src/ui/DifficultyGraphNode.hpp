#pragma once

#include "core/Types.hpp"

#include <Geode/Geode.hpp>
#include <optional>

namespace gdpp::ui {

    enum class GraphStyle : uint8_t {
        Full,
        Compact
    };

    /// @brief Reusable Cocos2d-x difficulty curve renderer for LevelInfoLayer, LevelAnalysisPopup, and Phase 4 HUD.
    class DifficultyGraphNode : public cocos2d::CCNode {
    public:
        static DifficultyGraphNode* create(cocos2d::CCSize size, GraphStyle style = GraphStyle::Full);

        bool init(cocos2d::CCSize size, GraphStyle style);

        void setProfile(std::optional<gdpp::core::LevelDifficultyProfile> profile);

        /// @brief Sets live progress cursor (`0.0f - 100.0f`). Pass `< 0.f` to hide cursor.
        void setProgressPct(float pct);

        /// @brief Maps Star Rating to an osu!-inspired color tier.
        [[nodiscard]] static cocos2d::ccColor3B starRatingColor(float starRating) noexcept;

        /// @brief Maps normalized strain `[0, 1]` to a low -> medium -> high -> extreme RGBA ramp.
        [[nodiscard]] static cocos2d::ccColor4F strainIntensityColor(float normalized01, float alpha) noexcept;

    private:
        void redraw();
        void redrawCursor();

        cocos2d::CCSize m_graphSize{};
        GraphStyle m_style = GraphStyle::Full;
        cocos2d::CCDrawNode* m_drawNode = nullptr;
        cocos2d::CCDrawNode* m_cursorNode = nullptr;
        cocos2d::CCLabelBMFont* m_emptyLabel = nullptr;
        cocos2d::CCNode* m_labelsLayer = nullptr;
        std::optional<gdpp::core::LevelDifficultyProfile> m_profile;
        float m_progressPct = -1.f;
    };

} // namespace gdpp::ui
