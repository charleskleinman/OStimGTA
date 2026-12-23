// src/social_reactions.h — Block 5 #12: Social Consequences / OCrime (Bystander & Police Reactions).
// Detects public vs private locations, drives realistic bystander AI reactions (watching, filming on phone,
// getting embarrassed/leaving, fleeing & reporting to police), optional wanted level + public indecency fines,
// and an instant "Private Mode / Ignore Bystanders" toggle.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "config.h"
#include "natives.h"

namespace ostim {

enum class BystanderReaction : uint8_t {
    None        = 0,
    Watch       = 1,  // stops and watches / cheers
    FilmPhone   = 2,  // pulls out phone to film (WORLD_HUMAN_MOBILE_FILM_SHOCKING)
    Embarrassed = 3,  // turns away & leaves briskly
    FleeReport  = 4   // flees and calls police -> increments witness report count
};

struct SocialEvaluationInput {
    bool     isPrivateLocation = false;
    bool     isNight           = false;
    float    distanceMeters    = 10.0f;
    bool     isSexualScene     = true;
    uint32_t pedSeed           = 0;
};

struct SocialStatusSnapshot {
    bool isPublicSpot       = false;
    int  watchingCount      = 0;
    int  filmingCount       = 0;
    int  fleeingCount       = 0;
    int  reportCount        = 0;
    int  wantedLevelApplied = 0;
    int  totalFinesApplied  = 0;
};

class SocialReactionsManager {
public:
    static constexpr size_t kMaxTrackedBystanders = 16;
    static constexpr float  kDetectRadiusM        = 18.0f;
    static constexpr float  kReportDelaySec       = 4.0f;
    static constexpr float  kCrimeCooldownSec     = 45.0f;

    // ---- Pure-logic helpers (unit-testable without game natives) ----
    static BystanderReaction evaluateBystanderReaction(const SocialEvaluationInput& in) {
        if (in.isPrivateLocation || in.distanceMeters > 22.0f || in.distanceMeters < 0.0f) {
            return BystanderReaction::None;
        }
        const uint32_t roll = (in.pedSeed * 2654435761u) % 100u;

        // Public non-sexual cuddle/foreplay rarely triggers police reports
        if (!in.isSexualScene) {
            if (roll < 42u) return BystanderReaction::Watch;
            if (roll < 64u) return BystanderReaction::FilmPhone;
            if (roll < 92u) return BystanderReaction::Embarrassed;
            return BystanderReaction::FleeReport;
        }

        // Daytime public sexual scene has higher report rate than late night
        const uint32_t watchEnd  = in.isNight ? 38u : 30u;
        const uint32_t filmEnd   = in.isNight ? 66u : 54u;
        const uint32_t embarrEnd = in.isNight ? 86u : 76u;

        if (roll < watchEnd)  return BystanderReaction::Watch;
        if (roll < filmEnd)   return BystanderReaction::FilmPhone;
        if (roll < embarrEnd) return BystanderReaction::Embarrassed;
        return BystanderReaction::FleeReport;
    }

    static int computeTargetWantedLevel(int witnessReports, bool policeCrimeEnabled) {
        if (!policeCrimeEnabled || witnessReports <= 0) return 0;
        if (witnessReports >= 3) return 2;
        if (witnessReports >= 1) return 1;
        return 0;
    }

    static bool isPublicLocation(Ped playerPed, bool privateModeEnabled) {
        if (privateModeEnabled) return false;
        if (!nat::doesEntityExist(playerPed)) return false;
        // Interior ID != 0 generally indicates indoor/hotel/apartment privacy
        if (nativeExists(nid::GET_INTERIOR_FROM_ENTITY)) {
            if (nat::getInteriorFromEntity(playerPed) != 0) return false;
        }
        return true;
    }

    const SocialStatusSnapshot& status() const { return status_; }

    void tick(float dtSec,
              bool sceneActive,
              bool isSexualScene,
              const Vector3& scenePos,
              Ped playerPed,
              const std::vector<Ped>& excludedActors,
              const OStimConfig& cfg,
              const std::function<void(int fineAmount, int wantedStars)>& onCrimeTriggered = nullptr,
              const std::function<void(const std::string&)>& onNotify = nullptr) {
        dtSec = std::clamp(dtSec, 0.0f, 0.25f);
        if (crimeCooldown_ > 0.0f) {
            crimeCooldown_ = std::max(0.0f, crimeCooldown_ - dtSec);
        }

        if (!sceneActive || !cfg.enableSocialReactions || cfg.privateMode) {
            if (!tracked_.empty()) {
                clearAll();
            }
            status_.isPublicSpot = false;
            return;
        }

        const bool isPublic = isPublicLocation(playerPed, cfg.privateMode);
        status_.isPublicSpot = isPublic;
        if (!isPublic) {
            if (!tracked_.empty()) clearAll();
            return;
        }

        // 1. Update tracked bystanders and process witness police reports
        int watchCnt = 0, filmCnt = 0, fleeCnt = 0;
        for (size_t i = 0; i < tracked_.size(); ) {
            TrackedPed& tp = tracked_[i];
            if (!safety::isAdultLivingHumanPed(tp.ped)) {
                tracked_.erase(tracked_.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            tp.ageSec += dtSec;
            if (tp.reaction == BystanderReaction::Watch) {
                ++watchCnt;
            } else if (tp.reaction == BystanderReaction::FilmPhone) {
                ++filmCnt;
            } else if (tp.reaction == BystanderReaction::FleeReport) {
                ++fleeCnt;
                if (!tp.reportedCrime && tp.ageSec >= kReportDelaySec) {
                    tp.reportedCrime = true;
                    status_.reportCount += 1;
                    if (cfg.enablePoliceCrime && crimeCooldown_ <= 0.0f) {
                        const int stars = computeTargetWantedLevel(status_.reportCount, true);
                        if (stars > 0) {
                            applyPoliceConsequence(stars, cfg.publicFineAmount, onCrimeTriggered, onNotify);
                            crimeCooldown_ = kCrimeCooldownSec;
                        }
                    }
                }
            }
            ++i;
        }
        status_.watchingCount = watchCnt;
        status_.filmingCount  = filmCnt;
        status_.fleeingCount  = fleeCnt;

        // 2. Periodically scan for new bystanders (~0.8 Hz)
        scanAccum_ += dtSec;
        if (scanAccum_ < 1.25f) return;
        scanAccum_ = 0.0f;

        if (tracked_.size() >= kMaxTrackedBystanders || !nat::doesEntityExist(playerPed)) return;

        auto isExcluded = [&](Ped p) -> bool {
            if (p == playerPed) return true;
            for (const Ped& a : excludedActors) {
                if (a == p) return true;
            }
            for (const auto& t : tracked_) {
                if (t.ped == p) return true;
            }
            return false;
        };

        const int hour = nat::getClockHours();
        const bool isNight = (hour >= 21 || hour < 6);
        const float r2Max = kDetectRadiusM * kDetectRadiusM;

        nat::forEachNearbyPed(playerPed, [&](Entity e) {
            if (tracked_.size() >= kMaxTrackedBystanders) return;
            if (isExcluded(e)) return;
            if (!nat::isEntityVisible(e)) return;
            if (!safety::isAdultLivingHumanPed(e)) return;

            const Vector3 ep = nat::getEntityCoords(e);
            const float dx = ep.x - scenePos.x;
            const float dy = ep.y - scenePos.y;
            const float dz = ep.z - scenePos.z;
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 > r2Max || d2 < 1.2f) return;

            const uint32_t seed = static_cast<uint32_t>(e.a & 0xFFFFFFFFu) ^
                                  static_cast<uint32_t>(nat::getEntityModel(e) & 0xFFFFFFFFu);
            SocialEvaluationInput eval{};
            eval.isPrivateLocation = false;
            eval.isNight           = isNight;
            eval.distanceMeters    = std::sqrt(d2);
            eval.isSexualScene     = isSexualScene;
            eval.pedSeed           = seed;

            const BystanderReaction rx = evaluateBystanderReaction(eval);
            if (rx == BystanderReaction::None) return;

            dispatchReactionTask(e, ep, scenePos, rx);
            tracked_.push_back(TrackedPed{e, rx, 0.0f, false});
        });
    }

    void clearAll() {
        for (const auto& tp : tracked_) {
            if (nat::doesEntityExist(tp.ped) &&
                (tp.reaction == BystanderReaction::Watch || tp.reaction == BystanderReaction::FilmPhone)) {
                nat::clearPedTasks(tp.ped);
            }
        }
        tracked_.clear();
        status_.watchingCount = 0;
        status_.filmingCount  = 0;
        status_.fleeingCount  = 0;
        status_.reportCount   = 0;
        scanAccum_            = 0.0f;
    }

    void resetSessionStats() {
        clearAll();
        status_        = SocialStatusSnapshot{};
        crimeCooldown_ = 0.0f;
    }

private:
    struct TrackedPed {
        Ped               ped{};
        BystanderReaction reaction      = BystanderReaction::None;
        float             ageSec        = 0.0f;
        bool              reportedCrime = false;
    };

    static void dispatchReactionTask(Ped bystander, const Vector3& pedPos, const Vector3& scenePos, BystanderReaction rx) {
        const float dx = scenePos.x - pedPos.x;
        const float dy = scenePos.y - pedPos.y;
        const float faceHeadingRad = std::atan2(-dx, dy);

        switch (rx) {
            case BystanderReaction::Watch:
                nat::clearPedTasks(bystander);
                if (nativeExists(nid::TASK_TURN_PED_TO_FACE_COORD)) {
                    nat::taskTurnPedToFaceCoord(bystander, scenePos, 3500);
                } else {
                    nat::setPedDesiredHeading(bystander, faceHeadingRad);
                }
                if (nativeExists(nid::TASK_LOOK_AT_COORD)) {
                    nat::taskLookAtCoord(bystander, scenePos, 12000);
                }
                break;

            case BystanderReaction::FilmPhone:
                nat::clearPedTasks(bystander);
                nat::setPedDesiredHeading(bystander, faceHeadingRad);
                if (nativeExists(nid::TASK_START_SCENARIO_IN_PLACE)) {
                    nat::taskStartScenarioInPlace(bystander, "WORLD_HUMAN_MOBILE_FILM_SHOCKING", 0, true);
                } else if (nativeExists(nid::TASK_TURN_PED_TO_FACE_COORD)) {
                    nat::taskTurnPedToFaceCoord(bystander, scenePos, 8000);
                }
                if (nativeExists(nid::TASK_LOOK_AT_COORD)) {
                    nat::taskLookAtCoord(bystander, scenePos, 15000);
                }
                break;

            case BystanderReaction::Embarrassed:
                nat::clearPedTasks(bystander);
                if (nativeExists(nid::TASK_SMART_FLEE_COORD)) {
                    nat::taskSmartFleeCoord(bystander, scenePos, 28.0f, 12000);
                } else {
                    nat::setPedDesiredHeading(bystander, faceHeadingRad + 3.14159265f);
                }
                break;

            case BystanderReaction::FleeReport:
                nat::clearPedTasks(bystander);
                if (nativeExists(nid::TASK_SMART_FLEE_COORD)) {
                    nat::taskSmartFleeCoord(bystander, scenePos, 45.0f, 20000);
                } else {
                    nat::setPedDesiredHeading(bystander, faceHeadingRad + 3.14159265f);
                }
                break;

            case BystanderReaction::None:
            default:
                break;
        }
    }

    void applyPoliceConsequence(int targetStars,
                                int fineAmount,
                                const std::function<void(int, int)>& onCrimeTriggered,
                                const std::function<void(const std::string&)>& onNotify) {
        if (nativeExists(nid::SET_PLAYER_WANTED_LEVEL)) {
            const int cur = nat::getPlayerWantedLevel();
            if (cur < targetStars) {
                nat::setPlayerWantedLevel(targetStars);
            }
        }
        status_.wantedLevelApplied = std::max(status_.wantedLevelApplied, targetStars);
        if (fineAmount > 0) {
            status_.totalFinesApplied += fineAmount;
        }
        if (onCrimeTriggered) {
            onCrimeTriggered(fineAmount, targetStars);
        }
        if (onNotify) {
            char buf[128];
            if (fineAmount > 0) {
                std::snprintf(buf, sizeof(buf), "Public Indecency Reported! Wanted %d* (-$%d)", targetStars, fineAmount);
            } else {
                std::snprintf(buf, sizeof(buf), "Public Indecency Reported! Wanted %d*", targetStars);
            }
            onNotify(buf);
        }
    }

    std::vector<TrackedPed> tracked_;
    SocialStatusSnapshot    status_{};
    float                   scanAccum_     = 0.0f;
    float                   crimeCooldown_ = 0.0f;
};

}  // namespace ostim
