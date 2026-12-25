// src/ostim_thread.h — Core OStim scene playback thread: actor locking, transition queue,
// annotation dispatch, excitement/climax, AutoMode, rhythmic foley & thread-safe UI snapshot.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <limits>
#include <mutex>
#include <string>
#include <vector>

#include "config.h"
#include "i18n.h"
#include "natives.h"
#include "ostim_alignment.h"
#include "ostim_furniture.h"
#include "ostim_graph.h"
#include "saved_characters.h"
#include "vicepeds_compat.h"
#include "vsu_undress.h"

namespace ostim {

// Publishes __OSTIMGTA_SCENE_ACTIVE ("1"/"0") for sibling ViceHook mods (e.g. BodyDetails)
// strictly on state transition (zero OS calls while idle).
inline void setSceneActiveEnv(bool active) {
    static std::atomic<int> s_sceneEnvState{-1};
    const int want = active ? 1 : 0;
    if (s_sceneEnvState.exchange(want, std::memory_order_relaxed) != want) {
        SetEnvironmentVariableA("__OSTIMGTA_SCENE_ACTIVE", want ? "1" : "0");
    }
}

// ============================================================================
//  Engine Integration Callbacks (decouples thread from Skeleton/Audio/UI/etc.)
// ============================================================================
struct ActorFloorDef {
    Ped   ped{};
    float point[3]  = {0.0f, 0.0f, 0.0f};
    float normal[3] = {0.0f, 0.0f, 1.0f};
};

struct ThreadActorState;

struct ThreadCallbacks {
    std::function<void(int actorSlot, Ped ped, const std::string& animStem,
                       float phaseSec, float speed, bool looping, bool crossfade)> onPlayAnim;
    std::function<void(Ped ped)>                                                   onReleaseAnim;
    std::function<void(Ped ped, uint32_t stripMask, bool fullStrip,
                       const FemaleAppearance& femApp,
                       const MaleAppearance& maleApp)>                             onUndress;
    std::function<void(Ped ped, vsu::UndressStage stage, bool bottomOnly,
                       const FemaleAppearance& femApp,
                       const MaleAppearance& maleApp)>                             onUndressVsu;
    std::function<void(int actorIdx, Ped actorPed, bool actorIsFemale,
                       int partnerIdx, Ped partnerPed, uint8_t penisTargetMode,
                       bool isPullout, bool isFacial, bool isChest, bool isBack,
                       bool isThigh, bool partnerOral, float climaxDurSec)>        onClimaxEvent;
    std::function<void(Ped ped)>                                                   onRedress;
    std::function<bool(Ped ped, bool isFemale, bool isPlayer,
                       const FemaleAppearance& femApp,
                       const MaleAppearance& maleApp)>                             onApplyAppearance;
    std::function<void(Ped ped, const std::string& exprName, float excitement,
                       float speed, float lookPitch, float lookYaw)>               onFacialUpdate;
    std::function<void(const std::string& category, Vector3 pos, bool isFemale)>   onPlaySound;
    std::function<void(const std::string& msg)>                                    onNotify;
    std::function<bool(Ped ped, float outTargetChar[3], float outRootBindT[3])>    onQueryActorRoot;
    std::function<void(Ped ped, int sosBend)>                                      onSetSosBend;
    std::function<void(Ped ped, float scale)>                                      onSetScale;
    std::function<float(Ped ped)>                                                  onReadBodySize;
    std::function<bool(Ped ped, float scale)>                                      onWriteBodySize;
    std::function<bool(Ped ped, float& outHeadH, float& outMouthH,
                       float& outHipToSole)>                                       onQueryActorBindMetrics;
    std::function<void(Ped ped, float entityScale, float actorScale,
                       float sceneScale, float alignScale)>                        onSetScaleParams;
    std::function<void(Ped ped, float offX, float offY, float offZ, float yawRad)> onSetActorSceneTransform;
    std::function<void(const ActorFloorDef* floors, int count)>                    onUpdateHairFloors;
    std::function<bool(float& outMinZ)>                                            onQuerySceneMinBodyZ;
    std::function<void(Ped ped, const std::vector<SavedCharacterExpr>& exprs)>     onReapplyExprs;
    std::function<void(Ped ped)>                                                   onDeleteSpawnedPed;
    std::function<void(float playbackSpeed)>                                       onSetPlaybackSpeed;
    std::function<void(int actorIdx, Ped ped, const std::string& actorName)>       onClimax;
    std::function<void(const SceneNode* node)>                                     onNodeEntered;
};

enum class AutoModeStage : uint8_t {
    None = 0,
    Foreplay,
    Main,
    Pullout
};

// ============================================================================
//  Live Actor State & Thread-Safe UI Snapshot
// ============================================================================
struct ThreadActorState {
    Ped         ped{};
    int         origSlot      = 0;
    std::string name;
    bool        isPlayer       = false;
    bool        isFemale       = true;
    bool        spawnedByOStim = false;
    std::vector<SavedCharacterExpr> savedExprs;

    float       excitement    = 0.0f;
    float       maxExcitement = 100.0f;
    float       baseExcInc    = 0.0f;
    int         climaxCount      = 0;
    bool        isClimaxing      = false;
    float       climaxTimer      = 0.0f;
    uint64_t    climaxStartMs    = 0;
    bool        isAfterglow      = false;
    float       afterglowTimer   = 0.0f;
    uint64_t    afterglowStartMs = 0;
    float       stamina          = 1.0f;   // 1.0 = fresh, 0.15 = fatigued
    bool        hasExplicitLook  = false;  // true when scene JSON explicitly sets lookUp/Down/Left/Right

    float            moanCooldown  = 2.0f;
    bool             undressed     = false;
    uint32_t         strippedMask  = 0;
    vsu::ActorVsuController vsu{};
    FemaleAppearance femaleApp{};
    MaleAppearance   maleApp{};

    Vector3     savedPos{};
    float       savedHeading  = 0.0f;
    float       originZOffset = 0.95f;  // entity center height above ground Z

    float       origBodySize     = 1.0f;
    bool        hasOrigBodySize  = false;
    float       targetBodySize   = 1.0f;
    float       lastAppliedSize  = 1.0f;
    float       sceneActorScale  = 1.0f;

    float       lookPitch     = 0.0f;   // normalized -1..1 (+up, -down)
    float       lookYaw           = 0.0f;   // normalized -1..1 (+left, -right)
    int         sosOffset         = 0;      // per-clip annotation OStimBendSoS offset (reset on enterNode)
    float       coordsZShift      = 0.95f;  // auto-calibrated SET_ENTITY_COORDS Z offset (capsule half-height)
    bool        coordsZCalibrated = false;
    Vector3     lastAppliedPos{};
    float       lastAppliedHdg    = 0.0f;
    bool        hasAppliedPos     = false;
    float       lastSceneOffX     = 0.0f;
    float       lastSceneOffY     = 0.0f;
    float       lastSceneOffZ     = 0.0f;
    float       lastSceneYawRad   = 0.0f;
    bool        hasSceneTransform = false;

    // Per-actor animation tracking
    std::string animStem;
    float       clipDuration  = 2.0f;
    bool        clipLooping   = true;
    float       animPhaseSec  = 0.0f;
    bool        roleMoan      = false;
    bool        roleTalk      = false;
    bool        roleMuffled   = false;
    bool        isKissing       = false;
    bool        isGivingOral    = false;
    bool        isReceivingOral = false;
    bool        isIdlePose      = false;
    uint8_t     penisTargetMode = 0;  // 0=None, 1=Oral, 2=Handjob, 3=Other (boobjob/etc.), 4=Vaginal, 5=Anal
    int         penisTargetSlot = -1; // Vaginal/Anal: scene slot of the receiving actor
    std::string roleExpr;
    std::string actionExpr;
};

struct ActorSnapshot {
    std::string name;
    bool        isPlayer      = false;
    bool        isFemale      = true;
    float       excitement    = 0.0f;
    float       maxExcitement = 100.0f;
    int         climaxCount   = 0;
    bool        isClimaxing   = false;
    bool        isAfterglow   = false;
    float       stamina       = 1.0f;
    bool             undressed     = false;
    uint8_t          vsuStage      = 0;
    ActorAlign       align{};
    int              effectiveSosBend = 0;
    FemaleAppearance femaleApp{};
    MaleAppearance   maleApp{};
};

struct NavSnapshot {
    std::string destination;
    std::string label;
    std::string icon;
    int         priority     = 0;
    bool        hasAnimation = true;
};

struct ThreadSnapshot {
    bool                       active         = false;
    std::string                sceneId;
    std::string                sceneName;
    std::string                furnitureType;
    std::string                furnitureLabel;
    std::string                comboKey;
    int                        speedIndex     = 0;
    int                        speedCount     = 1;
    int                        rolePermIndex  = 0;
    int                        rolePermTotal  = 1;
    float                      displaySpeed   = 1.0f;
    float                      playbackSpeed  = 1.0f;
    float                      phaseSec       = 0.0f;
    float                      durationSec    = 2.0f;
    bool                       isTransition   = false;
    bool                       autoMode       = false;
    AutoModeStage              autoStage      = AutoModeStage::None;
    Vector3                    sceneShiftWorld{};   // anchorPos_ - baseAnchorPos_ (meters)
    float                      sceneShiftRotDeg = 0.0f;
    std::vector<ActorSnapshot> actors;
    std::vector<NavSnapshot>   navigations;
};

// ============================================================================
//  OStimThread — Scene Lifecycle, Playback & Simulation Controller
// ============================================================================
class OStimThread {
public:
    static constexpr int   kMaxActors = 8;
    static constexpr float kPi        = 3.14159265358979323846f;
    static constexpr float kDegToRad = kPi / 180.0f;
    static constexpr float kRadToDeg = 180.0f / kPi;

    bool isActive() const { return active_; }
    bool isPaused() const { return paused_; }
    void setPaused(bool p) { paused_ = active_ && p; }
    void stepPausedTime(float deltaSec) {
        if (!active_ || !std::isfinite(deltaSec)) return;
        const float nodeDur = std::max(0.15f, sceneDurationSec_);
        phaseSec_ = std::fmod(phaseSec_ + deltaSec, nodeDur);
        if (phaseSec_ < 0.0f) phaseSec_ += nodeDur;
        for (ThreadActorState& a : actors_) {
            const float dur = std::max(0.1f, a.clipDuration);
            float t = a.animPhaseSec + deltaSec;
            if (a.clipLooping && dur > 0.0f) {
                t = std::fmod(t, dur);
                if (t < 0.0f) t += dur;
            } else {
                t = std::clamp(t, 0.0f, dur);
            }
            a.animPhaseSec = t;
        }
        publishSnapshot();
    }
    const SceneNode* currentNode() const { return currentNode_; }
    // Logical destination node for UI navigation options: during a transition or multi-hop route,
    // immediately expose the destination node's navigations so the menu never goes blank for 1-3s.
    const SceneNode* navigationSourceNode() const {
        if (!currentNode_) return nullptr;
        if (!nodeQueue_.empty() && nodeQueue_.back() != nullptr) {
            return nodeQueue_.back();
        }
        if (currentNode_->isTransition && !currentNode_->destination.empty() && graph_) {
            if (const SceneNode* dst = graph_->findNode(currentNode_->destination)) {
                return dst;
            }
        }
        return currentNode_;
    }
    int actorCount() const { return static_cast<int>(actors_.size()); }
    const std::vector<ThreadActorState>& actors() const { return actors_; }

    int setActorGenderByModelKey(uint64_t modelKey, bool isFemale) {
        if (!modelKey) return 0;
        int updated = 0;
        for (auto& a : actors_) {
            if (a.ped.valid() && nat::doesEntityExist(a.ped) && nat::getEntityModel(a.ped) == modelKey) {
                a.isFemale = isFemale;
                ++updated;
            }
        }
        return updated;
    }
    const std::string& comboKey() const { return comboKey_; }
    const FurnitureSpot& furniture() const { return furniture_; }
    Vector3 anchorPos() const { return anchorPos_; }
    float anchorHeadingRad() const { return anchorHeadingRad_; }
    bool isAutoMode() const { return autoMode_; }
    AutoModeStage autoStage() const { return autoStage_; }
    int speedIndex() const { return speedIdx_; }
    int speedCount() const { return currentNode_ ? std::max(1, static_cast<int>(currentNode_->speeds.size())) : 1; }
    float phaseSec() const { return phaseSec_; }
    float playbackSpeed() const { return currentPlaybackSpeed(); }
    float sceneElapsedSec() const { return sceneElapsedSec_; }
    int totalClimaxCount() const {
        int total = 0;
        for (const auto& a : actors_) total += a.climaxCount;
        return total;
    }
    void setBackgroundMode(bool isBg, uint8_t groupId) {
        isBackground_  = isBg;
        threadGroupId_ = groupId;
    }
    bool    isBackgroundMode() const { return isBackground_; }
    uint8_t threadGroupId() const { return threadGroupId_; }
    bool    isInAftercareMode() const { return inAftercareMode_; }

    // Smooth post-scene Aftercare transition (Block 5 #13)
    void enterAftercareMode(const SceneNode* calmNode) {
        if (!active_) return;
        inAftercareMode_ = true;
        autoMode_        = false;
        autoStage_       = AutoModeStage::None;
        nodeQueue_.clear();
        for (auto& a : actors_) {
            a.isClimaxing      = false;
            a.climaxTimer      = 0.0f;
            a.isAfterglow      = true;
            a.afterglowTimer   = 30.0f;
            a.afterglowStartMs = GetTickCount64();
        }
        if (calmNode && calmNode->hasAnimation && calmNode->actorCount() == actorCount()) {
            enterNode(calmNode, true);
        } else {
            speedIdx_ = 0;
            pushFacialUpdates();
        }
        publishSnapshot();
    }

    float climaxDurationSec() const { return climaxDurationSec_; }
    float afterglowDurationSec() const { return 7.5f; }
    bool  edgingEnabled() const { return enableEdging_; }
    int climaxingActorIndex() const {
        for (int i = 0; i < static_cast<int>(actors_.size()); ++i) {
            if (actors_[static_cast<size_t>(i)].isClimaxing) return i;
        }
        return -1;
    }
    bool isAnyActorClimaxing() const { return climaxingActorIndex() >= 0; }
    bool isAnyActorAfterglow() const {
        for (const auto& a : actors_) {
            if (a.isAfterglow) return true;
        }
        return false;
    }
    bool isCurrentSceneOral() const {
        for (const auto& a : actors_) {
            if (a.isGivingOral || a.isReceivingOral) return true;
        }
        return false;
    }
    bool isCurrentSceneKiss() const {
        for (const auto& a : actors_) {
            if (a.isKissing) return true;
        }
        return false;
    }
    float displaySpeed() const { return currentDisplaySpeed(); }
    bool autoScaleActors() const { return autoScaleActors_; }
    void setAutoScaleActors(bool enabled) {
        if (autoScaleActors_ == enabled) return;
        autoScaleActors_ = enabled;
        if (active_ && currentNode_) {
            recomputeActorScales(true);
            applyAllActorTransforms();
            holdAllActorBodySizes();
        }
    }

    void setMaxPartnerScaleChange(float ratio) {
        const float r = std::clamp(ratio, 0.0f, 0.25f);
        if (std::fabs(maxPartnerScaleChange_ - r) < 1e-5f) return;
        maxPartnerScaleChange_ = r;
        if (active_ && currentNode_ && autoScaleActors_) {
            recomputeActorScales(true);
            applyAllActorTransforms();
            holdAllActorBodySizes();
        }
    }

    void applyConfig(const OStimConfig& cfg) {
        resetPositionOnEnd_          = cfg.resetPositionOnEnd;
        setMaxPartnerScaleChange(cfg.maxPartnerScaleChange);
        setAutoScaleActors(cfg.autoScaleActors);
        autoUndress_                 = cfg.autoUndress;
        undressAtStart_              = cfg.undressAtStart;
        partialUndressing_           = cfg.partialUndressing;
        vsuMode_                     = vsu::clampVsuMode(cfg.vsuMode);
        enableUndressAnim_           = cfg.enableUndressAnim;
        redressOnEnd_                = cfg.redressOnEnd;
        noDirt_                      = cfg.noDirt;
        rememberAppearance_          = cfg.rememberAppearance;
        defaultFemale_               = cfg.defaultFemale;
        defaultMale_                 = cfg.defaultMale;
        defaultFemale_.clamp();
        defaultMale_.clamp();
        maleExcitementMult_          = std::clamp(cfg.maleExcitementMult, 0.1f, 5.0f);
        femaleExcitementMult_        = std::clamp(cfg.femaleExcitementMult, 0.1f, 5.0f);
        excitementDecayRate_         = std::clamp(cfg.excitementDecayRate, 0.0f, 5.0f);
        postOrgasmExcitement_        = std::clamp(cfg.postOrgasmExcitement, 0.0f, 80.0f);
        climaxDurationSec_           = std::clamp(cfg.climaxDurationSec, 1.0f, 20.0f);
        useAutoClimaxAnims_          = cfg.useAutoClimaxAnims;
        enableAfterglow_             = cfg.enableAfterglow;
        enableEdging_                = cfg.enableEdging;
        enableClimaxSlowMo_          = cfg.enableClimaxSlowMo;
        endOnPlayerOrgasm_           = cfg.endOnPlayerOrgasm;
        endOnAllOrgasm_              = cfg.endOnAllOrgasm;
        autoSpeedControl_            = cfg.autoSpeedControl;
        autoModeAnimDurationSec_     = std::clamp(cfg.autoModeAnimDurationSec, 5.0f, 90.0f);
        autoModeForeplayThreshold_   = std::clamp(cfg.autoModeForeplayThreshold, 10.0f, 90.0f);
        autoModeForeplayDurationSec_ = std::clamp(cfg.autoModeForeplayDurationSec, 4.0f, 90.0f);
        autoModePullout_             = cfg.autoModePullout;
        autoModePulloutThreshold_    = std::clamp(cfg.autoModePulloutThreshold, 50.0f, 98.0f);
        moanIntervalScale_           = std::clamp(cfg.moanIntervalScale, 0.3f, 3.0f);
        enableStrokeFoley_           = cfg.enableStrokeFoley;
    }

    bool start(const std::vector<Ped>& peds,
               const FurnitureSpot* furn,
               const SceneNode* startNode,
               GraphTable& graph,
               AlignmentDB& align,
               const ThreadCallbacks& cb) {
        if (active_) {
            stop(true);
        }
        if (peds.empty()) {
            if (cb.onNotify) cb.onNotify(i18n::tr(i18n::Str::MsgThreadNoActors));
            return false;
        }

        // Strict adult-only safety check on EVERY actor before starting
        for (const Ped& p : peds) {
            if (!safety::isAdultLivingHumanPed(p)) {
                if (cb.onNotify) cb.onNotify(i18n::tr(i18n::Str::MsgAdultOnlyBlocked));
                return false;
            }
        }

        graph_ = &graph;
        align_ = &align;
        cb_    = cb;

        // Build actor states
        actors_.clear();
        actors_.reserve(peds.size());
        int partnerNum = 0;
        for (size_t i = 0; i < peds.size(); ++i) {
            const bool isPl = nat::isPedAPlayer(peds[i]);
            if (!isPl) ++partnerNum;
            actors_.push_back(initActorState(
                peds[i], static_cast<int>(i), false, {}, nullptr, nullptr, nullptr,
                partnerNum, peds.size()));
        }

        for (ThreadActorState& a : actors_) {
            a.hasSceneTransform = false;
        }
        rebuildComboKey();

        // Setup furniture anchor
        if (furn && furn->valid) {
            furniture_        = *furn;
            anchorPos_        = {furn->pos.x, furn->pos.y, furn->surfaceZ};
            anchorHeadingRad_ = furn->headingRad;
        } else {
            const ThreadActorState& lead = actors_[0];
            float gZ = lead.savedPos.z - lead.originZOffset;
            nat::getGroundZAndNormal({lead.savedPos.x, lead.savedPos.y, lead.savedPos.z + 0.5f}, gZ);
            furniture_            = FurnitureSpot{};
            furniture_.type       = "none";
            furniture_.label      = "Current Ground";
            furniture_.pos        = {lead.savedPos.x, lead.savedPos.y, gZ};
            // Note: GET_ENTITY_HEADING returns RADIANS in GTA VI 1.0.2.1.
            furniture_.headingRad = lead.savedHeading;
            furniture_.surfaceZ   = gZ;
            furniture_.valid      = true;
            anchorPos_            = furniture_.pos;
            anchorHeadingRad_     = furniture_.headingRad;
        }
        baseAnchorPos_        = anchorPos_;
        baseAnchorHeadingRad_ = anchorHeadingRad_;
        sceneShiftRotDeg_     = 0.0f;

        // Resolve initial scene node
        const SceneNode* initial = startNode;
        if (!initial || !initial->hasAnimation || initial->actorCount() != static_cast<int>(actors_.size())) {
            initial = graph_->getRandomStartNode(static_cast<int>(actors_.size()), furniture_.type);
        }
        if (!initial) {
            if (cb_.onNotify) cb_.onNotify(i18n::tr(i18n::Str::MsgNoCompatScene));
            actors_.clear();
            return false;
        }

        // Lock & prepare peds cleanly
        for (const ThreadActorState& a : actors_) {
            lockPedForScene(a.ped);
        }

        active_              = true;
        inAftercareMode_     = false;
        sceneElapsedSec_     = 0.0f;
        resetRolePermutations();
        autoMode_            = false;
        autoStage_           = AutoModeStage::None;
        autoStageTimer_      = 0.0f;
        autoNavTimer_        = 0.0f;
        strokeFoleyAccum_    = 0.0f;
        peakAnnCooldown_     = 0.0f;
        facialAccum_         = 0.0f;
        hairFloorAccum_      = 0.0f;
        hairFloorDirty_      = true;
        resetNoDirtStats();
        nodeQueue_.clear();

        if (!isBackground_) setSceneActiveEnv(true);
        enterNode(initial, false);

        // Optional undress immediately at scene start (if undressAtStart is enabled)
        if (undressAtStart_ && (cb_.onUndress || cb_.onUndressVsu)) {
            const bool bottomOnly = (vsuMode_ == vsu::VsuMode::BottomOnly);
            for (int i = 0; i < static_cast<int>(actors_.size()); ++i) {
                const bool noStrip = (currentNode_ && i < static_cast<int>(currentNode_->actors.size())) &&
                                     currentNode_->actors[static_cast<size_t>(i)].noStrip;
                if (noStrip) continue;
                ThreadActorState& a = actors_[static_cast<size_t>(i)];
                if (!a.undressed) {
                    if (bottomOnly && cb_.onUndressVsu) {
                        a.vsu.currentStage  = static_cast<uint8_t>(vsu::UndressStage::Nude);
                        a.vsu.pendingStage  = static_cast<uint8_t>(vsu::UndressStage::Nude);
                        a.vsu.stepDelaySec  = 0.0f;
                        a.vsu.introCueFired = false;
                        a.strippedMask     |= vsu::stageToEquivalentMask(vsu::UndressStage::Nude, true);
                        cb_.onUndressVsu(a.ped, vsu::UndressStage::Nude, true, a.femaleApp, a.maleApp);
                    } else if (vsuMode_ == vsu::VsuMode::Staged && cb_.onUndressVsu) {
                        // In Staged mode, strip outerwear immediately at scene start if still dressed.
                        if (a.vsu.currentStage < static_cast<uint8_t>(vsu::UndressStage::Outerwear)) {
                            a.vsu.currentStage  = static_cast<uint8_t>(vsu::UndressStage::Outerwear);
                            a.vsu.pendingStage  = std::max(a.vsu.pendingStage, a.vsu.currentStage);
                            a.vsu.stepDelaySec  = 0.0f;
                            a.strippedMask     |= vsu::stageToEquivalentMask(vsu::UndressStage::Outerwear, false);
                            cb_.onUndressVsu(a.ped, vsu::UndressStage::Outerwear, false, a.femaleApp, a.maleApp);
                        }
                    } else if (cb_.onUndress) {
                        a.undressed         = true;
                        a.strippedMask      = 0xFFFFFFFFu;
                        a.vsu.currentStage  = static_cast<uint8_t>(vsu::UndressStage::Nude);
                        a.vsu.pendingStage  = static_cast<uint8_t>(vsu::UndressStage::Nude);
                        a.vsu.stepDelaySec  = 0.0f;
                        a.vsu.introCueFired = false;
                        cb_.onUndress(a.ped, 0xFFFFFFFFu, true, a.femaleApp, a.maleApp);
                    }
                    if (!a.savedExprs.empty() && cb_.onReapplyExprs) {
                        cb_.onReapplyExprs(a.ped, a.savedExprs);
                    }
                    a.hasAppliedPos = false;
                }
            }
        }

        publishSnapshot();

        if (cb_.onNotify) {
            cb_.onNotify(std::string(i18n::tr(i18n::Str::MsgThreadSceneStarted)) + currentNode_->displayName);
        }
        return true;
    }

    void stop(bool redress = true) {
        if (!active_ && actors_.empty()) return;

        for (ThreadActorState& a : actors_) {
            if (nat::doesEntityExist(a.ped)) {
                if (cb_.onReleaseAnim) cb_.onReleaseAnim(a.ped);
                if (a.spawnedByOStim) {
                    if (cb_.onDeleteSpawnedPed) cb_.onDeleteSpawnedPed(a.ped);
                } else {
                    if (a.hasOrigBodySize && cb_.onWriteBodySize) {
                        cb_.onWriteBodySize(a.ped, a.origBodySize);
                    }
                    if (redress && cb_.onRedress) {
                        cb_.onRedress(a.ped);
                    }
                    unlockPedAfterScene(a, resetPositionOnEnd_);
                }
            }
        }
        washActorsDirt("scene end", /*sceneEnd=*/true);  // after redress; deleted spawns are skipped
        resetNoDirtStats();

        active_             = false;
        paused_             = false;
        inAftercareMode_    = false;
        sceneElapsedSec_    = 0.0f;
        currentNode_        = nullptr;
        rolePermIndex_      = 0;
        autoFloorLiftZ_     = 0.0f;
        autoFloorLocked_    = false;
        autoFloorWarmupSec_ = 0.0f;
        autoFloorEasing_    = false;
        rolePermTotal_  = 1;
        autoMode_       = false;
        autoStage_      = AutoModeStage::None;
        hairFloorAccum_ = 0.0f;
        hairFloorDirty_ = true;
        nodeQueue_.clear();
        actors_.clear();
        if (cb_.onUpdateHairFloors) cb_.onUpdateHairFloors(nullptr, 0);
        publishSnapshot();
        if (!isBackground_) setSceneActiveEnv(false);

        if (cb_.onNotify) cb_.onNotify(i18n::tr(i18n::Str::MsgThreadSceneEnded));
    }

    // Must be called every script fiber tick while active.
    void tick(float dtSec) {
        if (!active_ || !currentNode_ || !graph_) return;
        dtSec = std::clamp(dtSec, 0.0f, 0.25f);
        if (dtSec <= 0.0f) return;
        sceneElapsedSec_ += dtSec;

        // 1. Validate actors are still alive and valid
        for (const ThreadActorState& a : actors_) {
            if (!safety::isAdultLivingHumanPed(a.ped)) {
                stop(redressOnEnd_);
                return;
            }
        }

        // 1b. One-shot Auto Ground-Floor Lift (measured once after all transitions + pose crossfade settle, then locked!)
        updateAutoFloorLift(dtSec);

        // 2. Maintain actor alignment, lock & body size (single post-transform pass)
        applyAllActorTransforms();
        holdAllActorBodySizes();

        // 2b. Refresh hair floor collider planes (throttled ~4 Hz unless invalidated)
        hairFloorAccum_ += dtSec;
        if (hairFloorDirty_ || hairFloorAccum_ >= 0.25f) {
            publishHairFloors();
        }

        // 2c. "noDirt": wash ground dirt off the actors once a second (blocks accumulation)
        noDirtAccum_ += dtSec;
        if (noDirtAccum_ >= 1.0f) {
            noDirtAccum_ = 0.0f;
            washActorsDirt("periodic");
        }

        // PhotoMode Freeze-Frame: hold animation phase, excitement, audio & AutoMode
        // while keeping live facial expression updates active so manual expression changes respond immediately!
        if (paused_) {
            facialAccum_ += dtSec;
            if (facialAccum_ >= 0.05f) {
                facialAccum_ = 0.0f;
                pushFacialUpdates();
            }
            publishSnapshot();
            return;
        }

        // 3. Advance scene & per-actor animation phase + fire timed annotations
        const float playSpeed = currentPlaybackSpeed();
        if (cb_.onSetPlaybackSpeed && std::fabs(playSpeed - lastPushedPlaySpeed_) > 0.01f) {
            lastPushedPlaySpeed_ = playSpeed;
            cb_.onSetPlaybackSpeed(playSpeed);
        }
        const float prevPhase = phaseSec_;
        phaseSec_ += dtSec * playSpeed;

        if (peakAnnCooldown_ > 0.0f) peakAnnCooldown_ = std::max(0.0f, peakAnnCooldown_ - dtSec);

        for (int i = 0; i < static_cast<int>(actors_.size()); ++i) {
            ThreadActorState& a = actors_[static_cast<size_t>(i)];
            const float actorPrev = a.animPhaseSec;
            float actorNext = actorPrev + dtSec * playSpeed;
            const float dur = std::max(0.1f, a.clipDuration);

            if (a.clipLooping && dur > 0.0f) {
                while (actorNext >= dur) {
                    processClipAnnotations(i, a.animStem, actorPrev, dur);
                    actorNext -= dur;
                    processClipAnnotations(i, a.animStem, -0.0001f, actorNext);
                }
                if (actorNext >= actorPrev) {
                    processClipAnnotations(i, a.animStem, actorPrev, actorNext);
                }
            } else {
                const float clampedNext = std::min(actorNext, dur);
                processClipAnnotations(i, a.animStem, actorPrev, clampedNext);
                actorNext = clampedNext;
            }
            a.animPhaseSec = actorNext;
        }

        // 4. Transition queue progression
        const float nodeDur = std::max(0.15f, sceneDurationSec_);
        if (currentNode_->isTransition) {
            if (phaseSec_ >= nodeDur) {
                advanceTransitionQueue();
            }
        } else if (!nodeQueue_.empty() && phaseSec_ >= std::min(nodeDur, 0.45f)) {
            advanceTransitionQueue();
        } else if (phaseSec_ >= nodeDur) {
            phaseSec_ = std::fmod(phaseSec_, nodeDur);
        }

        // 5. Rhythmic stroke peak foley (fallback when clip lacks explicit OStimPeak annotations)
        updateStrokeFoley(dtSec, prevPhase);

        // 6. Excitement, Climax & Voice Moans (may end scene if endOnPlayerOrgasm / endOnAllOrgasm)
        updateExcitementAndVocals(dtSec);
        if (!active_) return;

        // 6b. VSU progressive staged undressing progression
        updateVsuProgression(dtSec);

        // 7. Facial Expression & Eye Look updates (20 Hz)
        facialAccum_ += dtSec;
        if (facialAccum_ >= 0.05f) {
            facialAccum_ = 0.0f;
            pushFacialUpdates();
        }

        // 8. AutoMode AI director
        if (autoMode_) {
            updateAutoMode(dtSec);
        }

        publishSnapshot();
    }

    bool changeNode(const SceneNode* node) {
        if (!active_ || !node || !node->hasAnimation) return false;
        if (node->actorCount() != static_cast<int>(actors_.size())) return false;
        nodeQueue_.clear();
        enterNode(node, true);
        publishSnapshot();
        return true;
    }

    bool navigateTo(const SceneNode* dest) {
        if (!active_ || !graph_ || !dest || !dest->hasAnimation) return false;
        if (dest->actorCount() != static_cast<int>(actors_.size())) return false;
        if (currentNode_ && dest->id == currentNode_->id) return true;

        nodeQueue_.clear();
        std::vector<const SceneNode*> route;
        if (currentNode_) {
            route = graph_->findRoute(currentNode_, dest, 6);
        }
        if (route.empty()) {
            enterNode(dest, true);
            publishSnapshot();
            return true;
        }
        for (const SceneNode* step : route) {
            if (step && step->hasAnimation) nodeQueue_.push_back(step);
        }
        if (!nodeQueue_.empty()) {
            const SceneNode* first = nodeQueue_.front();
            nodeQueue_.pop_front();
            enterNode(first, true);
        }
        publishSnapshot();
        return true;
    }

    bool navigateOption(size_t navIdx) {
        if (!active_ || !currentNode_ || !graph_) return false;
        return navigateOptionFrom(currentNode_, navIdx);
    }

    bool navigateOptionFrom(const SceneNode* src, size_t navIdx) {
        if (!active_ || !src || !graph_) return false;
        if (navIdx >= src->navigations.size()) return false;

        const NavOption& opt = src->navigations[navIdx];
        nodeQueue_.clear();
        for (const std::string& nid : opt.routeNodes) {
            if (const SceneNode* step = graph_->findNode(nid)) {
                if (step->hasAnimation) nodeQueue_.push_back(step);
            }
        }
        if (nodeQueue_.empty()) {
            if (const SceneNode* dst = graph_->findNode(opt.destination)) {
                if (dst->hasAnimation) nodeQueue_.push_back(dst);
            }
        }
        if (nodeQueue_.empty()) return false;

        const SceneNode* first = nodeQueue_.front();
        nodeQueue_.pop_front();
        enterNode(first, true);
        publishSnapshot();
        return true;
    }

    void setSpeed(int idx) {
        if (!active_ || !currentNode_ || currentNode_->speeds.empty()) return;
        const int clamped = std::clamp(idx, 0, static_cast<int>(currentNode_->speeds.size()) - 1);
        if (clamped == speedIdx_) return;
        speedIdx_ = clamped;
        startAnimationsForCurrentSpeed(true);
        publishSnapshot();
    }

    void speedUp() {
        if (!active_ || !currentNode_) return;
        setSpeed(speedIdx_ + 1);
    }

    void speedDown() {
        if (!active_ || !currentNode_) return;
        setSpeed(speedIdx_ - 1);
    }

    void toggleAutoMode() {
        if (!active_) return;
        autoMode_ = !autoMode_;
        if (autoMode_) {
            autoStage_      = (currentNode_ && graph_ && graph_->isNodeSexual(*currentNode_))
                                  ? AutoModeStage::Main
                                  : AutoModeStage::Foreplay;
            autoStageTimer_ = 0.0f;
            autoNavTimer_   = 4.0f;
            if (cb_.onNotify) cb_.onNotify(i18n::tr(i18n::Str::MsgThreadAutoOn));
        } else {
            autoStage_ = AutoModeStage::None;
            if (cb_.onNotify) cb_.onNotify(i18n::tr(i18n::Str::MsgThreadAutoOff));
        }
        publishSnapshot();
    }

    bool triggerPullout(bool allowIdleFallback = false) {
        if (!active_ || !currentNode_ || !graph_) return false;

        // 1. Explicit autoTransition "pullout"
        auto it = currentNode_->autoTransitions.find("pullout");
        if (it != currentNode_->autoTransitions.end()) {
            if (const SceneNode* dst = graph_->findNode(it->second)) {
                if (dst->hasAnimation) return changeNode(dst);
            }
        }

        // 2. Search current navigations for pullout / masturbate / cum
        for (size_t i = 0; i < currentNode_->navigations.size(); ++i) {
            const NavOption& nav = currentNode_->navigations[i];
            const std::string dLow = strutil::toLower(nav.destination + " " + nav.description);
            if (dLow.find("pullout") != std::string::npos ||
                dLow.find("jerk") != std::string::npos ||
                dLow.find("cum") != std::string::npos ||
                dLow.find("masturbat") != std::string::npos) {
                if (navigateOption(i)) return true;
            }
        }

        // 3. Optional fallback to return / random idle node (disabled by default so manual P
        //    and AutoMode climax never abort to an idle standing pose without climaxing).
        if (allowIdleFallback) {
            for (size_t i = 0; i < currentNode_->navigations.size(); ++i) {
                if (currentNode_->navigations[i].priority <= -1000) {
                    if (navigateOption(i)) return true;
                }
            }
            if (const SceneNode* idle = graph_->getRandomStartNode(actorCount(), furniture_.type)) {
                return changeNode(idle);
            }
        }
        return false;
    }

    void triggerClimax(int actorIdx) {
        if (!active_ || actorIdx < 0 || actorIdx >= static_cast<int>(actors_.size())) return;
        ThreadActorState& a = actors_[static_cast<size_t>(actorIdx)];
        if (a.isClimaxing) return;

        a.isClimaxing    = true;
        a.climaxTimer    = climaxDurationSec_;
        a.climaxStartMs  = GetTickCount64();
        a.isAfterglow    = false;
        a.afterglowTimer = 0.0f;
        a.excitement     = 100.0f;
        a.climaxCount   += 1;

        if (cb_.onPlaySound) {
            cb_.onPlaySound("climax", nat::getEntityCoords(a.ped), a.isFemale);
        }
        if (cb_.onClimaxEvent) {
            bool isPullout = false, isFacial = false, isChest = false, isBack = false, isThigh = false;
            if (currentNode_) {
                auto scanHint = [&](const std::string& raw) {
                    const std::string lo = strutil::toLower(raw);
                    if (lo.find("pullout") != std::string::npos || lo.find("pull_out") != std::string::npos ||
                        lo.find("cumon") != std::string::npos) isPullout = true;
                    if (lo.find("facial") != std::string::npos || lo.find("onface") != std::string::npos ||
                        lo.find("cumface") != std::string::npos) isFacial = true;
                    if (lo.find("boobjob") != std::string::npos || lo.find("chest") != std::string::npos ||
                        lo.find("tits") != std::string::npos || lo.find("belly") != std::string::npos ||
                        lo.find("stomach") != std::string::npos) isChest = true;
                    if (lo.find("back") != std::string::npos || lo.find("doggy") != std::string::npos ||
                        lo.find("butt") != std::string::npos || lo.find("onass") != std::string::npos) isBack = true;
                    if (lo.find("thigh") != std::string::npos || lo.find("intercrural") != std::string::npos) isThigh = true;
                };
                scanHint(currentNode_->id);
                scanHint(currentNode_->displayName);
                for (const std::string& t : currentNode_->tags) scanHint(t);
                for (const SceneActionRef& act : currentNode_->actions) scanHint(act.type);
            }

            // Pick receiving partner slot (explicit penetration target first, else opposite-sex / nearest other)
            int partnerIdx = -1;
            if (a.penisTargetSlot >= 0 && a.penisTargetSlot < static_cast<int>(actors_.size()) &&
                a.penisTargetSlot != actorIdx) {
                partnerIdx = a.penisTargetSlot;
            } else {
                for (int j = 0; j < static_cast<int>(actors_.size()); ++j) {
                    if (j == actorIdx) continue;
                    if (actors_[static_cast<size_t>(j)].isGivingOral) { partnerIdx = j; break; }
                }
                if (partnerIdx < 0) {
                    for (int j = 0; j < static_cast<int>(actors_.size()); ++j) {
                        if (j == actorIdx) continue;
                        if (actors_[static_cast<size_t>(j)].isFemale != a.isFemale) { partnerIdx = j; break; }
                    }
                }
                if (partnerIdx < 0) {
                    for (int j = 0; j < static_cast<int>(actors_.size()); ++j) {
                        if (j != actorIdx) { partnerIdx = j; break; }
                    }
                }
            }
            const Ped partnerPed = (partnerIdx >= 0) ? actors_[static_cast<size_t>(partnerIdx)].ped : Ped{};
            const bool partnerOral = (partnerIdx >= 0) && actors_[static_cast<size_t>(partnerIdx)].isGivingOral;

            cb_.onClimaxEvent(actorIdx, a.ped, a.isFemale, partnerIdx, partnerPed,
                              a.penisTargetMode, isPullout, isFacial, isChest, isBack, isThigh,
                              partnerOral, climaxDurationSec_);
        }
        if (cb_.onNotify) {
            char msgBuf[128];
            std::snprintf(msgBuf, sizeof(msgBuf), i18n::tr(i18n::Str::MsgThreadClimaxFmt), a.name.c_str());
            cb_.onNotify(msgBuf);
        }
        if (cb_.onClimax) {
            cb_.onClimax(actorIdx, a.ped, a.name);
        }

        // Trigger climax auto-transition if enabled and current scene defines one for this actor
        if (useAutoClimaxAnims_ && currentNode_ && graph_ && !currentNode_->isTransition) {
            std::string climaxTarget;
            if (actorIdx < static_cast<int>(currentNode_->actors.size())) {
                const auto& aat = currentNode_->actors[static_cast<size_t>(actorIdx)].autoTransitions;
                auto it = aat.find("climax");
                if (it != aat.end()) climaxTarget = it->second;
            }
            if (climaxTarget.empty()) {
                auto it = currentNode_->autoTransitions.find("climax");
                if (it != currentNode_->autoTransitions.end()) climaxTarget = it->second;
            }
            if (!climaxTarget.empty() && climaxTarget != currentNode_->id) {
                if (const SceneNode* cn = graph_->findNode(climaxTarget)) {
                    if (cn->hasAnimation && cn->actorCount() == actorCount()) {
                        changeNode(cn);
                    }
                }
            }
        }

        publishSnapshot();
    }

    void swapActors(int delta = +1) {
        if (!active_ || actors_.size() < 2) return;
        auto cmpOrigSlot = [](const ThreadActorState& a, const ThreadActorState& b) {
            return a.origSlot < b.origSlot;
        };
        if (delta >= 0) {
            if (std::next_permutation(actors_.begin(), actors_.end(), cmpOrigSlot)) {
                ++rolePermIndex_;
            } else {
                rolePermIndex_ = 0;
            }
        } else {
            if (std::prev_permutation(actors_.begin(), actors_.end(), cmpOrigSlot)) {
                --rolePermIndex_;
            } else {
                rolePermIndex_ = std::max(0, rolePermTotal_ - 1);
            }
        }
        holdAutoFloorLift();
        for (ThreadActorState& a : actors_) {
            a.hasSceneTransform = false;
            a.sosOffset         = 0;
        }
        rebuildComboKey();
        if (currentNode_) {
            recomputeActorRolesFromNode();
            startAnimationsForCurrentSpeed(true);
            recomputeActorScales(true);
            pushAllActorSosBend();
            applyAllActorTransforms();
            holdAllActorBodySizes();
            publishHairFloors();
        }
        publishSnapshot();
    }

    void setFurniture(const FurnitureSpot& spot) {
        if (!active_ || !spot.valid) return;
        furniture_            = spot;
        anchorPos_            = {spot.pos.x, spot.pos.y, spot.surfaceZ};
        anchorHeadingRad_     = spot.headingRad;
        baseAnchorPos_        = anchorPos_;
        baseAnchorHeadingRad_ = anchorHeadingRad_;
        sceneShiftRotDeg_     = 0.0f;

        if (graph_ && currentNode_ &&
            !strutil::furnitureMatches(currentNode_->furnitureType, furniture_.type)) {
            if (const SceneNode* compatible = graph_->getRandomStartNode(actorCount(), furniture_.type)) {
                changeNode(compatible);
                return;
            }
        }
        recomputeActorScales(false);
        applyAllActorTransforms();
        holdAllActorBodySizes();
        publishHairFloors();
        publishSnapshot();
    }

    void configureActorMeta(int slot, bool spawnedByOStim, std::vector<SavedCharacterExpr> exprs,
                            const std::string& displayName) {
        if (!active_ || slot < 0 || slot >= static_cast<int>(actors_.size())) return;
        ThreadActorState& a = actors_[static_cast<size_t>(slot)];
        a.spawnedByOStim    = spawnedByOStim;
        a.savedExprs        = std::move(exprs);
        if (!displayName.empty()) a.name = displayName;
        if (!a.savedExprs.empty() && cb_.onReapplyExprs) {
            cb_.onReapplyExprs(a.ped, a.savedExprs);
        }
        publishSnapshot();
    }

    void applyAlignment(int actorIdx, const ActorAlign& a) {
        if (!active_ || !currentNode_ || !align_) return;
        if (actorIdx < 0 || actorIdx >= static_cast<int>(actors_.size())) return;
        align_->set(comboKey_, currentNode_->id, actorIdx, a);
        recomputeActorScales(false);
        pushActorSosBend(actorIdx);
        applyActorTransform(actorIdx);
        holdAllActorBodySizes();
        publishHairFloors();
        publishSnapshot();
    }

    // Moves the entire scene (all actors together) in world space without disrupting animations or IK.
    // Persists across pose transitions until the scene ends or furniture is changed.
    void shiftSceneWorld(float worldDx, float worldDy, float worldDz, float dRotDeg) {
        if (!active_ || !currentNode_) return;
        if (!std::isfinite(worldDx + worldDy + worldDz + dRotDeg)) return;

        const float newDx = std::clamp((anchorPos_.x - baseAnchorPos_.x) + worldDx, -50.0f, 50.0f);
        const float newDy = std::clamp((anchorPos_.y - baseAnchorPos_.y) + worldDy, -50.0f, 50.0f);
        const float newDz = std::clamp((anchorPos_.z - baseAnchorPos_.z) + worldDz, -20.0f, 20.0f);
        anchorPos_.x = baseAnchorPos_.x + newDx;
        anchorPos_.y = baseAnchorPos_.y + newDy;
        anchorPos_.z = baseAnchorPos_.z + newDz;

        if (std::fabs(dRotDeg) > 1e-4f) {
            sceneShiftRotDeg_ += dRotDeg;
            while (sceneShiftRotDeg_ >  180.0f) sceneShiftRotDeg_ -= 360.0f;
            while (sceneShiftRotDeg_ < -180.0f) sceneShiftRotDeg_ += 360.0f;
            anchorHeadingRad_ = baseAnchorHeadingRad_ + sceneShiftRotDeg_ * kDegToRad;
        }

        // Keep auto floor-lift from fighting an explicit manual vertical placement.
        if (std::fabs(worldDz) > 1e-4f) {
            autoFloorLocked_ = true;
            autoFloorEasing_ = false;
        }

        hairFloorDirty_ = true;
        applyAllActorTransforms();
        holdAllActorBodySizes();
        publishHairFloors();
        publishSnapshot();
    }

    void resetScenePosition() {
        if (!active_) return;
        anchorPos_        = baseAnchorPos_;
        anchorHeadingRad_ = baseAnchorHeadingRad_;
        sceneShiftRotDeg_ = 0.0f;
        hairFloorDirty_   = true;
        if (currentNode_) {
            applyAllActorTransforms();
            holdAllActorBodySizes();
            publishHairFloors();
        }
        publishSnapshot();
    }

    int baseSosBendForActor(int actorIdx) const {
        int base = 0;
        if (currentNode_ && actorIdx >= 0 && actorIdx < static_cast<int>(currentNode_->actors.size())) {
            base += currentNode_->actors[static_cast<size_t>(actorIdx)].sosBend;
        }
        if (actorIdx >= 0 && actorIdx < static_cast<int>(actors_.size())) {
            base += actors_[static_cast<size_t>(actorIdx)].sosOffset;
        }
        return base;
    }

    void toggleAllUndress() {
        if (!active_ || actors_.empty()) return;
        // Match UI state (ActorSnapshot::undressed): if actors are not fully undressed (even if
        // partialUndressing stripped a minor slot like gloves/shoes), toggle UNDRESSES them first.
        bool anyUndressed = false;
        for (const auto& a : actors_) {
            if (a.undressed) {
                anyUndressed = true;
                break;
            }
        }
        {
            char logBuf[192];
            std::snprintf(logBuf, sizeof(logBuf),
                          "[OStimGTA] toggleAllUndress: action=%s actors=%zu",
                          anyUndressed ? "redress" : "undress", actors_.size());
            logLine(logBuf);
        }
        for (ThreadActorState& a : actors_) {
            if (!nat::doesEntityExist(a.ped)) continue;
            if (anyUndressed) {
                a.undressed    = false;
                a.strippedMask = 0u;
                a.vsu.reset();
                if (cb_.onRedress) cb_.onRedress(a.ped);
            } else {
                a.undressed         = true;
                a.strippedMask      = 0xFFFFFFFFu;
                a.vsu.currentStage  = static_cast<uint8_t>(vsu::UndressStage::Nude);
                a.vsu.pendingStage  = static_cast<uint8_t>(vsu::UndressStage::Nude);
                a.vsu.stepDelaySec  = 0.0f;
                a.vsu.introCueFired = false;
                if (cb_.onUndress) cb_.onUndress(a.ped, 0xFFFFFFFFu, true, a.femaleApp, a.maleApp);
                if (!a.savedExprs.empty() && cb_.onReapplyExprs) {
                    cb_.onReapplyExprs(a.ped, a.savedExprs);
                }
            }
            a.hasAppliedPos = false;  // Re-verify Z on next transform (e.g. shoe height change)
        }
        publishSnapshot();
        if (cb_.onNotify) {
            cb_.onNotify(i18n::tr(anyUndressed ? i18n::Str::MsgThreadDressed : i18n::Str::MsgThreadUndressed));
        }
    }

    bool setActorAppearance(int slotIdx, const FemaleAppearance& f, const MaleAppearance& m, bool applyLive = true) {
        if (!active_ || slotIdx < 0 || slotIdx >= static_cast<int>(actors_.size())) return false;
        ThreadActorState& a = actors_[static_cast<size_t>(slotIdx)];
        a.femaleApp = f;
        a.maleApp   = m;
        a.femaleApp.clamp();
        a.maleApp.clamp();
        if (applyLive && cb_.onApplyAppearance && nat::doesEntityExist(a.ped)) {
            cb_.onApplyAppearance(a.ped, a.isFemale, a.isPlayer, a.femaleApp, a.maleApp);
        }
        publishSnapshot();
        return true;
    }

    bool getActorAppearance(int slotIdx, FemaleAppearance& f, MaleAppearance& m) const {
        if (!active_ || slotIdx < 0 || slotIdx >= static_cast<int>(actors_.size())) return false;
        const ThreadActorState& a = actors_[static_cast<size_t>(slotIdx)];
        f = a.femaleApp;
        m = a.maleApp;
        return true;
    }

    bool getActorInfo(int slotIdx,
                      Ped& outPed,
                      bool& outIsPlayer,
                      bool& outIsFemale,
                      std::string& outName,
                      FemaleAppearance& outFem,
                      MaleAppearance& outMale) const {
        if (!active_ || slotIdx < 0 || slotIdx >= static_cast<int>(actors_.size())) return false;
        const ThreadActorState& a = actors_[static_cast<size_t>(slotIdx)];
        outPed      = a.ped;
        outIsPlayer = a.isPlayer;
        outIsFemale = a.isFemale;
        outName     = a.name;
        outFem      = a.femaleApp;
        outMale     = a.maleApp;
        return true;
    }

    bool hasAnyActorUndressed() const {
        for (const auto& a : actors_) {
            if (a.undressed) return true;
        }
        return false;
    }

    // Replaces the actor at slotIdx with newPed while keeping the active scene node & origSlot.
    // Release contract for the displaced old actor:
    //   - Always releases skeleton/facial hooks (onReleaseAnim).
    //   - If old.spawnedByOStim: deletes via onDeleteSpawnedPed (no redress, no unlock).
    //   - If old.isPlayer: restores origBodySize & redresses (if redressOnEnd_), leaves ped
    //     locked/frozen so caller (OStimGTA.cpp) can immediately hide/park the player cleanly.
    //   - Otherwise (world NPC): immediately hides ped, restores origBodySize, redresses (if
    //     redressOnEnd_), returns ped to savedPos/savedHeading, and leaves it invisible/frozen/no-collision
    //     until OStimGTA.cpp restores hidden scene NPCs on stopActiveScene().
    bool replaceActor(int slotIdx,
                      Ped newPed,
                      bool newSpawnedByOStim,
                      const std::string& customName,
                      const FemaleAppearance* femOpt,
                      const MaleAppearance* maleOpt,
                      const std::vector<SavedCharacterExpr>* exprsOpt,
                      Ped& outOldPed,
                      bool& outOldWasPlayer,
                      bool& outOldSpawned,
                      Vector3& outOldSavedPos,
                      float& outOldSavedHeading) {
        if (!active_ || slotIdx < 0 || slotIdx >= static_cast<int>(actors_.size())) return false;
        if (!safety::isAdultLivingHumanPed(newPed)) return false;
        for (const auto& a : actors_) {
            if (a.ped == newPed) return false;
        }

        const ThreadActorState old = actors_[static_cast<size_t>(slotIdx)];
        outOldPed          = old.ped;
        outOldWasPlayer    = old.isPlayer;
        outOldSpawned      = old.spawnedByOStim;
        outOldSavedPos     = old.savedPos;
        outOldSavedHeading = old.savedHeading;

        releaseRemovedActor(old);

        ThreadActorState st = initActorState(
            newPed, old.origSlot, newSpawnedByOStim, customName, femOpt, maleOpt, exprsOpt,
            slotIdx + 1, actors_.size());
        lockPedForScene(newPed);

        if ((old.undressed || undressAtStart_) && cb_.onUndress) {
            st.undressed     = true;
            st.strippedMask  = 0xFFFFFFFFu;
            cb_.onUndress(newPed, 0xFFFFFFFFu, true, st.femaleApp, st.maleApp);
            if (!st.savedExprs.empty() && cb_.onReapplyExprs) {
                cb_.onReapplyExprs(newPed, st.savedExprs);
            }
            st.hasAppliedPos = false;
        }

        actors_[static_cast<size_t>(slotIdx)] = std::move(st);

        holdAutoFloorLift();
        for (ThreadActorState& a : actors_) {
            a.hasSceneTransform = false;
            a.sosOffset         = 0;
        }
        rebuildComboKey();
        if (currentNode_) {
            recomputeActorRolesFromNode();
            startAnimationsForCurrentSpeed(true);
            recomputeActorScales(true);
            pushAllActorSosBend();
            applyAllActorTransforms();
            holdAllActorBodySizes();
            publishHairFloors();
            pushFacialUpdates();
        }
        publishSnapshot();
        return true;
    }

    // Appends newPed to the active scene and transitions immediately to nextNode (N+1 actors).
    bool addActor(Ped newPed,
                  bool newSpawnedByOStim,
                  const std::string& customName,
                  const FemaleAppearance* femOpt,
                  const MaleAppearance* maleOpt,
                  const std::vector<SavedCharacterExpr>* exprsOpt,
                  const SceneNode* nextNode) {
        if (!active_ || !nextNode || !nextNode->hasAnimation) return false;
        if (static_cast<int>(actors_.size()) >= kMaxActors) return false;
        if (nextNode->actorCount() != static_cast<int>(actors_.size()) + 1) return false;
        if (!safety::isAdultLivingHumanPed(newPed)) return false;
        for (const auto& a : actors_) {
            if (a.ped == newPed) return false;
        }

        const bool shouldUndress = hasAnyActorUndressed() || undressAtStart_;
        const int newSlot = static_cast<int>(actors_.size());
        ThreadActorState st = initActorState(
            newPed, newSlot, newSpawnedByOStim, customName, femOpt, maleOpt, exprsOpt,
            newSlot + 1, actors_.size() + 1);
        lockPedForScene(newPed);

        if (shouldUndress && cb_.onUndress) {
            st.undressed     = true;
            st.strippedMask  = 0xFFFFFFFFu;
            cb_.onUndress(newPed, 0xFFFFFFFFu, true, st.femaleApp, st.maleApp);
            if (!st.savedExprs.empty() && cb_.onReapplyExprs) {
                cb_.onReapplyExprs(newPed, st.savedExprs);
            }
            st.hasAppliedPos = false;
        }

        actors_.push_back(std::move(st));
        for (size_t i = 0; i < actors_.size(); ++i) {
            actors_[i].origSlot = static_cast<int>(i);
        }
        resetRolePermutations();
        nodeQueue_.clear();
        rebuildComboKey();
        enterNode(nextNode, true);
        publishSnapshot();
        return true;
    }

    // Removes the actor at slotIdx and transitions immediately to nextNode (N-1 actors).
    // Uses the same release contract as replaceActor() for the removed actor.
    bool removeActor(int slotIdx,
                     const SceneNode* nextNode,
                     Ped& outOldPed,
                     bool& outOldWasPlayer,
                     bool& outOldSpawned,
                     Vector3& outOldSavedPos,
                     float& outOldSavedHeading) {
        if (!active_ || actors_.size() <= 1) return false;
        if (slotIdx < 0 || slotIdx >= static_cast<int>(actors_.size())) return false;
        if (!nextNode || !nextNode->hasAnimation) return false;
        if (nextNode->actorCount() != static_cast<int>(actors_.size()) - 1) return false;

        const ThreadActorState old = actors_[static_cast<size_t>(slotIdx)];
        outOldPed          = old.ped;
        outOldWasPlayer    = old.isPlayer;
        outOldSpawned      = old.spawnedByOStim;
        outOldSavedPos     = old.savedPos;
        outOldSavedHeading = old.savedHeading;

        releaseRemovedActor(old);

        actors_.erase(actors_.begin() + static_cast<std::ptrdiff_t>(slotIdx));
        for (size_t i = 0; i < actors_.size(); ++i) {
            actors_[i].origSlot = static_cast<int>(i);
        }
        resetRolePermutations();
        nodeQueue_.clear();
        rebuildComboKey();
        enterNode(nextNode, true);
        publishSnapshot();
        return true;
    }

    struct ReplacedActorInfo {
        Ped     ped{};
        bool    wasPlayer      = false;
        bool    spawnedByOStim = false;
        Vector3 savedPos{};
        float   savedHeading   = 0.0f;
    };

    struct NewCastActorSpec {
        Ped                             ped{};
        bool                            spawnedByOStim = true;
        std::string                     customName;
        FemaleAppearance                femaleApp{};
        MaleAppearance                  maleApp{};
        std::vector<SavedCharacterExpr> exprs;
    };

    // Atomically replaces the entire active cast with newSpecs (1..kMaxActors).
    // Any old actor ped NOT present in newSpecs is released and returned in outOldActors.
    bool replaceAllActors(const std::vector<NewCastActorSpec>& newSpecs,
                          const SceneNode* nextNodeOpt,
                          std::vector<ReplacedActorInfo>& outOldActors) {
        outOldActors.clear();
        if (!active_ || newSpecs.empty() || static_cast<int>(newSpecs.size()) > kMaxActors) return false;
        const bool countChanged = (newSpecs.size() != actors_.size());
        if (countChanged && (!nextNodeOpt || !nextNodeOpt->hasAnimation ||
                             nextNodeOpt->actorCount() != static_cast<int>(newSpecs.size()))) {
            return false;
        }
        for (const auto& s : newSpecs) {
            if (!safety::isAdultLivingHumanPed(s.ped)) return false;
        }

        const bool shouldUndress = hasAnyActorUndressed() || undressAtStart_;

        // Preserve saved positions/headings for any ped that is reused (e.g. player staying in cast)
        std::vector<ThreadActorState> oldActors = std::move(actors_);
        actors_.clear();

        auto isReused = [&](Ped p) {
            for (const auto& s : newSpecs) {
                if (s.ped == p) return true;
            }
            return false;
        };

        for (const ThreadActorState& old : oldActors) {
            if (!isReused(old.ped)) {
                ReplacedActorInfo info{};
                info.ped            = old.ped;
                info.wasPlayer      = old.isPlayer;
                info.spawnedByOStim = old.spawnedByOStim;
                info.savedPos       = old.savedPos;
                info.savedHeading   = old.savedHeading;
                outOldActors.push_back(info);
                releaseRemovedActor(old);
            }
        }

        actors_.reserve(newSpecs.size());
        for (size_t i = 0; i < newSpecs.size(); ++i) {
            const auto& sp = newSpecs[i];
            ThreadActorState st = initActorState(
                sp.ped, static_cast<int>(i), sp.spawnedByOStim, sp.customName,
                &sp.femaleApp, &sp.maleApp, sp.exprs.empty() ? nullptr : &sp.exprs,
                static_cast<int>(i) + 1, newSpecs.size());
            // Restore original pre-scene position/heading if this ped was already in the scene
            for (const auto& old : oldActors) {
                if (old.ped == sp.ped) {
                    st.savedPos     = old.savedPos;
                    st.savedHeading = old.savedHeading;
                    st.undressed    = old.undressed;
                    st.strippedMask = old.strippedMask;
                    break;
                }
            }
            lockPedForScene(sp.ped);
            if (shouldUndress && cb_.onUndress) {
                st.undressed    = true;
                st.strippedMask = 0xFFFFFFFFu;
                cb_.onUndress(sp.ped, 0xFFFFFFFFu, true, st.femaleApp, st.maleApp);
                if (!st.savedExprs.empty() && cb_.onReapplyExprs) {
                    cb_.onReapplyExprs(sp.ped, st.savedExprs);
                }
                st.hasAppliedPos = false;
            } else if (!st.savedExprs.empty() && cb_.onReapplyExprs) {
                cb_.onReapplyExprs(sp.ped, st.savedExprs);
            }
            actors_.push_back(std::move(st));
        }

        resetRolePermutations();
        nodeQueue_.clear();
        holdAutoFloorLift();
        for (ThreadActorState& a : actors_) {
            a.hasSceneTransform = false;
            a.sosOffset         = 0;
        }
        rebuildComboKey();
        if (countChanged || (nextNodeOpt && nextNodeOpt != currentNode_)) {
            enterNode(nextNodeOpt ? nextNodeOpt : currentNode_, true);
        } else if (currentNode_) {
            recomputeActorRolesFromNode();
            startAnimationsForCurrentSpeed(true);
            recomputeActorScales(true);
            pushAllActorSosBend();
            applyAllActorTransforms();
            holdAllActorBodySizes();
            publishHairFloors();
            pushFacialUpdates();
        }
        publishSnapshot();
        return true;
    }

    std::vector<SavedCharacterExpr>* mutableActorSavedExprs(int slotIdx) {
        if (!active_ || slotIdx < 0 || slotIdx >= static_cast<int>(actors_.size())) return nullptr;
        return &actors_[static_cast<size_t>(slotIdx)].savedExprs;
    }

    int applyAppearanceToGender(bool isFemale, const FemaleAppearance& f, const MaleAppearance& m, bool applyLive = true) {
        if (!active_ || actors_.empty()) return 0;
        FemaleAppearance fc = f;
        MaleAppearance   mc = m;
        fc.clamp();
        mc.clamp();
        int updated = 0;
        for (ThreadActorState& a : actors_) {
            if (a.isFemale != isFemale) continue;
            if (isFemale) a.femaleApp = fc;
            else          a.maleApp   = mc;
            if (applyLive && cb_.onApplyAppearance && nat::doesEntityExist(a.ped)) {
                cb_.onApplyAppearance(a.ped, a.isFemale, a.isPlayer, a.femaleApp, a.maleApp);
            }
            ++updated;
        }
        if (updated > 0) {
            publishSnapshot();
        }
        return updated;
    }

    ThreadSnapshot getSnapshot() const {
        std::lock_guard<std::mutex> lock(snapshotMtx_);
        return snapshot_;
    }

private:
    bool                          active_           = false;
    bool                          paused_           = false;
    GraphTable*                   graph_            = nullptr;
    AlignmentDB*                  align_            = nullptr;
    ThreadCallbacks               cb_{};

    std::vector<ThreadActorState> actors_;
    int                           rolePermIndex_    = 0;
    int                           rolePermTotal_    = 1;
    std::string                   comboKey_;
    FurnitureSpot                 furniture_{};
    Vector3                       anchorPos_{};
    float                         anchorHeadingRad_     = 0.0f;
    Vector3                       baseAnchorPos_{};
    float                         baseAnchorHeadingRad_ = 0.0f;
    float                         sceneShiftRotDeg_     = 0.0f;

    const SceneNode*              currentNode_      = nullptr;
    std::deque<const SceneNode*>  nodeQueue_;
    int                           speedIdx_         = 0;
    float                         phaseSec_         = 0.0f;
    float                         sceneDurationSec_ = 2.0f;
    float                         sceneElapsedSec_  = 0.0f;
    bool                          isBackground_     = false;
    uint8_t                       threadGroupId_    = 0;
    bool                          inAftercareMode_  = false;
    std::string                   activeSoundKind_  = "none";

    bool                          autoMode_                    = false;
    bool                          autoScaleActors_             = true;
    float                         maxPartnerScaleChange_       = 0.08f;
    bool                          resetPositionOnEnd_          = true;
    bool                          autoUndress_                 = true;
    bool                          undressAtStart_              = false;
    bool                          partialUndressing_           = true;
    vsu::VsuMode                  vsuMode_                     = vsu::VsuMode::Staged;
    bool                          enableUndressAnim_           = true;
    bool                          redressOnEnd_                = true;
    bool                          noDirt_                      = true;   // see washActorsDirt()
    float                         noDirtAccum_                 = 0.0f;
    int                           noDirtWashes_                = 0;
    int                           noDirtDirtyHits_             = 0;
    float                         noDirtMaxLevel_              = 0.0f;
    bool                          noDirtLoggedOn_              = false;
    bool                          noDirtLoggedOff_             = false;
    bool                          rememberAppearance_          = false;
    FemaleAppearance              defaultFemale_{};
    MaleAppearance                defaultMale_{};
    float                         maleExcitementMult_          = 1.0f;
    float                         femaleExcitementMult_        = 1.0f;
    float                         excitementDecayRate_         = 0.35f;
    float                         postOrgasmExcitement_        = 15.0f;
    float                         climaxDurationSec_           = 5.0f;
    bool                          useAutoClimaxAnims_          = true;
    bool                          enableAfterglow_             = true;
    bool                          enableEdging_                = false;
    bool                          enableClimaxSlowMo_          = false;
    float                         lastPushedPlaySpeed_         = -1.0f;
    bool                          endOnPlayerOrgasm_           = false;
    bool                          endOnAllOrgasm_              = false;
    bool                          autoSpeedControl_            = true;
    float                         autoModeAnimDurationSec_     = 20.0f;
    float                         autoModeForeplayThreshold_   = 35.0f;
    float                         autoModeForeplayDurationSec_ = 16.0f;
    bool                          autoModePullout_             = true;
    float                         autoModePulloutThreshold_    = 88.0f;
    float                         moanIntervalScale_           = 1.0f;
    bool                          enableStrokeFoley_           = true;
    AutoModeStage                 autoStage_                   = AutoModeStage::None;
    float                         autoStageTimer_   = 0.0f;
    float                         autoNavTimer_     = 0.0f;

    float                         strokeFoleyAccum_ = 0.0f;
    float                         peakAnnCooldown_  = 0.0f;
    float                         facialAccum_      = 0.0f;
    float                         hairFloorAccum_   = 0.0f;
    bool                          hairFloorDirty_     = true;
    float                         autoFloorLiftZ_     = 0.0f;
    bool                          autoFloorLocked_    = false;
    float                         autoFloorWarmupSec_ = 0.0f;
    bool                          autoFloorEasing_    = false;  // lift eases autoFloorEaseFrom_ -> autoFloorTargetZ_
    float                         autoFloorEaseFrom_  = 0.0f;
    float                         autoFloorTargetZ_   = 0.0f;
    float                         autoFloorEaseSec_   = 0.0f;

    mutable std::mutex            snapshotMtx_;
    ThreadSnapshot                snapshot_{};

    static float normalizeDeg(float deg) {
        deg = std::fmod(deg, 360.0f);
        if (deg < 0.0f) deg += 360.0f;
        return deg;
    }

    void rebuildComboKey() {
        std::vector<bool> fems;
        fems.reserve(actors_.size());
        for (const auto& a : actors_) fems.push_back(a.isFemale);
        comboKey_ = AlignmentDB::makeComboKey(fems);
    }

    void resetRolePermutations() {
        rolePermIndex_ = 0;
        rolePermTotal_ = 1;
        for (int k = 2; k <= static_cast<int>(actors_.size()); ++k) {
            if (rolePermTotal_ > (std::numeric_limits<int>::max() / k)) {
                rolePermTotal_ = std::numeric_limits<int>::max();
                break;
            }
            rolePermTotal_ *= k;
        }
    }

    ThreadActorState initActorState(Ped ped,
                                    int origSlot,
                                    bool spawnedByOStim,
                                    const std::string& customName,
                                    const FemaleAppearance* femOpt,
                                    const MaleAppearance* maleOpt,
                                    const std::vector<SavedCharacterExpr>* exprsOpt,
                                    int partnerNum = 0,
                                    size_t totalActorCount = 2) const {
        ThreadActorState st{};
        st.ped            = ped;
        st.origSlot       = origSlot;
        st.isPlayer       = nat::isPedAPlayer(st.ped);
        st.isFemale       = vicepeds::isPedFemaleSmart(st.ped);
        st.spawnedByOStim = spawnedByOStim;
        if (exprsOpt) {
            st.savedExprs = *exprsOpt;
        }
        st.savedPos     = nat::getEntityCoords(st.ped);
        st.savedHeading = nat::getEntityHeading(st.ped);

        float gZ = st.savedPos.z - 0.95f;
        if (nat::getGroundZAndNormal({st.savedPos.x, st.savedPos.y, st.savedPos.z + 0.5f}, gZ)) {
            const float dz = st.savedPos.z - gZ;
            if (std::isfinite(dz) && dz >= 0.60f && dz <= 1.25f) {
                st.originZOffset = dz;
            }
        }
        st.coordsZShift      = st.originZOffset;
        st.coordsZCalibrated = false;

        const float curBodySize = cb_.onReadBodySize ? cb_.onReadBodySize(st.ped) : 0.0f;
        if (curBodySize > 0.70f && curBodySize < 1.30f) {
            st.origBodySize    = curBodySize;
            st.targetBodySize  = curBodySize;
            st.lastAppliedSize = curBodySize;
            st.hasOrigBodySize = true;
        } else {
            st.origBodySize    = 1.0f;
            st.targetBodySize  = 1.0f;
            st.lastAppliedSize = 1.0f;
            st.hasOrigBodySize = false;
        }

        if (!customName.empty()) {
            st.name = customName;
        } else if (const std::string vpName = vicepeds::displayNameForPed(st.ped); !vpName.empty()) {
            st.name = vpName;
        } else if (st.isPlayer) {
            st.name = st.isFemale ? "Lucia" : "Jason";
        } else {
            const std::string pLbl = i18n::tr(i18n::Str::Partner);
            const int num = (partnerNum > 0) ? partnerNum : (origSlot + 1);
            st.name = (totalActorCount <= 2) ? pLbl : (pLbl + " " + std::to_string(num));
        }

        st.moanCooldown = 2.0f + static_cast<float>(origSlot) * 0.7f;
        st.femaleApp    = femOpt  ? *femOpt  : (rememberAppearance_ ? defaultFemale_ : FemaleAppearance{});
        st.maleApp      = maleOpt ? *maleOpt : (rememberAppearance_ ? defaultMale_   : MaleAppearance{});
        st.femaleApp.clamp();
        st.maleApp.clamp();
        return st;
    }

    void releaseRemovedActor(const ThreadActorState& old) {
        if (!nat::doesEntityExist(old.ped)) return;
        nat::setEntityVisible(old.ped, false);
        if (cb_.onReleaseAnim) cb_.onReleaseAnim(old.ped);
        if (old.spawnedByOStim) {
            if (cb_.onDeleteSpawnedPed) cb_.onDeleteSpawnedPed(old.ped);
            return;
        }
        if (old.hasOrigBodySize && old.origBodySize > 0.0f && cb_.onWriteBodySize) {
            cb_.onWriteBodySize(old.ped, old.origBodySize);
        }
        if (redressOnEnd_ && cb_.onRedress) {
            cb_.onRedress(old.ped);
        }
        if (!old.isPlayer) {
            const Vector3 standCmd{old.savedPos.x, old.savedPos.y, old.savedPos.z - old.originZOffset};
            nat::setEntityCoords(old.ped, standCmd, false, false, false, false, -1.0f);
            nat::setEntityHeading(old.ped, old.savedHeading);
            nat::freezeEntityPosition(old.ped, true);
            nat::setEntityCollision(old.ped, false, false, false);
            nat::setEntityVelocity(old.ped, {0.0f, 0.0f, 0.0f});
            nat::setEntityVisible(old.ped, false);
        }
    }

    std::vector<std::string> actorNamesList() const {
        std::vector<std::string> names;
        names.reserve(actors_.size());
        for (const auto& a : actors_) names.push_back(a.name);
        return names;
    }

    float currentPlaybackSpeed() const {
        if (!currentNode_ || currentNode_->speeds.empty()) return 1.0f;
        const int idx = std::clamp(speedIdx_, 0, static_cast<int>(currentNode_->speeds.size()) - 1);
        float base = std::max(0.1f, currentNode_->speeds[static_cast<size_t>(idx)].playbackSpeed);
        if (enableClimaxSlowMo_ && climaxDurationSec_ > 0.25f) {
            float strongestDilation = 1.0f;
            for (const ThreadActorState& a : actors_) {
                if (!a.isClimaxing) continue;
                const float prog = std::clamp(1.0f - (a.climaxTimer / climaxDurationSec_), 0.0f, 1.0f);
                // Smooth cinematic time-dilation: ease down to 0.56x over first 18%, hold through peak, ease back over last 35%
                float w = 1.0f;
                if (prog < 0.18f) {
                    const float u = prog / 0.18f;
                    w = u * u * (3.0f - 2.0f * u);
                } else if (prog > 0.65f) {
                    const float u = (1.0f - prog) / 0.35f;
                    w = u * u * (3.0f - 2.0f * u);
                }
                const float mult = 1.0f - 0.44f * std::clamp(w, 0.0f, 1.0f);
                if (mult < strongestDilation) strongestDilation = mult;
            }
            base = std::max(0.15f, base * strongestDilation);
        }
        if (inAftercareMode_) {
            base = std::max(0.15f, base * 0.62f);
        }
        return base;
    }

    float currentDisplaySpeed() const {
        if (!currentNode_ || currentNode_->speeds.empty()) return 1.0f;
        const int idx = std::clamp(speedIdx_, 0, static_cast<int>(currentNode_->speeds.size()) - 1);
        return std::max(0.1f, currentNode_->speeds[static_cast<size_t>(idx)].displaySpeed);
    }

    static void lockPedForScene(Ped ped) {
        nat::clearPedTasksImmediately(ped, false, true);
        nat::taskClearLookAt(ped);
        nat::setPedCanUseAutoConversationLookat(ped, false);
        nat::setBlockingOfNonTemporaryEvents(ped, true);
        nat::setPedKeepTask(ped, true);
        nat::setPedCanRagdoll(ped, false);
        nat::setPedCanRagdollFromPlayerImpact(ped, false);
        nat::setEntityCollision(ped, false, false, false);
        nat::freezeEntityPosition(ped, true);
        nat::setEntityInvincible(ped, true);
        nat::setEntityVelocity(ped, {0.0f, 0.0f, 0.0f});
        nat::forcePedUnarmed(ped);
        nat::hidePedWeaponForCutscene(ped, true);
        nat::taskStandStill(ped, -1);
    }

    static void unlockPedAfterScene(const ThreadActorState& a, bool resetPosition) {
        // Restore ped to standing height at savedPos before re-enabling collision & gravity
        // (origBodySize has already been restored, so use original pre-scene originZOffset)
        if (resetPosition) {
            const Vector3 standCmd{a.savedPos.x, a.savedPos.y, a.savedPos.z - a.originZOffset};
            nat::setEntityCoords(a.ped, standCmd, false, false, false, false, -1.0f);
            nat::setEntityHeading(a.ped, a.savedHeading);
        }
        nat::freezeEntityPosition(a.ped, false);
        nat::setEntityCollision(a.ped, true, true, false);
        nat::setEntityInvincible(a.ped, false);
        nat::setPedCanRagdoll(a.ped, true);
        nat::setPedCanRagdollFromPlayerImpact(a.ped, true);
        nat::setBlockingOfNonTemporaryEvents(a.ped, false);
        nat::setPedKeepTask(a.ped, false);
        nat::setPedCanUseAutoConversationLookat(a.ped, true);
        nat::hidePedWeaponForCutscene(a.ped, false);
        nat::clearPedTasks(a.ped, true, true);
        nat::setEntityVelocity(a.ped, {0.0f, 0.0f, 0.0f});
    }

    int computeEffectiveSosBend(int slot) const {
        if (slot < 0 || slot >= static_cast<int>(actors_.size())) return 0;
        const int sceneSosBend = (currentNode_ && slot < static_cast<int>(currentNode_->actors.size()))
                                     ? currentNode_->actors[static_cast<size_t>(slot)].sosBend
                                     : 0;
        const int alignOffset = (align_ && currentNode_)
                                    ? align_->get(comboKey_, currentNode_->id, slot).sosBendOffset
                                    : 0;
        const int annOffset = actors_[static_cast<size_t>(slot)].sosOffset;
        return std::clamp(sceneSosBend + alignOffset + annOffset, -10, 9);
    }

    void pushActorSosBend(int slot) {
        if (!cb_.onSetSosBend || slot < 0 || slot >= static_cast<int>(actors_.size())) return;
        cb_.onSetSosBend(actors_[static_cast<size_t>(slot)].ped, computeEffectiveSosBend(slot));
    }

    void pushAllActorSosBend() {
        for (int i = 0; i < static_cast<int>(actors_.size()); ++i) {
            pushActorSosBend(i);
        }
    }

    void holdAllActorBodySizes() {
        if (!cb_.onWriteBodySize) return;
        for (const ThreadActorState& a : actors_) {
            if (a.hasOrigBodySize && std::fabs(a.targetBodySize - a.origBodySize) > 1e-4f) {
                cb_.onWriteBodySize(a.ped, a.targetBodySize);
            }
        }
    }

    void recomputeActorScales(bool forceLog = false) {
        if (!currentNode_ || actors_.empty()) return;

        constexpr float kSkyHipH   = 0.981864f;
        constexpr float kSkyMouthH = 1.6641f;
        const size_t n = actors_.size();

        std::vector<float> normH(n, 1.0f);
        std::vector<float> sScene(n, 1.0f);
        std::vector<float> sAlign(n, 1.0f);

        for (size_t i = 0; i < n; ++i) {
            const ThreadActorState& a = actors_[i];
            float headH = 1.6487f, mouthH = 1.6340f, hipToSole = 0.96f;
            if (cb_.onQueryActorBindMetrics &&
                cb_.onQueryActorBindMetrics(a.ped, headH, mouthH, hipToSole)) {
                const float rawNorm = 0.5f * (hipToSole / kSkyHipH + mouthH / kSkyMouthH);
                if (std::isfinite(rawNorm)) {
                    normH[i] = std::clamp(rawNorm, 0.75f, 1.25f);
                }
            }
            if (i < currentNode_->actors.size()) {
                const float sc = currentNode_->actors[i].scale;
                if (std::isfinite(sc) && sc > 0.1f) {
                    sScene[i] = std::clamp(sc, 0.85f, 1.15f);
                }
            }
            if (align_) {
                const float alS = align_->get(comboKey_, currentNode_->id, static_cast<int>(i)).scale;
                if (std::isfinite(alS) && alS > 0.1f) {
                    sAlign[i] = std::clamp(alS, 0.80f, 1.25f);
                }
            }
        }

        float sceneScale = 0.96f;
        std::vector<float> targetSize(n, 1.0f);

        if (autoScaleActors_ && n >= 2) {
            size_t anchorIdx = 0;
            for (size_t i = 0; i < n; ++i) {
                if (actors_[i].isPlayer) {
                    anchorIdx = i;
                    break;
                }
            }
            // Player-anchored sceneScale keeps player at exact origBodySize (zero writes, 100% Kerosene coexistence)
            // even on elevated furniture (for Jason ~0.978, within 2% of 1.00).
            sceneScale = std::clamp((actors_[anchorIdx].origBodySize * normH[anchorIdx]) / sScene[anchorIdx],
                                    0.88f, 1.04f);
            for (size_t i = 0; i < n; ++i) {
                if (i == anchorIdx && std::fabs(sAlign[i] - 1.0f) < 1e-4f) {
                    targetSize[i] = actors_[i].origBodySize;
                } else {
                    // Full proportion match would visibly resize the partner (head included), so stay near the
                    // original size and leave the rest to Contact IK. Manual sAlign works in full on top.
                    // Hip joints are placed by sceneScale alone, so the limit cannot shift pelvis alignment.
                    float fit = sceneScale * sScene[i] / normH[i];
                    if (i != anchorIdx) {
                        fit = std::clamp(fit, actors_[i].origBodySize * (1.0f - maxPartnerScaleChange_),
                                              actors_[i].origBodySize * (1.0f + maxPartnerScaleChange_));
                    }
                    targetSize[i] = std::clamp(fit * sAlign[i], 0.80f, 1.25f);
                }
            }
        } else {
            sceneScale = std::clamp((actors_[0].origBodySize * normH[0]) / sScene[0], 0.88f, 1.04f);
            for (size_t i = 0; i < n; ++i) {
                targetSize[i] = std::clamp(actors_[i].origBodySize * sAlign[i], 0.80f, 1.25f);
            }
        }

        for (size_t i = 0; i < n; ++i) {
            ThreadActorState& a = actors_[i];
            const float target  = targetSize[i];
            const bool sizeChanged = std::fabs(target - a.lastAppliedSize) > 1e-3f;
            a.targetBodySize  = target;
            a.sceneActorScale = sScene[i];

            if (cb_.onSetScaleParams) {
                cb_.onSetScaleParams(a.ped, target, sScene[i], sceneScale, sAlign[i]);
            }
            const bool wantWrite = a.hasOrigBodySize &&
                                   (std::fabs(target - a.origBodySize) > 1e-4f ||
                                    std::fabs(target - a.lastAppliedSize) > 1e-4f);
            if (wantWrite && cb_.onWriteBodySize) {
                cb_.onWriteBodySize(a.ped, target);
            }
            if (sizeChanged) {
                a.hasAppliedPos     = false;
                a.coordsZCalibrated = false;
                a.lastAppliedSize   = target;
            } else if (wantWrite) {
                a.lastAppliedSize = target;
            }

            if (forceLog || sizeChanged) {
                char logBuf[256];
                std::snprintf(logBuf, sizeof(logBuf),
                              "[OStimGTA] Scale[%zu]: orig=%.3f target=%.3f normH=%.3f sScene=%.3f sAlign=%.3f sceneSc=%.3f%s",
                              i, a.origBodySize, target, normH[i], sScene[i], sAlign[i], sceneScale,
                              a.hasOrigBodySize ? "" : " (noSize)");
                logLine(logBuf);
            }
        }
    }

    void applyActorTransform(int slot) {
        if (!currentNode_ || !align_ || slot < 0 || slot >= static_cast<int>(actors_.size())) return;
        ThreadActorState& a = actors_[static_cast<size_t>(slot)];
        const ActorAlign al = align_->get(comboKey_, currentNode_->id, slot);

        // Anchor basis in GTA world coordinates: forward = (-sin(h), cos(h)), right = (cos(h), sin(h))
        // Negate scene offset X/Y because GTA VI crSkeleton has qBasis = R_z(180 deg) (Right=-X_ent, Fwd=-Y_ent).
        const float aSin = std::sin(anchorHeadingRad_);
        const float aCos = std::cos(anchorHeadingRad_);
        const float offEntX = -currentNode_->offset.x;
        const float offEntY = -currentNode_->offset.y;
        const Vector3 sceneOrigin{
            anchorPos_.x + aCos * offEntX - aSin * offEntY,
            anchorPos_.y + aSin * offEntX + aCos * offEntY,
            anchorPos_.z + currentNode_->offset.z
        };

        // Skyrim offset.rot is clockwise while GTA VI heading is counter-clockwise
        const float sceneRad = anchorHeadingRad_ - currentNode_->offset.rot * kDegToRad;
        const float sSin     = std::sin(sceneRad);
        const float sCos     = std::cos(sceneRad);

        // Optional per-actor SceneActorDef::offset
        float actorOffX = 0.0f, actorOffY = 0.0f, actorOffZ = 0.0f, actorOffRot = 0.0f;
        if (slot < static_cast<int>(currentNode_->actors.size())) {
            const SceneOffset& ao = currentNode_->actors[static_cast<size_t>(slot)].offset;
            actorOffX   = ao.x;
            actorOffY   = ao.y;
            actorOffZ   = ao.z;
            actorOffRot = ao.rot;
        }

        // Unified 1:1 world placement: targetChar is already scaled & hip-pivot compensated;
        // subtract all 3 components of SKEL_ROOT bind translation so CPed aligns 1:1 with posed pelvis.
        float targetChar[3] = {0.0f, 0.0f, a.originZOffset};
        float rootBindT[3]  = {0.0f, 0.0f, 0.056f};
        const bool hasRoot = cb_.onQueryActorRoot && cb_.onQueryActorRoot(a.ped, targetChar, rootBindT);

        const float localRight = (hasRoot ? targetChar[0] : 0.0f) + actorOffX + al.x;
        const float localFwd   = (hasRoot ? targetChar[1] : 0.0f) + actorOffY + al.y;
        const float entX       = -localRight - rootBindT[0];
        const float entY       = -localFwd   - rootBindT[1];
        const float targetX    = sceneOrigin.x + sCos * entX - sSin * entY;
        const float targetY    = sceneOrigin.y + sSin * entX + sCos * entY;

        const float desiredCenterZ = hasRoot
            ? (sceneOrigin.z + autoFloorLiftZ_ + targetChar[2] + actorOffZ + al.z - rootBindT[2])
            : (sceneOrigin.z + autoFloorLiftZ_ + a.originZOffset + actorOffZ + al.z);
        const float cmdZ = desiredCenterZ - a.coordsZShift;

        // SET_ENTITY_HEADING takes RADIANS on GTA VI 1.0.2.1.
        const float sceneOffX        = actorOffX + al.x;
        const float sceneOffY        = actorOffY + al.y;
        const float sceneOffZ        = actorOffZ + al.z;
        const float sceneYawRad      = -actorOffRot * kDegToRad + al.rotDeg * kDegToRad;
        const float targetHeadingRad = sceneRad + sceneYawRad;

        if (cb_.onSetActorSceneTransform &&
            (!a.hasSceneTransform ||
             std::fabs(sceneOffX   - a.lastSceneOffX)   > 1e-4f ||
             std::fabs(sceneOffY   - a.lastSceneOffY)   > 1e-4f ||
             std::fabs(sceneOffZ   - a.lastSceneOffZ)   > 1e-4f ||
             std::fabs(sceneYawRad - a.lastSceneYawRad) > 1e-4f)) {
            cb_.onSetActorSceneTransform(a.ped, sceneOffX, sceneOffY, sceneOffZ, sceneYawRad);
            a.lastSceneOffX     = sceneOffX;
            a.lastSceneOffY     = sceneOffY;
            a.lastSceneOffZ     = sceneOffZ;
            a.lastSceneYawRad   = sceneYawRad;
            a.hasSceneTransform = true;
        }

        nat::freezeEntityPosition(a.ped, true);
        nat::setEntityCollision(a.ped, false, false, false);
        nat::setEntityVelocity(a.ped, {0.0f, 0.0f, 0.0f});

        // Only issue SET_ENTITY_COORDS / SET_ENTITY_HEADING when delta > 2mm / 0.002 rad
        // OR when live entity coords/heading drifted (e.g. player ped turning toward camera during scenes/FreeCam)!
        const float dx = targetX - a.lastAppliedPos.x;
        const float dy = targetY - a.lastAppliedPos.y;
        const float dz = cmdZ    - a.lastAppliedPos.z;
        const float dPosSq = dx * dx + dy * dy + dz * dz;
        const float dHdg   = std::fabs(targetHeadingRad - a.lastAppliedHdg);

        const float liveHdg = nat::getEntityHeading(a.ped);
        float hdgDiff = targetHeadingRad - liveHdg;
        if (std::isfinite(hdgDiff)) {
            hdgDiff = std::fmod(hdgDiff + kPi, 2.0f * kPi);
            if (hdgDiff < 0.0f) hdgDiff += 2.0f * kPi;
            hdgDiff -= kPi;
        } else {
            hdgDiff = 0.0f;
        }
        const float liveHdgErr = std::fabs(hdgDiff);

        float livePosErrSq = 0.0f;
        if (a.coordsZCalibrated && a.hasAppliedPos) {
            const Vector3 livePos = nat::getEntityCoords(a.ped);
            const float ldx = targetX        - livePos.x;
            const float ldy = targetY        - livePos.y;
            const float ldz = desiredCenterZ - livePos.z;
            if (std::isfinite(ldx + ldy + ldz)) {
                livePosErrSq = ldx * ldx + ldy * ldy + ldz * ldz;
            }
        }

        const bool needCoords  = !a.coordsZCalibrated || !a.hasAppliedPos ||
                                 dPosSq > (0.002f * 0.002f) ||
                                 livePosErrSq > (0.008f * 0.008f);
        const bool needHeading = !a.hasAppliedPos || liveHdgErr > 0.004f ||
                                 dHdg > 0.002f || dPosSq > (0.002f * 0.002f);

        if (needCoords) {
            if (!a.hasAppliedPos || (dx * dx + dy * dy) > (0.02f * 0.02f)) {
                hairFloorDirty_ = true;
            }
            nat::setEntityCoords(a.ped, {targetX, targetY, cmdZ}, false, false, false, false, -1.0f);
            a.lastAppliedPos = {targetX, targetY, cmdZ};
            a.hasAppliedPos  = true;
            if (!a.coordsZCalibrated) {
                const Vector3 actual = nat::getEntityCoords(a.ped);
                const float err = actual.z - desiredCenterZ;
                if (std::isfinite(err) && std::fabs(err) < 2.5f) {
                    a.coordsZShift += err;
                    a.coordsZCalibrated = true;
                    if (std::fabs(err) > 0.003f) {
                        const float fixedZ = desiredCenterZ - a.coordsZShift;
                        nat::setEntityCoords(a.ped, {targetX, targetY, fixedZ},
                                             false, false, false, false, -1.0f);
                        a.lastAppliedPos.z = fixedZ;
                    }
                    const Vector3 finalPos = nat::getEntityCoords(a.ped);
                    char logBuf[256];
                    std::snprintf(logBuf, sizeof(logBuf),
                                  "[OStimGTA] Actor[%d] Z-cal: surfZ=%.3f rootZ=%.3f shift=%.3f desired=%.3f final=%.3f hdg=%.3f",
                                  slot, sceneOrigin.z, hasRoot ? targetChar[2] : -1.0f, a.coordsZShift,
                                  desiredCenterZ, finalPos.z, targetHeadingRad);
                    logLine(logBuf);
                }
            } else {
                // Re-verify Z after SET_ENTITY_COORDS (catches capsule/heel shift after undressing shoes or scale change)
                const Vector3 actual = nat::getEntityCoords(a.ped);
                const float err = actual.z - desiredCenterZ;
                if (std::isfinite(err) && std::fabs(err) > 0.003f && std::fabs(err) < 1.5f) {
                    a.coordsZShift += err;
                    const float fixedZ = desiredCenterZ - a.coordsZShift;
                    nat::setEntityCoords(a.ped, {targetX, targetY, fixedZ},
                                         false, false, false, false, -1.0f);
                    a.lastAppliedPos.z = fixedZ;
                }
            }
        }
        if (needHeading) {
            nat::setEntityHeading(a.ped, targetHeadingRad);
            nat::setPedDesiredHeading(a.ped, targetHeadingRad);
            nat::forceAllHeadingValuesToAlign(a.ped);
            a.lastAppliedHdg = targetHeadingRad;
        }
    }

    // Auto Ground-Floor Lift across a scene/stage switch (also role swap / actor replace): the lift of the previous
    // stage is HELD while the clips cross-fade (0.25 s) and settle, then the new stage is measured once and the lift
    // EASES to the new value. Before, it dropped to 0 at the switch and popped to the new value 0.40 s later: two hard
    // jerks of the whole scene on every switch.
    static constexpr float kAutoFloorSettleSec = 0.40f;  // 0.25 s pose crossfade + 0.15 s settle (as before)
    static constexpr float kAutoFloorEaseSec   = 0.50f;  // smoothstep, no velocity step at either end

    void holdAutoFloorLift() {
        autoFloorLocked_    = false;
        autoFloorWarmupSec_ = 0.0f;
        autoFloorEasing_    = false;  // an ease still running stops where it is and is held
    }

    void updateAutoFloorLift(float dtSec) {
        if (autoFloorEasing_) {
            autoFloorEaseSec_ += dtSec;
            const float t = std::clamp(autoFloorEaseSec_ / kAutoFloorEaseSec, 0.0f, 1.0f);
            autoFloorLiftZ_ = autoFloorEaseFrom_ + (autoFloorTargetZ_ - autoFloorEaseFrom_) * (t * t * (3.0f - 2.0f * t));
            if (t >= 1.0f) autoFloorEasing_ = false;
        }
        if (autoFloorLocked_) return;
        if (!active_ || !currentNode_ || !cb_.onQuerySceneMinBodyZ) {
            autoFloorLiftZ_     = 0.0f;
            autoFloorWarmupSec_ = 0.0f;
            autoFloorEasing_    = false;
            return;
        }
        const std::string fType = strutil::canonicalFurniture(furniture_.type);
        const bool isElevatedFurniture = furniture_.valid && !fType.empty() && fType != "wall";
        if (isElevatedFurniture) {
            autoFloorLiftZ_  = 0.0f;
            autoFloorLocked_ = true;
            autoFloorEasing_ = false;
            return;
        }

        // Never measure or lock during intermediate transition nodes or multi-hop route queues (the lift is held)
        if (currentNode_->isTransition || !nodeQueue_.empty()) {
            autoFloorWarmupSec_ = 0.0f;
            return;
        }

        // Wait for the skeleton crossfade + settle margin so all actors are in the final scene pose before measuring
        autoFloorWarmupSec_ += dtSec;
        if (autoFloorWarmupSec_ < kAutoFloorSettleSec) {
            return;
        }

        float liveMinZ = 0.0f;
        if (!cb_.onQuerySceneMinBodyZ(liveMinZ)) return;

        // One-shot measurement. The held lift has not changed since the switch, so the measured bodies carry it:
        // take it back out (zero feedback, the same result as measuring at lift 0).
        const float held = autoFloorLiftZ_;
        float neededLift = anchorPos_.z - (liveMinZ - held);
        if (neededLift < 0.015f) neededLift = 0.0f;  // 15 mm deadzone so normal ground scenes stay at exact 0.0
        autoFloorTargetZ_  = std::clamp(neededLift, 0.0f, 1.25f);
        autoFloorEaseFrom_ = held;
        autoFloorEaseSec_  = 0.0f;
        autoFloorEasing_   = std::fabs(autoFloorTargetZ_ - held) > 1e-4f;
        if (!autoFloorEasing_) autoFloorLiftZ_ = autoFloorTargetZ_;
        autoFloorLocked_   = true;
        char logBuf[160];
        std::snprintf(logBuf, sizeof(logBuf), "[OStimGTA] FloorLift: held=%.3f -> target=%.3f (ease %.2fs after %.2fs settle)",
                      held, autoFloorTargetZ_, autoFloorEasing_ ? kAutoFloorEaseSec : 0.0f, kAutoFloorSettleSec);
        logLine(logBuf);
    }

    Vector3 computeSceneOrigin() const {
        if (!currentNode_) return anchorPos_;
        const float aSin    = std::sin(anchorHeadingRad_);
        const float aCos    = std::cos(anchorHeadingRad_);
        const float offEntX = -currentNode_->offset.x;
        const float offEntY = -currentNode_->offset.y;
        return {
            anchorPos_.x + aCos * offEntX - aSin * offEntY,
            anchorPos_.y + aSin * offEntX + aCos * offEntY,
            anchorPos_.z + currentNode_->offset.z
        };
    }

    void publishHairFloors() {
        if (!cb_.onUpdateHairFloors) return;
        if (!active_ || !currentNode_ || actors_.empty()) {
            cb_.onUpdateHairFloors(nullptr, 0);
            hairFloorAccum_ = 0.0f;
            hairFloorDirty_ = false;
            return;
        }

        const Vector3 sceneOrigin = computeSceneOrigin();
        const std::string fType = strutil::canonicalFurniture(furniture_.type);
        // Elevated furniture (bed/bench/chair/table) uses calibrated surfaceZ so hair rests
        // on the furniture top instead of falling through to the ground below.
        const bool isElevatedFurniture = furniture_.valid && !fType.empty() && fType != "wall";

        ActorFloorDef out[8]{};
        int outCount = 0;
        for (size_t i = 0; i < actors_.size() && outCount < 8; ++i) {
            const ThreadActorState& a = actors_[i];
            if (!a.ped.valid()) continue;

            const float ax = a.hasAppliedPos ? a.lastAppliedPos.x : sceneOrigin.x;
            const float ay = a.hasAppliedPos ? a.lastAppliedPos.y : sceneOrigin.y;
            float az = sceneOrigin.z;
            float nx = 0.0f, ny = 0.0f, nz = 1.0f;

            if (!isElevatedFurniture) {
                float gz = sceneOrigin.z;
                Vector3 gn{0.0f, 0.0f, 1.0f};
                if (nat::getGroundZAndNormal({ax, ay, sceneOrigin.z + 1.5f}, gz, &gn) &&
                    std::fabs(gz - sceneOrigin.z) <= 0.45f) {
                    az = gz;
                    const float len = std::sqrt(gn.x * gn.x + gn.y * gn.y + gn.z * gn.z);
                    if (std::isfinite(len) && len > 0.5f) {
                        float ux = gn.x / len;
                        float uy = gn.y / len;
                        float uz = gn.z / len;
                        if (uz < 0.0f) { ux = -ux; uy = -uy; uz = -uz; }
                        if (uz > 0.7f) {
                            nx = ux; ny = uy; nz = uz;
                        }
                    }
                }
            }

            ActorFloorDef& dst = out[outCount++];
            dst.ped       = a.ped;
            dst.point[0]  = ax;
            dst.point[1]  = ay;
            dst.point[2]  = az;
            dst.normal[0] = nx;
            dst.normal[1] = ny;
            dst.normal[2] = nz;
        }
        cb_.onUpdateHairFloors(out, outCount);
        hairFloorAccum_ = 0.0f;
        hairFloorDirty_ = false;
    }

    void applyAllActorTransforms() {
        for (int i = 0; i < static_cast<int>(actors_.size()); ++i) {
            applyActorTransform(i);
        }
    }

    void recomputeActorRolesFromNode() {
        activeSoundKind_ = "none";
        for (int i = 0; i < static_cast<int>(actors_.size()); ++i) {
            ThreadActorState& a = actors_[static_cast<size_t>(i)];
            a.baseExcInc    = 0.0f;
            a.maxExcitement = 100.0f;
            a.roleMoan        = false;
            a.roleTalk        = false;
            a.roleMuffled     = false;
            a.isKissing       = false;
            a.isGivingOral    = false;
            a.isReceivingOral = false;
            a.isIdlePose      = false;
            a.penisTargetMode = 0;
            a.penisTargetSlot = -1;
            a.roleExpr.clear();
            a.actionExpr.clear();

            if (currentNode_ && i < static_cast<int>(currentNode_->actors.size())) {
                const SceneActorDef& ad = currentNode_->actors[static_cast<size_t>(i)];
                a.roleMoan    = ad.moan;
                a.roleTalk    = ad.talk;
                a.roleMuffled = ad.muffled;
                a.roleExpr        = ad.expressionOverride;
                a.lookPitch       = std::clamp((ad.lookUp - ad.lookDown) / 90.0f, -1.0f, 1.0f);
                a.lookYaw         = std::clamp((ad.lookLeft - ad.lookRight) / 90.0f, -1.0f, 1.0f);
                a.hasExplicitLook = (std::fabs(ad.lookUp - ad.lookDown) > 0.5f ||
                                     std::fabs(ad.lookLeft - ad.lookRight) > 0.5f);
            }
        }

        if (!currentNode_ || !graph_) return;

        std::vector<uint32_t> pendingStripMask(actors_.size(), 0u);
        std::vector<bool>     pendingFullStrip(actors_.size(), false);
        std::vector<bool>     hasActionMax(actors_.size(), false);

        auto applyRole = [&](int slot, const ActionRoleDef& role) {
            if (slot < 0 || slot >= static_cast<int>(actors_.size())) return;
            ThreadActorState& a = actors_[static_cast<size_t>(slot)];
            a.baseExcInc += std::max(0.0f, role.stimulation);
            if (!hasActionMax[static_cast<size_t>(slot)]) {
                a.maxExcitement = role.maxStimulation;
                hasActionMax[static_cast<size_t>(slot)] = true;
            } else {
                a.maxExcitement = std::max(a.maxExcitement, role.maxStimulation);
            }
            if (role.moan)    a.roleMoan    = true;
            if (role.talk)    a.roleTalk    = true;
            if (role.muffled) a.roleMuffled = true;
            if (a.roleExpr.empty() && !role.expressionOverride.empty()) {
                a.roleExpr = role.expressionOverride;
            }
            pendingStripMask[static_cast<size_t>(slot)] |= role.strippingMask;
            if (role.fullStrip) pendingFullStrip[static_cast<size_t>(slot)] = true;
        };

        for (const SceneActionRef& ref : currentNode_->actions) {
            const ActionDef* ad = graph_->findAction(ref.type);
            if (!ad) continue;
            applyRole(ref.actor, ad->actor);
            if (ref.target != ref.actor) applyRole(ref.target, ad->target);
            if (ref.performer >= 0 && ref.performer != ref.actor && ref.performer != ref.target) {
                applyRole(ref.performer, ad->performer);
            }
            if (activeSoundKind_ == "none" && ad->soundKind != "none") {
                activeSoundKind_ = ad->soundKind;
            }
        }

        // Resolve per-actor action-derived expression (target role takes precedence over actor role)
        auto setActionExprIfEmpty = [&](int slot, const char* exprName) {
            if (slot < 0 || slot >= static_cast<int>(actors_.size())) return;
            ThreadActorState& a = actors_[static_cast<size_t>(slot)];
            if (a.actionExpr.empty()) a.actionExpr = exprName;
        };
        auto canonicalActionId = [&](const SceneActionRef& ref) -> std::string {
            if (const ActionDef* ad = graph_->findAction(ref.type)) return ad->id;
            return ref.type;
        };
        // Pass 1: target roles
        for (const SceneActionRef& ref : currentNode_->actions) {
            const std::string aid = canonicalActionId(ref);
            if (aid.rfind("kissing", 0) == 0 && aid != "frenchkissing") {
                setActionExprIfEmpty(ref.target, "kissing");
            } else if (aid == "vaginalsex" || aid == "analsex" ||
                       aid == "vaginalfisting" || aid == "analfisting") {
                setActionExprIfEmpty(ref.target, "penetrated");
            } else if (aid == "blowjob" || aid == "cunnilingus" || aid == "handjob" ||
                       aid == "boobjob" || aid == "footjob" || aid == "thighjob" ||
                       aid == "vaginalfingering" || aid == "analfingering" ||
                       aid == "femalemasturbation" || aid == "malemasturbation" ||
                       aid == "rimjob" || aid == "suckingnipple" ||
                       aid == "vulvallicking" || aid == "penilelicking") {
                setActionExprIfEmpty(ref.target, "stimulated");
            } else if (aid == "ticklingfeet") {
                setActionExprIfEmpty(ref.target, "tickled");
            }
        }
        // Pass 2: actor roles
        for (const SceneActionRef& ref : currentNode_->actions) {
            const std::string aid = canonicalActionId(ref);
            if (aid.rfind("kissing", 0) == 0 && aid != "frenchkissing") {
                setActionExprIfEmpty(ref.actor, "kissing");
            } else if (aid == "teasing") {
                setActionExprIfEmpty(ref.actor, "teasing");
            } else if (aid == "sleeping") {
                setActionExprIfEmpty(ref.actor, "sleeping");
            }
        }

        // Pass 3: classify per-actor FaceEngine mood flags (kiss / oral giver / oral receiver / idle)
        auto containsAny = [](const std::string& s, std::initializer_list<const char*> toks) -> bool {
            for (const char* tk : toks) {
                if (s.find(tk) != std::string::npos) return true;
            }
            return false;
        };
        bool anyExplicitActionFlag = false;
        for (const SceneActionRef& ref : currentNode_->actions) {
            const std::string aid = strutil::toLower(canonicalActionId(ref));
            const ActionDef*  ad  = graph_->findAction(ref.type);

            bool actOral = containsAny(aid, {
                "blowjob", "deepthroat", "fellatio", "facefuck", "face fuck", "skullfuck",
                "throat", "suckingpenis", "lickingpenis", "cunnilingus", "rimjob",
                "anilingus", "facesit", "vulvallicking", "penilelicking",
                "suckingnipple", "oral", "69"
            });
            bool actHandjob = !actOral && containsAny(aid, {
                "handjob", "jerking", "stroking", "masturbat", "rubbingpenis", "wank"
            });
            bool actOtherSex = !actOral && !actHandjob && containsAny(aid, {
                "vaginal", "anal", "boobjob", "titfuck", "footjob", "thighjob",
                "grinding", "tribbing", "frot", "cowgirl", "missionary", "doggy",
                "penetration", "intercourse", "sex"
            });
            bool actKiss = containsAny(aid, {"kiss", "makeout", "cuddle", "hug"});
            if (ad) {
                for (const auto& t : ad->tags) {
                    const std::string tl = strutil::toLower(t);
                    if (containsAny(tl, {"oral", "blowjob", "cunnilingus", "fellatio", "deepthroat"})) actOral = true;
                    if (!actOral && containsAny(tl, {"handjob", "masturbation", "jerking"})) actHandjob = true;
                    if (!actOral && !actHandjob && containsAny(tl, {"vaginal", "anal", "intercourse", "penetration", "boobjob", "footjob", "thighjob"})) actOtherSex = true;
                    if (containsAny(tl, {"kiss", "makeout", "cuddle"})) actKiss = true;
                }
            }

            if (actOral) {
                // In OStim JSON, ref.actor is ALWAYS the anatomical oral giver (mouth owner) and ref.target
                // is the receiver; ref.performer only marks the dominant mover (e.g. male in Facefuck)!
                const int giverSlot = ref.actor;
                if (giverSlot >= 0 && giverSlot < static_cast<int>(actors_.size())) {
                    actors_[static_cast<size_t>(giverSlot)].isGivingOral = true;
                    anyExplicitActionFlag = true;
                }
                if (ref.target >= 0 && ref.target < static_cast<int>(actors_.size()) && ref.target != giverSlot) {
                    ThreadActorState& rcv = actors_[static_cast<size_t>(ref.target)];
                    rcv.isReceivingOral = true;
                    rcv.penisTargetMode = 1;  // Oral (highest priority)
                    anyExplicitActionFlag = true;
                }
            } else if (actHandjob) {
                const int hjTarget = (ref.target >= 0 && ref.target < static_cast<int>(actors_.size()))
                                         ? ref.target
                                         : ref.actor;
                if (hjTarget >= 0 && hjTarget < static_cast<int>(actors_.size())) {
                    ThreadActorState& rcv = actors_[static_cast<size_t>(hjTarget)];
                    if (rcv.penisTargetMode != 1) rcv.penisTargetMode = 2;  // Handjob
                    anyExplicitActionFlag = true;
                }
            } else if (actOtherSex) {
                auto markOther = [&](int s) {
                    if (s >= 0 && s < static_cast<int>(actors_.size())) {
                        ThreadActorState& act = actors_[static_cast<size_t>(s)];
                        if (act.penisTargetMode == 0) act.penisTargetMode = 3;  // Other
                    }
                };
                markOther(ref.actor);
                markOther(ref.target);
            }
            if (actKiss) {
                if (ref.actor >= 0 && ref.actor < static_cast<int>(actors_.size())) {
                    actors_[static_cast<size_t>(ref.actor)].isKissing = true;
                    anyExplicitActionFlag = true;
                }
                if (ref.target >= 0 && ref.target < static_cast<int>(actors_.size())) {
                    actors_[static_cast<size_t>(ref.target)].isKissing = true;
                    anyExplicitActionFlag = true;
                }
            }
        }

        // Penetration: ref.actor is the one with the penis, ref.target the receiver. It states where this actor's
        // penis is, so it wins over any mode derived from other actions (e.g. somebody's hand on him).
        for (const SceneActionRef& ref : currentNode_->actions) {
            const std::string aid = canonicalActionId(ref);
            const uint8_t mode = (aid == "vaginalsex") ? 4 : (aid == "analsex") ? 5 : 0;
            const int nAct = static_cast<int>(actors_.size());
            if (mode == 0 || ref.actor < 0 || ref.actor >= nAct) continue;
            if (ref.target < 0 || ref.target >= nAct || ref.target == ref.actor) continue;
            ThreadActorState& act = actors_[static_cast<size_t>(ref.actor)];
            if (act.penisTargetSlot >= 0) continue;  // first penetration action wins
            act.penisTargetMode = mode;
            act.penisTargetSlot = ref.target;
        }

        // Fallback to scene ID / tags when actions didn't specify oral/kiss explicitly
        if (!anyExplicitActionFlag) {
            std::string metaLow = strutil::toLower(currentNode_->id + " " + currentNode_->displayName);
            for (const auto& t : currentNode_->tags) {
                metaLow += ' ';
                metaLow += strutil::toLower(t);
            }
            const bool nodeKiss = containsAny(metaLow, {"kiss", "makeout", "cuddle"});
            const bool nodeOral = containsAny(metaLow, {"oral", "blowjob", "fellatio", "facefuck", "face fuck", "skullfuck", "throat", "suckingpenis", "lickingpenis", "cunnilingus", "facesit", "deepthroat", "69"});
            const bool nodeHandjob = !nodeOral && containsAny(metaLow, {"handjob", "jerk", "masturbat", "wank"});
            const bool nodeOtherSex = !nodeOral && !nodeHandjob && graph_->isNodeSexual(*currentNode_);
            const bool nodeIdle = (currentNode_->isIdle() || currentNode_->isIntro()) &&
                                  !nodeKiss && !nodeOral && !nodeHandjob && !graph_->isNodeSexual(*currentNode_);

            for (ThreadActorState& a : actors_) {
                if (nodeKiss) {
                    a.isKissing = true;
                } else if (nodeOral) {
                    const std::string re = strutil::toLower(a.roleExpr);
                    if (containsAny(re, {"openmouth", "oral", "blowjob", "tongue", "lick", "deepthroat"})) {
                        a.isGivingOral = true;
                    } else if (containsAny(metaLow, {"69"})) {
                        a.isGivingOral = true;
                        a.isReceivingOral = true;
                        if (a.penisTargetMode == 0) a.penisTargetMode = 1;
                    } else if (containsAny(metaLow, {"cunnilingus", "facesit"})) {
                        if (!a.isFemale) a.isGivingOral = true;
                        else             a.isReceivingOral = true;
                    } else {
                        if (a.isFemale)  a.isGivingOral = true;
                        else {
                            a.isReceivingOral = true;
                            if (a.penisTargetMode == 0) a.penisTargetMode = 1;
                        }
                    }
                } else if (nodeHandjob) {
                    if (!a.isFemale && a.penisTargetMode == 0) a.penisTargetMode = 2;
                } else if (nodeOtherSex) {
                    if (a.penisTargetMode == 0) a.penisTargetMode = 3;
                } else if (nodeIdle) {
                    a.isIdlePose = true;
                }
            }
        }

        // Apply automatic undressing required by scene actions (unless actor has noStrip)
        if (autoUndress_) {
            if (vsuMode_ != vsu::VsuMode::Off && cb_.onUndressVsu) {
                const bool bottomOnly = (vsuMode_ == vsu::VsuMode::BottomOnly);
                for (int i = 0; i < static_cast<int>(actors_.size()); ++i) {
                    const bool noStrip = (i < static_cast<int>(currentNode_->actors.size())) &&
                                         currentNode_->actors[static_cast<size_t>(i)].noStrip;
                    if (noStrip) continue;
                    ThreadActorState& a = actors_[static_cast<size_t>(i)];
                    const vsu::VsuSceneSignals sig = buildVsuSignals(
                        a, pendingStripMask[static_cast<size_t>(i)], pendingFullStrip[static_cast<size_t>(i)]);
                    const vsu::UndressStage desired = vsu::computeDesiredStage(vsuMode_, sig);
                    const bool urgent = !enableUndressAnim_;
                    a.vsu.requestStage(desired, enableUndressAnim_, urgent);
                    if (!enableUndressAnim_) {
                        vsu::UndressStage applied = vsu::UndressStage::Dressed;
                        if (a.vsu.tick(0.0f, false, applied)) {
                            applyVsuStageToActor(a, applied, bottomOnly);
                        }
                    }
                }
            } else {
                for (int i = 0; i < static_cast<int>(actors_.size()); ++i) {
                    const bool noStrip = (i < static_cast<int>(currentNode_->actors.size())) &&
                                         currentNode_->actors[static_cast<size_t>(i)].noStrip;
                    if (noStrip) continue;
                    ThreadActorState& a = actors_[static_cast<size_t>(i)];
                    const uint32_t reqMask  = pendingStripMask[static_cast<size_t>(i)];
                    const bool     wantFull = pendingFullStrip[static_cast<size_t>(i)] ||
                                              (!partialUndressing_ && reqMask != 0u);
                    const uint32_t effMask  = wantFull ? 0xFFFFFFFFu : reqMask;
                    const uint32_t newMask  = effMask & (~a.strippedMask);
                    if ((wantFull && !a.undressed) || newMask != 0u) {
                        a.strippedMask |= effMask;
                        if (wantFull) a.undressed = true;
                        if (cb_.onUndress) cb_.onUndress(a.ped, effMask, wantFull, a.femaleApp, a.maleApp);
                        if (!a.savedExprs.empty() && cb_.onReapplyExprs) {
                            cb_.onReapplyExprs(a.ped, a.savedExprs);
                        }
                        a.hasAppliedPos = false;  // Re-verify Z after clothing/shoe change
                    }
                }
            }
        }
    }

    vsu::VsuSceneSignals buildVsuSignals(const ThreadActorState& a,
                                         uint32_t reqMask = 0u,
                                         bool wantFull = false) const {
        constexpr uint32_t kTorsoMask = (1u << (32 - 30)) | (1u << (56 - 30));
        constexpr uint32_t kLowerMask = (1u << (32 - 30)) | (1u << (52 - 30)) |
                                        (1u << (53 - 30)) | (1u << (54 - 30));
        vsu::VsuSceneSignals sig{};
        sig.autoUndress     = autoUndress_;
        sig.undressAtStart  = undressAtStart_;
        sig.noStrip         = false;
        sig.isIdlePose      = a.isIdlePose;
        sig.isKissing       = a.isKissing;
        sig.isOral          = a.isGivingOral || a.isReceivingOral || (a.penisTargetMode == 1);
        sig.isSexualAction  = (a.penisTargetMode >= 2) ||
                              (currentNode_ && graph_ && graph_->isNodeSexual(*currentNode_));
        sig.isForeplay      = !sig.isIdlePose && !sig.isSexualAction && !sig.isOral;
        sig.wantsTorsoStrip = (reqMask & kTorsoMask) != 0u;
        sig.wantsLowerStrip = (reqMask & kLowerMask) != 0u;
        sig.wantsFullStrip  = wantFull;
        sig.excitement      = a.excitement;
        sig.currentStage    = a.vsu.currentStage;
        return sig;
    }

    void applyVsuStageToActor(ThreadActorState& a, vsu::UndressStage stage, bool bottomOnly) {
        if (!cb_.onUndressVsu || !nat::doesEntityExist(a.ped)) return;
        a.strippedMask |= vsu::stageToEquivalentMask(stage, bottomOnly);
        if (stage == vsu::UndressStage::Nude && !bottomOnly) {
            a.undressed = true;
        }
        cb_.onUndressVsu(a.ped, stage, bottomOnly, a.femaleApp, a.maleApp);
        if (!a.savedExprs.empty() && cb_.onReapplyExprs) {
            cb_.onReapplyExprs(a.ped, a.savedExprs);
        }
        a.hasAppliedPos = false;
    }

    void updateVsuProgression(float dtSec) {
        if (!autoUndress_ || vsuMode_ == vsu::VsuMode::Off || !currentNode_ || !cb_.onUndressVsu) return;
        const bool bottomOnly = (vsuMode_ == vsu::VsuMode::BottomOnly);
        for (int i = 0; i < static_cast<int>(actors_.size()); ++i) {
            const bool noStrip = (i < static_cast<int>(currentNode_->actors.size())) &&
                                 currentNode_->actors[static_cast<size_t>(i)].noStrip;
            if (noStrip) continue;
            ThreadActorState& a = actors_[static_cast<size_t>(i)];
            const vsu::VsuSceneSignals sig = buildVsuSignals(a);
            const vsu::UndressStage desired = vsu::computeDesiredStage(vsuMode_, sig);
            a.vsu.requestStage(desired, enableUndressAnim_, !enableUndressAnim_);
            vsu::UndressStage applied = vsu::UndressStage::Dressed;
            if (a.vsu.tick(dtSec, enableUndressAnim_, applied)) {
                applyVsuStageToActor(a, applied, bottomOnly);
            }
        }
    }

    void startAnimationsForCurrentSpeed(bool crossfade) {
        if (!currentNode_ || !graph_) return;

        const float playSpeed = currentPlaybackSpeed();
        const bool  loopNode  = !currentNode_->isTransition;
        float       maxDur    = currentNode_->lengthSec;

        for (int i = 0; i < static_cast<int>(actors_.size()); ++i) {
            ThreadActorState& a = actors_[static_cast<size_t>(i)];
            const std::string stem = graph_->animFileFor(*currentNode_, speedIdx_, i);
            a.animStem     = stem;
            a.animPhaseSec = 0.0f;
            a.clipDuration = currentNode_->lengthSec;
            a.clipLooping  = loopNode;

            if (const AnimClipMeta* meta = graph_->findAnimMeta(stem)) {
                if (meta->duration > 0.05f) {
                    a.clipDuration = meta->duration;
                    if (currentNode_->isTransition) maxDur = std::max(maxDur, meta->duration);
                }
                a.clipLooping = loopNode && meta->looping;
            }

            if (cb_.onPlayAnim && !stem.empty()) {
                cb_.onPlayAnim(i, a.ped, stem, 0.0f, playSpeed, a.clipLooping, crossfade);
            }
        }
        sceneDurationSec_ = std::max(0.15f, maxDur);
    }

    void enterNode(const SceneNode* node, bool crossfade) {
        if (!node) return;
        currentNode_        = node;
        speedIdx_           = node->defaultSpeed;
        phaseSec_           = 0.0f;
        strokeFoleyAccum_   = 0.0f;
        holdAutoFloorLift();  // keep the previous stage's lift until the new stage has settled
        for (ThreadActorState& a : actors_) {
            a.sosOffset         = 0;
            a.hasSceneTransform = false;
        }
        {
            char logBuf[256];
            std::snprintf(logBuf, sizeof(logBuf), "[OStimGTA] Scene -> id='%s' actors=%d",
                          node->id.c_str(), static_cast<int>(actors_.size()));
            logLine(logBuf);
        }
        recomputeActorRolesFromNode();
        startAnimationsForCurrentSpeed(crossfade);
        recomputeActorScales(true);
        pushAllActorSosBend();
        applyAllActorTransforms();
        holdAllActorBodySizes();
        publishHairFloors();
        pushFacialUpdates();
        washActorsDirt("stage");
        if (cb_.onNodeEntered) {
            cb_.onNodeEntered(node);
        }
    }

    // ---- "noDirt" option: keep scene actors clean ----
    // Washes environment dirt (CLEAR_PED_ENV_DIRT) and blood/mud damage (CLEAR_PED_BLOOD_DAMAGE)
    // off every scene actor: at scene start + every stage (enterNode), once a second (tick) and
    // at scene end (stop). Tattoos, makeup, wetness, sweat and the mod's MetaPed items are not
    // touched (see natives.h). The dirt level is read BEFORE each wash, so the log shows whether
    // dirt kept coming back and whether the wash actually removes it. Script fiber only.
    void resetNoDirtStats() {
        noDirtAccum_     = 0.0f;
        noDirtWashes_    = 0;
        noDirtDirtyHits_ = 0;
        noDirtMaxLevel_  = 0.0f;
        noDirtLoggedOn_  = false;
        noDirtLoggedOff_ = false;
    }

    void washActorsDirt(const char* why, bool sceneEnd = false) {
        if (actors_.empty()) return;
        if (!noDirt_) {
            if (!noDirtLoggedOff_) {
                noDirtLoggedOff_ = true;
                logLine("[OStimGTA] NoDirt: off (option disabled) - scene actors are not washed");
            }
            return;
        }
        const bool logNow = !noDirtLoggedOn_ || sceneEnd;
        char lvls[160];
        size_t len = 0;
        lvls[0] = '\0';
        for (size_t i = 0; i < actors_.size(); ++i) {
            const Ped ped = actors_[i].ped;
            if (!nat::doesEntityExist(ped)) continue;
            const float lvl = nat::getPedDirtLevel(ped);  // -1 = getter missing
            if (lvl > 0.02f) ++noDirtDirtyHits_;
            noDirtMaxLevel_ = std::max(noDirtMaxLevel_, lvl);
            nat::clearPedEnvDirt(ped);
            nat::clearPedBloodDamage(ped);
            if (logNow && len + 24 < sizeof(lvls)) {
                const int n = std::snprintf(lvls + len, sizeof(lvls) - len, " %d:%.2f%s",
                                            static_cast<int>(i), lvl, actors_[i].isPlayer ? "(player)" : "");
                if (n > 0) len = std::min(sizeof(lvls) - 1, len + static_cast<size_t>(n));
            }
        }
        ++noDirtWashes_;
        if (!logNow) return;
        char logBuf[400];
        if (!noDirtLoggedOn_) {
            noDirtLoggedOn_ = true;
            std::snprintf(logBuf, sizeof(logBuf),
                          "[OStimGTA] NoDirt: on - natives envDirt=%d blood=%d dirtLevel=%d; first wash at %s, "
                          "then every stage, every 1 s and at scene end; dirt level before (actor:level):%s",
                          nativeExists(nid::CLEAR_PED_ENV_DIRT) ? 1 : 0,
                          nativeExists(nid::CLEAR_PED_BLOOD_DAMAGE) ? 1 : 0,
                          nativeExists(nid::_GET_PED_DIRT_LEVEL) ? 1 : 0, why, lvls);
        } else {
            std::snprintf(logBuf, sizeof(logBuf),
                          "[OStimGTA] NoDirt: %s - washes=%d, dirty-before-wash=%d, max dirt level=%.2f; "
                          "levels before final wash (actor:level):%s",
                          why, noDirtWashes_, noDirtDirtyHits_, noDirtMaxLevel_, lvls);
        }
        logLine(logBuf);
    }

    void advanceTransitionQueue() {
        if (!nodeQueue_.empty()) {
            const SceneNode* next = nodeQueue_.front();
            nodeQueue_.pop_front();
            enterNode(next, true);
            return;
        }
        if (currentNode_ && currentNode_->isTransition && !currentNode_->destination.empty() && graph_) {
            if (const SceneNode* dst = graph_->findNode(currentNode_->destination)) {
                if (dst->hasAnimation && dst->actorCount() == actorCount()) {
                    enterNode(dst, true);
                    return;
                }
            }
        }
        phaseSec_ = 0.0f;
    }

    void processClipAnnotations(int actorSlot, const std::string& animStem, float prevT, float currT) {
        if (!graph_ || animStem.empty()) return;
        const AnimClipMeta* meta = graph_->findAnimMeta(animStem);
        if (!meta || meta->annotations.empty()) return;

        for (const AnimAnnotationMeta& ann : meta->annotations) {
            if (ann.time > prevT && ann.time <= currT) {
                dispatchAnnotation(actorSlot, ann.text);
            }
        }
    }

    void dispatchAnnotation(int actorSlot, const std::string& rawText) {
        if (actorSlot < 0 || actorSlot >= static_cast<int>(actors_.size())) return;
        ThreadActorState& a = actors_[static_cast<size_t>(actorSlot)];
        const std::string text = strutil::trim(rawText);
        if (text.empty()) return;

        if (text == "OStimClimax") {
            triggerClimax(actorSlot);
            return;
        }
        if (text == "OStimPeak") {
            peakAnnCooldown_ = 0.8f;
            if (enableStrokeFoley_ && cb_.onPlaySound && activeSoundKind_ != "none") {
                cb_.onPlaySound(activeSoundKind_, nat::getEntityCoords(a.ped), a.isFemale);
            }
            return;
        }
        if (text == "OStimUndress") {
            if (autoUndress_) {
                a.undressed         = true;
                a.strippedMask      = 0xFFFFFFFFu;
                a.vsu.currentStage  = static_cast<uint8_t>(vsu::UndressStage::Nude);
                a.vsu.pendingStage  = static_cast<uint8_t>(vsu::UndressStage::Nude);
                a.vsu.stepDelaySec  = 0.0f;
                a.vsu.introCueFired = false;
                if (cb_.onUndress) cb_.onUndress(a.ped, 0xFFFFFFFFu, true, a.femaleApp, a.maleApp);
                if (!a.savedExprs.empty() && cb_.onReapplyExprs) {
                    cb_.onReapplyExprs(a.ped, a.savedExprs);
                }
            }
            return;
        }
        if (text.rfind("OStimUndressPartial.", 0) == 0) {
            if (autoUndress_) {
                const std::string arg = text.substr(20);
                const uint32_t mask = static_cast<uint32_t>(std::strtoul(arg.c_str(), nullptr, 0));
                if (!partialUndressing_) {
                    a.undressed         = true;
                    a.strippedMask      = 0xFFFFFFFFu;
                    a.vsu.currentStage  = static_cast<uint8_t>(vsu::UndressStage::Nude);
                    a.vsu.pendingStage  = static_cast<uint8_t>(vsu::UndressStage::Nude);
                    a.vsu.stepDelaySec  = 0.0f;
                    a.vsu.introCueFired = false;
                    if (cb_.onUndress) cb_.onUndress(a.ped, 0xFFFFFFFFu, true, a.femaleApp, a.maleApp);
                } else {
                    a.strippedMask |= mask;
                    if (cb_.onUndress) cb_.onUndress(a.ped, mask, false, a.femaleApp, a.maleApp);
                }
                if (!a.savedExprs.empty() && cb_.onReapplyExprs) {
                    cb_.onReapplyExprs(a.ped, a.savedExprs);
                }
            }
            return;
        }
        if (text == "OStimRedress" || text.rfind("OStimRedressPartial.", 0) == 0) {
            a.undressed    = false;
            a.strippedMask = 0;
            a.vsu.reset();
            if (cb_.onRedress) cb_.onRedress(a.ped);
            return;
        }
        if (text == "OStimResetLooking" || text == "OStimUnsetLooking") {
            if (currentNode_ && actorSlot < static_cast<int>(currentNode_->actors.size())) {
                const SceneActorDef& ad = currentNode_->actors[static_cast<size_t>(actorSlot)];
                a.lookPitch = std::clamp((ad.lookUp - ad.lookDown) / 90.0f, -1.0f, 1.0f);
                a.lookYaw   = std::clamp((ad.lookLeft - ad.lookRight) / 90.0f, -1.0f, 1.0f);
            } else {
                a.lookPitch = 0.0f;
                a.lookYaw   = 0.0f;
            }
            return;
        }
        if (text.rfind("OStimSetLooking.", 0) == 0) {
            const std::string args = text.substr(16);
            const size_t comma = args.find(',');
            if (comma != std::string::npos) {
                const float upDeg   = std::strtof(args.substr(0, comma).c_str(), nullptr);
                const float leftDeg = std::strtof(args.substr(comma + 1).c_str(), nullptr);
                if (std::isfinite(upDeg))   a.lookPitch = std::clamp(upDeg / 90.0f, -1.0f, 1.0f);
                if (std::isfinite(leftDeg)) a.lookYaw   = std::clamp(leftDeg / 90.0f, -1.0f, 1.0f);
            }
            return;
        }
        if (text == "OStimResetSoS") {
            a.sosOffset = 0;
            pushActorSosBend(actorSlot);
            return;
        }
        if (text.rfind("OStimBendSoS", 0) == 0 && text.size() > 12 &&
            (text[12] == ' ' || text[12] == '.' || text[12] == ':' || text[12] == '\t')) {
            const std::string arg = strutil::trim(text.substr(13));
            if (!arg.empty()) {
                a.sosOffset = std::clamp(std::atoi(arg.c_str()), -19, 19);
                pushActorSosBend(actorSlot);
            }
            return;
        }
        if (text.rfind("OStimEvent.", 0) == 0) {
            std::string evName = text.substr(11);
            const size_t comma = evName.find(',');
            if (comma != std::string::npos) evName.resize(comma);
            evName = strutil::toLower(strutil::trim(evName));
            if (cb_.onPlaySound && !evName.empty()) {
                std::string cat = evName;
                if (evName.find("spank") != std::string::npos || evName.find("slap") != std::string::npos) {
                    cat = "spank";
                }
                cb_.onPlaySound(cat, nat::getEntityCoords(a.ped), a.isFemale);
            }
            return;
        }
    }

    void updateStrokeFoley(float dtSec, float /*prevPhase*/) {
        if (!enableStrokeFoley_ || !cb_.onPlaySound || activeSoundKind_ == "none" || peakAnnCooldown_ > 0.0f) return;
        const float strokesPerSec = std::clamp(currentDisplaySpeed() * 0.95f, 0.45f, 4.0f);
        const float interval      = 1.0f / strokesPerSec;
        strokeFoleyAccum_ += dtSec;
        if (strokeFoleyAccum_ >= interval) {
            strokeFoleyAccum_ -= interval;
            const Vector3 pos = !actors_.empty() ? nat::getEntityCoords(actors_[0].ped) : anchorPos_;
            const bool isFem  = !actors_.empty() ? actors_[0].isFemale : true;
            cb_.onPlaySound(activeSoundKind_, pos, isFem);
        }
    }

    void updateExcitementAndVocals(float dtSec) {
        const float dispSpeed  = currentDisplaySpeed();
        const float speedBoost = 0.55f + 0.45f * dispSpeed;

        for (int i = 0; i < static_cast<int>(actors_.size()); ++i) {
            ThreadActorState& a = actors_[static_cast<size_t>(i)];

            if (a.isClimaxing) {
                a.climaxTimer -= dtSec;
                a.stamina      = std::max(0.15f, a.stamina - 0.065f * dtSec);
                if (a.climaxTimer <= 0.0f) {
                    a.isClimaxing = false;
                    a.climaxTimer = 0.0f;
                    a.excitement  = postOrgasmExcitement_;
                    if (endOnPlayerOrgasm_ && a.isPlayer) {
                        stop(redressOnEnd_);
                        return;
                    }
                    if (endOnAllOrgasm_) {
                        bool allClimaxed = !actors_.empty();
                        for (const auto& act : actors_) {
                            if (act.climaxCount <= 0 || act.isClimaxing) {
                                allClimaxed = false;
                                break;
                            }
                        }
                        if (allClimaxed) {
                            stop(redressOnEnd_);
                            return;
                        }
                    }
                    if (enableAfterglow_) {
                        a.isAfterglow      = true;
                        a.afterglowTimer   = 7.5f;
                        a.afterglowStartMs = GetTickCount64();
                    }
                }
                continue;
            }

            if (a.isAfterglow) {
                a.afterglowTimer -= dtSec;
                a.stamina = std::min(1.0f, a.stamina + 0.048f * dtSec);
                if (a.afterglowTimer <= 0.0f) {
                    a.isAfterglow    = false;
                    a.afterglowTimer = 0.0f;
                }
            }

            // Actor stamina / fatigue dynamics: high-speed intense action drains stamina, slow/idle recovers
            if (a.baseExcInc > 0.0f && dispSpeed >= 1.15f && !a.isAfterglow) {
                const float drain = (0.011f + 0.014f * std::min(dispSpeed - 1.0f, 1.5f)) * dtSec;
                a.stamina = std::max(0.15f, a.stamina - drain);
            } else if (!a.isAfterglow) {
                const float recov = (a.isIdlePose ? 0.040f : 0.016f) * dtSec;
                a.stamina = std::min(1.0f, a.stamina + recov);
            }

            if (a.baseExcInc > 0.0f) {
                const float sexMult = a.isFemale ? femaleExcitementMult_ : maleExcitementMult_;
                // Slight afterglow recovery damping for the first few seconds after orgasm
                const float glowDamp = a.isAfterglow ? 0.45f : 1.0f;
                const float gain = a.baseExcInc * speedBoost * 1.6f * sexMult * glowDamp * dtSec;
                // Edging mode holds arousal right on the brink (96%) until manual climax (P) or edging disabled
                const float effCap = enableEdging_ ? std::min(a.maxExcitement, 96.0f) : a.maxExcitement;
                if (a.excitement < effCap) {
                    a.excitement = std::min(effCap, a.excitement + gain);
                }
                if (!enableEdging_ && a.excitement >= 100.0f) {
                    triggerClimax(i);
                    continue;
                }
            } else if (a.excitement > 0.0f && excitementDecayRate_ > 0.0f) {
                // Slow natural cooldown during idle scenes
                a.excitement = std::max(0.0f, a.excitement - excitementDecayRate_ * dtSec);
            }

            // Periodic vocal moans when aroused or performing a moan action
            if (a.roleMoan || a.excitement >= 18.0f) {
                a.moanCooldown -= dtSec;
                if (a.moanCooldown <= 0.0f) {
                    const float arousalFactor = std::clamp(a.excitement / 100.0f, 0.0f, 1.0f);
                    const float fatigueFactor = 0.88f + 0.16f * a.stamina;  // slightly breathier when tired
                    const float baseInterval  = std::max(1.1f, 5.2f - arousalFactor * 3.4f - dispSpeed * 0.35f);
                    a.moanCooldown            = baseInterval * fatigueFactor * moanIntervalScale_ * rng::nextFloat(0.80f, 1.25f);

                    if (cb_.onPlaySound) {
                        const std::string cat = a.roleMuffled ? "moan_muffled" : "moan";
                        cb_.onPlaySound(cat, nat::getEntityCoords(a.ped), a.isFemale);
                    }
                }
            }
        }
    }

    void pushFacialUpdates() {
        if (!cb_.onFacialUpdate) return;
        const float dispSpeed = currentDisplaySpeed();
        for (const ThreadActorState& a : actors_) {
            std::string expr = "neutral";
            if (a.isClimaxing) {
                expr = "climax";
            } else if (a.isAfterglow && a.roleExpr.empty()) {
                expr = "afterglow";
            } else if (!a.roleExpr.empty()) {
                expr = a.roleExpr;
            } else if (!a.actionExpr.empty()) {
                expr = a.actionExpr;
            } else if (a.roleMoan) {
                expr = "moan";
            } else if (a.excitement >= 80.0f) {
                expr = "tier_intense";
            } else if (a.excitement >= 55.0f) {
                expr = "tier_moan";
            } else if (a.excitement >= 25.0f) {
                expr = "tier_pleasure";
            } else if (a.excitement >= 10.0f) {
                expr = "tier_happy";
            }
            cb_.onFacialUpdate(a.ped, expr, a.excitement, dispSpeed, a.lookPitch, a.lookYaw);
        }
    }

    void updateAutoMode(float dtSec) {
        if (!currentNode_ || !graph_ || currentNode_->isTransition) return;

        autoStageTimer_ += dtSec;
        autoNavTimer_   -= dtSec;

        float maxExc = 0.0f;
        float avgExc = 0.0f;
        for (const auto& a : actors_) {
            maxExc = std::max(maxExc, a.excitement);
            avgExc += a.excitement;
        }
        if (!actors_.empty()) avgExc /= static_cast<float>(actors_.size());

        // Adjust speed organically with excitement in Main stage
        if (autoSpeedControl_ && autoStage_ == AutoModeStage::Main && currentNode_->speeds.size() > 1) {
            const int nSpeeds = static_cast<int>(currentNode_->speeds.size());
            const int desired = std::clamp(static_cast<int>(std::floor((maxExc / 95.0f) * nSpeeds)), 0, nSpeeds - 1);
            if (desired > speedIdx_ && autoStageTimer_ > 5.0f) {
                setSpeed(speedIdx_ + 1);
            }
        }

        if (autoNavTimer_ > 0.0f) return;

        if (autoStage_ == AutoModeStage::Foreplay) {
            if (autoStageTimer_ >= autoModeForeplayDurationSec_ || avgExc >= autoModeForeplayThreshold_) {
                // Prefer a sexual navigation from current node
                std::vector<size_t> sexualNavs;
                for (size_t i = 0; i < currentNode_->navigations.size(); ++i) {
                    const SceneNode* dst = graph_->findNode(currentNode_->navigations[i].destination);
                    if (dst && dst->hasAnimation && graph_->isNodeSexual(*dst)) {
                        sexualNavs.push_back(i);
                    }
                }
                if (!sexualNavs.empty()) {
                    navigateOption(sexualNavs[rng::nextIndex(sexualNavs.size())]);
                    autoStage_      = AutoModeStage::Main;
                    autoStageTimer_ = 0.0f;
                    autoNavTimer_   = autoModeAnimDurationSec_;
                    return;
                }
                // Or pick any non-return forward navigation toward main action
                std::vector<size_t> forwardNavs;
                for (size_t i = 0; i < currentNode_->navigations.size(); ++i) {
                    if (currentNode_->navigations[i].priority >= 0) {
                        const SceneNode* dst = graph_->findNode(currentNode_->navigations[i].destination);
                        if (dst && dst->hasAnimation) forwardNavs.push_back(i);
                    }
                }
                if (!forwardNavs.empty()) {
                    navigateOption(forwardNavs[rng::nextIndex(forwardNavs.size())]);
                }
                autoNavTimer_ = std::max(5.0f, autoModeAnimDurationSec_ * 0.6f);
            } else {
                autoNavTimer_ = std::max(4.0f, autoModeForeplayDurationSec_ * 0.5f);
            }
        } else if (autoStage_ == AutoModeStage::Main) {
            if (autoModePullout_ && maxExc >= autoModePulloutThreshold_) {
                autoStage_      = AutoModeStage::Pullout;
                autoStageTimer_ = 0.0f;
                autoNavTimer_   = 4.0f;
                return;
            }
            // Occasionally switch between valid sexual positions
            std::vector<size_t> choices;
            for (size_t i = 0; i < currentNode_->navigations.size(); ++i) {
                if (currentNode_->navigations[i].priority < 0) continue;
                const SceneNode* dst = graph_->findNode(currentNode_->navigations[i].destination);
                if (dst && dst->hasAnimation && graph_->isNodeSexual(*dst)) {
                    choices.push_back(i);
                }
            }
            if (!choices.empty()) {
                navigateOption(choices[rng::nextIndex(choices.size())]);
            }
            autoNavTimer_ = autoModeAnimDurationSec_;
        } else if (autoStage_ == AutoModeStage::Pullout) {
            const float triggerAt = std::min(98.0f, std::max(autoModePulloutThreshold_ + 4.0f, 95.0f));
            if (maxExc >= triggerAt) {
                triggerPullout();
                autoStage_      = AutoModeStage::Foreplay;
                autoStageTimer_ = 0.0f;
                autoNavTimer_   = autoModeForeplayDurationSec_;
            } else {
                autoNavTimer_ = 3.0f;
            }
        }
    }

    void publishSnapshot() {
        ThreadSnapshot snap{};
        snap.active         = active_;
        snap.furnitureType  = furniture_.type;
        snap.furnitureLabel = furniture_.label;
        snap.comboKey       = comboKey_;
        snap.speedIndex     = speedIdx_;
        snap.speedCount     = speedCount();
        snap.rolePermIndex  = rolePermIndex_;
        snap.rolePermTotal  = rolePermTotal_;
        snap.displaySpeed   = currentDisplaySpeed();
        snap.playbackSpeed  = currentPlaybackSpeed();
        snap.phaseSec       = phaseSec_;
        snap.durationSec    = sceneDurationSec_;
        snap.autoMode         = autoMode_;
        snap.autoStage        = autoStage_;
        snap.sceneShiftWorld  = {
            anchorPos_.x - baseAnchorPos_.x,
            anchorPos_.y - baseAnchorPos_.y,
            anchorPos_.z - baseAnchorPos_.z
        };
        snap.sceneShiftRotDeg = sceneShiftRotDeg_;

        const std::vector<std::string> names = actorNamesList();

        if (currentNode_) {
            const SceneNode* navSrc    = navigationSourceNode();
            const SceneNode* titleNode = navSrc ? navSrc : currentNode_;
            snap.sceneId      = titleNode->id;
            snap.sceneName    = titleNode->displayName;
            snap.isTransition = currentNode_->isTransition;

            if (navSrc) {
                const int curActors = actorCount();
                const std::string spotFurn = strutil::canonicalFurniture(furniture_.type);
                snap.navigations.reserve(navSrc->navigations.size());
                for (const NavOption& nav : navSrc->navigations) {
                    NavSnapshot ns{};
                    ns.destination = nav.destination;
                    ns.label       = strutil::formatActorPlaceholders(nav.description, names);
                    ns.icon        = nav.icon;
                    ns.priority    = nav.priority;
                    if (graph_) {
                        const SceneNode* dst = graph_->findNode(nav.destination);
                        bool ok = (dst != nullptr && dst->hasAnimation && dst->actorCount() == curActors);
                        if (ok) {
                            // Filter out furniture-mismatched transitions (e.g., never show "sit on bed" hubs on ground,
                            // while still allowing shared ground hubs when on furniture or returning from explicit furniture scenes).
                            const bool matchSpot = strutil::furnitureMatches(dst->furnitureType, spotFurn);
                            const bool matchCurr = !navSrc->furnitureType.empty() &&
                                                   strutil::furnitureMatches(dst->furnitureType, navSrc->furnitureType);
                            const bool sharedGroundHub = dst->furnitureType.empty() &&
                                                         (!spotFurn.empty() || !navSrc->furnitureType.empty());
                            ok = matchSpot || matchCurr || sharedGroundHub;
                        }
                        ns.hasAnimation = ok;
                    }
                    snap.navigations.push_back(std::move(ns));
                }
            }
        }

        snap.actors.reserve(actors_.size());
        for (int i = 0; i < static_cast<int>(actors_.size()); ++i) {
            const ThreadActorState& a = actors_[static_cast<size_t>(i)];
            ActorSnapshot as{};
            as.name          = a.name;
            as.isPlayer      = a.isPlayer;
            as.isFemale      = a.isFemale;
            as.excitement    = a.excitement;
            as.maxExcitement = a.maxExcitement;
            as.climaxCount   = a.climaxCount;
            as.isClimaxing   = a.isClimaxing;
            as.isAfterglow   = a.isAfterglow;
            as.stamina       = a.stamina;
            as.undressed     = a.undressed;
            as.vsuStage      = static_cast<uint8_t>(a.vsu.currentStage);
            if (align_ && currentNode_) {
                as.align = align_->get(comboKey_, currentNode_->id, i);
            }
            as.effectiveSosBend = computeEffectiveSosBend(i);
            as.femaleApp        = a.femaleApp;
            as.maleApp          = a.maleApp;
            snap.actors.push_back(std::move(as));
        }

        std::lock_guard<std::mutex> lock(snapshotMtx_);
        snapshot_ = std::move(snap);
    }
};

}  // namespace ostim
