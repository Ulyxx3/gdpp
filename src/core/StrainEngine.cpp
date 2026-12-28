#include "StrainEngine.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace gdpp::core {

    namespace {

        float safeFinite(float v, float fallback = 0.f) noexcept {
            return std::isfinite(v) ? v : fallback;
        }

        double modeMultiplier(PlayerMode mode) noexcept {
            switch (mode) {
                case PlayerMode::Cube:   return 1.00;
                case PlayerMode::Ball:   return 1.02;
                case PlayerMode::Robot:  return 1.08;
                case PlayerMode::UFO:    return 1.10;
                case PlayerMode::Spider: return 1.10;
                case PlayerMode::Ship:   return 1.15;
                case PlayerMode::Swing:  return 1.18;
                case PlayerMode::Wave:   return 1.22;
                default:                 return 1.00;
            }
        }

        double speedMultiplier(float speedMult) noexcept {
            if (speedMult <= 0.6f) return 0.92;
            if (speedMult <= 1.4f) return 1.00;
            if (speedMult <= 2.4f) return 1.08;
            if (speedMult <= 3.4f) return 1.18;
            return 1.30;
        }

        double precisionTightness(uint16_t windowTicks) noexcept {
            const double wTicks = std::max(1.0, static_cast<double>(windowTicks));
            return 1.0 / (1.0 + std::pow(wTicks / 5.2, 2.0));
        }

    } // namespace

    float StrainEngine::computeActionInjection(ActionWindow const& action) const noexcept {
        constexpr double SQRT2 = 1.41421356237309504880;
        const double msPerTick = 1000.0 / PHYSICS_TPS;
        const double wTicks = std::max(1.0, static_cast<double>(action.windowTicks));
        const double windowMs = wTicks * msPerTick;
        const double sigmaMs = std::max(1.0, static_cast<double>(m_config.humanSigmaMs));

        // Precision-first kernel: narrow 1-4 tick gaps dominate over raw CPS.
        const double prec = precisionTightness(action.windowTicks);
        const double pPass = std::erf(windowMs / (2.0 * SQRT2 * sigmaMs));
        const double baseWin = std::max(0.10, std::pow(1.0 / std::max(0.04, pPass), 0.68) - 0.80);
        const double kWin = baseWin * (0.35 + 1.45 * prec);

        // Couple CPS strongly to window tightness: forgiving high-CPS spam is attenuated,
        // while tight precision spam compounds sharply.
        const double cps = std::max(0.0, static_cast<double>(safeFinite(action.localCps)));
        const double cpsExcess = std::max(0.0, cps - 3.5);
        const double kCps = 1.0
            + 0.10 * std::log1p(cpsExcess * 0.45)
            + 0.55 * prec * std::pow(cpsExcess / 6.0, 0.85);

        const double kMode = modeMultiplier(action.mode);
        const double kSpeed = speedMultiplier(safeFinite(action.speedMult, 1.0f));
        const double kTrans = action.isTransition ? 1.14 : 1.00;

        // Tight releases (e.g. wave/ship/robot micro-releases) carry near-full weight; wide releases scale down.
        const double kRelease = action.isPress ? 1.00 : (action.windowTicks <= 4 ? 0.90 : 0.70);

        const double injection = kWin * kCps * kMode * kSpeed * kTrans * kRelease;
        return safeFinite(static_cast<float>(std::max(0.0, injection)));
    }

    LevelDifficultyProfile StrainEngine::computeProfile(
        std::vector<ActionWindow> actions,
        StrainProfileMeta const& meta
    ) const {
        LevelDifficultyProfile profile;
        profile.levelId = meta.levelId;
        profile.levelVersion = meta.levelVersion;
        profile.schemaVersion = PROFILE_SCHEMA_VERSION;
        profile.starsCount = meta.starsCount;
        profile.usedMacroFallback = meta.usedMacroFallback;
        profile.inhumanFlag = meta.inhumanFlag;
        profile.solverConfidence = meta.solverConfidence;

        const uint32_t numBuckets = std::max(1u, m_config.numBuckets);
        float maxActionX = 0.f;
        for (auto const& a : actions) {
            maxActionX = std::max(maxActionX, safeFinite(a.xPos));
        }
        const float effectiveLengthX = std::max({1.f, safeFinite(meta.levelLengthX), maxActionX + 1.f});
        profile.levelLengthX = effectiveLengthX;
        profile.curve.resize(numBuckets);

        const float bucketWidthX = effectiveLengthX / static_cast<float>(numBuckets);
        for (uint32_t b = 0; b < numBuckets; ++b) {
            auto& bucket = profile.curve[b];
            bucket.startX = static_cast<float>(b) * bucketWidthX;
            bucket.endX = (b + 1u == numBuckets) ? effectiveLengthX : static_cast<float>(b + 1u) * bucketWidthX;
            bucket.progressPct = ((static_cast<float>(b) + 0.5f) / static_cast<float>(numBuckets)) * 100.f;
        }

        // Edge case: Auto / 0-action level -> clean 0* / 0 PP flat curve.
        if (actions.empty()) {
            return profile;
        }

        std::sort(actions.begin(), actions.end(), [](ActionWindow const& a, ActionWindow const& b) {
            return a.tick < b.tick;
        });

        profile.actionCount = static_cast<uint32_t>(actions.size());

        // 1. Exponential strain decay across sorted actions (osu! ppv2 style).
        double runningStrain = 0.0;
        uint32_t prevTick = actions.front().tick;
        const double decayBase = std::clamp(m_config.strainDecayBase, 0.001, 0.999);

        uint16_t minWindow = std::numeric_limits<uint16_t>::max();
        float peakCps = 0.f;

        for (auto& action : actions) {
            const double dtSec = static_cast<double>(action.tick - prevTick) / PHYSICS_TPS;
            const double prec = precisionTightness(action.windowTicks);
            const double effDecay = std::pow(decayBase, 1.0 + 1.2 * (1.0 - prec));
            runningStrain = runningStrain * std::pow(effDecay, std::max(0.0, dtSec))
                + static_cast<double>(computeActionInjection(action));
            action.strainValue = safeFinite(static_cast<float>(runningStrain));
            prevTick = action.tick;

            if (action.windowTicks > 0) {
                minWindow = std::min(minWindow, action.windowTicks);
            }
            peakCps = std::max(peakCps, safeFinite(action.localCps));
        }

        profile.minWindowTicks = (minWindow == std::numeric_limits<uint16_t>::max()) ? 0 : minWindow;
        profile.peakCps = peakCps;

        // 2. Map per-action strain peaks into N uniform progress buckets.
        std::vector<bool> bucketHasAction(numBuckets, false);
        for (auto const& action : actions) {
            float x = std::clamp(safeFinite(action.xPos), 0.f, effectiveLengthX - 1e-3f);
            uint32_t b = std::min(numBuckets - 1u, static_cast<uint32_t>(x / bucketWidthX));
            auto& bucket = profile.curve[b];
            bucketHasAction[b] = true;

            bucket.strain = std::max(bucket.strain, action.strainValue);
            bucket.peakCps = std::max(bucket.peakCps, safeFinite(action.localCps));
            if (action.windowTicks > 0) {
                bucket.minWindowTicks = (bucket.minWindowTicks == 0)
                    ? action.windowTicks
                    : std::min(bucket.minWindowTicks, action.windowTicks);
            }
            if (bucket.peakCps >= m_config.spamCpsThreshold) {
                bucket.isSpamSection = true;
            }
        }

        // Smooth decay tail across empty buckets so difficulty curves exhibit continuous osu!-style decay.
        const double totalDurationSec = std::max(
            0.5,
            static_cast<double>(actions.back().tick - actions.front().tick) / PHYSICS_TPS
        );
        const double bucketDtSec = totalDurationSec / static_cast<double>(numBuckets);
        const float bucketDecay = static_cast<float>(std::pow(decayBase, bucketDtSec));

        for (uint32_t b = 1; b < numBuckets; ++b) {
            if (!bucketHasAction[b] && profile.curve[b - 1u].strain > 0.f) {
                float decayed = profile.curve[b - 1u].strain * bucketDecay;
                profile.curve[b].strain = (decayed >= 1e-4f) ? decayed : 0.f;
            }
        }

        float peakStrain = 0.f;
        uint32_t spamCount = 0;
        uint32_t activeBucketCount = 0;
        std::vector<float> sortedStrains;
        sortedStrains.reserve(numBuckets);

        for (auto const& bucket : profile.curve) {
            peakStrain = std::max(peakStrain, bucket.strain);
            if (bucket.isSpamSection) {
                ++spamCount;
            }
            if (bucket.strain > 0.01f) {
                ++activeBucketCount;
            }
            sortedStrains.push_back(bucket.strain);
        }

        profile.peakStrain = safeFinite(peakStrain);
        profile.spamBucketCount = spamCount;

        // 3. osu! ppv2-style weighted strain sum -> recalibrated Star Rating & ~1200 PP Top-1 ceiling.
        std::sort(sortedStrains.begin(), sortedStrains.end(), std::greater<float>());
        double weightedDifficulty = 0.0;
        double weight = 1.0;
        for (float s : sortedStrains) {
            weightedDifficulty += static_cast<double>(s) * weight;
            weight *= 0.90;
        }

        const double starRating = (weightedDifficulty > 0.0)
            ? 2.05 * std::pow(weightedDifficulty, 0.275)
            : 0.0;
        const double lengthBonus = 0.88 + 0.12 * std::min(1.3, static_cast<double>(activeBucketCount) / 65.0);
        const double rawPP = (starRating > 0.0)
            ? 4.6 * std::pow(starRating, 2.38) * lengthBonus
            : 0.0;
        const double maxPP = (rawPP > 0.0)
            ? 1235.0 * std::tanh(rawPP / 1235.0)
            : 0.0;

        profile.starRating = safeFinite(static_cast<float>(starRating));
        profile.maxPP = safeFinite(static_cast<float>(maxPP));

        // 4. Choke-point detection: local maxima exceeding mean + sigma threshold (or tight window spikes).
        double sum = 0.0;
        for (auto const& b : profile.curve) sum += static_cast<double>(b.strain);
        const double mean = sum / static_cast<double>(numBuckets);

        double varSum = 0.0;
        for (auto const& b : profile.curve) {
            double d = static_cast<double>(b.strain) - mean;
            varSum += d * d;
        }
        const double stddev = std::sqrt(varSum / static_cast<double>(numBuckets));
        const double chokeThreshold = mean + static_cast<double>(m_config.chokeSigmaThreshold) * stddev;

        struct PeakCandidate {
            uint32_t idx = 0;
            float strain = 0.f;
        };
        std::vector<PeakCandidate> candidates;

        for (uint32_t b = 0; b < numBuckets; ++b) {
            const float s = profile.curve[b].strain;
            if (s <= 0.f) continue;

            const float left = (b > 0) ? profile.curve[b - 1u].strain : 0.f;
            const float right = (b + 1u < numBuckets) ? profile.curve[b + 1u].strain : 0.f;
            const bool isLocalMax = (s >= left && s >= right && (s > left || s > right || numBuckets == 1u));
            const bool tightSpike = (profile.curve[b].minWindowTicks > 0 &&
                                     profile.curve[b].minWindowTicks <= 3 &&
                                     static_cast<double>(s) >= mean * 1.15);

            if (isLocalMax && (static_cast<double>(s) >= chokeThreshold || tightSpike)) {
                candidates.push_back(PeakCandidate{.idx = b, .strain = s});
            }
        }

        // Fallback: if a very uniform hard level has no strict statistical outliers, tag top-1 peak if non-trivial.
        if (candidates.empty() && peakStrain > 0.f) {
            uint32_t bestIdx = 0;
            for (uint32_t b = 1; b < numBuckets; ++b) {
                if (profile.curve[b].strain > profile.curve[bestIdx].strain) {
                    bestIdx = b;
                }
            }
            if (profile.curve[bestIdx].minWindowTicks > 0 && profile.curve[bestIdx].minWindowTicks <= 4) {
                candidates.push_back(PeakCandidate{.idx = bestIdx, .strain = profile.curve[bestIdx].strain});
            }
        }

        std::sort(candidates.begin(), candidates.end(), [](PeakCandidate const& a, PeakCandidate const& b) {
            return a.strain > b.strain;
        });

        struct Span {
            uint32_t lo = 0;
            uint32_t hi = 0;
            uint32_t peak = 0;
            float peakStrain = 0.f;
        };
        std::vector<Span> spans;

        for (auto const& cand : candidates) {
            if (spans.size() >= m_config.maxChokePoints) break;
            const float cutoff = cand.strain * 0.75f;
            uint32_t lo = cand.idx;
            uint32_t hi = cand.idx;
            for (uint32_t step = 0; step < 3u && lo > 0 && profile.curve[lo - 1u].strain >= cutoff; ++step) {
                --lo;
            }
            for (uint32_t step = 0; step < 3u && hi + 1u < numBuckets && profile.curve[hi + 1u].strain >= cutoff; ++step) {
                ++hi;
            }

            // Merge with any overlapping existing span.
            bool merged = false;
            for (auto& sp : spans) {
                if (lo <= sp.hi + 1u && hi + 1u >= sp.lo) {
                    sp.lo = std::min(sp.lo, lo);
                    sp.hi = std::max(sp.hi, hi);
                    if (cand.strain > sp.peakStrain) {
                        sp.peak = cand.idx;
                        sp.peakStrain = cand.strain;
                    }
                    merged = true;
                    break;
                }
            }
            if (!merged) {
                spans.push_back(Span{.lo = lo, .hi = hi, .peak = cand.idx, .peakStrain = cand.strain});
            }
        }

        std::sort(spans.begin(), spans.end(), [](Span const& a, Span const& b) {
            return a.lo < b.lo;
        });

        for (auto const& sp : spans) {
            for (uint32_t b = sp.lo; b <= sp.hi; ++b) {
                profile.curve[b].isChokePoint = true;
            }
        }

        // 5. Power-weighted section ppWeights normalized so sum(curve[b].ppWeight) == maxPP.
        double totalRawWeight = 0.0;
        std::vector<double> rawWeights(numBuckets, 0.0);
        for (uint32_t b = 0; b < numBuckets; ++b) {
            auto const& bucket = profile.curve[b];
            double w = (bucket.strain > 0.f)
                ? std::pow(static_cast<double>(bucket.strain), static_cast<double>(m_config.sectionWeightExponent))
                : 0.0;
            if (bucket.isChokePoint) {
                w *= static_cast<double>(m_config.chokeWeightBoost);
            }
            rawWeights[b] = w;
            totalRawWeight += w;
        }

        if (totalRawWeight > 0.0 && profile.maxPP > 0.f) {
            for (uint32_t b = 0; b < numBuckets; ++b) {
                profile.curve[b].ppWeight = safeFinite(
                    static_cast<float>((rawWeights[b] / totalRawWeight) * static_cast<double>(profile.maxPP))
                );
            }
        }

        // Build final ChokePoint list with exact X spans and summed ppWeight.
        profile.chokePoints.reserve(spans.size());
        for (uint32_t i = 0; i < static_cast<uint32_t>(spans.size()); ++i) {
            auto const& sp = spans[i];
            float cpWeight = 0.f;
            uint16_t cpMinWin = std::numeric_limits<uint16_t>::max();
            for (uint32_t b = sp.lo; b <= sp.hi; ++b) {
                cpWeight += profile.curve[b].ppWeight;
                if (profile.curve[b].minWindowTicks > 0) {
                    cpMinWin = std::min(cpMinWin, profile.curve[b].minWindowTicks);
                }
            }
            profile.chokePoints.push_back(ChokePoint{
                .id = i + 1u,
                .startX = profile.curve[sp.lo].startX,
                .endX = profile.curve[sp.hi].endX,
                .peakX = 0.5f * (profile.curve[sp.peak].startX + profile.curve[sp.peak].endX),
                .progressPct = profile.curve[sp.peak].progressPct,
                .peakStrain = sp.peakStrain,
                .minWindowTicks = (cpMinWin == std::numeric_limits<uint16_t>::max()) ? static_cast<uint16_t>(0) : cpMinWin,
                .ppWeight = safeFinite(cpWeight)
            });
        }

        // Cache local-only actions and source inputs for Export Replay & Click Editor.
        if (!meta.sourceInputs.empty()) {
            profile.scannedInputs = meta.sourceInputs;
        } else {
            profile.scannedInputs.reserve(actions.size() * 2u);
            for (size_t i = 0; i < actions.size(); ++i) {
                auto const& a = actions[i];
                profile.scannedInputs.push_back(TickInput{
                    .tick = a.tick,
                    .isPress = a.isPress,
                    .isPlayer2 = false
                });
                if (a.isPress) {
                    uint32_t relTick = a.tick + 8u;
                    if (i + 1u < actions.size() && actions[i + 1u].tick > a.tick + 1u) {
                        relTick = std::min(relTick, actions[i + 1u].tick - 1u);
                    }
                    if (relTick > a.tick) {
                        profile.scannedInputs.push_back(TickInput{
                            .tick = relTick,
                            .isPress = false,
                            .isPlayer2 = false
                        });
                    }
                }
            }
        }
        profile.scannedActions = std::move(actions);

        return profile;
    }

} // namespace gdpp::core
