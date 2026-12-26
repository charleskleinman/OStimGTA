// src/multithread_manager.h — Block 5 #11: OStim NPCs / ONights (Autonomous Background Scenes & Multi-Thread).
// Manages up to 3 concurrent background NPC OStimThread instances (threadGroupId 1..3) running in parallel
// alongside the player's main thread (threadGroupId 0), respecting the 8-actor SkeletonManager budget,
// enforcing strict adult-only checks, and supporting seamless player join on the fly.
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
#include "ostim_alignment.h"
#include "ostim_furniture.h"
#include "ostim_graph.h"
#include "ostim_thread.h"

namespace ostim {

struct BgThreadSummary {
    int         index          = 0;
    bool        active         = false;
    std::string sceneName;
    std::string furnitureLabel;
    int         actorCount     = 0;
    float       distFromPlayer = 0.0f;
    Vector3     anchorPos{};
};

struct BgJoinPayload {
    std::vector<Ped> actors;
    FurnitureSpot    furniture{};
    std::string      sceneId;
};

class MultiThreadManager {
public:
    static constexpr int   kMaxBgThreads     = 3;      // threadGroupId 1..3 (0 = player main thread)
    static constexpr int   kMaxTotalSkelSlots = 8;     // matches skel::kMaxActors
    static constexpr float kMaxBgDistanceM   = 65.0f;  // auto-stop bg scene if player leaves area
    static constexpr float kMaxBgDurationSec = 180.0f; // rotate autonomous scenes naturally

    // ---- Pure-logic helpers (unit-testable without game natives) ----
    static int computeAvailableActorBudget(int maxTotalActors,
                                           int mainThreadActors,
                                           int activeBgActors) {
        const int used = std::max(0, mainThreadActors) + std::max(0, activeBgActors);
        return std::max(0, maxTotalActors - used);
    }

    static bool isNightHour(int clockHour) {
        const int h = ((clockHour % 24) + 24) % 24;
        return (h >= 21 || h < 6);
    }

    static float computeAutonomousSpawnChance(int clockHour, bool isIndoor, float baseChance = 0.35f) {
        float c = baseChance;
        if (isNightHour(clockHour)) c += 0.25f;
        if (isIndoor)               c += 0.20f;
        return std::clamp(c, 0.10f, 0.95f);
    }

    static uint8_t groupIdForSlot(int bgIdx) {
        return static_cast<uint8_t>(std::clamp(bgIdx, 0, kMaxBgThreads - 1) + 1);
    }

    // ---- Configuration ----
    void applyConfig(const OStimConfig& cfg) {
        enabled_          = cfg.enableBgNpcScenes;
        maxBgThreads_     = std::clamp(cfg.bgNpcMaxThreads, 1, kMaxBgThreads);
        spawnIntervalSec_ = std::clamp(cfg.bgNpcSpawnIntervalSec, 10.0f, 300.0f);
        searchRadius_     = std::clamp(cfg.bgNpcSearchRadius, 8.0f, 45.0f);
        redressOnEnd_     = cfg.redressOnEnd;
        for (int i = 0; i < kMaxBgThreads; ++i) {
            slots_[i].thread.applyConfig(cfg);
            slots_[i].thread.setBackgroundMode(true, groupIdForSlot(i));
        }
    }

    bool isEnabled() const { return enabled_; }
    int  maxBgThreads() const { return maxBgThreads_; }

    int activeCount() const {
        int n = 0;
        for (int i = 0; i < kMaxBgThreads; ++i) {
            if (slots_[i].thread.isActive()) ++n;
        }
        return n;
    }

    int totalActiveBgActors() const {
        int n = 0;
        for (int i = 0; i < kMaxBgThreads; ++i) {
            if (slots_[i].thread.isActive()) n += slots_[i].thread.actorCount();
        }
        return n;
    }

    bool isPedInAnyBgThread(Ped ped) const {
        if (!ped.valid()) return false;
        for (int i = 0; i < kMaxBgThreads; ++i) {
            if (!slots_[i].thread.isActive()) continue;
            for (const auto& a : slots_[i].thread.actors()) {
                if (a.ped == ped) return true;
            }
        }
        return false;
    }

    std::vector<Ped> collectAllBgActors() const {
        std::vector<Ped> out;
        for (int i = 0; i < kMaxBgThreads; ++i) {
            if (!slots_[i].thread.isActive()) continue;
            for (const auto& a : slots_[i].thread.actors()) {
                if (a.ped.valid()) out.push_back(a.ped);
            }
        }
        return out;
    }

    // ---- Main per-frame tick ----
    void tick(float dtSec,
              Ped playerPed,
              int mainThreadActorCount,
              const std::vector<Ped>& excludedPeds,
              GraphTable& graph,
              AlignmentDB& align,
              const std::function<ThreadCallbacks(uint8_t groupId)>& cbFactory) {
        dtSec = std::clamp(dtSec, 0.0f, 0.25f);
        if (dtSec <= 0.0f) return;

        const bool hasPlayer = nat::doesEntityExist(playerPed);
        const Vector3 pPos   = hasPlayer ? nat::getEntityCoords(playerPed) : Vector3{};

        // 1. Tick all active background threads & retire stale/distant ones
        for (int i = 0; i < kMaxBgThreads; ++i) {
            BgSlot& s = slots_[i];
            if (!s.thread.isActive()) continue;
            s.ageSec += dtSec;
            s.thread.tick(dtSec);
            if (!s.thread.isActive()) {
                s.ageSec = 0.0f;
                continue;
            }

            bool shouldStop = (s.ageSec >= s.maxDurationSec);
            if (!shouldStop && hasPlayer) {
                const Vector3 aPos = s.thread.anchorPos();
                const float dx = aPos.x - pPos.x;
                const float dy = aPos.y - pPos.y;
                if (dx * dx + dy * dy > kMaxBgDistanceM * kMaxBgDistanceM) {
                    shouldStop = true;
                }
            }
            if (shouldStop) {
                s.thread.stop(redressOnEnd_);
                s.ageSec = 0.0f;
            }
        }

        // 2. Autonomous ONights scheduler
        if (!enabled_ || !hasPlayer || graph.playableSceneCount() == 0) return;
        if (activeCount() >= maxBgThreads_) {
            spawnTimer_ = 0.0f;
            return;
        }
        if (computeAvailableActorBudget(kMaxTotalSkelSlots, mainThreadActorCount, totalActiveBgActors()) < 2) {
            return;
        }

        spawnTimer_ += dtSec;
        if (spawnTimer_ < spawnIntervalSec_) return;
        spawnTimer_ = 0.0f;

        const int clockHr  = nat::getClockHours();
        const bool indoor  = (nat::getInteriorFromEntity(playerPed) != 0);
        const float chance = computeAutonomousSpawnChance(clockHr, indoor, 0.38f);
        rngState_ = rngState_ * 1664525u + 1013904223u;
        const float roll   = static_cast<float>((rngState_ >> 8) & 0xFFFFu) / 65535.0f;
        if (roll > chance) return;

        spawnNearbyBgScene(playerPed, mainThreadActorCount, excludedPeds, graph, align, cbFactory, nullptr);
    }

    // ---- Manual or Autonomous 2P Background NPC Scene Spawn ----
    bool spawnNearbyBgScene(Ped playerPed,
                            int mainThreadActorCount,
                            const std::vector<Ped>& excludedPeds,
                            GraphTable& graph,
                            AlignmentDB& align,
                            const std::function<ThreadCallbacks(uint8_t groupId)>& cbFactory,
                            std::string* outReason = nullptr) {
        if (!nat::doesEntityExist(playerPed) || graph.playableSceneCount() == 0) {
            if (outReason) *outReason = "Graph not ready";
            return false;
        }
        if (computeAvailableActorBudget(kMaxTotalSkelSlots, mainThreadActorCount, totalActiveBgActors()) < 2) {
            if (outReason) *outReason = "Actor slot limit reached (max 8)";
            return false;
        }

        int freeIdx = -1;
        for (int i = 0; i < maxBgThreads_; ++i) {
            if (!slots_[i].thread.isActive()) {
                freeIdx = i;
                break;
            }
        }
        if (freeIdx < 0) {
            if (outReason) *outReason = "Max background threads active";
            return false;
        }

        auto isExcluded = [&](Ped p) -> bool {
            if (p == playerPed) return true;
            for (const Ped& ex : excludedPeds) {
                if (ex == p) return true;
            }
            return isPedInAnyBgThread(p);
        };

        struct Cand {
            Ped     ped{};
            Vector3 pos{};
            float   distFromPlayer = 0.0f;
        };
        std::vector<Cand> cands;
        const Vector3 pPos = nat::getEntityCoords(playerPed);
        const float maxR2  = searchRadius_ * searchRadius_;

        nat::forEachNearbyPed(playerPed, [&](Entity e) {
            if (isExcluded(e)) return;
            if (!nat::isEntityVisible(e)) return;
            if (!safety::isAdultLivingHumanPed(e)) return;
            const Vector3 ep = nat::getEntityCoords(e);
            const float dx = ep.x - pPos.x;
            const float dy = ep.y - pPos.y;
            const float dz = ep.z - pPos.z;
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 >= 2.25f && d2 <= maxR2) {  // at least 1.5m from player so it doesn't hijack player space
                cands.push_back(Cand{e, ep, std::sqrt(d2)});
            }
        });

        if (cands.size() < 2) {
            if (outReason) *outReason = "Need at least 2 nearby adult NPCs";
            return false;
        }

        // Pick closest pair of NPCs to each other (within 14m)
        int bestA = -1, bestB = -1;
        float bestPairDist2 = 14.0f * 14.0f;
        for (size_t i = 0; i < cands.size(); ++i) {
            for (size_t j = i + 1; j < cands.size(); ++j) {
                const float dx = cands[i].pos.x - cands[j].pos.x;
                const float dy = cands[i].pos.y - cands[j].pos.y;
                const float dz = cands[i].pos.z - cands[j].pos.z;
                const float d2 = dx * dx + dy * dy + dz * dz;
                if (d2 < bestPairDist2) {
                    bestPairDist2 = d2;
                    bestA = static_cast<int>(i);
                    bestB = static_cast<int>(j);
                }
            }
        }
        if (bestA < 0 || bestB < 0) {
            // Fallback to two closest NPCs
            std::sort(cands.begin(), cands.end(),
                      [](const Cand& a, const Cand& b) { return a.distFromPlayer < b.distFromPlayer; });
            bestA = 0;
            bestB = 1;
        }

        const std::vector<Ped> pair = {cands[static_cast<size_t>(bestA)].ped,
                                       cands[static_cast<size_t>(bestB)].ped};

        // Safe floor placement for autonomous background NPC scenes:
        // Always anchor on verified flat walkable ground at pair[0] ("none") rather than
        // auto-snapping onto heuristic prop bboxes (which can misclassify cafe/diner tables or
        // display counters as chairs/benches). Trust FurnitureScanner's groundZ directly — do NOT
        // subtract 0.95m from p0Pos.z because seated NPCs sit ~0.5m lower, which sinks actors below floor.
        FurnitureSpot chosenSpot{};
        const auto spots = FurnitureScanner::scanNearby(pair[0], 2.0f);
        if (!spots.empty()) {
            chosenSpot = spots[0];  // Current Ground ("none")
        }

        const SceneNode* startNode = graph.getRandomStartNode(2, chosenSpot.valid ? chosenSpot.type : "none");
        if (!startNode) {
            chosenSpot = FurnitureSpot{};
            startNode  = graph.getRandomStartNode(2, "none");
        }
        if (!startNode) {
            if (outReason) *outReason = "No compatible 2P scene";
            return false;
        }

        const uint8_t grp = groupIdForSlot(freeIdx);
        BgSlot& slot = slots_[freeIdx];
        slot.thread.setBackgroundMode(true, grp);
        ThreadCallbacks cb = cbFactory ? cbFactory(grp) : ThreadCallbacks{};
        // Background threads never spam global notifications
        cb.onNotify = nullptr;

        if (!slot.thread.start(pair, chosenSpot.valid ? &chosenSpot : nullptr, startNode, graph, align, cb)) {
            if (outReason) *outReason = "Failed to start background thread";
            return false;
        }
        // Enable AutoMode so background NPC couples naturally progress through foreplay/main scenes
        if (!slot.thread.isAutoMode()) {
            slot.thread.toggleAutoMode();
        }
        slot.ageSec         = 0.0f;
        slot.maxDurationSec = kMaxBgDurationSec;
        return true;
    }

    // ---- Join Background Scene on the Fly ----
    // Extracts the background thread's living actors and furniture, releases the background slot
    // WITHOUT redressing so the player can seamlessly promote them into a 3P (or 2P) main scene.
    bool prepareJoinBgThread(int bgIdx, BgJoinPayload& outPayload) {
        outPayload = BgJoinPayload{};
        if (bgIdx < 0 || bgIdx >= kMaxBgThreads) return false;
        BgSlot& slot = slots_[bgIdx];
        if (!slot.thread.isActive()) return false;

        outPayload.furniture = slot.thread.furniture();
        if (const SceneNode* n = slot.thread.currentNode()) {
            outPayload.sceneId = n->id;
        }
        for (const auto& a : slot.thread.actors()) {
            if (safety::isAdultLivingHumanPed(a.ped)) {
                outPayload.actors.push_back(a.ped);
            }
        }
        slot.thread.stop(/*redress=*/false);
        slot.ageSec = 0.0f;
        return !outPayload.actors.empty();
    }

    // ---- External API: a scene for two given people (no search, no automatic choice of who) ----
    // Returns the slot index, or -1 with the reason.
    int startExternalScene(const std::vector<Ped>& pair,
                           const SceneNode* startNode,
                           GraphTable& graph,
                           AlignmentDB& align,
                           const std::function<ThreadCallbacks(uint8_t groupId)>& cbFactory,
                           std::string* outReason = nullptr) {
        const auto fail = [&](const char* why) { if (outReason) *outReason = why; return -1; };
        if (pair.size() != 2 || !startNode) return fail("No compatible 2P scene");
        for (const Ped& p : pair) {
            if (!safety::isAdultLivingHumanPed(p)) return fail("Adults only");
            if (isPedInAnyBgThread(p)) return fail("Already in a scene");
        }
        int idx = -1;
        for (int i = 0; i < maxBgThreads_ && idx < 0; ++i) if (!slots_[i].thread.isActive()) idx = i;
        if (idx < 0) return fail("Max background threads active");
        FurnitureSpot spot{};
        const auto spots = FurnitureScanner::scanNearby(pair[0], 2.0f);
        if (!spots.empty()) spot = spots[0];  // Current Ground ("none"), as in spawnNearbyBgScene
        BgSlot& slot = slots_[idx];
        slot.thread.setBackgroundMode(true, groupIdForSlot(idx));
        ThreadCallbacks cb = cbFactory ? cbFactory(groupIdForSlot(idx)) : ThreadCallbacks{};
        cb.onNotify = nullptr;
        if (!slot.thread.start(pair, spot.valid ? &spot : nullptr, startNode, graph, align, cb)) {
            return fail("Failed to start background thread");
        }
        slot.ageSec         = 0.0f;
        slot.maxDurationSec = kMaxBgDurationSec;
        return idx;
    }

    OStimThread& externalThread(int bgIdx) { return slots_[std::clamp(bgIdx, 0, kMaxBgThreads - 1)].thread; }

    void stopThread(int bgIdx, bool redress = true) {
        if (bgIdx < 0 || bgIdx >= kMaxBgThreads) return;
        if (slots_[bgIdx].thread.isActive()) {
            slots_[bgIdx].thread.stop(redress);
        }
        slots_[bgIdx].ageSec = 0.0f;
    }

    void stopAll(bool redress = true) {
        for (int i = 0; i < kMaxBgThreads; ++i) {
            stopThread(i, redress);
        }
    }

    std::vector<BgThreadSummary> buildSummaries(const Vector3& playerPos) const {
        std::vector<BgThreadSummary> out;
        for (int i = 0; i < kMaxBgThreads; ++i) {
            if (!slots_[i].thread.isActive()) continue;
            BgThreadSummary sum{};
            sum.index          = i;
            sum.active         = true;
            sum.actorCount     = slots_[i].thread.actorCount();
            sum.anchorPos      = slots_[i].thread.anchorPos();
            sum.furnitureLabel = slots_[i].thread.furniture().label;
            if (const SceneNode* n = slots_[i].thread.currentNode()) {
                sum.sceneName = n->displayName;
            }
            const float dx = sum.anchorPos.x - playerPos.x;
            const float dy = sum.anchorPos.y - playerPos.y;
            sum.distFromPlayer = std::sqrt(dx * dx + dy * dy);
            out.push_back(std::move(sum));
        }
        return out;
    }

private:
    struct BgSlot {
        OStimThread thread;
        float       ageSec         = 0.0f;
        float       maxDurationSec = kMaxBgDurationSec;
    };

    BgSlot   slots_[kMaxBgThreads]{};
    bool     enabled_          = false;
    int      maxBgThreads_     = 2;
    float    spawnIntervalSec_ = 45.0f;
    float    searchRadius_     = 22.0f;
    bool     redressOnEnd_     = true;
    float    spawnTimer_       = 0.0f;
    uint32_t rngState_         = 0x6A09E667u;
};

}  // namespace ostim
