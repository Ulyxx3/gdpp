#include "SessionManager.hpp"
#include "PathProvider.hpp"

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
        m_armedMode = SessionMode::SafeNoclipPP;
        m_armedLevelId = levelId;
        m_armedLevelVersion = levelVersion;
        m_armedStarsCount = starsCount;
        m_hasArmedStars = true;
        m_armedAutoplayInputs.clear();
        m_levelName = std::move(levelName);
    }

    void SessionManager::armForAutoplay(
        int32_t levelId,
        int32_t levelVersion,
        std::string levelName,
        std::vector<TickInput> replayInputs
    ) {
        m_armed = true;
        m_armedMode = SessionMode::Autoplay;
        m_armedLevelId = levelId;
        m_armedLevelVersion = levelVersion;
        m_armedStarsCount = 0;
        m_hasArmedStars = true;
        m_armedAutoplayInputs = sanitizeTickInputs(std::move(replayInputs));
        m_levelName = std::move(levelName);
    }

    void SessionManager::disarm() {
        m_armed = false;
        m_armedMode = SessionMode::None;
        m_armedLevelId = 0;
        m_armedLevelVersion = 0;
        m_armedStarsCount = 0;
        m_hasArmedStars = false;
        m_armedAutoplayInputs.clear();
    }

    bool SessionManager::isArmedForLevel(int32_t levelId) const noexcept {
        return m_armed && m_armedLevelId == levelId;
    }

    void SessionManager::cacheProfile(LevelDifficultyProfile profile) {
        const uint64_t key = profileCacheKey(profile.levelId, profile.levelVersion);
        std::lock_guard<std::mutex> lock(m_cacheMutex);
        m_profileCache[key] = std::move(profile);
    }

    std::optional<LevelDifficultyProfile> SessionManager::getCachedProfile(
        int32_t levelId,
        int32_t levelVersion
    ) const {
        std::lock_guard<std::mutex> lock(m_cacheMutex);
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
        const SessionMode launchMode = (m_armed && m_armedMode == SessionMode::Autoplay)
            ? SessionMode::Autoplay
            : SessionMode::SafeNoclipPP;
        const bool hadArmedStars = m_hasArmedStars;
        const int32_t armedStars = m_armedStarsCount;
        std::vector<TickInput> autoplayInputs = std::move(m_armedAutoplayInputs);

        m_armed = false;
        m_armedMode = SessionMode::None;
        m_hasArmedStars = false;
        m_armedStarsCount = 0;
        m_armedAutoplayInputs.clear();

        if (profile.has_value()) {
            m_profile = std::move(profile);
        } else {
            m_profile = getCachedProfile(levelId, levelVersion);
        }

        m_autoplayInputs = (launchMode == SessionMode::Autoplay)
            ? sanitizeTickInputs(std::move(autoplayInputs))
            : std::vector<TickInput>{};
        m_autoplayCursor = 0;

        m_state = LivePPRunState{};
        m_state.mode = launchMode;
        m_state.levelId = levelId;
        m_state.levelVersion = levelVersion;
        if (launchMode == SessionMode::Autoplay) {
            m_state.starsCount = 0;
            m_state.isRated = false;
        } else if (starsCountOverride.has_value()) {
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
        m_state.autoplayHolding = false;

        m_ppEngine.loadProfile(m_profile);
        if (m_profile.has_value()) {
            m_state.maxPossiblePP = (launchMode == SessionMode::Autoplay) ? 0.f : m_profile->maxPP;
            m_ppEngine.syncToState(m_state);
            if (launchMode == SessionMode::Autoplay) {
                m_state.maxPossiblePP = 0.f;
            }
        }

        if (launchMode == SessionMode::Autoplay) {
            m_state.integrity.addViolation("Autoplay");
        } else if (!m_state.isRated) {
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
        m_state.autoplayHolding = false;
        m_autoplayCursor = 0;
        m_state.integrity = std::move(integrity);
        if (m_state.mode == SessionMode::Autoplay) {
            m_state.maxPossiblePP = 0.f;
            bool hasAuto = false;
            for (auto const& v : m_state.integrity.violations) {
                if (v == "Autoplay") { hasAuto = true; break; }
            }
            if (!hasAuto) m_state.integrity.addViolation("Autoplay");
        } else if (!m_state.isRated) {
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

    std::vector<TickInput> SessionManager::pollAutoplayInputs(uint32_t rawHalfTickProgress) {
        std::vector<TickInput> due;
        if (!m_state.active || m_state.mode != SessionMode::Autoplay || m_state.completed) {
            return due;
        }
        const uint32_t tick = halfTicksToTicks(rawHalfTickProgress);
        while (m_autoplayCursor < m_autoplayInputs.size() &&
               m_autoplayInputs[m_autoplayCursor].tick <= tick) {
            auto const& inp = m_autoplayInputs[m_autoplayCursor++];
            if (!inp.isPlayer2) {
                m_state.autoplayHolding = inp.isPress;
            }
            due.push_back(inp);
        }
        return due;
    }

    void SessionManager::endSession() {
        m_armed = false;
        m_armedMode = SessionMode::None;
        m_armedLevelId = 0;
        m_armedLevelVersion = 0;
        m_armedStarsCount = 0;
        m_hasArmedStars = false;
        m_armedAutoplayInputs.clear();
        m_autoplayInputs.clear();
        m_autoplayCursor = 0;
        m_levelName.clear();
        m_wouldDieTick = false;
        m_deadLastTick = false;
        m_lastCollision.reset();
        m_profile.reset();
        m_ppEngine.loadProfile(std::nullopt);
        m_state = LivePPRunState{};
    }

} // namespace gdpp::core
