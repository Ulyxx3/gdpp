#pragma once

#include "core/TrajectoryPreview.hpp"
#include "core/Types.hpp"

#include <Geode/Geode.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace gdpp::ui {

    /// @brief Interactive 2D software-clipped viewport rendering real level hitboxes (blue/cyan/red),
    /// orbs/pads/portals, yellow trajectory curve (red + death X on crash), clickable input nodes,
    /// pan/zoom, and a bottom 0%-100% progress scrubber bar.
    /// Strict touch isolation: ignores any touch outside its own bounding rect so popup buttons stay clickable.
    class TrajectoryCanvasNode : public cocos2d::CCLayer {
    public:
        using SelectCallback = std::function<void(std::optional<size_t> index)>;
        using DragInputCallback = std::function<void(size_t index, uint32_t newTick, bool finished)>;
        using AddAtTickCallback = std::function<void(uint32_t tick)>;
        using ViewChangedCallback = std::function<void(float cameraX, uint32_t centerTick)>;

        static TrajectoryCanvasNode* create(cocos2d::CCSize size);
        bool init(cocos2d::CCSize size);

        void onEnter() override;
        void onExit() override;

        bool ccTouchBegan(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
        void ccTouchMoved(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
        void ccTouchEnded(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
        void ccTouchCancelled(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;

        void setSnapshot(gdpp::core::LevelVisualSnapshot const* snapshot);
        void setPreview(gdpp::core::PreviewTrajectoryResult const& preview);
        void setInputsAndActions(
            std::vector<gdpp::core::TickInput> const& inputs,
            std::vector<gdpp::core::ActionWindow> const& actions
        );

        void setSelectedInput(std::optional<size_t> index);
        void setZoom(float zoom);
        void scrollToX(float worldX);
        void scrollToProgress(float progress01);

        [[nodiscard]] float zoom() const noexcept { return m_zoom; }
        [[nodiscard]] float cameraX() const noexcept { return m_cameraX; }
        [[nodiscard]] uint32_t centerTick() const;
        [[nodiscard]] float levelEndX() const noexcept { return m_levelEndX; }

        void setCallbacks(
            SelectCallback onSelect,
            DragInputCallback onDragInput,
            AddAtTickCallback onAddAtTick,
            ViewChangedCallback onViewChanged = nullptr
        );

        void redraw();

    private:
        enum class DragMode : uint8_t {
            None,
            Pan,
            Scrub,
            DragMarker
        };

        [[nodiscard]] cocos2d::CCPoint worldToCanvas(float wx, float wy) const noexcept;
        [[nodiscard]] cocos2d::CCPoint canvasToWorld(cocos2d::CCPoint pt) const noexcept;
        [[nodiscard]] uint32_t tickForWorldX(float wx) const noexcept;
        [[nodiscard]] std::optional<cocos2d::CCPoint> samplePosForTick(uint32_t tick) const noexcept;
        [[nodiscard]] std::optional<size_t> hitTestMarker(cocos2d::CCPoint localPt) const noexcept;
        [[nodiscard]] uint16_t windowTicksForInput(gdpp::core::TickInput const& inp) const noexcept;
        void clampCamera() noexcept;
        void applyScrubAt(float localX);

        cocos2d::CCSize m_size{414.f, 146.f};
        cocos2d::CCDrawNode* m_drawNode = nullptr;

        gdpp::core::LevelVisualSnapshot const* m_snapshot = nullptr;
        gdpp::core::PreviewTrajectoryResult m_preview;
        std::vector<gdpp::core::TickInput> m_inputs;
        std::vector<gdpp::core::ActionWindow> m_actions;

        float m_levelEndX = 1000.f;
        float m_cameraX = 200.f;
        float m_cameraY = 105.f;
        float m_zoom = 1.0f;
        std::optional<size_t> m_selectedIdx;

        DragMode m_dragMode = DragMode::None;
        cocos2d::CCPoint m_touchStartLocal{};
        cocos2d::CCPoint m_touchLastLocal{};
        float m_dragStartCamX = 0.f;
        float m_dragStartCamY = 0.f;
        uint32_t m_dragStartTick = 0;
        bool m_dragMoved = false;

        SelectCallback m_onSelect;
        DragInputCallback m_onDragInput;
        AddAtTickCallback m_onAddAtTick;
        ViewChangedCallback m_onViewChanged;
    };

} // namespace gdpp::ui
