#pragma once

#include "core/RankingMath.hpp"
#include "core/Types.hpp"

#include <Geode/Geode.hpp>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace gdpp::net {

    struct GlobalLeaderboardResult {
        std::vector<gdpp::core::PlayerProfile> entries;
        std::optional<gdpp::core::PlayerProfile> selfEntry;
    };

    struct PlayerProfileResult {
        gdpp::core::PlayerProfile profile;
        std::vector<gdpp::core::PlayerPPScore> topPlays;
    };

    struct ScoreSubmissionResult {
        bool isNewPB = false;
        float earnedPP = 0.f;
        float previousBestPP = 0.f;
        float totalPP = 0.f;
        float ppGain = 0.f;
        int32_t globalRank = 0;
    };

    /// @brief Async Geode v6 Supabase client using anon key + RLS + Argon v2 Edge Function.
    /// Never embeds a `service_role` key; gracefully operates offline when unconfigured.
    class SupabaseClient {
    public:
        [[nodiscard]] static bool isConfigured();

        static void fetchLevelProfile(
            int32_t levelId,
            int32_t levelVersion,
            std::function<void(geode::Result<std::optional<gdpp::core::LevelDifficultyProfile>>)> callback
        );

        static void uploadLevelProfile(
            gdpp::core::LevelDifficultyProfile const& profile,
            std::string const& levelName,
            std::function<void(geode::Result<void>)> callback = nullptr
        );

        static void fetchGlobalLeaderboard(
            int limit,
            int32_t selfAccountId,
            std::function<void(geode::Result<GlobalLeaderboardResult>)> callback
        );

        static void fetchLevelLeaderboard(
            int32_t levelId,
            int limit,
            std::function<void(geode::Result<std::vector<gdpp::core::PlayerPPScore>>)> callback
        );

        static void fetchPlayerProfile(
            int32_t accountId,
            std::function<void(geode::Result<PlayerProfileResult>)> callback
        );

        static void submitScore(
            std::string const& argonToken,
            gdpp::core::ScoreSubmissionPayload const& payload,
            std::function<void(geode::Result<ScoreSubmissionResult>)> callback
        );

        static void checkModeratorStatus(
            int32_t accountId,
            std::function<void(geode::Result<bool>)> callback
        );

        static void deleteScore(
            std::string const& argonToken,
            int32_t targetAccountId,
            int32_t levelId,
            bool deleteAll,
            std::function<void(geode::Result<void>)> callback
        );
    };

} // namespace gdpp::net
