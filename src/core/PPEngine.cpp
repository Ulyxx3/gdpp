#include "PPEngine.hpp"

#include <algorithm>
#include <cmath>

namespace gdpp::core {

    namespace {
        constexpr size_t MAX_QUEUED_EVENTS = 64;

        [[nodiscard]] bool spansOverlap(float a0, float a1, float b0, float b1) noexcept {
            // Half-open [startX, endX) semantics so a collision at x=200 only fails [200,300), not [100,200).
            return a0 < b1 && a1 >= b0;
        }
    } // namespace

    void PPEngine::loadProfile(std::optional<LevelDifficultyProfile> const& profile) {
        m_sections.clear();
        m_sectionEntered.clear();
        m_sectionDirty.clear();
        m_chokes.clear();
        m_hasProfile = false;
        m_maxPP = 0.f;

        if (!profile.has_value()) {
            reset();
            return;
        }

        m_hasProfile = true;
        m_maxPP = std::max(0.f, std::isfinite(profile->maxPP) ? profile->maxPP : 0.f);

        // Prefer Phase 3 curve buckets with pre-normalized ppWeights.
        bool curveHasWeights = false;
        for (auto const& b : profile->curve) {
            if (b.ppWeight > 0.f) {
                curveHasWeights = true;
                break;
            }
        }

        if (curveHasWeights) {
            m_sections.reserve(profile->curve.size());
            for (uint32_t i = 0; i < static_cast<uint32_t>(profile->curve.size()); ++i) {
                auto const& b = profile->curve[i];
                m_sections.push_back(SectionRunState{
                    .sectionIndex = i,
                    .startX = b.startX,
                    .endX = b.endX,
                    .ppWeight = std::max(0.f, std::isfinite(b.ppWeight) ? b.ppWeight : 0.f),
                    .isChokePoint = b.isChokePoint,
                    .status = SectionStatus::Pending,
                    .hitsInSection = 0
                });
            }
        } else if (!profile->chokePoints.empty()) {
            m_sections.reserve(profile->chokePoints.size());
            for (auto const& cp : profile->chokePoints) {
                m_sections.push_back(SectionRunState{
                    .sectionIndex = cp.id,
                    .startX = cp.startX,
                    .endX = cp.endX,
                    .ppWeight = std::max(0.f, std::isfinite(cp.ppWeight) ? cp.ppWeight : 0.f),
                    .isChokePoint = true,
                    .status = SectionStatus::Pending,
                    .hitsInSection = 0
                });
            }
        } else if (!profile->curve.empty()) {
            float eq = m_maxPP / static_cast<float>(profile->curve.size());
            m_sections.reserve(profile->curve.size());
            for (uint32_t i = 0; i < static_cast<uint32_t>(profile->curve.size()); ++i) {
                auto const& b = profile->curve[i];
                m_sections.push_back(SectionRunState{
                    .sectionIndex = i,
                    .startX = b.startX,
                    .endX = b.endX,
                    .ppWeight = eq,
                    .isChokePoint = b.isChokePoint,
                    .status = SectionStatus::Pending,
                    .hitsInSection = 0
                });
            }
        }

        m_sectionEntered.assign(m_sections.size(), false);
        m_sectionDirty.assign(m_sections.size(), false);

        m_chokes.reserve(profile->chokePoints.size());
        for (auto const& cp : profile->chokePoints) {
            m_chokes.push_back(ChokeTracker{
                .info = cp,
                .status = SectionStatus::Pending,
                .entered = false,
                .approachAnnounced = false
            });
        }

        reset();
    }

    void PPEngine::reset() {
        for (auto& s : m_sections) {
            s.status = SectionStatus::Pending;
            s.hitsInSection = 0;
        }
        std::fill(m_sectionEntered.begin(), m_sectionEntered.end(), false);
        std::fill(m_sectionDirty.begin(), m_sectionDirty.end(), false);

        for (auto& ct : m_chokes) {
            ct.status = SectionStatus::Pending;
            ct.entered = false;
            ct.approachAnnounced = false;
        }

        m_earnedBasePP = 0.f;
        m_currentPP = 0.f;
        m_rawMissCount = 0;
        m_effectiveMisses = 0.f;
        m_cleanChokes = 0;
        m_cleanSections = 0;
        m_failedSections = 0;
        m_chokeHudStatus = ChokeHudStatus::Clean;

        m_wouldDieTick = false;
        m_deadLastTick = false;
        m_pendingMiss = false;
        m_pendingMissWeight = m_config.normalMissWeight;
        m_pendingMissChokeId = 0;
        m_hasLastMiss = false;
        m_lastMissTick = 0;
        m_lastMissObstacleKey = 0;

        m_hasLastX = false;
        m_lastX = 0.f;
        m_lastTick = 0;
        m_events.clear();
    }

    void PPEngine::recomputeLivePP() noexcept {
        const double decay = std::clamp(m_config.missDecayFactor, 0.01, 1.0);
        double live = static_cast<double>(m_earnedBasePP) * std::pow(decay, static_cast<double>(m_effectiveMisses));
        if (!std::isfinite(live) || live < 0.0) {
            live = 0.0;
        }
        if (m_maxPP > 0.f) {
            live = std::min(live, static_cast<double>(m_maxPP));
        }
        m_currentPP = static_cast<float>(live);
    }

    void PPEngine::emit(PPEventType type, float deltaPP, uint32_t chokeId, uint32_t tick) {
        if (m_events.size() >= MAX_QUEUED_EVENTS) {
            m_events.erase(m_events.begin());
        }
        m_events.push_back(PPEvent{
            .type = type,
            .deltaPP = std::isfinite(deltaPP) ? deltaPP : 0.f,
            .chokeId = chokeId,
            .tick = tick
        });
    }

    void PPEngine::markRangeDirty(float loX, float hiX) {
        for (size_t i = 0; i < m_sections.size(); ++i) {
            auto& s = m_sections[i];
            if (spansOverlap(loX, hiX, s.startX, s.endX)) {
                m_sectionEntered[i] = true;
                m_sectionDirty[i] = true;
                s.hitsInSection++;
                if (s.status == SectionStatus::Clean) {
                    // Retroactive fail if player re-entered & collided inside the section span.
                    m_earnedBasePP = std::max(0.f, m_earnedBasePP - s.ppWeight);
                    if (m_cleanSections > 0) --m_cleanSections;
                }
                if (s.status != SectionStatus::Failed) {
                    s.status = SectionStatus::Failed;
                    ++m_failedSections;
                }
            }
        }

        for (auto& ct : m_chokes) {
            if (spansOverlap(loX, hiX, ct.info.startX, ct.info.endX)) {
                ct.entered = true;
                if (ct.status == SectionStatus::Clean && m_cleanChokes > 0) {
                    --m_cleanChokes;
                }
                ct.status = SectionStatus::Failed;
                m_chokeHudStatus = ChokeHudStatus::Missed;
            }
        }
    }

    void PPEngine::onCollision(float playerX, uint32_t tick, uintptr_t obstacleKey) {
        m_wouldDieTick = true;

        float loX = playerX;
        float hiX = playerX;
        if (m_hasLastX && std::fabs(playerX - m_lastX) <= m_config.maxNormalTickDeltaX) {
            loX = std::min(m_lastX, playerX);
            hiX = std::max(m_lastX, playerX);
        }

        // Anti-cheese: ALWAYS invalidate every overlapping section/choke on every lethal tick.
        markRangeDirty(loX, hiX);

        // Deduplicated miss penalty counting (separate from per-tick section invalidation).
        bool isInsideChoke = false;
        uint32_t chokeId = 0;
        for (auto const& ct : m_chokes) {
            if (spansOverlap(loX, hiX, ct.info.startX, ct.info.endX)) {
                isInsideChoke = true;
                chokeId = ct.info.id;
                break;
            }
        }

        const bool sameObstacle = (obstacleKey != 0 && m_hasLastMiss && obstacleKey == m_lastMissObstacleKey);
        const uint32_t dtTicks = (m_hasLastMiss && tick >= m_lastMissTick) ? (tick - m_lastMissTick) : 999999u;

        bool shouldCountMiss = false;
        if (!m_pendingMiss) {
            if (!m_deadLastTick) {
                // Rising edge: respect cooldown for the exact same obstacle.
                if (!m_hasLastMiss || !sameObstacle || dtTicks >= m_config.missCooldownTicks) {
                    shouldCountMiss = true;
                }
            } else if (obstacleKey != 0 && m_hasLastMiss && obstacleKey != m_lastMissObstacleKey &&
                       dtTicks >= m_config.switchObstacleCooldownTicks) {
                // Continuous collision crossing onto a distinct obstacle after brief cooldown.
                shouldCountMiss = true;
            }
        }

        if (shouldCountMiss) {
            m_pendingMiss = true;
            m_pendingMissWeight = isInsideChoke ? m_config.chokeMissWeight : m_config.normalMissWeight;
            m_pendingMissChokeId = chokeId;
            m_hasLastMiss = true;
            m_lastMissTick = tick;
            m_lastMissObstacleKey = obstacleKey;
        }
    }

    void PPEngine::onPhysicsTick(float playerX, float /*progressPct*/, uint32_t tick) {
        m_lastTick = tick;

        // 1. Apply any pending deduplicated miss immediately so live PP visibly drops in real time.
        if (m_pendingMiss) {
            const float prevPP = m_currentPP;
            ++m_rawMissCount;
            m_effectiveMisses += m_pendingMissWeight;
            recomputeLivePP();
            const float delta = m_currentPP - prevPP;
            emit(PPEventType::MissPenaltyApplied, delta, m_pendingMissChokeId, tick);
            m_pendingMiss = false;
        }

        const bool jumpedAhead = m_hasLastX && (playerX - m_lastX > m_config.maxNormalTickDeltaX);
        const float sweepStart = (m_hasLastX && !jumpedAhead) ? std::min(m_lastX, playerX) : playerX;
        const float sweepEnd = playerX;

        // 2. Track bucket entry & clean-pass PP awards.
        for (size_t i = 0; i < m_sections.size(); ++i) {
            auto& s = m_sections[i];
            if (s.status != SectionStatus::Pending) {
                continue;
            }

            if (m_sectionDirty[i]) {
                s.status = SectionStatus::Failed;
                ++m_failedSections;
                continue;
            }

            if (!m_sectionEntered[i]) {
                // Guard against teleporting past the section start (StartPos / Practice skip).
                if (!jumpedAhead && spansOverlap(sweepStart, sweepEnd, s.startX, s.endX)) {
                    m_sectionEntered[i] = true;
                }
            }

            if (m_sectionEntered[i] && !m_sectionDirty[i] && playerX >= s.endX) {
                const float prevPP = m_currentPP;
                s.status = SectionStatus::Clean;
                ++m_cleanSections;
                m_earnedBasePP += s.ppWeight;
                recomputeLivePP();
                if (!s.isChokePoint) {
                    emit(PPEventType::CleanSectionPassed, m_currentPP - prevPP, 0u, tick);
                }
            }
        }

        // 3. Track choke-point clean-pass and approaching status for HUD.
        bool approachingAny = false;
        bool insideAnyMissed = false;
        for (auto& ct : m_chokes) {
            if (ct.status == SectionStatus::Failed) {
                if (playerX >= ct.info.startX && playerX <= ct.info.endX + 40.f) {
                    insideAnyMissed = true;
                }
                continue;
            }
            if (ct.status == SectionStatus::Clean) {
                continue;
            }

            if (!ct.entered && !jumpedAhead && spansOverlap(sweepStart, sweepEnd, ct.info.startX, ct.info.endX)) {
                ct.entered = true;
            }

            if (ct.entered && playerX >= ct.info.endX) {
                ct.status = SectionStatus::Clean;
                ++m_cleanChokes;
                const double decay = std::clamp(m_config.missDecayFactor, 0.01, 1.0);
                float awarded = static_cast<float>(
                    static_cast<double>(ct.info.ppWeight) * std::pow(decay, static_cast<double>(m_effectiveMisses))
                );
                emit(PPEventType::CleanChokePassed, awarded, ct.info.id, tick);
                m_chokeHudStatus = ChokeHudStatus::Cleared;
            } else if (playerX < ct.info.endX && (ct.info.startX - playerX) <= m_config.chokeApproachDistanceX) {
                approachingAny = true;
                if (!ct.approachAnnounced) {
                    ct.approachAnnounced = true;
                    emit(PPEventType::ApproachingChoke, 0.f, ct.info.id, tick);
                }
            }
        }

        if (insideAnyMissed) {
            m_chokeHudStatus = ChokeHudStatus::Missed;
        } else if (approachingAny) {
            m_chokeHudStatus = ChokeHudStatus::Approaching;
        } else if (m_chokeHudStatus == ChokeHudStatus::Approaching) {
            m_chokeHudStatus = ChokeHudStatus::Clean;
        }

        m_deadLastTick = m_wouldDieTick;
        m_wouldDieTick = false;
        m_lastX = playerX;
        m_hasLastX = true;
    }

    void PPEngine::completeRun() {
        for (size_t i = 0; i < m_sections.size(); ++i) {
            auto& s = m_sections[i];
            if (s.status == SectionStatus::Pending && m_sectionEntered[i] && !m_sectionDirty[i]) {
                s.status = SectionStatus::Clean;
                ++m_cleanSections;
                m_earnedBasePP += s.ppWeight;
            }
        }
        recomputeLivePP();

        for (auto& ct : m_chokes) {
            if (ct.status == SectionStatus::Pending && ct.entered) {
                ct.status = SectionStatus::Clean;
                ++m_cleanChokes;
                emit(PPEventType::CleanChokePassed, ct.info.ppWeight, ct.info.id, m_lastTick);
            }
        }
    }

    void PPEngine::syncToState(LivePPRunState& state) const {
        if (!m_hasProfile) {
            return;
        }
        state.currentPP = m_currentPP;
        state.earnedBasePP = m_earnedBasePP;
        state.maxPossiblePP = m_maxPP;
        state.totalNoclipMisses = m_rawMissCount;
        state.effectiveMisses = m_effectiveMisses;
        state.cleanChokes = m_cleanChokes;
        state.totalChokes = static_cast<uint32_t>(m_chokes.size());
        state.cleanSections = m_cleanSections;
        state.failedSections = m_failedSections;
        state.chokeHudStatus = m_chokeHudStatus;
        state.sections = m_sections;
    }

    std::vector<PPEvent> PPEngine::drainEvents() {
        std::vector<PPEvent> out;
        out.swap(m_events);
        return out;
    }

} // namespace gdpp::core
