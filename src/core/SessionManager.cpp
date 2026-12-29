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
        std::vector<TickInput> replayInputs,
        uint32_t startFromTick
    ) {
        m_armed = true;
        m_armedMode = SessionMode::Autoplay;
        m_armedLevelId = levelId;
        m_armedLevelVersion = levelVersion;
        m_armedStarsCount = 0;
        m_hasArmedStars = true;
        m_armedAutoplayInputs = sanitizeTickInputs(std::move(replayInputs));
        m_armedAutoplayStartTick = startFromTick;
        m_levelName = std::move(levelName);
    }

    void SessionManager::armForRecordBot(
        int32_t levelId,
        int32_t levelVersion,
        std::string levelName,
        int32_t starsCount
    ) {
        m_armed = true;
        m_armedMode = SessionMode::RecordBot;
        m_armedLevelId = levelId;
        m_armedLevelVersion = levelVersion;
        m_armedStarsCount = starsCount;
        m_hasArmedStars = true;
        m_armedAutoplayInputs.clear();
        m_armedAutoplayStartTick = 0;
        m_levelName = std::move(levelName);
    }

    void SessionManager::armForInEngineScan(InEngineScanRequest req) {
        req.seedInputs = sanitizeTickInputs(std::move(req.seedInputs));
        m_armed = true;
        m_armedMode = req.analyzeOnly ? SessionMode::InEngineAnalyze : SessionMode::InEngineScan;
        m_armedLevelId = req.levelId;
        m_armedLevelVersion = req.levelVersion;
        m_armedStarsCount = req.starsCount;
        m_hasArmedStars = true;
        m_armedAutoplayInputs.clear();
        m_armedAutoplayStartTick = 0;
        m_levelName = req.levelName;
        m_armedScanRequest = std::move(req);
    }

    void SessionManager::disarm() {
        m_armed = false;
        m_armedMode = SessionMode::None;
        m_armedLevelId = 0;
        m_armedLevelVersion = 0;
        m_armedStarsCount = 0;
        m_hasArmedStars = false;
        m_armedAutoplayInputs.clear();
        m_armedAutoplayStartTick = 0;
        m_armedScanRequest = InEngineScanRequest{};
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

    void SessionManager::cacheVisualSnapshot(LevelVisualSnapshot snapshot) {
        const uint64_t key = profileCacheKey(snapshot.levelId, snapshot.levelVersion);
        std::lock_guard<std::mutex> lock(m_cacheMutex);
        m_snapshotCache[key] = std::move(snapshot);
    }

    std::optional<LevelVisualSnapshot> SessionManager::getCachedVisualSnapshot(
        int32_t levelId,
        int32_t levelVersion
    ) const {
        std::lock_guard<std::mutex> lock(m_cacheMutex);
        auto it = m_snapshotCache.find(profileCacheKey(levelId, levelVersion));
        if (it == m_snapshotCache.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    void SessionManager::setPendingPostScanAction(int32_t levelId, bool openEditor) {
        std::lock_guard<std::mutex> lock(m_cacheMutex);
        m_pendingPostScan = PendingPostScanAction{
            .levelId = levelId,
            .openEditor = openEditor
        };
    }

    std::optional<PendingPostScanAction> SessionManager::consumePendingPostScanAction(int32_t levelId) {
        std::lock_guard<std::mutex> lock(m_cacheMutex);
        if (!m_pendingPostScan.has_value()) {
            return std::nullopt;
        }
        if (levelId > 0 && m_pendingPostScan->levelId != levelId) {
            return std::nullopt;
        }
        auto out = *m_pendingPostScan;
        m_pendingPostScan.reset();
        return out;
    }

    void SessionManager::beginSession(
        int32_t levelId,
        int32_t levelVersion,
        std::optional<LevelDifficultyProfile> profile,
        std::optional<int32_t> starsCountOverride
    ) {
        const SessionMode launchMode = (m_armed &&
                (m_armedMode == SessionMode::Autoplay ||
                 m_armedMode == SessionMode::RecordBot ||
                 m_armedMode == SessionMode::InEngineScan ||
                 m_armedMode == SessionMode::InEngineAnalyze))
            ? m_armedMode
            : SessionMode::SafeNoclipPP;
        const bool hadArmedStars = m_hasArmedStars;
        const int32_t armedStars = m_armedStarsCount;
        std::vector<TickInput> autoplayInputs = std::move(m_armedAutoplayInputs);
        const uint32_t autoplayStart = m_armedAutoplayStartTick;
        m_activeScanRequest = std::move(m_armedScanRequest);
        m_armedScanRequest = InEngineScanRequest{};

        m_armed = false;
        m_armedMode = SessionMode::None;
        m_hasArmedStars = false;
        m_armedStarsCount = 0;
        m_armedAutoplayInputs.clear();
        m_armedAutoplayStartTick = 0;

        if (profile.has_value()) {
            m_profile = std::move(profile);
        } else {
            m_profile = getCachedProfile(levelId, levelVersion);
        }

        m_autoplayInputs = (launchMode == SessionMode::Autoplay)
            ? sanitizeTickInputs(std::move(autoplayInputs))
            : std::vector<TickInput>{};
        m_autoplayStartTick = (launchMode == SessionMode::Autoplay) ? autoplayStart : 0u;
        m_autoplayCursor = 0;
        m_recordedInputs.clear();

        m_state = LivePPRunState{};
        m_state.mode = launchMode;
        m_state.levelId = levelId;
        m_state.levelVersion = levelVersion;
        const bool isScanMode = (launchMode == SessionMode::InEngineScan ||
                                 launchMode == SessionMode::InEngineAnalyze);
        if (launchMode == SessionMode::Autoplay) {
            m_state.starsCount = 0;
            m_state.isRated = false;
        } else if (launchMode == SessionMode::RecordBot || isScanMode) {
            // Preserve starsCount for re-analyzing/caching, while keeping run strictly non-ranked.
            m_state.starsCount = starsCountOverride.has_value() ? *starsCountOverride : (hadArmedStars ? armedStars : 0);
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
        m_state.recordedInputCount = 0;

        const bool isBotOrScanMode = (launchMode == SessionMode::Autoplay ||
                                      launchMode == SessionMode::RecordBot ||
                                      isScanMode);
        m_ppEngine.loadProfile(m_profile);
        if (m_profile.has_value()) {
            m_state.maxPossiblePP = isBotOrScanMode ? 0.f : m_profile->maxPP;
            m_ppEngine.syncToState(m_state);
            if (isBotOrScanMode) {
                m_state.maxPossiblePP = 0.f;
            }
        }

        if (launchMode == SessionMode::Autoplay) {
            m_state.integrity.addViolation("Autoplay");
        } else if (launchMode == SessionMode::RecordBot) {
            m_state.integrity.addViolation("RecordBot");
        } else if (isScanMode) {
            m_state.integrity.addViolation("InEngineScan");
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
        } else if (m_state.mode == SessionMode::RecordBot) {
            m_state.maxPossiblePP = 0.f;
            bool hasRec = false;
            for (auto const& v : m_state.integrity.violations) {
                if (v == "RecordBot") { hasRec = true; break; }
            }
            if (!hasRec) m_state.integrity.addViolation("RecordBot");
            m_state.recordedInputCount = static_cast<uint32_t>(m_recordedInputs.size());
        } else if (m_state.mode == SessionMode::InEngineScan ||
                   m_state.mode == SessionMode::InEngineAnalyze) {
            m_state.maxPossiblePP = 0.f;
            bool hasScan = false;
            for (auto const& v : m_state.integrity.violations) {
                if (v == "InEngineScan") { hasScan = true; break; }
            }
            if (!hasScan) m_state.integrity.addViolation("InEngineScan");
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

    void SessionManager::seekAutoplay(uint32_t frame) {
        m_autoplayCursor = 0;
        while (m_autoplayCursor < m_autoplayInputs.size() &&
               m_autoplayInputs[m_autoplayCursor].tick < frame) {
            ++m_autoplayCursor;
        }
        m_state.autoplayHolding = this->isAutoplayButtonDownAt(frame, false);
    }

    bool SessionManager::isAutoplayButtonDownAt(uint32_t frame, bool isPlayer2) const noexcept {
        for (auto it = m_autoplayInputs.rbegin(); it != m_autoplayInputs.rend(); ++it) {
            if (it->tick <= frame && it->isPlayer2 == isPlayer2) {
                return it->isPress;
            }
        }
        return false;
    }

    uint32_t SessionManager::autoplayMaxFrame() const noexcept {
        return m_autoplayInputs.empty() ? 0u : m_autoplayInputs.back().tick;
    }

    void SessionManager::recordBotInput(uint32_t tick, bool isPress, bool isPlayer2) {
        if (!m_state.active || m_state.mode != SessionMode::RecordBot || m_state.completed) {
            return;
        }
        m_recordedInputs.push_back(TickInput{
            .tick = tick,
            .isPress = isPress,
            .isPlayer2 = isPlayer2
        });
        m_state.recordedInputCount = static_cast<uint32_t>(m_recordedInputs.size());
    }

    void SessionManager::rollbackRecordedInputsAfter(uint32_t checkpointTick) {
        if (!m_state.active || m_state.mode != SessionMode::RecordBot) {
            return;
        }
        std::erase_if(m_recordedInputs, [checkpointTick](TickInput const& inp) {
            return inp.tick > checkpointTick;
        });

        auto wasHeld = [&](bool p2) -> bool {
            for (auto it = m_recordedInputs.rbegin(); it != m_recordedInputs.rend(); ++it) {
                if (it->tick <= checkpointTick && it->isPlayer2 == p2) {
                    return it->isPress;
                }
            }
            return false;
        };

        // Match eclipse_ulyx Bot::loadFromCheckpoint: release any held button at checkpoint frame
        // so the respawned player state matches cleanly.
        if (wasHeld(false)) {
            m_recordedInputs.push_back(TickInput{.tick = checkpointTick, .isPress = false, .isPlayer2 = false});
        }
        if (wasHeld(true)) {
            m_recordedInputs.push_back(TickInput{.tick = checkpointTick, .isPress = false, .isPlayer2 = true});
        }
        m_state.recordedInputCount = static_cast<uint32_t>(m_recordedInputs.size());
    }

    void SessionManager::clearRecordedInputs() {
        m_recordedInputs.clear();
        m_state.recordedInputCount = 0;
    }

    std::vector<TickInput> SessionManager::recordedInputs() const {
        return sanitizeTickInputs(m_recordedInputs);
    }

    void SessionManager::endSession() {
        m_armed = false;
        m_armedMode = SessionMode::None;
        m_armedLevelId = 0;
        m_armedLevelVersion = 0;
        m_armedStarsCount = 0;
        m_hasArmedStars = false;
        m_armedAutoplayInputs.clear();
        m_armedAutoplayStartTick = 0;
        m_armedScanRequest = InEngineScanRequest{};
        m_activeScanRequest = InEngineScanRequest{};
        m_autoplayInputs.clear();
        m_autoplayStartTick = 0;
        m_autoplayCursor = 0;
        m_recordedInputs.clear();
        m_levelName.clear();
        m_wouldDieTick = false;
        m_deadLastTick = false;
        m_lastCollision.reset();
        m_profile.reset();
        m_ppEngine.loadProfile(std::nullopt);
        m_state = LivePPRunState{};
    }

} // namespace gdpp::core
