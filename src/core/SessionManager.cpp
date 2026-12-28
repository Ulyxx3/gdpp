#include "SessionManager.hpp"

#include <algorithm>

namespace gdpp::core {

    namespace {
        [[nodiscard]] constexpr uint64_t profileCacheKey(int32_t levelId, int32_t levelVersion) noexcept {
            return (static_cast<uint64_t>(static_cast<uint32_t>(levelId)) << 32) |
                static_cast<uint64_t>(static_cast<uint32_t>(levelVersion));
        }
    } // namespace

    SessionManager& SessionManager::get() {
        static SessionManager instance;
        return instance;
    }

    void SessionManager::armForLevel(
        int32_t levelId,
        int32_t levelVersion,
        std::string levelName,
        int32_t starsCount
    ) {
        m_armed = true;
        m_armedLevelId = levelId;
        m_armedLevelVersion = levelVersion;
        m_armedStarsCount = starsCount;
        m_hasArmedStars = true;
        m_levelName = std::move(levelName);
    }

    void SessionManager::disarm() {
        m_armed = false;
        m_armedLevelId = 0;
        m_armedLevelVersion = 0;
        m_armedStarsCount = 0;
        m_hasArmedStars = false;
    }

    bool SessionManager::isArmedForLevel(int32_t levelId) const noexcept {
        return m_armed && m_armedLevelId == levelId;
    }

    void SessionManager::cacheProfile(LevelDifficultyProfile profile) {
        const uint64_t key = profileCacheKey(profile.levelId, profile.levelVersion);
        m_profileCache[key] = std::move(profile);
    }

    std::optional<LevelDifficultyProfile> SessionManager::getCachedProfile(
        int32_t levelId,
        int32_t levelVersion
    ) const {
        auto it = m_profileCache.find(profileCacheKey(levelId, levelVersion));
        if (it == m_profileCache.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    void SessionManager::beginSession(
        int32_t levelId,
        int32_t levelVersion,
        std::optional<LevelDifficultyProfile> profile,
        std::optional<int32_t> starsCountOverride
    ) {
        const bool hadArmedStars = m_hasArmedStars;
        const int32_t armedStars = m_armedStarsCount;
        m_armed = false;
        m_hasArmedStars = false;
        m_armedStarsCount = 0;

        if (profile.has_value()) {
            m_profile = std::move(profile);
        } else {
            m_profile = getCachedProfile(levelId, levelVersion);
        }

        m_state = LivePPRunState{};
        m_state.levelId = levelId;
        m_state.levelVersion = levelVersion;
        if (starsCountOverride.has_value()) {
            m_state.starsCount = *starsCountOverride;
            m_state.isRated = (*starsCountOverride > 0);
        } else if (hadArmedStars) {
            m_state.starsCount = armedStars;
            m_state.isRated = (armedStars > 0);
        } else {
            m_state.starsCount = 0;
            m_state.isRated = true;
        }
        m_state.active = true;
        m_state.completed = false;

        m_ppEngine.loadProfile(m_profile);
        if (m_profile.has_value()) {
            m_state.maxPossiblePP = m_profile->maxPP;
            m_ppEngine.syncToState(m_state);
        }

        if (!m_state.isRated) {
            m_state.integrity.addViolation("UnratedLevel");
        }

        m_wouldDieTick = false;
        m_deadLastTick = false;
        m_lastCollision.reset();
    }

    void SessionManager::populateSectionsFromProfile() {
        m_state.sections.clear();
        if (!m_profile.has_value()) {
            return;
        }

        // Prefer Phase 3 curve buckets when they carry pre-normalized ppWeights.
        bool curveHasWeights = false;
        for (auto const& bucket : m_profile->curve) {
            if (bucket.ppWeight > 0.f) {
                curveHasWeights = true;
                break;
            }
        }

        if (curveHasWeights) {
            m_state.sections.reserve(m_profile->curve.size());
            for (uint32_t i = 0; i < static_cast<uint32_t>(m_profile->curve.size()); ++i) {
                auto const& bucket = m_profile->curve[i];
                SectionRunState section;
                section.sectionIndex = i;
                section.startX = bucket.startX;
                section.endX = bucket.endX;
                section.ppWeight = bucket.ppWeight;
                section.isChokePoint = bucket.isChokePoint;
                section.status = SectionStatus::Pending;
                m_state.sections.push_back(section);
            }
            return;
        }

        if (!m_profile->chokePoints.empty()) {
            m_state.sections.reserve(m_profile->chokePoints.size());
            for (const auto& choke : m_profile->chokePoints) {
                SectionRunState section;
                section.sectionIndex = choke.id;
                section.startX = choke.startX;
                section.endX = choke.endX;
                section.ppWeight = choke.ppWeight;
                section.isChokePoint = true;
                section.status = SectionStatus::Pending;
                m_state.sections.push_back(section);
            }
            return;
        }

        if (!m_profile->curve.empty()) {
            const float equalWeight = m_profile->maxPP / static_cast<float>(m_profile->curve.size());
            m_state.sections.reserve(m_profile->curve.size());
            for (uint32_t i = 0; i < static_cast<uint32_t>(m_profile->curve.size()); ++i) {
                const auto& bucket = m_profile->curve[i];
                SectionRunState section;
                section.sectionIndex = i;
                section.startX = bucket.startX;
                section.endX = bucket.endX;
                section.ppWeight = equalWeight;
                section.isChokePoint = bucket.isChokePoint;
                section.status = SectionStatus::Pending;
                m_state.sections.push_back(section);
            }
        }
    }

    void SessionManager::resetAttempt(RunIntegrityStatus integrity) {
        if (!m_state.active) {
            return;
        }

        m_state.completed = false;
        m_state.currentPP = 0.f;
        m_state.earnedBasePP = 0.f;
        m_state.progressPct = 0.f;
        m_state.totalNoclipMisses = 0;
        m_state.deadTicks = 0;
        m_state.totalTicks = 0;
        m_state.currentTick = 0;
        m_state.effectiveMisses = 0.f;
        m_state.cleanChokes = 0;
        m_state.cleanSections = 0;
        m_state.failedSections = 0;
        m_state.chokeHudStatus = ChokeHudStatus::Clean;
        m_state.integrity = std::move(integrity);
        if (!m_state.isRated) {
            bool hasUnrated = false;
            for (auto const& v : m_state.integrity.violations) {
                if (v == "UnratedLevel") {
                    hasUnrated = true;
                    break;
                }
            }
            if (!hasUnrated) {
                m_state.integrity.addViolation("UnratedLevel");
            }
        }

        m_ppEngine.reset();
        if (m_ppEngine.hasProfile()) {
            m_ppEngine.syncToState(m_state);
        } else {
            for (auto& section : m_state.sections) {
                section.status = SectionStatus::Pending;
                section.hitsInSection = 0;
            }
        }

        m_wouldDieTick = false;
        m_deadLastTick = false;
        m_lastCollision.reset();
    }

    void SessionManager::onNoclipCollision(
        float playerX,
        uint32_t rawHalfTickProgress,
        int32_t objectId,
        uintptr_t obstacleKey
    ) {
        if (!m_state.active || m_state.completed) {
            return;
        }

        const uint32_t tick = halfTicksToTicks(rawHalfTickProgress);
        m_wouldDieTick = true;
        m_lastCollision = NoclipCollisionEvent{
            .playerX = playerX,
            .tick = tick,
            .objectId = objectId
        };

        if (m_ppEngine.hasProfile()) {
            m_ppEngine.onCollision(playerX, tick, obstacleKey);
        }
    }

    void SessionManager::onPhysicsTick(
        float playerX,
        float progressPct,
        uint32_t rawHalfTickProgress
    ) {
        if (!m_state.active || m_state.completed) {
            return;
        }

        const uint32_t tick = halfTicksToTicks(rawHalfTickProgress);
        m_state.currentTick = tick;
        m_state.totalTicks++;
        m_state.progressPct = std::clamp(progressPct, 0.f, 100.f);

        if (m_wouldDieTick) {
            m_state.deadTicks++;
            if (!m_deadLastTick && !m_ppEngine.hasProfile()) {
                m_state.totalNoclipMisses++;
            }
        }

        if (m_ppEngine.hasProfile()) {
            m_ppEngine.onPhysicsTick(playerX, m_state.progressPct, tick);
            m_ppEngine.syncToState(m_state);
        }

        m_deadLastTick = m_wouldDieTick;
        m_wouldDieTick = false;
    }

    void SessionManager::markUnranked(std::string reason) {
        if (!m_state.active) {
            return;
        }
        m_state.integrity.addViolation(std::move(reason));
    }

    LivePPRunState SessionManager::completeRun() {
        if (!m_state.active) {
            return m_state;
        }

        if (m_ppEngine.hasProfile()) {
            m_ppEngine.completeRun();
            m_ppEngine.syncToState(m_state);
        }

        m_state.completed = true;
        m_state.progressPct = 100.f;
        m_wouldDieTick = false;
        m_deadLastTick = false;
        return m_state;
    }

    std::vector<PPEvent> SessionManager::drainEvents() {
        return m_ppEngine.drainEvents();
    }

    void SessionManager::endSession() {
        m_armed = false;
        m_armedLevelId = 0;
        m_armedLevelVersion = 0;
        m_armedStarsCount = 0;
        m_hasArmedStars = false;
        m_levelName.clear();
        m_wouldDieTick = false;
        m_deadLastTick = false;
        m_lastCollision.reset();
        m_profile.reset();
        m_ppEngine.loadProfile(std::nullopt);
        m_state = LivePPRunState{};
    }

} // namespace gdpp::core
