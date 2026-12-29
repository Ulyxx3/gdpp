#include "TrajectoryCanvasNode.hpp"

#include <algorithm>
#include <array>
#include <cmath>

using namespace geode::prelude;

namespace gdpp::ui {

    namespace {
        constexpr float SCRUB_HEIGHT = 18.f;
        constexpr float MIN_ZOOM = 0.40f;
        constexpr float MAX_ZOOM = 2.50f;
        constexpr float BASE_PIXELS_PER_WORLD_UNIT = 0.85f;
        constexpr float MARKER_HIT_RADIUS = 11.f;
        constexpr int TOUCH_PRIORITY = -510;

        void drawClippedRect(
            CCDrawNode* node,
            float x0, float y0, float x1, float y1,
            float viewMinX, float viewMinY, float viewMaxX, float viewMaxY,
            ccColor4F const& fill,
            float borderW,
            ccColor4F const& border
        ) {
            float cx0 = std::clamp(x0, viewMinX, viewMaxX);
            float cy0 = std::clamp(y0, viewMinY, viewMaxY);
            float cx1 = std::clamp(x1, viewMinX, viewMaxX);
            float cy1 = std::clamp(y1, viewMinY, viewMaxY);
            if (cx1 - cx0 < 0.4f || cy1 - cy0 < 0.4f) return;
            std::array<CCPoint, 4> v = {
                CCPoint{cx0, cy0},
                CCPoint{cx0, cy1},
                CCPoint{cx1, cy1},
                CCPoint{cx1, cy0}
            };
            node->drawPolygon(v.data(), v.size(), fill, borderW, border);
        }

        bool insideView(CCPoint pt, float minX, float minY, float maxX, float maxY) noexcept {
            return pt.x >= minX && pt.x <= maxX && pt.y >= minY && pt.y <= maxY;
        }
    } // namespace

    TrajectoryCanvasNode* TrajectoryCanvasNode::create(CCSize size) {
        auto* ret = new TrajectoryCanvasNode();
        if (ret && ret->init(size)) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    bool TrajectoryCanvasNode::init(CCSize size) {
        if (!CCLayer::init()) {
            return false;
        }

        m_size = size;
        this->setContentSize(size);
        this->ignoreAnchorPointForPosition(false);
        this->setAnchorPoint({0.5f, 0.5f});
        this->setTouchEnabled(true);
        this->setTouchMode(kCCTouchesOneByOne);

        m_drawNode = CCDrawNode::create();
        m_drawNode->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
        m_drawNode->m_bUseArea = false;
        this->addChild(m_drawNode, 1);

        this->redraw();
        return true;
    }

    void TrajectoryCanvasNode::onEnter() {
        CCLayer::onEnter();
        if (auto* td = CCDirector::sharedDirector()->getTouchDispatcher()) {
            td->removeDelegate(this);
            td->addTargetedDelegate(this, TOUCH_PRIORITY, true);
        }
    }

    void TrajectoryCanvasNode::onExit() {
        if (auto* td = CCDirector::sharedDirector()->getTouchDispatcher()) {
            td->removeDelegate(this);
        }
        CCLayer::onExit();
    }

    void TrajectoryCanvasNode::setCallbacks(
        SelectCallback onSelect,
        DragInputCallback onDragInput,
        AddAtTickCallback onAddAtTick,
        ViewChangedCallback onViewChanged
    ) {
        m_onSelect = std::move(onSelect);
        m_onDragInput = std::move(onDragInput);
        m_onAddAtTick = std::move(onAddAtTick);
        m_onViewChanged = std::move(onViewChanged);
    }

    void TrajectoryCanvasNode::setSnapshot(gdpp::core::LevelVisualSnapshot const* snapshot) {
        m_snapshot = snapshot;
        if (snapshot && snapshot->levelEndX > 50.f) {
            m_levelEndX = snapshot->levelEndX;
        }
        this->clampCamera();
        this->redraw();
    }

    void TrajectoryCanvasNode::setPreview(gdpp::core::PreviewTrajectoryResult const& preview) {
        m_preview = preview;
        if (!m_preview.samples.empty()) {
            float lastX = m_preview.samples.back().x;
            if (lastX > m_levelEndX) {
                m_levelEndX = lastX;
            }
        }
        this->redraw();
    }

    void TrajectoryCanvasNode::setInputsAndActions(
        std::vector<gdpp::core::TickInput> const& inputs,
        std::vector<gdpp::core::ActionWindow> const& actions
    ) {
        m_inputs = inputs;
        m_actions = actions;
        this->redraw();
    }

    void TrajectoryCanvasNode::setSelectedInput(std::optional<size_t> index) {
        m_selectedIdx = index;
        this->redraw();
    }

    void TrajectoryCanvasNode::setZoom(float zoom) {
        m_zoom = std::clamp(zoom, MIN_ZOOM, MAX_ZOOM);
        this->clampCamera();
        this->redraw();
    }

    void TrajectoryCanvasNode::scrollToX(float worldX) {
        m_cameraX = worldX;
        this->clampCamera();
        this->redraw();
        if (m_onViewChanged) {
            m_onViewChanged(m_cameraX, this->centerTick());
        }
    }

    void TrajectoryCanvasNode::scrollToProgress(float progress01) {
        this->scrollToX(std::clamp(progress01, 0.f, 1.f) * std::max(1.f, m_levelEndX));
    }

    void TrajectoryCanvasNode::clampCamera() noexcept {
        m_cameraX = std::clamp(m_cameraX, 0.f, std::max(200.f, m_levelEndX));
        m_cameraY = std::clamp(m_cameraY, 20.f, 1800.f);
    }

    CCPoint TrajectoryCanvasNode::worldToCanvas(float wx, float wy) const noexcept {
        const float scale = BASE_PIXELS_PER_WORLD_UNIT * m_zoom;
        const float viewH = m_size.height - SCRUB_HEIGHT;
        const float cx = m_size.width * 0.5f + (wx - m_cameraX) * scale;
        const float cy = SCRUB_HEIGHT + viewH * 0.48f + (wy - m_cameraY) * scale;
        return {cx, cy};
    }

    CCPoint TrajectoryCanvasNode::canvasToWorld(CCPoint pt) const noexcept {
        const float scale = BASE_PIXELS_PER_WORLD_UNIT * m_zoom;
        const float viewH = m_size.height - SCRUB_HEIGHT;
        const float wx = m_cameraX + (pt.x - m_size.width * 0.5f) / scale;
        const float wy = m_cameraY + (pt.y - (SCRUB_HEIGHT + viewH * 0.48f)) / scale;
        return {wx, wy};
    }

    uint32_t TrajectoryCanvasNode::tickForWorldX(float wx) const noexcept {
        auto const& samples = m_preview.samples;
        if (samples.empty()) {
            return static_cast<uint32_t>(std::max(0.f, wx / (311.58f / 240.f)));
        }
        size_t bestIdx = 0;
        float bestDist = std::fabs(samples[0].x - wx);
        for (size_t i = 1; i < samples.size(); ++i) {
            float d = std::fabs(samples[i].x - wx);
            if (d < bestDist) {
                bestDist = d;
                bestIdx = i;
            }
        }
        return samples[bestIdx].tick;
    }

    uint32_t TrajectoryCanvasNode::centerTick() const {
        return this->tickForWorldX(m_cameraX);
    }

    std::optional<CCPoint> TrajectoryCanvasNode::samplePosForTick(uint32_t tick) const noexcept {
        auto const& samples = m_preview.samples;
        if (samples.empty()) return std::nullopt;
        auto it = std::lower_bound(
            samples.begin(), samples.end(), tick,
            [](gdpp::core::TrajectorySample const& s, uint32_t t) { return s.tick < t; }
        );
        if (it == samples.end()) {
            return this->worldToCanvas(samples.back().x, samples.back().y);
        }
        if (it == samples.begin()) {
            return this->worldToCanvas(it->x, it->y);
        }
        auto prev = std::prev(it);
        const float span = static_cast<float>(std::max<uint32_t>(1u, it->tick - prev->tick));
        const float t = std::clamp(static_cast<float>(tick - prev->tick) / span, 0.f, 1.f);
        const float wx = prev->x + (it->x - prev->x) * t;
        const float wy = prev->y + (it->y - prev->y) * t;
        return this->worldToCanvas(wx, wy);
    }

    uint16_t TrajectoryCanvasNode::windowTicksForInput(gdpp::core::TickInput const& inp) const noexcept {
        for (auto const& aw : m_actions) {
            if (aw.tick == inp.tick && aw.isPress == inp.isPress) {
                return aw.windowTicks;
            }
        }
        return 0;
    }

    std::optional<size_t> TrajectoryCanvasNode::hitTestMarker(CCPoint localPt) const noexcept {
        std::optional<size_t> best;
        float bestD2 = MARKER_HIT_RADIUS * MARKER_HIT_RADIUS;
        for (size_t i = 0; i < m_inputs.size(); ++i) {
            auto pos = this->samplePosForTick(m_inputs[i].tick);
            if (!pos.has_value()) continue;
            if (pos->x < 0.f || pos->x > m_size.width || pos->y < SCRUB_HEIGHT || pos->y > m_size.height) {
                continue;
            }
            float dx = pos->x - localPt.x;
            float dy = pos->y - localPt.y;
            float d2 = dx * dx + dy * dy;
            if (d2 <= bestD2) {
                bestD2 = d2;
                best = i;
            }
        }
        return best;
    }

    void TrajectoryCanvasNode::applyScrubAt(float localX) {
        float t = std::clamp(localX / std::max(1.f, m_size.width), 0.f, 1.f);
        m_cameraX = t * std::max(1.f, m_levelEndX);
        this->clampCamera();
        this->redraw();
        if (m_onViewChanged) {
            m_onViewChanged(m_cameraX, this->centerTick());
        }
    }

    bool TrajectoryCanvasNode::ccTouchBegan(CCTouch* touch, CCEvent* /*event*/) {
        if (!touch || !geode::cocos::nodeIsVisible(this)) {
            return false;
        }
        CCPoint local = this->convertTouchToNodeSpace(touch);
        // STRICT touch isolation: ignore every touch outside our clipped canvas rectangle.
        if (local.x < 0.f || local.x > m_size.width || local.y < 0.f || local.y > m_size.height) {
            return false;
        }

        m_touchStartLocal = local;
        m_touchLastLocal = local;
        m_dragMoved = false;

        if (local.y <= SCRUB_HEIGHT) {
            m_dragMode = DragMode::Scrub;
            this->applyScrubAt(local.x);
            return true;
        }

        if (auto hit = this->hitTestMarker(local); hit.has_value()) {
            m_selectedIdx = *hit;
            m_dragStartTick = m_inputs[*hit].tick;
            m_dragMode = DragMode::DragMarker;
            if (m_onSelect) m_onSelect(m_selectedIdx);
            this->redraw();
            return true;
        }

        m_dragMode = DragMode::Pan;
        m_dragStartCamX = m_cameraX;
        m_dragStartCamY = m_cameraY;
        return true;
    }

    void TrajectoryCanvasNode::ccTouchMoved(CCTouch* touch, CCEvent* /*event*/) {
        if (!touch || m_dragMode == DragMode::None) return;
        CCPoint local = this->convertTouchToNodeSpace(touch);
        float dist = ccpDistance(local, m_touchStartLocal);
        if (dist > 4.f) {
            m_dragMoved = true;
        }

        if (m_dragMode == DragMode::Scrub) {
            this->applyScrubAt(local.x);
        } else if (m_dragMode == DragMode::Pan) {
            const float scale = BASE_PIXELS_PER_WORLD_UNIT * m_zoom;
            m_cameraX = m_dragStartCamX - (local.x - m_touchStartLocal.x) / scale;
            m_cameraY = m_dragStartCamY - (local.y - m_touchStartLocal.y) / scale;
            this->clampCamera();
            this->redraw();
            if (m_onViewChanged) {
                m_onViewChanged(m_cameraX, this->centerTick());
            }
        } else if (m_dragMode == DragMode::DragMarker && m_selectedIdx.has_value() && m_dragMoved) {
            const float scale = BASE_PIXELS_PER_WORLD_UNIT * m_zoom;
            const float deltaWorldX = (local.x - m_touchStartLocal.x) / scale;
            const int32_t deltaTicks = static_cast<int32_t>(std::round(deltaWorldX / (311.58f / 240.f)));
            const uint32_t newTick = static_cast<uint32_t>(
                std::max<int64_t>(0, static_cast<int64_t>(m_dragStartTick) + deltaTicks)
            );
            if (m_onDragInput) {
                m_onDragInput(*m_selectedIdx, newTick, false);
            }
        }
        m_touchLastLocal = local;
    }

    void TrajectoryCanvasNode::ccTouchEnded(CCTouch* touch, CCEvent* /*event*/) {
        if (m_dragMode == DragMode::DragMarker && m_selectedIdx.has_value() && m_dragMoved && touch) {
            CCPoint local = this->convertTouchToNodeSpace(touch);
            const float scale = BASE_PIXELS_PER_WORLD_UNIT * m_zoom;
            const float deltaWorldX = (local.x - m_touchStartLocal.x) / scale;
            const int32_t deltaTicks = static_cast<int32_t>(std::round(deltaWorldX / (311.58f / 240.f)));
            const uint32_t newTick = static_cast<uint32_t>(
                std::max<int64_t>(0, static_cast<int64_t>(m_dragStartTick) + deltaTicks)
            );
            if (m_onDragInput) {
                m_onDragInput(*m_selectedIdx, newTick, true);
            }
        } else if (m_dragMode == DragMode::Pan && !m_dragMoved && touch) {
            // Short tap inside viewport -> add a click right at that X/tick!
            CCPoint local = this->convertTouchToNodeSpace(touch);
            if (local.y > SCRUB_HEIGHT && m_onAddAtTick) {
                CCPoint world = this->canvasToWorld(local);
                m_onAddAtTick(this->tickForWorldX(world.x));
            }
        }
        m_dragMode = DragMode::None;
        m_dragMoved = false;
    }

    void TrajectoryCanvasNode::ccTouchCancelled(CCTouch* /*touch*/, CCEvent* /*event*/) {
        m_dragMode = DragMode::None;
        m_dragMoved = false;
    }

    void TrajectoryCanvasNode::redraw() {
        if (!m_drawNode) return;
        m_drawNode->clear();

        const float vx0 = 1.f;
        const float vy0 = SCRUB_HEIGHT + 1.f;
        const float vx1 = m_size.width - 1.f;
        const float vy1 = m_size.height - 1.f;

        // 1. Dark viewport background + border
        std::array<CCPoint, 4> bg = {
            CCPoint{0.f, SCRUB_HEIGHT},
            CCPoint{0.f, m_size.height},
            CCPoint{m_size.width, m_size.height},
            CCPoint{m_size.width, SCRUB_HEIGHT}
        };
        m_drawNode->drawPolygon(bg.data(), bg.size(), {0.04f, 0.055f, 0.095f, 0.96f}, 0.75f, {0.35f, 0.45f, 0.65f, 0.85f});

        // 2. Faint 30-unit world grid + ground line (y=0)
        const float scale = BASE_PIXELS_PER_WORLD_UNIT * m_zoom;
        const float worldLeft = this->canvasToWorld({vx0, vy0}).x;
        const float worldRight = this->canvasToWorld({vx1, vy0}).x;
        const float worldBottom = this->canvasToWorld({vx0, vy0}).y;
        const float worldTop = this->canvasToWorld({vx0, vy1}).y;

        if (scale >= 0.45f) {
            const float startGridX = std::floor(worldLeft / 60.f) * 60.f;
            for (float gx = startGridX; gx <= worldRight; gx += 60.f) {
                float sx = this->worldToCanvas(gx, 0.f).x;
                if (sx >= vx0 && sx <= vx1) {
                    m_drawNode->drawSegment({sx, vy0}, {sx, vy1}, 0.25f, {0.22f, 0.28f, 0.40f, 0.22f});
                }
            }
            const float startGridY = std::floor(worldBottom / 60.f) * 60.f;
            for (float gy = startGridY; gy <= worldTop; gy += 60.f) {
                float sy = this->worldToCanvas(0.f, gy).y;
                if (sy >= vy0 && sy <= vy1) {
                    m_drawNode->drawSegment({vx0, sy}, {vx1, sy}, 0.25f, {0.22f, 0.28f, 0.40f, 0.22f});
                }
            }
        }
        float groundY = this->worldToCanvas(0.f, 0.f).y;
        if (groundY >= vy0 && groundY <= vy1) {
            m_drawNode->drawSegment({vx0, groundY}, {vx1, groundY}, 0.8f, {0.35f, 0.58f, 0.95f, 0.72f});
        }

        // 3. Level Hitboxes (Blue solid, Cyan passable, Red hazards, Gold/Green orbs/pads/portals)
        if (m_snapshot != nullptr) {
            for (auto const& hb : m_snapshot->hitboxes) {
                if (hb.maxX < worldLeft - 20.f || hb.minX > worldRight + 20.f) continue;
                if (hb.maxY < worldBottom - 20.f || hb.minY > worldTop + 20.f) continue;

                CCPoint p0 = this->worldToCanvas(hb.minX, hb.minY);
                CCPoint p1 = this->worldToCanvas(hb.maxX, hb.maxY);

                switch (hb.kind) {
                    case gdpp::core::VisualHitboxKind::Solid:
                        drawClippedRect(
                            m_drawNode, p0.x, p0.y, p1.x, p1.y, vx0, vy0, vx1, vy1,
                            {0.08f, 0.34f, 0.95f, 0.24f}, 0.4f, {0.22f, 0.54f, 1.0f, 0.85f}
                        );
                        break;
                    case gdpp::core::VisualHitboxKind::Passable:
                        drawClippedRect(
                            m_drawNode, p0.x, p0.y, p1.x, p1.y, vx0, vy0, vx1, vy1,
                            {0.05f, 0.78f, 0.85f, 0.16f}, 0.35f, {0.12f, 0.92f, 0.98f, 0.75f}
                        );
                        break;
                    case gdpp::core::VisualHitboxKind::HazardRect:
                        drawClippedRect(
                            m_drawNode, p0.x, p0.y, p1.x, p1.y, vx0, vy0, vx1, vy1,
                            {0.96f, 0.15f, 0.18f, 0.34f}, 0.5f, {1.0f, 0.24f, 0.26f, 0.95f}
                        );
                        break;
                    case gdpp::core::VisualHitboxKind::HazardCircle: {
                        CCPoint c = this->worldToCanvas(hb.cx, hb.cy);
                        if (insideView(c, vx0, vy0, vx1, vy1)) {
                            float r = std::clamp(hb.radius * scale, 1.5f, 36.f);
                            m_drawNode->drawCircle(
                                c, r, {0.96f, 0.15f, 0.18f, 0.32f}, 0.5f, {1.0f, 0.25f, 0.28f, 0.95f}, 14
                            );
                        }
                        break;
                    }
                    case gdpp::core::VisualHitboxKind::HazardOBB:
                    case gdpp::core::VisualHitboxKind::Slope: {
                        if (hb.polyCount >= 3) {
                            std::array<CCPoint, 4> pts;
                            bool anyInside = false;
                            for (uint8_t vi = 0; vi < hb.polyCount && vi < 4; ++vi) {
                                CCPoint cp = this->worldToCanvas(hb.poly[vi * 2], hb.poly[vi * 2 + 1]);
                                cp.x = std::clamp(cp.x, vx0, vx1);
                                cp.y = std::clamp(cp.y, vy0, vy1);
                                pts[vi] = cp;
                                if (cp.x > vx0 && cp.x < vx1 && cp.y > vy0 && cp.y < vy1) anyInside = true;
                            }
                            if (anyInside) {
                                const bool isHaz = (hb.kind == gdpp::core::VisualHitboxKind::HazardOBB);
                                m_drawNode->drawPolygon(
                                    pts.data(), hb.polyCount,
                                    isHaz ? ccColor4F{0.96f, 0.15f, 0.18f, 0.30f} : ccColor4F{0.08f, 0.34f, 0.95f, 0.24f},
                                    0.45f,
                                    isHaz ? ccColor4F{1.0f, 0.24f, 0.26f, 0.95f} : ccColor4F{0.25f, 0.58f, 1.0f, 0.85f}
                                );
                            }
                        } else {
                            drawClippedRect(
                                m_drawNode, p0.x, p0.y, p1.x, p1.y, vx0, vy0, vx1, vy1,
                                {0.96f, 0.15f, 0.18f, 0.30f}, 0.45f, {1.0f, 0.24f, 0.26f, 0.95f}
                            );
                        }
                        break;
                    }
                    case gdpp::core::VisualHitboxKind::Orb: {
                        CCPoint c = this->worldToCanvas(hb.cx, hb.cy);
                        if (insideView(c, vx0, vy0, vx1, vy1)) {
                            float r = std::clamp(hb.radius * scale * 0.65f, 2.5f, 18.f);
                            m_drawNode->drawCircle(
                                c, r, {0.25f, 0.95f, 0.45f, 0.24f}, 0.55f, {0.98f, 0.88f, 0.20f, 0.92f}, 12
                            );
                        }
                        break;
                    }
                    case gdpp::core::VisualHitboxKind::Pad:
                        drawClippedRect(
                            m_drawNode, p0.x, p0.y, p1.x, p1.y, vx0, vy0, vx1, vy1,
                            {0.98f, 0.82f, 0.15f, 0.45f}, 0.45f, {1.0f, 0.92f, 0.35f, 0.95f}
                        );
                        break;
                    case gdpp::core::VisualHitboxKind::Portal:
                        drawClippedRect(
                            m_drawNode, p0.x, p0.y, p1.x, p1.y, vx0, vy0, vx1, vy1,
                            {0.62f, 0.26f, 0.95f, 0.18f}, 0.4f, {0.78f, 0.45f, 1.0f, 0.72f}
                        );
                        break;
                }
            }
        }

        // 4. Trajectory Curve (Yellow while clean; Red near crash + bold X death marker)
        auto const& samples = m_preview.samples;
        for (size_t i = 1; i < samples.size(); ++i) {
            auto const& a = samples[i - 1];
            auto const& b = samples[i];
            if (b.x < worldLeft - 40.f || a.x > worldRight + 40.f) continue;

            CCPoint pa = this->worldToCanvas(a.x, a.y);
            CCPoint pb = this->worldToCanvas(b.x, b.y);
            if (!insideView(pa, vx0, vy0, vx1, vy1) && !insideView(pb, vx0, vy0, vx1, vy1)) {
                continue;
            }
            pa.x = std::clamp(pa.x, vx0, vx1);
            pa.y = std::clamp(pa.y, vy0, vy1);
            pb.x = std::clamp(pb.x, vx0, vx1);
            pb.y = std::clamp(pb.y, vy0, vy1);

            const bool redSeg = m_preview.died && b.tick >= (m_preview.deathTick > 60u ? m_preview.deathTick - 60u : 0u);
            ccColor4F segCol = redSeg
                ? ccColor4F{1.0f, 0.22f, 0.25f, 0.98f}
                : (b.isHolding ? ccColor4F{0.99f, 0.86f, 0.18f, 0.98f} : ccColor4F{0.98f, 0.76f, 0.16f, 0.78f});
            m_drawNode->drawSegment(pa, pb, b.isHolding ? 1.15f : 0.85f, segCol);
        }

        // Death X marker
        if (m_preview.died) {
            CCPoint dp = this->worldToCanvas(m_preview.deathX, m_preview.deathY);
            if (insideView(dp, vx0, vy0, vx1, vy1)) {
                constexpr float R = 6.5f;
                m_drawNode->drawSegment({dp.x - R, dp.y - R}, {dp.x + R, dp.y + R}, 1.4f, {1.f, 0.18f, 0.2f, 1.f});
                m_drawNode->drawSegment({dp.x - R, dp.y + R}, {dp.x + R, dp.y - R}, 1.4f, {1.f, 0.18f, 0.2f, 1.f});
                m_drawNode->drawCircle(dp, 9.f, {1.f, 0.15f, 0.18f, 0.18f}, 0.8f, {1.f, 0.22f, 0.24f, 0.95f}, 16);
            }
        }

        // 5. Click Markers (Filled yellow = Press, Hollow ring = Release, Red halo = choke <= 4t, White = Selected)
        for (size_t i = 0; i < m_inputs.size(); ++i) {
            auto pos = this->samplePosForTick(m_inputs[i].tick);
            if (!pos.has_value() || !insideView(*pos, vx0 + 2.f, vy0 + 2.f, vx1 - 2.f, vy1 - 2.f)) {
                continue;
            }
            const bool isSel = (m_selectedIdx.has_value() && *m_selectedIdx == i);
            const uint16_t winT = this->windowTicksForInput(m_inputs[i]);
            const bool isTight = (winT > 0 && winT <= 4);

            if (isTight) {
                m_drawNode->drawCircle(*pos, 6.2f, {1.f, 0.22f, 0.22f, 0.24f}, 0.7f, {1.f, 0.28f, 0.22f, 0.95f}, 12);
            }
            if (m_inputs[i].isPress) {
                m_drawNode->drawDot(*pos, isSel ? 4.2f : 3.2f, {1.0f, 0.88f, 0.15f, 1.0f});
            } else {
                m_drawNode->drawCircle(*pos, isSel ? 4.0f : 3.0f, {0.04f, 0.06f, 0.10f, 0.85f}, 0.9f, {0.98f, 0.84f, 0.22f, 0.95f}, 10);
            }
            if (isSel) {
                m_drawNode->drawCircle(*pos, 7.6f, {1.f, 1.f, 1.f, 0.12f}, 1.0f, {1.f, 1.f, 1.f, 0.98f}, 14);
            }
        }

        // 6. Center playhead hairline
        float midX = m_size.width * 0.5f;
        m_drawNode->drawSegment({midX, vy0}, {midX, vy1}, 0.35f, {1.f, 1.f, 1.f, 0.18f});

        // 7. Bottom 0%-100% scrubber bar
        std::array<CCPoint, 4> track = {
            CCPoint{0.f, 0.f},
            CCPoint{0.f, SCRUB_HEIGHT - 2.f},
            CCPoint{m_size.width, SCRUB_HEIGHT - 2.f},
            CCPoint{m_size.width, 0.f}
        };
        m_drawNode->drawPolygon(track.data(), track.size(), {0.08f, 0.10f, 0.15f, 0.95f}, 0.5f, {0.35f, 0.42f, 0.58f, 0.7f});

        // Choke point ticks on scrubber
        for (auto const& aw : m_actions) {
            if (aw.windowTicks > 0 && aw.windowTicks <= 4 && m_levelEndX > 0.f) {
                float sx = std::clamp((aw.xPos / m_levelEndX) * m_size.width, 2.f, m_size.width - 2.f);
                m_drawNode->drawSegment({sx, 2.f}, {sx, SCRUB_HEIGHT - 4.f}, 0.8f, {1.f, 0.28f, 0.22f, 0.9f});
            }
        }

        // Scrubber thumb
        const float prog = std::clamp(m_cameraX / std::max(1.f, m_levelEndX), 0.f, 1.f);
        const float thumbX = std::clamp(prog * m_size.width, 5.f, m_size.width - 5.f);
        drawClippedRect(
            m_drawNode, thumbX - 4.f, 2.f, thumbX + 4.f, SCRUB_HEIGHT - 4.f,
            0.f, 0.f, m_size.width, SCRUB_HEIGHT,
            {0.98f, 0.82f, 0.18f, 0.95f}, 0.5f, {1.f, 1.f, 1.f, 0.9f}
        );
    }

} // namespace gdpp::ui
