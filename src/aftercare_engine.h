// src/aftercare_engine.h — Block 5 #13: Post-Scene Aftercare.
// Smoothly transitions an ending scene into calm post-scene rest (cuddle/idle, sleep, smoke/relax,
// or gentle delayed redress) while Afterglow plays out, with instant skip on pressing End again.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "natives.h"
#include "ostim_graph.h"
#include "ostim_thread.h"

namespace ostim {

enum class AftercareMode : int {
    Auto          = 0,  // picks CuddleIdle on bed/2P+, SmokeRelax outdoors/1P, GentleRedress otherwise
    CuddleIdle    = 1,  // transitions to calm cuddle/idle node at slow breathing speed
    RestSleep     = 2,  // transitions to calm rest/sleep pose (especially on bed/bench)
    SmokeRelax    = 3,  // calm slow idle followed by post-release smoke/lean relaxation scenario
    GentleRedress = 4   // gentle slow idle then redresses actors softly before releasing
};

enum class AftercareState : uint8_t {
    Inactive  = 0,
    Active    = 1,
    Completed = 2
};

struct AftercareSnapshot {
    bool          active       = false;
    AftercareMode resolvedMode = AftercareMode::CuddleIdle;
    float         elapsedSec   = 0.0f;
    float         durationSec  = 8.0f;
    bool          redressDone  = false;
};

class AftercareEngine {
public:
    // ---- Pure-logic helpers (unit-testable offline) ----
    static AftercareMode resolveMode(AftercareMode requested,
                                     const std::string& furnitureType,
                                     int actorCount,
                                     bool hadClimax) {
        if (requested != AftercareMode::Auto) return requested;
        const std::string ft = strutil::toLower(furnitureType);
        if (ft == "bed" || ft == "car_backseat") {
            return hadClimax ? AftercareMode::RestSleep : AftercareMode::CuddleIdle;
        }
        if (actorCount >= 2) {
            return hadClimax ? AftercareMode::CuddleIdle : AftercareMode::GentleRedress;
        }
        return AftercareMode::SmokeRelax;
    }

    static const char* modeLabel(AftercareMode m) {
        switch (m) {
            case AftercareMode::Auto:          return "Auto";
            case AftercareMode::CuddleIdle:    return "Cuddle / Idle";
            case AftercareMode::RestSleep:     return "Rest / Sleep";
            case AftercareMode::SmokeRelax:    return "Smoke / Relax";
            case AftercareMode::GentleRedress: return "Gentle Redress";
            default:                           return "Auto";
        }
    }

    // Finds the best calm non-sexual idle/cuddle/sleep node for the active actor count & furniture.
    static const SceneNode* findCalmAftercareNode(const GraphTable& graph,
                                                  int actorCount,
                                                  const std::string& furnitureType,
                                                  AftercareMode mode) {
        if (graph.playableSceneCount() == 0 || actorCount <= 0) return nullptr;
        const SceneNode* bestNode  = nullptr;
        int              bestScore = -100000;

        auto candidates = graph.getNodesFor(actorCount, furnitureType);
        if (candidates.empty() && !furnitureType.empty()) {
            candidates = graph.getNodesFor(actorCount, "");
        }
        for (const SceneNode* n : candidates) {
            if (!n || !n->hasAnimation || n->isTransition) continue;
            if (n->actorCount() != actorCount) continue;
            if (graph.isNodeSexual(*n)) continue;

            int score = 0;
            const std::string hay = strutil::toLower(n->id + " " + n->displayName);
            if (hay.find("cuddle") != std::string::npos || hay.find("hug") != std::string::npos ||
                hay.find("embrace") != std::string::npos || hay.find("hold") != std::string::npos) {
                score += (mode == AftercareMode::CuddleIdle) ? 40 : 20;
            }
            if (hay.find("sleep") != std::string::npos || hay.find("rest") != std::string::npos ||
                hay.find("lie") != std::string::npos || hay.find("lay") != std::string::npos) {
                score += (mode == AftercareMode::RestSleep) ? 45 : 15;
            }
            if (hay.find("idle") != std::string::npos || hay.find("relax") != std::string::npos ||
                hay.find("kiss") != std::string::npos) {
                score += 18;
            }
            for (const std::string& t : n->tags) {
                const std::string tl = strutil::toLower(t);
                if (tl == "idle" || tl == "cuddling" || tl == "romantic" || tl == "loving") score += 22;
                if (tl == "sleeping" || tl == "resting") score += (mode == AftercareMode::RestSleep) ? 35 : 10;
            }
            if (!n->furnitureType.empty() && strutil::toLower(n->furnitureType) == strutil::toLower(furnitureType)) {
                score += 12;
            }
            if (score > bestScore) {
                bestScore = score;
                bestNode  = n;
            }
        }
        return bestNode;
    }

    // ---- Runtime lifecycle ----
    bool isActive() const { return state_ == AftercareState::Active; }
    AftercareState state() const { return state_; }
    AftercareMode  resolvedMode() const { return resolvedMode_; }
    float          elapsedSec() const { return elapsedSec_; }
    float          durationSec() const { return durationSec_; }

    AftercareSnapshot snapshot() const {
        AftercareSnapshot s{};
        s.active       = (state_ == AftercareState::Active);
        s.resolvedMode = resolvedMode_;
        s.elapsedSec   = elapsedSec_;
        s.durationSec  = durationSec_;
        s.redressDone  = redressTriggered_;
        return s;
    }

    // Begins aftercare on a still-active OStimThread. Returns true if entered aftercare,
    // false if caller should stop the scene immediately.
    bool begin(OStimThread& thread,
               const GraphTable& graph,
               AftercareMode requestedMode,
               float durationSec,
               bool redressOnEnd) {
        if (!thread.isActive()) return false;

        bool hadClimax = false;
        for (const auto& a : thread.actors()) {
            if (a.climaxCount > 0 || a.isClimaxing || a.isAfterglow) {
                hadClimax = true;
                break;
            }
        }

        resolvedMode_     = resolveMode(requestedMode, thread.furniture().type, thread.actorCount(), hadClimax);
        durationSec_      = std::clamp(durationSec, 2.5f, 30.0f);
        elapsedSec_       = 0.0f;
        redressOnEnd_     = redressOnEnd;
        redressTriggered_ = false;
        state_            = AftercareState::Active;

        const SceneNode* calmNode =
            findCalmAftercareNode(graph, thread.actorCount(), thread.furniture().type, resolvedMode_);
        thread.enterAftercareMode(calmNode);
        return true;
    }

    // Pure state-machine advance (returns true on the exact tick when aftercare finishes and
    // caller should finalize stopActiveScene).
    bool tickPure(float dtSec, bool* outShouldRedressNow = nullptr) {
        if (outShouldRedressNow) *outShouldRedressNow = false;
        if (state_ != AftercareState::Active) return false;
        dtSec = std::clamp(dtSec, 0.0f, 0.25f);
        elapsedSec_ += dtSec;

        // Gentle delayed redress triggers at 70% of aftercare duration when redressOnEnd is active
        if (!redressTriggered_ && redressOnEnd_ &&
            (resolvedMode_ == AftercareMode::GentleRedress || resolvedMode_ == AftercareMode::SmokeRelax ||
             resolvedMode_ == AftercareMode::CuddleIdle) &&
            elapsedSec_ >= durationSec_ * 0.70f) {
            redressTriggered_ = true;
            if (outShouldRedressNow) *outShouldRedressNow = true;
        }

        if (elapsedSec_ >= durationSec_) {
            state_ = AftercareState::Completed;
            return true;
        }
        return false;
    }

    // Runtime tick integrated with OStimThread. Returns true when aftercare finishes and caller should finalize stop.
    bool tick(float dtSec, OStimThread& thread) {
        if (state_ != AftercareState::Active) return false;
        if (!thread.isActive()) {
            reset();
            return false;
        }

        bool doRedress = false;
        const bool done = tickPure(dtSec, &doRedress);
        if (doRedress && thread.hasAnyActorUndressed()) {
            thread.toggleAllUndress();
        }
        return done;
    }

    // Optional post-release GTA relaxation scenario (called right after actors unlock).
    void applyPostReleaseScenario(const std::vector<Ped>& releasedActors) const {
        if (resolvedMode_ != AftercareMode::SmokeRelax) return;
        if (!nativeExists(nid::TASK_START_SCENARIO_IN_PLACE)) return;
        for (const Ped& p : releasedActors) {
            if (!safety::isAdultLivingHumanPed(p)) continue;
            if (nat::isPedAPlayer(p)) continue;  // Never lock player controls after scene release
            nat::taskStartScenarioInPlace(p, "WORLD_HUMAN_SMOKING", 0, true);
        }
    }

    // Instant cancel (e.g. pressing End a second time)
    void skip() {
        state_ = AftercareState::Completed;
    }

    void reset() {
        state_            = AftercareState::Inactive;
        elapsedSec_       = 0.0f;
        redressTriggered_ = false;
    }

private:
    AftercareState state_            = AftercareState::Inactive;
    AftercareMode  resolvedMode_     = AftercareMode::CuddleIdle;
    float          elapsedSec_       = 0.0f;
    float          durationSec_      = 8.0f;
    bool           redressOnEnd_     = true;
    bool           redressTriggered_ = false;
};

}  // namespace ostim
