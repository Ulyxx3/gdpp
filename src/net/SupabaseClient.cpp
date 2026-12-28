#include "SupabaseClient.hpp"

#include <Geode/loader/Mod.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/web.hpp>
#include <matjson.hpp>

#include <memory>

using namespace geode::prelude;

namespace gdpp::net {

    namespace {

        std::string getBaseUrl() {
            std::string url = Mod::get()->getSettingValue<std::string>("supabase-url");
            while (!url.empty() && (url.back() == '/' || url.back() == ' ')) {
                url.pop_back();
            }
            return url;
        }

        std::string getAnonKey() {
            return Mod::get()->getSettingValue<std::string>("supabase-anon-key");
        }

        web::WebRequest makeRequest(std::string const& anonKey) {
            web::WebRequest req;
            req.header("apikey", anonKey);
            req.header("Authorization", fmt::format("Bearer {}", anonKey));
            req.header("Content-Type", "application/json");
            req.timeout(asp::Duration::fromSecs(15));
            return req;
        }

        std::string extractErrorMessage(web::WebResponse const& res) {
            if (auto jsonRes = res.json()) {
                auto json = jsonRes.unwrap();
                if (auto err = json["error"].asString()) return err.unwrap();
                if (auto msg = json["message"].asString()) return msg.unwrap();
            }
            auto raw = res.string().unwrapOr("");
            if (!raw.empty()) {
                return fmt::format("HTTP {}: {}", res.code(), raw.substr(0, 120));
            }
            return fmt::format("HTTP {} {}", res.code(), res.errorMessage());
        }

        gdpp::core::PlayerProfile parsePlayerProfileRow(matjson::Value const& row) {
            gdpp::core::PlayerProfile p;
            p.accountId = static_cast<int32_t>(row["account_id"].asInt().unwrapOr(0));
            p.username = row["username"].asString().unwrapOr("Unknown");
            p.totalPP = static_cast<float>(row["total_pp"].asDouble().unwrapOr(0.0));
            p.globalRank = static_cast<int32_t>(row["global_rank"].asInt().unwrapOr(0));
            p.playCount = static_cast<int32_t>(row["play_count"].asInt().unwrapOr(0));
            p.bestPlayPP = static_cast<float>(row["best_play_pp"].asDouble().unwrapOr(0.0));
            p.updatedAt = row["updated_at"].asString().unwrapOr("");
            return p;
        }

        gdpp::core::PlayerPPScore parseScoreRow(matjson::Value const& row) {
            gdpp::core::PlayerPPScore s;
            s.playerAccountId = static_cast<int32_t>(row["account_id"].asInt().unwrapOr(0));
            s.playerName = row["username"].asString().unwrapOr("");
            if (s.playerName.empty()) {
                s.playerName = fmt::format("Player {}", s.playerAccountId);
            }
            s.levelId = static_cast<int32_t>(row["level_id"].asInt().unwrapOr(0));
            s.levelVersion = static_cast<int32_t>(row["level_version"].asInt().unwrapOr(0));
            s.levelName = row["level_name"].asString().unwrapOr(fmt::format("Level {}", s.levelId));
            s.starRating = static_cast<float>(row["star_rating"].asDouble().unwrapOr(0.0));
            s.earnedPP = static_cast<float>(row["earned_pp"].asDouble().unwrapOr(0.0));
            s.maxPP = static_cast<float>(row["max_pp"].asDouble().unwrapOr(0.0));
            s.cleanChokes = static_cast<uint32_t>(row["clean_chokes"].asInt().unwrapOr(0));
            s.totalChokes = static_cast<uint32_t>(row["total_chokes"].asInt().unwrapOr(0));
            s.noclipMisses = static_cast<float>(row["noclip_misses"].asDouble().unwrapOr(0.0));
            s.progressPct = static_cast<float>(row["progress_pct"].asDouble().unwrapOr(0.0));
            s.achievedAt = row["achieved_at"].asString().unwrapOr("");
            return s;
        }

        gdpp::core::LevelDifficultyProfile parseLevelProfileRow(matjson::Value const& row) {
            gdpp::core::LevelDifficultyProfile p;
            p.levelId = static_cast<int32_t>(row["level_id"].asInt().unwrapOr(0));
            p.levelVersion = static_cast<int32_t>(row["level_version"].asInt().unwrapOr(0));
            p.schemaVersion = static_cast<uint32_t>(row["schema_version"].asInt().unwrapOr(1));
            p.starsCount = static_cast<int32_t>(row["stars_count"].asInt().unwrapOr(0));
            p.starRating = static_cast<float>(row["star_rating"].asDouble().unwrapOr(0.0));
            p.maxPP = static_cast<float>(row["max_pp"].asDouble().unwrapOr(0.0));
            p.peakStrain = static_cast<float>(row["peak_strain"].asDouble().unwrapOr(0.0));
            p.peakCps = static_cast<float>(row["peak_cps"].asDouble().unwrapOr(0.0));
            p.minWindowTicks = static_cast<uint16_t>(row["min_window_ticks"].asInt().unwrapOr(0));
            p.actionCount = static_cast<uint32_t>(row["action_count"].asInt().unwrapOr(0));
            p.levelLengthX = static_cast<float>(row["level_length_x"].asDouble().unwrapOr(0.0));
            p.usedMacroFallback = row["used_macro_fallback"].asBool().unwrapOr(false);
            p.inhumanFlag = row["inhuman_flag"].asBool().unwrapOr(false);
            p.solverConfidence = row["solver_confidence"].asString().unwrapOr("cached");

            if (auto curveArr = row["curve_json"].asArray()) {
                for (auto const& b : curveArr.unwrap()) {
                    gdpp::core::StrainBucket bucket;
                    bucket.progressPct = static_cast<float>(b["p"].asDouble().unwrapOr(0.0));
                    bucket.startX = static_cast<float>(b["x0"].asDouble().unwrapOr(0.0));
                    bucket.endX = static_cast<float>(b["x1"].asDouble().unwrapOr(0.0));
                    bucket.strain = static_cast<float>(b["s"].asDouble().unwrapOr(0.0));
                    bucket.peakCps = static_cast<float>(b["c"].asDouble().unwrapOr(0.0));
                    bucket.minWindowTicks = static_cast<uint16_t>(b["w"].asInt().unwrapOr(0));
                    bucket.isChokePoint = b["ch"].asBool().unwrapOr(false);
                    bucket.isSpamSection = b["sp"].asBool().unwrapOr(false);
                    bucket.ppWeight = static_cast<float>(b["pp"].asDouble().unwrapOr(0.0));
                    if (bucket.isSpamSection) {
                        ++p.spamBucketCount;
                    }
                    p.curve.push_back(bucket);
                }
            }

            if (auto chokeArr = row["choke_points_json"].asArray()) {
                for (auto const& c : chokeArr.unwrap()) {
                    gdpp::core::ChokePoint cp;
                    cp.id = static_cast<uint32_t>(c["id"].asInt().unwrapOr(0));
                    cp.startX = static_cast<float>(c["x0"].asDouble().unwrapOr(0.0));
                    cp.endX = static_cast<float>(c["x1"].asDouble().unwrapOr(0.0));
                    cp.peakX = static_cast<float>(c["px"].asDouble().unwrapOr(0.0));
                    cp.progressPct = static_cast<float>(c["p"].asDouble().unwrapOr(0.0));
                    cp.peakStrain = static_cast<float>(c["s"].asDouble().unwrapOr(0.0));
                    cp.minWindowTicks = static_cast<uint16_t>(c["w"].asInt().unwrapOr(0));
                    cp.ppWeight = static_cast<float>(c["pp"].asDouble().unwrapOr(0.0));
                    p.chokePoints.push_back(cp);
                }
            }

            return p;
        }

        matjson::Value serializeLevelProfile(
            gdpp::core::LevelDifficultyProfile const& profile,
            std::string const& levelName
        ) {
            auto curveArr = matjson::Value::array();
            for (auto const& b : profile.curve) {
                curveArr.push(matjson::makeObject({
                    {"p", b.progressPct},
                    {"x0", b.startX},
                    {"x1", b.endX},
                    {"s", b.strain},
                    {"c", b.peakCps},
                    {"w", b.minWindowTicks},
                    {"ch", b.isChokePoint},
                    {"sp", b.isSpamSection},
                    {"pp", b.ppWeight}
                }));
            }

            auto chokeArr = matjson::Value::array();
            for (auto const& cp : profile.chokePoints) {
                chokeArr.push(matjson::makeObject({
                    {"id", cp.id},
                    {"x0", cp.startX},
                    {"x1", cp.endX},
                    {"px", cp.peakX},
                    {"p", cp.progressPct},
                    {"s", cp.peakStrain},
                    {"w", cp.minWindowTicks},
                    {"pp", cp.ppWeight}
                }));
            }

            return matjson::makeObject({
                {"level_id", profile.levelId},
                {"level_version", profile.levelVersion},
                {"level_name", levelName},
                {"schema_version", profile.schemaVersion},
                {"stars_count", profile.starsCount},
                {"is_rated", profile.isRated()},
                {"star_rating", profile.starRating},
                {"max_pp", profile.maxPP},
                {"peak_strain", profile.peakStrain},
                {"peak_cps", profile.peakCps},
                {"min_window_ticks", profile.minWindowTicks},
                {"action_count", profile.actionCount},
                {"level_length_x", profile.levelLengthX},
                {"curve_json", std::move(curveArr)},
                {"choke_points_json", std::move(chokeArr)},
                {"used_macro_fallback", profile.usedMacroFallback},
                {"inhuman_flag", profile.inhumanFlag},
                {"solver_confidence", profile.solverConfidence}
            });
        }

    } // namespace

    bool SupabaseClient::isConfigured() {
        return !getBaseUrl().empty() && !getAnonKey().empty();
    }

    void SupabaseClient::fetchLevelProfile(
        int32_t levelId,
        int32_t levelVersion,
        std::function<void(geode::Result<std::optional<gdpp::core::LevelDifficultyProfile>>)> callback
    ) {
        if (!callback) return;
        if (!isConfigured()) {
            callback(geode::Err("Supabase not configured (offline mode)"));
            return;
        }

        std::string url = fmt::format(
            "{}/rest/v1/level_profiles?level_id=eq.{}&level_version=eq.{}&select=*&limit=1",
            getBaseUrl(), levelId, levelVersion
        );
        auto req = makeRequest(getAnonKey());

        geode::async::spawn(
            req.get(url),
            [cb = std::move(callback)](web::WebResponse res) mutable {
                if (!res.ok()) {
                    cb(geode::Err(extractErrorMessage(res)));
                    return;
                }
                auto jsonRes = res.json();
                if (!jsonRes) {
                    cb(geode::Err("Invalid JSON from Supabase"));
                    return;
                }
                auto arrRes = jsonRes.unwrap().asArray();
                if (!arrRes || arrRes.unwrap().empty()) {
                    cb(geode::Ok(std::nullopt));
                    return;
                }
                cb(geode::Ok(parseLevelProfileRow(arrRes.unwrap().front())));
            }
        );
    }

    void SupabaseClient::uploadLevelProfile(
        gdpp::core::LevelDifficultyProfile const& profile,
        std::string const& levelName,
        std::function<void(geode::Result<void>)> callback
    ) {
        if (!isConfigured()) {
            if (callback) callback(geode::Err("Supabase not configured (offline mode)"));
            return;
        }
        if (profile.levelId <= 0 || profile.curve.size() < 10 || profile.curve.size() > 200) {
            if (callback) callback(geode::Err("Level profile does not satisfy upload bounds"));
            return;
        }

        std::string url = fmt::format("{}/rest/v1/level_profiles?on_conflict=level_id,level_version", getBaseUrl());
        auto req = makeRequest(getAnonKey());
        req.header("Prefer", "resolution=merge-duplicates,return=minimal");
        req.bodyJSON(serializeLevelProfile(profile, levelName));

        geode::async::spawn(
            req.post(url),
            [cb = std::move(callback)](web::WebResponse res) mutable {
                if (!res.ok()) {
                    log::warn("GD-PP uploadLevelProfile failed: {}", extractErrorMessage(res));
                    if (cb) cb(geode::Err(extractErrorMessage(res)));
                    return;
                }
                if (cb) cb(geode::Ok());
            }
        );
    }

    void SupabaseClient::fetchGlobalLeaderboard(
        int limit,
        int32_t selfAccountId,
        std::function<void(geode::Result<GlobalLeaderboardResult>)> callback
    ) {
        if (!callback) return;
        if (!isConfigured()) {
            callback(geode::Err("Supabase not configured. Set URL & Anon Key in GD-PP mod settings."));
            return;
        }

        std::string baseUrl = getBaseUrl();
        std::string anonKey = getAnonKey();
        std::string url = fmt::format(
            "{}/rest/v1/global_leaderboard?select=*&order=global_rank.asc&limit={}",
            baseUrl, std::clamp(limit, 1, 100)
        );
        auto req = makeRequest(anonKey);

        geode::async::spawn(
            req.get(url),
            [baseUrl, anonKey, selfAccountId, cb = std::move(callback)](web::WebResponse res) mutable {
                if (!res.ok()) {
                    cb(geode::Err(extractErrorMessage(res)));
                    return;
                }
                auto jsonRes = res.json();
                if (!jsonRes) {
                    cb(geode::Err("Invalid JSON from global_leaderboard"));
                    return;
                }

                GlobalLeaderboardResult out;
                if (auto arrRes = jsonRes.unwrap().asArray()) {
                    for (auto const& row : arrRes.unwrap()) {
                        auto p = parsePlayerProfileRow(row);
                        if (selfAccountId > 0 && p.accountId == selfAccountId) {
                            out.selfEntry = p;
                        }
                        out.entries.push_back(std::move(p));
                    }
                }

                // Fetch self row if not inside the top N page.
                if (selfAccountId > 0 && !out.selfEntry.has_value()) {
                    std::string selfUrl = fmt::format(
                        "{}/rest/v1/global_leaderboard?account_id=eq.{}&select=*&limit=1",
                        baseUrl, selfAccountId
                    );
                    auto selfReq = makeRequest(anonKey);
                    geode::async::spawn(
                        selfReq.get(selfUrl),
                        [out = std::move(out), cb = std::move(cb)](web::WebResponse sres) mutable {
                            if (sres.ok()) {
                                if (auto sjson = sres.json()) {
                                    if (auto sarr = sjson.unwrap().asArray(); sarr && !sarr.unwrap().empty()) {
                                        out.selfEntry = parsePlayerProfileRow(sarr.unwrap().front());
                                    }
                                }
                            }
                            cb(geode::Ok(std::move(out)));
                        }
                    );
                    return;
                }

                cb(geode::Ok(std::move(out)));
            }
        );
    }

    void SupabaseClient::fetchLevelLeaderboard(
        int32_t levelId,
        int limit,
        std::function<void(geode::Result<std::vector<gdpp::core::PlayerPPScore>>)> callback
    ) {
        if (!callback) return;
        if (!isConfigured()) {
            callback(geode::Err("Supabase not configured. Set URL & Anon Key in GD-PP mod settings."));
            return;
        }

        std::string url = fmt::format(
            "{}/rest/v1/player_best_scores?level_id=eq.{}&select=*&order=earned_pp.desc&limit={}",
            getBaseUrl(), levelId, std::clamp(limit, 1, 100)
        );
        auto req = makeRequest(getAnonKey());

        geode::async::spawn(
            req.get(url),
            [cb = std::move(callback)](web::WebResponse res) mutable {
                if (!res.ok()) {
                    cb(geode::Err(extractErrorMessage(res)));
                    return;
                }
                auto jsonRes = res.json();
                if (!jsonRes) {
                    cb(geode::Err("Invalid JSON from player_best_scores"));
                    return;
                }
                std::vector<gdpp::core::PlayerPPScore> rows;
                if (auto arrRes = jsonRes.unwrap().asArray()) {
                    for (auto const& row : arrRes.unwrap()) {
                        rows.push_back(parseScoreRow(row));
                    }
                }
                cb(geode::Ok(std::move(rows)));
            }
        );
    }

    void SupabaseClient::fetchPlayerProfile(
        int32_t accountId,
        std::function<void(geode::Result<PlayerProfileResult>)> callback
    ) {
        if (!callback) return;
        if (!isConfigured()) {
            callback(geode::Err("Supabase not configured (offline mode)"));
            return;
        }

        std::string baseUrl = getBaseUrl();
        std::string anonKey = getAnonKey();
        std::string profileUrl = fmt::format(
            "{}/rest/v1/global_leaderboard?account_id=eq.{}&select=*&limit=1",
            baseUrl, accountId
        );
        auto req = makeRequest(anonKey);

        geode::async::spawn(
            req.get(profileUrl),
            [baseUrl, anonKey, accountId, cb = std::move(callback)](web::WebResponse res) mutable {
                if (!res.ok()) {
                    cb(geode::Err(extractErrorMessage(res)));
                    return;
                }

                PlayerProfileResult out;
                out.profile.accountId = accountId;
                out.profile.username = fmt::format("Player {}", accountId);
                if (auto j = res.json()) {
                    if (auto arr = j.unwrap().asArray(); arr && !arr.unwrap().empty()) {
                        out.profile = parsePlayerProfileRow(arr.unwrap().front());
                    }
                }

                std::string playsUrl = fmt::format(
                    "{}/rest/v1/player_best_scores?account_id=eq.{}&select=*&order=earned_pp.desc&limit=50",
                    baseUrl, accountId
                );
                auto playsReq = makeRequest(anonKey);
                geode::async::spawn(
                    playsReq.get(playsUrl),
                    [out = std::move(out), cb = std::move(cb)](web::WebResponse pres) mutable {
                        if (!pres.ok()) {
                            cb(geode::Err(extractErrorMessage(pres)));
                            return;
                        }
                        if (auto pj = pres.json()) {
                            if (auto parr = pj.unwrap().asArray()) {
                                std::vector<gdpp::core::PlayerPPScore> raw;
                                for (auto const& row : parr.unwrap()) {
                                    raw.push_back(parseScoreRow(row));
                                }
                                out.topPlays = gdpp::core::deduplicateBestPerLevel(raw);
                            }
                        }
                        cb(geode::Ok(std::move(out)));
                    }
                );
            }
        );
    }

    void SupabaseClient::submitScore(
        std::string const& argonToken,
        gdpp::core::ScoreSubmissionPayload const& payload,
        std::function<void(geode::Result<ScoreSubmissionResult>)> callback
    ) {
        if (!callback) return;
        if (!isConfigured()) {
            callback(geode::Err("Supabase not configured. Set URL & Anon Key in GD-PP mod settings."));
            return;
        }

        auto validation = gdpp::core::validateScorePayload(payload);
        if (!validation.valid) {
            callback(geode::Err(validation.error));
            return;
        }

        std::string url = fmt::format("{}/functions/v1/submit-pp-score", getBaseUrl());
        auto req = makeRequest(getAnonKey());
        req.bodyJSON(matjson::makeObject({
            {"argon_token", argonToken},
            {"level_id", payload.levelId},
            {"level_version", payload.levelVersion},
            {"level_name", payload.levelName},
            {"earned_pp", payload.earnedPP},
            {"clean_chokes", payload.cleanChokes},
            {"total_chokes", payload.totalChokes},
            {"noclip_misses", payload.noclipMisses},
            {"progress_pct", payload.progressPct},
            {"integrity_status", payload.isRankedEligible ? "RankedEligible" : "Unranked"}
        }));

        geode::async::spawn(
            req.post(url),
            [cb = std::move(callback)](web::WebResponse res) mutable {
                if (!res.ok()) {
                    cb(geode::Err(extractErrorMessage(res)));
                    return;
                }
                auto jsonRes = res.json();
                if (!jsonRes) {
                    cb(geode::Err("Invalid response JSON from submit-pp-score"));
                    return;
                }
                auto json = jsonRes.unwrap();
                if (!json["ok"].asBool().unwrapOr(false)) {
                    cb(geode::Err(json["error"].asString().unwrapOr("Score rejected by server")));
                    return;
                }
                ScoreSubmissionResult out;
                out.isNewPB = json["is_new_pb"].asBool().unwrapOr(false);
                out.earnedPP = static_cast<float>(json["earned_pp"].asDouble().unwrapOr(0.0));
                out.previousBestPP = static_cast<float>(json["previous_best_pp"].asDouble().unwrapOr(0.0));
                out.totalPP = static_cast<float>(json["total_pp"].asDouble().unwrapOr(0.0));
                out.ppGain = static_cast<float>(json["pp_gain"].asDouble().unwrapOr(0.0));
                out.globalRank = static_cast<int32_t>(json["global_rank"].asInt().unwrapOr(0));
                cb(geode::Ok(out));
            }
        );
    }

    void SupabaseClient::checkModeratorStatus(
        int32_t accountId,
        std::function<void(geode::Result<bool>)> callback
    ) {
        if (!callback) return;
        if (!isConfigured() || accountId <= 0) {
            callback(geode::Ok(false));
            return;
        }
        std::string url = fmt::format(
            "{}/rest/v1/moderators?account_id=eq.{}&select=account_id&limit=1",
            getBaseUrl(), accountId
        );
        auto req = makeRequest(getAnonKey());
        geode::async::spawn(
            req.get(url),
            [cb = std::move(callback)](web::WebResponse res) mutable {
                if (!res.ok()) {
                    cb(geode::Ok(false));
                    return;
                }
                auto jsonRes = res.json();
                if (!jsonRes) {
                    cb(geode::Ok(false));
                    return;
                }
                auto arr = jsonRes.unwrap().asArray();
                cb(geode::Ok(arr.isOk() && !arr.unwrap().empty()));
            }
        );
    }

    void SupabaseClient::deleteScore(
        std::string const& argonToken,
        int32_t targetAccountId,
        int32_t levelId,
        bool deleteAll,
        std::function<void(geode::Result<void>)> callback
    ) {
        if (!callback) return;
        if (!isConfigured()) {
            callback(geode::Err("Supabase not configured."));
            return;
        }
        std::string url = fmt::format("{}/functions/v1/delete-pp-score", getBaseUrl());
        auto req = makeRequest(getAnonKey());
        req.bodyJSON(matjson::makeObject({
            {"argon_token", argonToken},
            {"target_account_id", targetAccountId},
            {"level_id", levelId},
            {"delete_all", deleteAll}
        }));
        geode::async::spawn(
            req.post(url),
            [cb = std::move(callback)](web::WebResponse res) mutable {
                if (!res.ok()) {
                    cb(geode::Err(extractErrorMessage(res)));
                    return;
                }
                auto jsonRes = res.json();
                if (!jsonRes) {
                    cb(geode::Err("Invalid response from delete-pp-score"));
                    return;
                }
                auto json = jsonRes.unwrap();
                if (!json["ok"].asBool().unwrapOr(false)) {
                    cb(geode::Err(json["error"].asString().unwrapOr("Deletion rejected by server")));
                    return;
                }
                cb(geode::Ok());
            }
        );
    }

} // namespace gdpp::net
