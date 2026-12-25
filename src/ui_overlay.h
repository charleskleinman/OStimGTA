// src/ui_overlay.h — Decoupled OStimGTA ViceHook 2D Overlay UI (Russian + English).
//
// Threading & Architecture Contract:
//   - scriptMain fiber produces `UiViewState` snapshots via `UiOverlay::setViewState(...)`
//     and consumes `UiCommand` items via `UiOverlay::drainCommands(...)`.
//   - uiScriptMain fiber ONLY calls `UiOverlay::renderFrame()` (reads `UiViewState` under a
//     short mutex lock and invokes ViceHook 2D draw calls: drawRect / drawText / drawImage).
//     ZERO game native calls ever occur on the UI fiber!
//   - keyboardHandler forwards key transitions into `UiOverlay::handleMenuKey(...)` which
//     updates local panel navigation and pushes `UiCommand`s for scriptMain.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "appearance_config.h"
#include "config.h"
#include "i18n.h"
#include "main.h"
#include "ostim_graph.h"  // scene_search (SEARCH_MENU word matching)
#include "saved_characters.h"

namespace ostim::ui {

// ============================================================================
//  Color Palette — Dark Translucent Glass + OStim Accents (0xRRGGBBAA)
// ============================================================================
namespace col {
constexpr uint32_t kPanelBg        = 0x0D1117D8u;  // Dark glass panel
constexpr uint32_t kHeaderBg       = 0x161B22EEu;  // Darker glass header
constexpr uint32_t kFooterBg       = 0x11161DE8u;  // Subtle footer strip
constexpr uint32_t kBorder         = 0x30363DD8u;  // Crisp hairline border
constexpr uint32_t kAccentPink     = 0xEC4899FFu;  // OStim signature magenta/pink
constexpr uint32_t kAccentPinkSoft = 0xEC489938u;  // Selected row fill
constexpr uint32_t kAccentBlue     = 0x3B82F6FFu;  // Actor 0 / Blue accent
constexpr uint32_t kAccentPurple   = 0xA855F7FFu;  // Actor 2 / Purple accent
constexpr uint32_t kAccentTeal     = 0x14B8A6FFu;  // Actor 3+ / Active badge
constexpr uint32_t kAccentAmber    = 0xF59E0BFFu;  // Warning / Furniture badge
constexpr uint32_t kAccentGreen    = 0x22C55EFFu;  // Active / ON state
constexpr uint32_t kAccentRed      = 0xEF4444FFu;  // Stop / Danger
constexpr uint32_t kTextPrimary    = 0xF3F4F6FFu;  // Primary white-gray
constexpr uint32_t kTextSecondary  = 0x9CA3AFFFu;  // Muted label
constexpr uint32_t kTextDim        = 0x6B7280FFu;  // Subtle hint
constexpr uint32_t kRowHoverBg     = 0x1F2937CCu;  // Selected/hovered row
constexpr uint32_t kBarTrackBg     = 0x1F2937E0u;  // Progress bar background
constexpr uint32_t kSeparator      = 0x374151AAu;  // Horizontal divider
constexpr uint32_t kTabActiveBg    = 0xEC489955u;  // Active tab pill
constexpr uint32_t kTabInactiveBg  = 0x1F293788u;  // Inactive tab pill
constexpr uint32_t kBadgeBg        = 0x1F2937DDu;  // Status badge pill
}  // namespace col

// ============================================================================
//  UI Panel Modes & Search Categories
// ============================================================================
enum class UiPanel : uint8_t {
    NONE = 0,
    HUD_ONLY,
    START_MENU,
    SCENE_MENU,
    ALIGN_MENU,
    SEARCH_MENU,
    FURNITURE_MENU,
    SETTINGS_MENU,
    KEYBINDS_MENU,
    APPEARANCE_MENU,
    BODY_MORPH_MENU,
    ACTORS_MENU,
    LIVING_WORLD_MENU,
    PHOTO_STUDIO_MENU,
};

enum class SceneCategory : uint8_t {
    ALL = 0,
    SEX,
    ORAL,
    FURNITURE,
    SOLO,
    FOREPLAY,
    IDLE,
    COUNT,
};

inline const char* categoryLabel(SceneCategory c) {
    using ostim::i18n::Str;
    using ostim::i18n::tr;
    switch (c) {
        case SceneCategory::ALL:       return tr(Str::CatAll);
        case SceneCategory::IDLE:      return tr(Str::CatIdle);
        case SceneCategory::FOREPLAY:  return tr(Str::CatForeplay);
        case SceneCategory::ORAL:      return tr(Str::CatOral);
        case SceneCategory::SEX:       return tr(Str::CatSex);
        case SceneCategory::FURNITURE: return tr(Str::CatFurniture);
        case SceneCategory::SOLO:      return tr(Str::CatSolo);
        default:                       return tr(Str::CatAll);
    }
}

// Position of a scene in its pack's linear "Next" sequence (SceneNode::seqPos). As a SEARCH_MENU filter ALL shows
// everything; as a per-scene value (SceneEntryView::stage) ALL means "not part of an ordered sequence".
enum class SceneStage : uint8_t {
    ALL = 0,
    LAST,
    FIRST,
    MIDDLE,
    COUNT,
};

inline const char* stageLabel(SceneStage s) {
    using ostim::i18n::Str;
    using ostim::i18n::tr;
    switch (s) {
        case SceneStage::FIRST:  return tr(Str::SearchStageFirst);
        case SceneStage::MIDDLE: return tr(Str::SearchStageMiddle);
        case SceneStage::LAST:   return tr(Str::SearchStageLast);
        default:                 return tr(Str::SearchStageAll);
    }
}

enum class SettingsTab : uint8_t {
    GENERAL = 0,
    UNDRESSING,
    ORGASM,
    AUTOMODE,
    AUDIO_FACIAL,
    CAMERA_HUD,
    LIVING_WORLD,
    COUNT,
};

inline const char* settingsTabLabel(SettingsTab t) {
    using ostim::i18n::Str;
    using ostim::i18n::tr;
    switch (t) {
        case SettingsTab::GENERAL:      return tr(Str::TabGeneral);
        case SettingsTab::UNDRESSING:   return tr(Str::TabUndressing);
        case SettingsTab::ORGASM:       return tr(Str::TabOrgasm);
        case SettingsTab::AUTOMODE:     return tr(Str::TabAutoMode);
        case SettingsTab::AUDIO_FACIAL: return tr(Str::TabAudioFacial);
        case SettingsTab::CAMERA_HUD:   return tr(Str::TabCameraHud);
        case SettingsTab::LIVING_WORLD: return (ostim::i18n::getLang() == ostim::i18n::Lang::RU) ? "Мир" : "World";
        default:                        return tr(Str::TabGeneral);
    }
}

// ============================================================================
//  Decoupled View State (Written by scriptMain, Read by uiScriptMain)
// ============================================================================
struct ActorHudView {
    int              slotIndex   = 0;
    std::string      label;                  // e.g. "Актёр 0 (М)" / "Игрок"
    bool             isPlayer    = false;
    bool             isFemale    = false;
    float            excitement  = 0.0f;     // 0.0 .. 100.0
    bool             isClimaxing = false;
    bool             isAfterglow = false;
    bool             isUndressed = false;
    FemaleAppearance femaleApp{};
    MaleAppearance   maleApp{};
    float            bodyMorphs[kBodyMorphChannelCount] = {};
};

struct NavItemView {
    std::string destinationId;          // Target OStim scene ID
    std::string label;                  // Translated description
    std::string iconPath;               // e.g. "OStim/symbols/gender_mf"
    bool        isTransition = false;
};

struct SceneEntryView {
    std::string   sceneId;
    std::string   name;                 // Translated display name
    std::string   modpack;              // Pack display name (e.g. "OStim", "OARE")
    int           packIndex    = 0;     // Index in UiViewState::availablePacks (1..N; 0 = unknown)
    std::string   iconPath;
    int           actorCount   = 2;
    std::string   furnitureType;        // Empty if ground scene
    uint32_t      categoryMask = 0;     // Bitmask of (1u << static_cast<uint8_t>(SceneCategory))
    std::string   searchKey;            // scene_search::buildKey(name, file id, pack): lowercase words
    SceneStage    stage        = SceneStage::ALL;  // FIRST/MIDDLE/LAST in an ordered sequence, ALL = unordered
    int           seqPos       = 0;     // 1-based position in the sequence (0 = none)
    int           seqLen       = 0;     // scenes in the sequence
    int           seqHeadIdx   = -1;    // index in UiViewState::allScenes of the sequence's first scene
    int           seqNextIdx   = -1;    // index in UiViewState::allScenes of the next scene (-1 = last)
};

struct PackOptionView {
    std::string   name;                 // Empty for "Все", else exact modpack name
    std::string   label;                // Display label ("Все", "OStim", "OARE", ...)
    int           sceneCount   = 0;
};

struct FurnitureSpotView {
    int         spotIndex = 0;
    std::string type;                   // e.g. "bed", "chair", "bench", "wall"
    std::string label;                  // e.g. "Кровать", "Диван", "Стул"
    float       distanceMeters = 0.0f;
};

struct AlignSlotView {
    std::string label;                  // e.g. "Актёр 0 (Игрок)"
    float       offsetX   = 0.0f;       // meters
    float       offsetY   = 0.0f;       // meters
    float       offsetZ   = 0.0f;       // meters
    float       rotation  = 0.0f;       // degrees (-180..180)
    float       scale     = 1.0f;       // 0.70..1.30
    int         sosBend   = 0;          // -10 (flaccid) .. +9
};

struct KeyHintLabels {
    std::string menuStart  = ";";
    std::string endScene   = "End";
    std::string freeCam    = "'";
    std::string speedDown  = ",";
    std::string speedUp    = ".";
    std::string alignMenu  = "/";
    std::string searchMenu = "K";
    std::string autoMode   = "L";
    std::string pullout      = "P";
    std::string toggleHud    = "-";
    std::string cinematicCam = "C";
    std::string hideAllUi    = "H";
    std::string photoMode    = "J";
    std::string autoLight    = "U";

    static KeyHintLabels fromConfig(const OStimConfig& cfg) {
        KeyHintLabels k;
        k.menuStart    = OStimConfig::vkToShortLabel(cfg.keyMenuStart);
        k.endScene     = OStimConfig::vkToShortLabel(cfg.keyEndScene);
        k.freeCam      = OStimConfig::vkToShortLabel(cfg.keyFreeCam);
        k.speedDown    = OStimConfig::vkToShortLabel(cfg.keySpeedDown);
        k.speedUp      = OStimConfig::vkToShortLabel(cfg.keySpeedUp);
        k.alignMenu    = OStimConfig::vkToShortLabel(cfg.keyAlignMenu);
        k.searchMenu   = OStimConfig::vkToShortLabel(cfg.keySearchMenu);
        k.autoMode     = OStimConfig::vkToShortLabel(cfg.keyAutoMode);
        k.pullout      = OStimConfig::vkToShortLabel(cfg.keyPullout);
        k.toggleHud    = OStimConfig::vkToShortLabel(cfg.keyToggleHud);
        k.cinematicCam = OStimConfig::vkToShortLabel(cfg.keyCinematicCam);
        k.hideAllUi    = OStimConfig::vkToShortLabel(cfg.keyHideAllUi);
        k.photoMode    = OStimConfig::vkToShortLabel(cfg.keyPhotoMode);
        k.autoLight    = OStimConfig::vkToShortLabel(cfg.keyAutoLight);
        return k;
    }
};

struct UiViewState {
    // Asset root for IconCache
    std::string dataDir;

    // Engine health
    bool        engineReady      = false;
    bool        poseHookActive   = false;
    int         loadedSceneCount = 0;

    // Active scene state
    bool        sceneActive      = false;
    std::string sceneId;
    std::string sceneTitle;             // Translated scene title
    std::string furnitureLabel;         // Empty if on ground
    int         actorCount       = 0;
    int         speedIndex       = 0;   // 0-based (displays as S1..SN)
    int         speedCount       = 1;
    int         rolePermIndex    = 0;
    int         rolePermTotal    = 1;
    float       speedMultiplier  = 1.0f;
    bool        autoModeActive   = false;
    bool        freeCamActive    = false;
    int         cinematicCamMode = 0;   // 0=Off, 1=Director, 2=FirstPersonPOV
    int         cinematicPovIdx  = 0;
    std::string cinematicShotTag;
    bool        edgingActive     = false;
    bool        actorsUndressed  = false;
    bool        hudVisible       = true;

    // Block 2: PhotoMode (Freeze-Frame / Roll / DoF / Facial) & Studio Lighting live state
    bool        photoFrozen          = false;
    float       cameraRollDeg        = 0.0f;
    bool        dofEnabled           = false;
    bool        dofAutoFocus         = true;
    float       dofFocusDist         = 1.6f;
    float       dofManualDist        = 1.6f;
    float       dofStrength          = 0.65f;
    bool        dofDirectorEnabled   = false;
    int         actorFacialPreset[8] = {};
    int         autoLightMode        = 1;     // 0=Off, 1=Auto, 2=AlwaysOn
    int         autoLightPreset      = 0;     // 0..4
    float       autoLightIntensity   = 1.35f;
    float       autoLightRange       = 4.5f;
    float       autoLightRimStrength = 0.75f;
    bool        autoLightCrotchFill  = true;
    float       autoLightDarkness    = 0.0f;
    bool        autoLightInterior    = false;
    int         autoLightHour        = 12;
    int         activeLightCount     = 0;
    struct CustomLightView {
        bool  enabled   = false;
        int   preset    = 0;
        float intensity = 1.60f;
        float range     = 5.0f;
    };
    CustomLightView customLights[3]{};

    // Nearest adult NPC info (for START_MENU)
    bool        hasNearestNpc       = false;
    float       nearestNpcDist      = 0.0f;
    bool        nearestNpcFemale    = false;
    std::string nearestNpcName;
    int         nearbyAdultNpcCount = 0;

    // Actors (excitement bars & alignment)
    std::vector<ActorHudView>      actors;
    std::vector<AlignSlotView>     alignSlots;
    float                          sceneShiftX   = 0.0f;  // whole-scene shift (Left/Right, meters)
    float                          sceneShiftY   = 0.0f;  // whole-scene shift (Forward/Back, meters)
    float                          sceneShiftZ   = 0.0f;  // whole-scene shift (Up/Down, meters)
    float                          sceneShiftRot = 0.0f;  // whole-scene yaw offset (degrees)

    // Outbound navigation items for current scene
    std::vector<NavItemView>       navItems;

    // Scene browser catalog & pack list (shared immutable pointers — zero per-frame deep copies/allocs!)
    std::shared_ptr<const std::vector<SceneEntryView>> allScenes;
    std::shared_ptr<const std::vector<PackOptionView>> availablePacks;

    // Scanned nearby furniture
    std::vector<FurnitureSpotView> nearbyFurniture;

    // Live editable settings mirror
    OStimConfig   settings;
    KeyHintLabels keyHints;

    // Appearance / Anatomy state & presets
    bool                          rememberAppearance = false;
    FemaleAppearance              defaultFemale{};
    MaleAppearance                defaultMale{};
    float                         playerBodyMorphs[kBodyMorphChannelCount] = {};
    std::vector<AppearancePreset> appearancePresets;

    // Scene Characters & Saved 1:1 Characters state
    bool playerHiddenForScene = false;
    struct SavedCharSummary {
        std::string name;
        bool        isFemale    = true;
        bool        isVicePeds  = false;
        int         pieceCount  = 0;
        int         pubicStyle  = -1;
        int         areolaStyle = -1;
    };
    std::vector<SavedCharSummary> savedChars;

    struct CastPresetSummary {
        std::string name;
        int         actorCount = 0;
        std::string actorsDesc;  // e.g. "Jason (M), Niger (Ж)"
    };
    std::vector<CastPresetSummary> castPresets;

    // Block 5: Living World state (Multi-Thread, Social/Crime, Aftercare, Romance/Economy, Archive, OEquip)
    struct BgThreadView {
        int         index          = 0;
        std::string sceneName;
        std::string furnitureLabel;
        int         actorCount     = 2;
        float       distMeters     = 0.0f;
    };
    struct DiaryRowView {
        std::string timestamp;
        std::string partners;
        std::string sceneName;
        std::string furnitureType;
        int         durationSec    = 0;
        int         climaxes       = 0;
    };

    std::vector<BgThreadView> bgThreads;
    bool                      socialIsPublic        = false;
    int                       socialWatching        = 0;
    int                       socialFilming         = 0;
    int                       socialFleeing         = 0;
    int                       socialWantedStars     = 0;
    bool                      aftercareActive       = false;
    std::string               aftercareModeLabel;
    float                     aftercareRemainingSec = 0.0f;

    int                       walletCash            = 2500;
    int                       totalEarned           = 0;
    int                       totalSpent            = 0;
    int                       contractsCompleted    = 0;
    int                       nearestNpcAffinity    = 0;
    std::string               nearestNpcTier;
    int                       nearestNpcEncounters  = 0;
    int                       nearestNpcHirePrice   = 250;
    int                       nearestNpcEscortPay   = 320;
    std::string               activeContractLabel;

    int                       archiveTotalScenes    = 0;
    int                       archiveTotalClimaxes  = 0;
    int                       archiveTotalMinutes   = 0;
    int                       archiveShotsCaptured  = 0;
    std::string               archiveFavScene;
    std::string               archiveFavFurniture;
    std::string               archiveFavPartner;
    std::vector<DiaryRowView> archiveRecentDiary;

    std::string               equippedPropsSummary;
    uint32_t                  actorStraponMask      = 0;
    bool                      sceneOnVehicle        = false;

    // Transient status banner (e.g. "Скелет сохранён в skeleton_dump.json")
    std::string statusBanner;
    ULONGLONG   statusBannerUntilMs = 0;
};

struct HeadMarkerView {
    bool        visible  = false;
    float       sx       = 0.5f;
    float       sy       = 0.5f;
    bool        isFemale = true;
    std::string label;
};

// ============================================================================
//  UI -> scriptMain Commands
// ============================================================================
enum class UiCommandType : uint8_t {
    NONE = 0,
    START_2P_SCENE,
    START_3P_SCENE,
    START_1P_SOLO,
    START_CAST_PRESET,          // intValue = castPresetIdx (starts scene directly from saved cast preset)
    END_SCENE,
    NAVIGATE_SCENE,         // strArg = destination sceneId
    JUMP_TO_SCENE,          // strArg = sceneId
    SPEED_DELTA,            // intArg = -1 or +1
    TOGGLE_UNDRESS,
    CLEAN_ACTORS,           // manual wash: cum stains, sweat, blush, belly inflation, dirt & blood
    SWAP_ROLES,
    TOGGLE_FREECAM,
    TOGGLE_CINEMATIC_CAM,
    TOGGLE_AUTOMODE,
    TRIGGER_PULLOUT,
    SCAN_FURNITURE,
    SELECT_FURNITURE,       // intArg = spotIndex (-1 = ground)
    ALIGN_ADJUST,           // intArg = actorSlot, subArg = axis(0=X,1=Y,2=Z,3=Rot,4=Scale,5=SoS), floatArg = delta
    ALIGN_RESET,            // intArg = actorSlot (-1 = all)
    ALIGN_SAVE,
    SCENE_SHIFT,            // subArg = axis(0=Left/Right,1=Fwd/Back,2=Up/Down,3=Rot), floatArg = delta
    SCENE_SHIFT_RESET,      // resets whole-scene anchor position/rotation back to start
    APPLY_SETTINGS,         // configPayload = updated OStimConfig
    SAVE_CONFIG,            // configPayload = updated OStimConfig
    DUMP_SKELETON,
    SET_ACTOR_APPEARANCE,       // intValue = slot (0..N-1) or -1 (def F) / -2 (def M); femApp, maleApp
    APPLY_APPEARANCE_TO_GENDER, // boolValue = isFemale; femApp, maleApp
    SET_REMEMBER_APPEARANCE,    // boolValue = remember
    APPLY_APPEARANCE_PRESET,    // intValue = presetIdx, intValue2 = targetSlot / -1 / -2
    SAVE_NEW_APPEARANCE_PRESET, // femApp, maleApp
    OVERWRITE_APPEARANCE_PRESET,// intValue = presetIdx; femApp, maleApp
    DELETE_APPEARANCE_PRESET,   // intValue = presetIdx
    SAVE_ACTOR_CHARACTER,       // intValue = actorSlot (or -1 for player outside scene)
    REPLACE_SCENE_ACTOR,        // intValue = actorSlot, intValue2 = savedCharIdx
    ADD_SAVED_ACTOR_TO_SCENE,   // intValue = savedCharIdx
    REMOVE_SCENE_ACTOR,         // intValue = actorSlot
    RESTORE_PLAYER_TO_SCENE,
    RENAME_SAVED_CHARACTER,     // intValue = savedCharIdx, strArg = new name
    DELETE_SAVED_CHARACTER,     // intValue = savedCharIdx
    TOGGLE_SAVED_CHAR_GENDER,   // intValue = savedCharIdx (persists VicePeds override or saved char gender)
    SET_ACTOR_BODY_MORPH,       // intValue = actorSlot, subArg = channelIdx (0..11 or -1 reset), floatArg = val
    SAVE_CAST_PRESET,           // captures all current scene actors 1:1 into a cast preset
    APPLY_CAST_PRESET,          // intValue = castPresetIdx
    RENAME_CAST_PRESET,         // intValue = castPresetIdx, strArg = new name
    DELETE_CAST_PRESET,         // intValue = castPresetIdx
    // Block 5: Living World Commands
    SPAWN_BG_SCENE,             // spawn autonomous 2P background NPC scene nearby
    JOIN_BG_SCENE,              // intValue = bgThreadIndex (join on the fly)
    STOP_BG_SCENE,              // intValue = bgThreadIndex
    STOP_ALL_BG_SCENES,
    TOGGLE_PRIVATE_MODE,
    ROMANCE_FLIRT,
    ROMANCE_GIFT,
    ROMANCE_INVITE,             // intValue = ServiceLocationPref (0=ground, 1=bed, 2=vehicle)
    SERVICE_HIRE_NPC,           // intValue = ServiceLocationPref
    SERVICE_WORK_ESCORT,        // intValue = ServiceLocationPref
    TOGGLE_ACTOR_STRAPON,       // intValue = actorSlot
    EQUIP_SCENE_PROP,           // intValue = ScenePropKind (1..5), intValue2 = actorSlot
    CLEAR_SCENE_PROPS,
    TAKE_ARCHIVE_SCREENSHOT,
    SKIP_AFTERCARE,
    // Block 2: PhotoMode & Studio Lighting commands
    TOGGLE_PHOTOMODE,           // instant Freeze-Frame PhotoMode toggle
    PHOTO_STEP_FRAME,           // floatArg = deltaSec (±0.05s) while frozen
    PHOTO_ADJUST_ROLL,          // floatArg = deltaDeg, boolValue = true resets roll to 0
    PHOTO_SET_DOF,              // subArg: 0=toggle, 1=autoFocus, 2=manualDist delta, 3=strength delta, 4=directorDof
    PHOTO_SET_FACIAL,           // intArg = actorSlot, subArg = deltaPreset (-1/+1) or -99 clear all
    PHOTO_RESET_ALL,            // reset roll + clear all manual facial overrides
    LIGHT_SET_AUTO,             // subArg: 0=mode delta, 1=preset delta, 2=intensity delta, 3=range delta, 4=rim delta, 5=toggle crotchFill
    LIGHT_CUSTOM_OP,            // intArg = slot (0..2), subArg: 0=toggle, 1=placeCam, 2=snapFace, 3=snapCenter, 4=preset delta, 5=intensity delta, 6=range delta, 7=resetAll
};

struct UiCommand {
    UiCommandType    type       = UiCommandType::NONE;
    int              intArg     = 0;
    int              subArg     = 0;
    float            floatArg   = 0.0f;
    std::string      strArg;
    OStimConfig      configPayload;
    bool             boolValue  = false;
    int              intValue   = 0;
    int              intValue2  = 0;
    FemaleAppearance femApp{};
    MaleAppearance   maleApp{};
};

// ============================================================================
//  IconCache — Safe ViceHook Texture Loader with Core Priority & Graceful Fallback
//
//  ViceHook Texture API Note (verified against sdk/main.h & ViceHook overlay.cpp):
//    - ViceHook only exports `createTexture(utf8Path)` and `drawImage(...)`; there is
//      NO `destroyTexture` / unload API.
//    - Newer ViceHook deduplicates texture IDs by path and LRU-evicts decoded D2D bitmaps
//      at kDecodedMax = 64; older builds keep registered textures resident.
//    - To stay leak-free and safely under 64 textures across all ViceHook builds even with
//      10 animation packs (500+ distinct icons), we cap total registered textures at
//      kMaxTextures = 60 and reserve kCoreReserve = 12 slots strictly for core UI icons
//      ("logo" and "OStim/symbols/*"). Once the dynamic slot budget fills, non-core icons
//      return -1 immediately (zero disk stats, zero createTexture calls, zero log spam)
//      and menus draw crisp category/pack glyph badges instead.
// ============================================================================
class IconCache {
public:
    static constexpr size_t kMaxTextures   = 60;
    static constexpr size_t kCoreReserve   = 12;
    static constexpr size_t kMaxDynamic    = kMaxTextures - kCoreReserve;
    static constexpr size_t kMaxFailedKeys = 2048;

    void setDataDir(const std::string& dir) {
        if (dir == dataDir_) return;
        dataDir_ = dir;
        failed_.clear();
    }

    // Call once per renderFrame() to cap synchronous disk/PNG decodes per frame (zero UI stutter on scene switch).
    void beginFrame(size_t maxNewLoadsPerFrame = 2) {
        frameLoadsRemaining_ = maxNewLoadsPerFrame;
    }

    // Must ONLY be called from uiScriptMain fiber!
    // Returns valid texture id (>= 0) or -1 if unavailable / budget reached.
    int get(const std::string& iconRelPath) {
        if (iconRelPath.empty() || dataDir_.empty()) return -1;

        auto it = cache_.find(iconRelPath);
        if (it != cache_.end()) return it->second;

        if (failed_.count(iconRelPath) != 0) return -1;

        const bool core = isCoreIcon(iconRelPath);
        if (cache_.size() >= kMaxTextures) return -1;
        if (!core && dynamicLoadedCount_ >= kMaxDynamic) return -1;
        if (frameLoadsRemaining_ == 0) return -1;  // Defer disk/PNG decode to next frame so text renders on Frame 0
        --frameLoadsRemaining_;

        const std::string resolved = resolvePath(iconRelPath);
        if (resolved.empty()) {
            rememberFailed(iconRelPath);
            return -1;
        }

        const int tex = createTexture(resolved.c_str());
        if (tex < 0) {
            rememberFailed(iconRelPath);
            return -1;
        }

        cache_.emplace(iconRelPath, tex);
        if (!core) ++dynamicLoadedCount_;
        return tex;
    }

    int getLogo() {
        return get("logo");
    }

    size_t loadedCount() const { return cache_.size(); }

private:
    static bool isCoreIcon(const std::string& path) {
        if (path == "logo") return true;
        if (path.size() >= 14 && _strnicmp(path.c_str(), "OStim/symbols/", 14) == 0) return true;
        if (path.size() >= 14 && _strnicmp(path.c_str(), "OStim\\symbols\\", 14) == 0) return true;
        return false;
    }

    void rememberFailed(const std::string& key) {
        if (failed_.size() >= kMaxFailedKeys) {
            failed_.clear();
        }
        failed_.insert(key);
    }

    static bool fileExists(const std::string& p) {
        const DWORD a = GetFileAttributesA(p.c_str());
        return (a != INVALID_FILE_ATTRIBUTES) && ((a & FILE_ATTRIBUTE_DIRECTORY) == 0);
    }

    std::string resolvePath(const std::string& raw) const {
#ifdef OSTIM_PENGVIN
        const char sep = '/';
#else
        const char sep = '\\';
#endif
        std::string norm = raw;
        for (char& c : norm) {
            if (c == '/' || c == '\\') c = sep;
        }
        while (!norm.empty() && norm.front() == sep) norm.erase(norm.begin());

        const bool hasPng = (norm.size() >= 4 &&
                             _stricmp(norm.c_str() + norm.size() - 4, ".png") == 0);
        const std::string withExt = hasPng ? norm : (norm + ".png");

        // Check standard layout (<dataDir>/icons/<path>.png), then converted OStim tree
        // (<dataDir>/icons/icons/<path>.png), then direct (<dataDir>/<path>.png).
        const std::string c1 = dataDir_ + sep + "icons" + sep + withExt;
        if (fileExists(c1)) return c1;
        const std::string c2 = dataDir_ + sep + "icons" + sep + "icons" + sep + withExt;
        if (fileExists(c2)) return c2;
        const std::string c3 = dataDir_ + sep + withExt;
        if (fileExists(c3)) return c3;

        return {};
    }

    std::string                          dataDir_;
    std::unordered_map<std::string, int> cache_;
    std::unordered_set<std::string>      failed_;
    size_t                               dynamicLoadedCount_  = 0;
    size_t                               frameLoadsRemaining_ = 2;
};

// ============================================================================
//  UiOverlay — Complete OStimGTA 2D UI State Machine & Renderer
// ============================================================================
class UiOverlay {
public:
    static constexpr int kMaxVisibleRows = 12;

    // ---- scriptMain-side API (thread-safe) ----
    void setViewState(UiViewState st) {
        std::lock_guard<std::mutex> lk(stateMtx_);
        const bool wasActive = view_.sceneActive;
        const std::string prevSceneId = view_.sceneId;
        const size_t prevPresetCount     = view_.appearancePresets.size();
        const size_t prevSavedCount      = view_.savedChars.size();
        const size_t prevCastPresetCount = view_.castPresets.size();
        view_ = std::move(st);
        // Auto-transition panels cleanly when a scene starts or ends
        if (!wasActive && view_.sceneActive) {
            if (!view_.autoModeActive) {
                // Auto-Mode is OFF: open/keep SCENE_MENU immediately so user can pick transitions right away
                // (setPanelLocked calls leaveSearchPanelLocked to preserve SEARCH_MENU pack/query/scroll state).
                setPanelLocked(UiPanel::SCENE_MENU);
            } else {
                // Auto-Mode is ON: close menu so user watches unobstructed
                if (panel_ == UiPanel::START_MENU || panel_ == UiPanel::FURNITURE_MENU ||
                    panel_ == UiPanel::SEARCH_MENU || panel_ == UiPanel::APPEARANCE_MENU ||
                    panel_ == UiPanel::BODY_MORPH_MENU || panel_ == UiPanel::ACTORS_MENU) {
                    leaveSearchPanelLocked();
                    setRenamingSavedLocked(false);
                    panel_ = view_.hudVisible ? UiPanel::HUD_ONLY : UiPanel::NONE;
                } else if (panel_ == UiPanel::NONE) {
                    panel_ = view_.hudVisible ? UiPanel::HUD_ONLY : UiPanel::NONE;
                }
            }
        } else if (wasActive && !view_.sceneActive) {
            if (panel_ == UiPanel::SCENE_MENU || panel_ == UiPanel::ALIGN_MENU ||
                panel_ == UiPanel::SEARCH_MENU || panel_ == UiPanel::APPEARANCE_MENU ||
                panel_ == UiPanel::BODY_MORPH_MENU || panel_ == UiPanel::ACTORS_MENU ||
                panel_ == UiPanel::PHOTO_STUDIO_MENU || panel_ == UiPanel::HUD_ONLY) {
                leaveSearchPanelLocked();
                setRenamingSavedLocked(false);
                panel_ = UiPanel::NONE;
            }
        } else if (wasActive && view_.sceneActive && panel_ == UiPanel::SCENE_MENU &&
                   prevSceneId != view_.sceneId) {
            // If user navigated via a "Back" transition, keep cursor on "Back" in the new scene;
            // otherwise reset cursor/scroll cleanly to top.
            cursor_ = 0;
            scroll_ = 0;
            if (preferBackNavOnNextScene_) {
                int matchIdx = -1;
                for (int i = 0; i < static_cast<int>(view_.navItems.size()); ++i) {
                    const auto& nav = view_.navItems[static_cast<size_t>(i)];
                    if (isBackNavItem(nav)) {
                        if (!lastBackNavIcon_.empty() && nav.iconPath == lastBackNavIcon_) {
                            matchIdx = i;
                            break;
                        }
                        if (matchIdx < 0) matchIdx = i;
                    }
                }
                if (matchIdx >= 0) {
                    const int navCount = static_cast<int>(view_.navItems.size());
                    const int total = (sceneMenuCompact_ && navCount > 0) ? navCount : (navCount + kSceneQuickActionCount);
                    cursor_ = matchIdx;
                    clampScroll(cursor_, scroll_, total);
                }
                preferBackNavOnNextScene_ = false;
                lastBackNavIcon_.clear();
            }
        }
        const int nPacks = view_.availablePacks ? static_cast<int>(view_.availablePacks->size()) : 0;
        if (searchPackIdx_ < 0 || (nPacks > 0 && searchPackIdx_ >= nPacks)) {
            searchPackIdx_ = 0;
        }
        const int nPresets = static_cast<int>(view_.appearancePresets.size());
        if (appSelectNewestPreset_ && view_.appearancePresets.size() > prevPresetCount) {
            selectedPresetIdx_ = nPresets - 1;
            appSelectNewestPreset_ = false;
        }
        if (nPresets <= 0) {
            selectedPresetIdx_ = 0;
        } else {
            selectedPresetIdx_ = std::clamp(selectedPresetIdx_, 0, nPresets - 1);
        }
        const int appTargetCount = (view_.sceneActive && !view_.actors.empty())
                                       ? static_cast<int>(view_.actors.size())
                                       : 2;
        appTargetIdx_ = std::clamp(appTargetIdx_, 0, std::max(0, appTargetCount - 1));

        const int nSaved = static_cast<int>(view_.savedChars.size());
        if (actorsSelectNewestSaved_ && view_.savedChars.size() > prevSavedCount) {
            selectedSavedIdx_ = nSaved - 1;
            actorsSelectNewestSaved_ = false;
        }
        if (nSaved <= 0) {
            selectedSavedIdx_ = 0;
            if (!renamingCastPreset_) setRenamingSavedLocked(false);
        } else {
            selectedSavedIdx_ = std::clamp(selectedSavedIdx_, 0, nSaved - 1);
        }
        const int nCastPresets = static_cast<int>(view_.castPresets.size());
        if (actorsSelectNewestCastPreset_ && view_.castPresets.size() > prevCastPresetCount) {
            selectedCastPresetIdx_ = nCastPresets - 1;
            actorsSelectNewestCastPreset_ = false;
        }
        if (nCastPresets <= 0) {
            selectedCastPresetIdx_ = 0;
            if (renamingCastPreset_) setRenamingSavedLocked(false);
        } else {
            selectedCastPresetIdx_ = std::clamp(selectedCastPresetIdx_, 0, nCastPresets - 1);
        }
        const int actorCnt = static_cast<int>(view_.actors.size());
        if (actorCnt <= 0) {
            actorsMenuTargetIdx_ = 0;
            alignActorIdx_       = 0;
        } else {
            actorsMenuTargetIdx_ = std::clamp(actorsMenuTargetIdx_, 0, actorCnt - 1);
            // alignActorIdx_: 0 = All Actors (Whole Scene), 1..actorCnt = individual actor slot 0..actorCnt-1
            alignActorIdx_       = std::clamp(alignActorIdx_, 0, actorCnt);
        }
        updateHighlightedActorLocked();
    }

    void setHeadMarker(const HeadMarkerView& hm) {
        std::lock_guard<std::mutex> lk(headMarkerMtx_);
        headMarker_ = hm;
    }

    int getHighlightedActorIndex() const {
        return highlightedActorIdx_.load(std::memory_order_relaxed);
    }

    void drainCommands(std::vector<UiCommand>& out) {
        std::lock_guard<std::mutex> lk(cmdMtx_);
        while (!cmdQueue_.empty()) {
            out.push_back(std::move(cmdQueue_.front()));
            cmdQueue_.pop_front();
        }
    }

    void pushCommand(UiCommand cmd) {
        std::lock_guard<std::mutex> lk(cmdMtx_);
        if (cmdQueue_.size() < 64) {
            cmdQueue_.push_back(std::move(cmd));
        }
    }

    // ---- Panel Control (callable from keyboardHandler or scriptMain) ----
    UiPanel currentPanel() const {
        std::lock_guard<std::mutex> lk(stateMtx_);
        return panel_;
    }

    bool isMenuOpen() const {
        std::lock_guard<std::mutex> lk(stateMtx_);
        return !allUiHidden_ && panel_ != UiPanel::NONE && panel_ != UiPanel::HUD_ONLY;
    }

    bool isAllUiHidden() const {
        return allUiHiddenAtomic_.load(std::memory_order_relaxed);
    }

    bool isBlindSceneNavActive() const {
        std::lock_guard<std::mutex> lk(stateMtx_);
        return allUiHidden_ && view_.sceneActive;
    }

    bool toggleAllUiHidden() {
        std::lock_guard<std::mutex> lk(stateMtx_);
        allUiHidden_ = !allUiHidden_;
        allUiHiddenAtomic_.store(allUiHidden_, std::memory_order_relaxed);
        return allUiHidden_;
    }

    void setAllUiHidden(bool hidden) {
        std::lock_guard<std::mutex> lk(stateMtx_);
        allUiHidden_ = hidden;
        allUiHiddenAtomic_.store(hidden, std::memory_order_relaxed);
    }

    bool wantsKeyboardBlock() const {
        return isMenuOpen();
    }

    // Lock-free queries for onKey / kb_filter
    bool isSearchTyping() const {
        return searchTypingAtomic_.load(std::memory_order_relaxed);
    }

    bool isRenamingSaved() const {
        return renamingSavedAtomic_.load(std::memory_order_relaxed);
    }

    bool isTextInputActive() const {
        return isSearchTyping() || isRenamingSaved();
    }

    void openPanel(UiPanel p) {
        std::lock_guard<std::mutex> lk(stateMtx_);
        setPanelLocked(p);
    }

    void togglePhotoStudio(int tab = -1) {
        std::lock_guard<std::mutex> lk(stateMtx_);
        if (panel_ == UiPanel::PHOTO_STUDIO_MENU && (tab < 0 || photoStudioTab_ == tab)) {
            panel_ = (view_.sceneActive && view_.hudVisible) ? UiPanel::HUD_ONLY : UiPanel::NONE;
            updateHighlightedActorLocked();
        } else {
            if (tab >= 0 && tab <= 1) {
                photoStudioTab_ = tab;
            }
            setPanelLocked(UiPanel::PHOTO_STUDIO_MENU);
        }
    }

    void closeMenu() {
        std::lock_guard<std::mutex> lk(stateMtx_);
        leaveSearchPanelLocked();
        setRenamingSavedLocked(false);
        panel_ = (view_.sceneActive && view_.hudVisible) ? UiPanel::HUD_ONLY : UiPanel::NONE;
        updateHighlightedActorLocked();
    }

    void toggleMainMenu() {
        std::lock_guard<std::mutex> lk(stateMtx_);
        if (panel_ != UiPanel::NONE && panel_ != UiPanel::HUD_ONLY) {
            leaveSearchPanelLocked();
            setRenamingSavedLocked(false);
            panel_ = (view_.sceneActive && view_.hudVisible) ? UiPanel::HUD_ONLY : UiPanel::NONE;
            updateHighlightedActorLocked();
        } else {
            setPanelLocked(view_.sceneActive ? UiPanel::SCENE_MENU : UiPanel::START_MENU);
        }
    }

    void toggleHud() {
        std::lock_guard<std::mutex> lk(stateMtx_);
        view_.hudVisible = !view_.hudVisible;
        if (panel_ == UiPanel::HUD_ONLY && !view_.hudVisible) {
            panel_ = UiPanel::NONE;
        } else if (panel_ == UiPanel::NONE && view_.sceneActive && view_.hudVisible) {
            panel_ = UiPanel::HUD_ONLY;
        }
    }

    // Blind scene-transition navigation while Master Hide-All-UI is active during a scene.
    // Walks strictly over view_.navItems (Up/Down/Enter/Space/Gamepad) so the user can switch
    // scenes blindly without ever hitting quick-actions (Settings / End Scene) by mistake.
    bool handleBlindSceneKey(DWORD vk, bool isUp) {
        if (isUp) return false;
        std::lock_guard<std::mutex> lk(stateMtx_);
        if (!allUiHidden_ || !view_.sceneActive) return false;

        const bool isNavUp   = (vk == VK_UP     || vk == VK_GAMEPAD_DPAD_UP);
        const bool isNavDown = (vk == VK_DOWN   || vk == VK_GAMEPAD_DPAD_DOWN);
        const bool isSelect  = (vk == VK_RETURN || vk == VK_SPACE || vk == VK_GAMEPAD_A);
        if (!isNavUp && !isNavDown && !isSelect) return false;

        const int navCount = static_cast<int>(view_.navItems.size());
        if (navCount <= 0) return true;

        if (cursor_ < 0 || cursor_ >= navCount) {
            cursor_ = 0;
            scroll_ = 0;
        }
        stepCursor(cursor_, scroll_, navCount, isNavUp, isNavDown);
        if (isSelect && cursor_ >= 0 && cursor_ < navCount) {
            const NavItemView& nav = view_.navItems[static_cast<size_t>(cursor_)];
            if (isBackNavItem(nav)) {
                preferBackNavOnNextScene_ = true;
                lastBackNavIcon_          = nav.iconPath;
            } else {
                preferBackNavOnNextScene_ = false;
                lastBackNavIcon_.clear();
            }
            UiCommand cmd;
            cmd.type   = UiCommandType::NAVIGATE_SCENE;
            cmd.strArg = nav.destinationId;
            pushCommand(std::move(cmd));
        }
        return true;
    }

    // Handles navigation keys when a menu panel is open (Up/Down/Left/Right/Enter/Backspace/Esc).
    // Returns true if the key was consumed by the active menu.
    bool handleMenuKey(DWORD vk, bool isUp) {
        if (isUp) return false;

        std::lock_guard<std::mutex> lk(stateMtx_);
        if (panel_ == UiPanel::NONE || panel_ == UiPanel::HUD_ONLY) return false;

        // ---- Active text-typing mode inside SEARCH_MENU ----
        if (panel_ == UiPanel::SEARCH_MENU && searchTyping_) {
            handleSearchTypingKeyLocked(vk);
            return true;  // Always swallow all keys while typing
        }

        // ---- Active inline rename mode inside ACTORS_MENU ----
        if (panel_ == UiPanel::ACTORS_MENU && renamingSaved_) {
            handleActorsRenameKeyLocked(vk);
            return true;  // Always swallow all keys while renaming
        }

        const bool isNavUp    = (vk == VK_UP    || vk == VK_GAMEPAD_DPAD_UP);
        const bool isNavDown  = (vk == VK_DOWN  || vk == VK_GAMEPAD_DPAD_DOWN);
        const bool isNavLeft  = (vk == VK_LEFT  || vk == VK_GAMEPAD_DPAD_LEFT);
        const bool isNavRight = (vk == VK_RIGHT || vk == VK_GAMEPAD_DPAD_RIGHT);
        const bool isSelect   = (vk == VK_RETURN || vk == VK_SPACE || vk == VK_GAMEPAD_A);
        const bool isBack     = (vk == VK_ESCAPE || vk == VK_BACK || vk == VK_GAMEPAD_B);
        const bool shiftDown  = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;

        // SCENE_MENU compact mode toggle (Tab): keeps only the scene transitions list
        if (panel_ == UiPanel::SCENE_MENU && vk == VK_TAB) {
            sceneMenuCompact_ = !sceneMenuCompact_;
            const int navCount = static_cast<int>(view_.navItems.size());
            const int total = (sceneMenuCompact_ && navCount > 0) ? navCount : (navCount + kSceneQuickActionCount);
            clampScroll(cursor_, scroll_, total);
            return true;
        }

        // SEARCH_MENU-only controls: text search (/ / F / Tab), quick clear (Del),
        // fast pack switching (Q/E) & fast paging (PgUp/PgDn/Home/End)
        const bool isSearchPanel = (panel_ == UiPanel::SEARCH_MENU);
        if (isSearchPanel && (vk == VK_OEM_2 || vk == 'F' || vk == VK_TAB)) {
            setSearchTypingLocked(true);
            return true;
        }
        if (isSearchPanel && vk == VK_DELETE) {
            if (searchQueryLen_ > 0) {
                clearSearchQueryLocked();
            }
            return true;
        }
        if (isSearchPanel && (vk == 'R' || vk == VK_GAMEPAD_Y)) {  // stage filter (Shift+R = back)
            cycleSearchStageLocked(shiftDown ? -1 : +1);
            return true;
        }
        if (isSearchPanel && (vk == 'X' || vk == VK_GAMEPAD_X)) {  // expand / fold a sequence
            toggleSearchExpandLocked();
            return true;
        }

        const bool isSettingsPanel = (panel_ == UiPanel::SETTINGS_MENU);
        const bool isTabPrev       = isSettingsPanel && (vk == 'Q' || vk == VK_GAMEPAD_LEFT_SHOULDER);
        const bool isTabNext       = isSettingsPanel && (vk == 'E' || vk == VK_GAMEPAD_RIGHT_SHOULDER);

        const bool isAppearancePanel = (panel_ == UiPanel::APPEARANCE_MENU || panel_ == UiPanel::BODY_MORPH_MENU);
        const bool isAppPrev         = isAppearancePanel && (vk == 'Q' || vk == VK_GAMEPAD_LEFT_SHOULDER);
        const bool isAppNext         = isAppearancePanel && (vk == 'E' || vk == VK_GAMEPAD_RIGHT_SHOULDER);

        const bool isActorsPanel     = (panel_ == UiPanel::ACTORS_MENU);
        const bool isActorsPrev      = isActorsPanel && (vk == 'Q' || vk == VK_GAMEPAD_LEFT_SHOULDER);
        const bool isActorsNext      = isActorsPanel && (vk == 'E' || vk == VK_GAMEPAD_RIGHT_SHOULDER);

        const bool isLivingPanel     = (panel_ == UiPanel::LIVING_WORLD_MENU);
        const bool isLivingPrev      = isLivingPanel && (vk == 'Q' || vk == VK_GAMEPAD_LEFT_SHOULDER);
        const bool isLivingNext      = isLivingPanel && (vk == 'E' || vk == VK_GAMEPAD_RIGHT_SHOULDER);

        const bool isPhotoPanel      = (panel_ == UiPanel::PHOTO_STUDIO_MENU);
        const bool isPhotoPrev       = isPhotoPanel && (vk == 'Q' || vk == VK_GAMEPAD_LEFT_SHOULDER);
        const bool isPhotoNext       = isPhotoPanel && (vk == 'E' || vk == VK_GAMEPAD_RIGHT_SHOULDER);

        const bool isPackPrev    = isSearchPanel && (vk == 'Q' || vk == VK_GAMEPAD_LEFT_SHOULDER);
        const bool isPackNext    = isSearchPanel && (vk == 'E' || vk == VK_GAMEPAD_RIGHT_SHOULDER);
        const bool isPageUp      = isSearchPanel && (vk == VK_PRIOR || vk == VK_GAMEPAD_LEFT_TRIGGER);
        const bool isPageDown    = isSearchPanel && (vk == VK_NEXT  || vk == VK_GAMEPAD_RIGHT_TRIGGER);
        const bool isJumpHome    = isSearchPanel && (vk == VK_HOME);
        const bool isJumpEnd     = isSearchPanel && (vk == VK_END);

        if (!isNavUp && !isNavDown && !isNavLeft && !isNavRight && !isSelect && !isBack &&
            !isPackPrev && !isPackNext && !isPageUp && !isPageDown && !isJumpHome && !isJumpEnd &&
            !isTabPrev && !isTabNext && !isAppPrev && !isAppNext && !isActorsPrev && !isActorsNext &&
            !isLivingPrev && !isLivingNext && !isPhotoPrev && !isPhotoNext) {
            return false;
        }

        if (isBack) {
            if (panel_ == UiPanel::BODY_MORPH_MENU) {
                setPanelLocked(UiPanel::APPEARANCE_MENU);
            } else if (panel_ == UiPanel::ALIGN_MENU || panel_ == UiPanel::SEARCH_MENU ||
                       panel_ == UiPanel::FURNITURE_MENU || panel_ == UiPanel::SETTINGS_MENU ||
                       panel_ == UiPanel::KEYBINDS_MENU || panel_ == UiPanel::APPEARANCE_MENU ||
                       panel_ == UiPanel::ACTORS_MENU || panel_ == UiPanel::LIVING_WORLD_MENU ||
                       panel_ == UiPanel::PHOTO_STUDIO_MENU) {
                setPanelLocked(view_.sceneActive ? UiPanel::SCENE_MENU : UiPanel::START_MENU);
            } else {
                panel_ = (view_.sceneActive && view_.hudVisible) ? UiPanel::HUD_ONLY : UiPanel::NONE;
                updateHighlightedActorLocked();
            }
            return true;
        }

        switch (panel_) {
            case UiPanel::START_MENU:
                handleStartMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect);
                break;
            case UiPanel::SCENE_MENU:
                handleSceneMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect, shiftDown);
                break;
            case UiPanel::ALIGN_MENU:
                handleAlignMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect, shiftDown);
                break;
            case UiPanel::SEARCH_MENU:
                handleSearchMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect,
                                            isPackPrev, isPackNext, isPageUp, isPageDown, isJumpHome, isJumpEnd);
                break;
            case UiPanel::FURNITURE_MENU:
                handleFurnitureMenuInputLocked(isNavUp, isNavDown, isSelect);
                break;
            case UiPanel::SETTINGS_MENU:
                handleSettingsMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect,
                                              isTabPrev, isTabNext, shiftDown);
                break;
            case UiPanel::KEYBINDS_MENU:
                handleKeybindsMenuInputLocked(isNavUp, isNavDown, isSelect, shiftDown);
                break;
            case UiPanel::APPEARANCE_MENU:
                handleAppearanceMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect,
                                                isAppPrev, isAppNext, shiftDown);
                break;
            case UiPanel::BODY_MORPH_MENU:
                handleBodyMorphMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect,
                                               isAppPrev, isAppNext, shiftDown);
                break;
            case UiPanel::ACTORS_MENU:
                handleActorsMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect,
                                            isActorsPrev, isActorsNext, shiftDown);
                break;
            case UiPanel::LIVING_WORLD_MENU:
                handleLivingWorldMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect,
                                                 isLivingPrev, isLivingNext);
                break;
            case UiPanel::PHOTO_STUDIO_MENU:
                handlePhotoStudioMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect,
                                                 isPhotoPrev, isPhotoNext, shiftDown);
                break;
            default:
                break;
        }
        return true;
    }

    // ---- Keybind capture bridge (called from the keyboard-handler thread) ----
    // While capturing, the next key press from onKey replaces the selected bind.
    int rebindCaptureIndex() {
        std::lock_guard<std::mutex> lk(stateMtx_);
        return rebindCapture_;
    }
    void cancelRebindCapture() {
        std::lock_guard<std::mutex> lk(stateMtx_);
        rebindCapture_ = -1;
    }
    bool applyRebindCapture(DWORD vk) {
        std::lock_guard<std::mutex> lk(stateMtx_);
        if (rebindCapture_ < 0 || rebindCapture_ >= kKeybindCount) { rebindCapture_ = -1; return false; }
        view_.settings.*(keybindRows()[rebindCapture_].field) = vk;
        rebindCapture_ = -1;
        pushSaveConfigLocked();
        return true;
    }

    // ---- uiScriptMain-side Renderer (ZERO native calls!) ----
    // Returns true while any menu, active scene HUD, or status banner needs per-frame rendering;
    // returns false when completely idle so uiScriptMain can sleep cooperatively (WAIT(25)).
    bool renderFrame() {
        const ULONGLONG nowMs = GetTickCount64();

        UiViewState st;
        UiPanel     curPanel = UiPanel::NONE;
        int         cursor   = 0;
        int         scroll   = 0;
        int         alignActor = 0;
        int         alignStep  = 1;
        SceneCategory searchCat = SceneCategory::ALL;
        int         searchPack  = 0;
        SceneStage  searchStg   = SceneStage::ALL;
        int         searchExp   = -1;
        char        searchQ[kSearchQueryCap] = {};
        int         searchQLen  = 0;
        bool        searchType  = false;
        SettingsTab settingsTab = SettingsTab::GENERAL;
        int         rebindCap   = -1;
        int         appTarget   = 0;
        int         appPreset   = 0;
        int         actorsTarget = 0;
        int         savedIdx     = 0;
        int         castPresetIdx = 0;
        bool        renaming     = false;
        bool        renamingCast = false;
        bool        sceneCompact = false;
        int         livingTab    = 0;
        int         serviceLoc   = 0;
        int         photoTab     = 0;
        int         photoActor   = 0;
        int         customLight  = 0;
        char        renameBuf[kRenameBufCap] = {};

        {
            std::lock_guard<std::mutex> lk(stateMtx_);
            if (allUiHidden_) {
                return view_.sceneActive;  // Master Hide-All-UI active: render nothing
            }
            const bool hasBanner = (!view_.statusBanner.empty() && nowMs < view_.statusBannerUntilMs);
            if (panel_ == UiPanel::NONE && !hasBanner) {
                return view_.sceneActive;  // Zero allocations & zero copies while idle!
            }
            st            = view_;
            curPanel      = panel_;
            cursor        = cursor_;
            scroll        = scroll_;
            alignActor    = alignActorIdx_;
            alignStep     = alignStepIdx_;
            searchCat     = searchCategory_;
            searchPack    = searchPackIdx_;
            searchStg     = searchStage_;
            searchExp     = searchExpandedIdx_;
            std::memcpy(searchQ, searchQuery_, sizeof(searchQ));
            searchQLen    = searchQueryLen_;
            searchType    = searchTyping_;
            settingsTab   = settingsTab_;
            rebindCap     = rebindCapture_;
            appTarget     = appTargetIdx_;
            appPreset     = selectedPresetIdx_;
            actorsTarget  = actorsMenuTargetIdx_;
            savedIdx      = selectedSavedIdx_;
            castPresetIdx = selectedCastPresetIdx_;
            renaming      = renamingSaved_;
            renamingCast  = renamingCastPreset_;
            sceneCompact  = sceneMenuCompact_;
            livingTab     = livingWorldTab_;
            serviceLoc    = serviceLocPref_;
            photoTab      = photoStudioTab_;
            photoActor    = photoActorIdx_;
            customLight   = photoLightSlot_;
            std::memcpy(renameBuf, renameBuf_, sizeof(renameBuf));
        }

        HeadMarkerView hm{};
        if (st.sceneActive &&
            (curPanel == UiPanel::APPEARANCE_MENU ||
             curPanel == UiPanel::BODY_MORPH_MENU ||
             curPanel == UiPanel::ACTORS_MENU ||
             curPanel == UiPanel::ALIGN_MENU ||
             (curPanel == UiPanel::PHOTO_STUDIO_MENU && photoTab == 0))) {
            std::lock_guard<std::mutex> lk(headMarkerMtx_);
            hm = headMarker_;
        }

        if (!st.dataDir.empty()) {
            iconCache_.setDataDir(st.dataDir);
        }
        iconCache_.beginFrame(2);

        // 3D -> 2D head pointer over currently highlighted actor (drawn behind menu panels)
        if (hm.visible) {
            drawHeadMarker(hm);
        }

        // Always draw OStim Excitement HUD & hotkey strip while scene is active and HUD visible
        if (st.sceneActive && st.hudVisible && curPanel != UiPanel::NONE) {
            if (st.settings.showExcitementBars) {
                drawExcitementHud(st, nowMs, sceneCompact && curPanel == UiPanel::SCENE_MENU);
            }
            if (st.settings.showKeyHints) {
                drawHotkeyStrip(st);
            }
        }

        // Draw active interactive panel
        switch (curPanel) {
            case UiPanel::START_MENU:
                drawStartMenu(st, cursor, castPresetIdx);
                break;
            case UiPanel::SCENE_MENU:
                drawSceneMenu(st, cursor, scroll, sceneCompact);
                break;
            case UiPanel::ALIGN_MENU:
                drawAlignMenu(st, cursor, alignActor, alignStep);
                break;
            case UiPanel::SEARCH_MENU:
                drawSearchMenu(st, cursor, scroll, searchCat, searchPack, searchQ, searchQLen, searchType, nowMs,
                               searchStg, searchExp);
                break;
            case UiPanel::FURNITURE_MENU:
                drawFurnitureMenu(st, cursor, scroll);
                break;
            case UiPanel::SETTINGS_MENU:
                drawSettingsMenu(st, cursor, scroll, settingsTab);
                break;
            case UiPanel::KEYBINDS_MENU:
                drawKeybindsMenu(st, cursor, scroll, rebindCap);
                break;
            case UiPanel::APPEARANCE_MENU:
                drawAppearanceMenu(st, cursor, scroll, appTarget, appPreset);
                break;
            case UiPanel::BODY_MORPH_MENU:
                drawBodyMorphMenu(st, cursor, scroll, appTarget);
                break;
            case UiPanel::ACTORS_MENU:
                drawActorsMenu(st, cursor, scroll, actorsTarget, savedIdx, castPresetIdx,
                               renaming, renamingCast, renameBuf, nowMs);
                break;
            case UiPanel::LIVING_WORLD_MENU:
                drawLivingWorldMenu(st, cursor, scroll, livingTab, serviceLoc);
                break;
            case UiPanel::PHOTO_STUDIO_MENU:
                drawPhotoStudioMenu(st, cursor, scroll, photoTab, photoActor, customLight);
                break;
            default:
                break;
        }

        // Transient status banner at top-center
        if (!st.statusBanner.empty() && nowMs < st.statusBannerUntilMs) {
            drawStatusBanner(st.statusBanner);
        }
        return true;
    }

private:
    static constexpr int   kAlignStepCount = 6;
    static constexpr float kAlignPosSteps[kAlignStepCount] = {0.005f, 0.01f, 0.05f, 0.10f, 0.25f, 0.50f};
    static constexpr float kAlignRotSteps[kAlignStepCount] = {1.0f,   5.0f,  15.0f, 30.0f, 45.0f, 90.0f};
    static constexpr float kAlignSclSteps[kAlignStepCount] = {0.005f, 0.01f, 0.02f, 0.05f, 0.05f, 0.10f};
    static constexpr int   kSceneQuickActionCount = 17;
    static constexpr int   kSearchQueryCap        = 64;
    static constexpr int   kSearchQueryMaxLen     = kSearchQueryCap - 1;
    static constexpr int   kRenameBufCap          = 48;
    static constexpr int   kRenameBufMaxLen       = kRenameBufCap - 1;

    // ---- Categorized OStim MCM-style Settings Descriptors (7 tabs) ----
    enum class SettingKind : uint8_t {
        Bool = 0,
        Language,     // Auto (GTA) + 12 languages, live-applied & saved immediately
        VsuMode,      // 0=Off, 1=Staged, 2=BottomOnly
        FloatPct,     // 0.0..1.5 stored as ratio, shown as %
        FloatMult,    // e.g. 1.0x
        FloatSec,     // e.g. 5.0s
        FloatMeters,  // e.g. 12m
        FloatSpeed,   // e.g. 3.0 m/s
        FloatDeg,     // e.g. 55°
        FloatRate,    // e.g. 0.35/s
        FloatRawPct,  // 0..100 stored as %, shown as %
        IntCount,     // e.g. 1..3
        IntDollars,   // e.g. $200
        AftercareEnum,// 0..4 AftercareMode
    };

    struct SettingItemDesc {
        i18n::Str            labelId;
        SettingKind          kind;
        bool  OStimConfig::* bField;
        float OStimConfig::* fField;
        float                minVal;
        float                maxVal;
        float                step;
        int   OStimConfig::* iField     = nullptr;
        const char*          customRu   = nullptr;
        const char*          customEn   = nullptr;
        const char*          customDescRu = nullptr;
        const char*          customDescEn = nullptr;
    };

    static const SettingItemDesc* settingsTabItems(SettingsTab tab, int& outCount) {
        using i18n::Str;
        static const SettingItemDesc kGeneral[] = {
            {Str::SetLanguage,         SettingKind::Language,    nullptr,                               nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetResetPosOnEnd,    SettingKind::Bool,        &OStimConfig::resetPositionOnEnd,      nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetAutoScaleActors,  SettingKind::Bool,        &OStimConfig::autoScaleActors,         nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetContactIK,        SettingKind::Bool,        &OStimConfig::enableContactIK,         nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetHeadIK,           SettingKind::Bool,        &OStimConfig::enableHeadIK,            nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetLegIK,            SettingKind::Bool,        &OStimConfig::enableLegIK,             nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetBodyPhysics,      SettingKind::Bool,        &OStimConfig::enableBodyPhysics,       nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetBodyPhysStrength, SettingKind::FloatMult,   nullptr, &OStimConfig::bodyPhysicsStrength,     0.0f,  2.0f, 0.1f},
            {Str::SetPPA,              SettingKind::Bool,        &OStimConfig::enablePPA,               nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetPPAStrength,      SettingKind::FloatMult,   nullptr, &OStimConfig::ppaStrength,             0.0f,  2.0f, 0.1f},
            {Str::SetBreathingSpasms,  SettingKind::Bool,        &OStimConfig::enableBreathingAndSpasms,nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetNpcSearchRadius,  SettingKind::FloatMeters, nullptr, &OStimConfig::npcSearchRadius,         4.0f, 40.0f, 2.0f},
            {Str::SetFurnSearchRadius, SettingKind::FloatMeters, nullptr, &OStimConfig::furnitureSearchRadius,   2.0f, 20.0f, 1.0f},
            {Str::SetAutoUseFurniture, SettingKind::Bool,        &OStimConfig::autoUseFurniture,        nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetPenetrationAim,   SettingKind::Bool,        &OStimConfig::enablePenetrationAim,    nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetMaxPartnerScale,  SettingKind::FloatPct,    nullptr, &OStimConfig::maxPartnerScaleChange,   0.0f, 0.25f, 0.01f},
        };
        static const SettingItemDesc kUndressing[] = {
            {Str::SetAutoUndress,      SettingKind::Bool,        &OStimConfig::autoUndress,             nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetVsuMode,          SettingKind::VsuMode,     nullptr,                               nullptr, 0.0f, 2.0f, 1.0f, &OStimConfig::vsuMode},
            {Str::SetUndressAnim,      SettingKind::Bool,        &OStimConfig::enableUndressAnim,       nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetUndressAtStart,   SettingKind::Bool,        &OStimConfig::undressAtStart,          nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetPartialUndress,   SettingKind::Bool,        &OStimConfig::partialUndressing,       nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetApplyAnatomy,     SettingKind::Bool,        &OStimConfig::applyAnatomy,            nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetRedressOnEnd,     SettingKind::Bool,        &OStimConfig::redressOnEnd,            nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetNoDirt,           SettingKind::Bool,        &OStimConfig::noDirt,                  nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetSweat,            SettingKind::Bool,        &OStimConfig::enableSweat,             nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetSweatStrength,    SettingKind::FloatMult,   nullptr, &OStimConfig::sweatStrength,           0.0f,  2.0f, 0.1f},
            {Str::SetBlush,            SettingKind::Bool,        &OStimConfig::enableBlush,             nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetBlushStrength,    SettingKind::FloatMult,   nullptr, &OStimConfig::blushStrength,           0.0f,  2.0f, 0.1f},
        };
        static const SettingItemDesc kOrgasm[] = {
            {Str::SetMaleExcMult,      SettingKind::FloatMult,   nullptr, &OStimConfig::maleExcitementMult,      0.1f,  5.0f, 0.1f},
            {Str::SetFemaleExcMult,    SettingKind::FloatMult,   nullptr, &OStimConfig::femaleExcitementMult,    0.1f,  5.0f, 0.1f},
            {Str::SetExcDecayRate,     SettingKind::FloatRate,   nullptr, &OStimConfig::excitementDecayRate,     0.0f,  5.0f, 0.05f},
            {Str::SetPostOrgasmExc,    SettingKind::FloatRawPct, nullptr, &OStimConfig::postOrgasmExcitement,    0.0f, 80.0f, 5.0f},
            {Str::SetClimaxDuration,   SettingKind::FloatSec,    nullptr, &OStimConfig::climaxDurationSec,       1.0f, 20.0f, 0.5f},
            {Str::SetAutoClimaxAnims,  SettingKind::Bool,        &OStimConfig::useAutoClimaxAnims,      nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetAfterglow,        SettingKind::Bool,        &OStimConfig::enableAfterglow,         nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetClimaxAhegao,     SettingKind::Bool,        &OStimConfig::enableClimaxAhegao,      nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetEdging,           SettingKind::Bool,        &OStimConfig::enableEdging,            nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetClimaxSlowMo,     SettingKind::Bool,        &OStimConfig::enableClimaxSlowMo,      nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetCumEffects,       SettingKind::Bool,        &OStimConfig::enableCumEffects,        nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetCumDecals,        SettingKind::Bool,        &OStimConfig::enableCumDecals,         nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetCumStrength,      SettingKind::FloatMult,   nullptr, &OStimConfig::cumStrength,             0.0f,  2.0f, 0.1f},
            {Str::SetCumDuration,      SettingKind::FloatSec,    nullptr, &OStimConfig::cumDurationSec,         30.0f,600.0f,15.0f},
            {Str::SetInflation,        SettingKind::Bool,        &OStimConfig::enableInflation,         nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetInflationStrength,SettingKind::FloatMult,   nullptr, &OStimConfig::inflationStrength,       0.0f,  2.0f, 0.1f},
            {Str::SetInflationDuration,SettingKind::FloatSec,    nullptr, &OStimConfig::inflationDurationSec,   20.0f,600.0f,15.0f},
            {Str::SetEndOnPlayerOrgasm,SettingKind::Bool,        &OStimConfig::endOnPlayerOrgasm,       nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetEndOnAllOrgasm,   SettingKind::Bool,        &OStimConfig::endOnAllOrgasm,          nullptr, 0.0f, 0.0f, 0.0f},
        };
        static const SettingItemDesc kAutoMode[] = {
            {Str::SetAutoModeDefault,  SettingKind::Bool,        &OStimConfig::enableAutoModeDefault,   nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetAutoSpeedControl, SettingKind::Bool,        &OStimConfig::autoSpeedControl,        nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetAutoAnimDur,      SettingKind::FloatSec,    nullptr, &OStimConfig::autoModeAnimDurationSec,     5.0f, 90.0f, 2.0f},
            {Str::SetAutoForeplayThresh,SettingKind::FloatRawPct,nullptr, &OStimConfig::autoModeForeplayThreshold,  10.0f, 90.0f, 5.0f},
            {Str::SetAutoForeplayDur,  SettingKind::FloatSec,    nullptr, &OStimConfig::autoModeForeplayDurationSec, 4.0f, 90.0f, 2.0f},
            {Str::SetAutoPullout,      SettingKind::Bool,        &OStimConfig::autoModePullout,         nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetAutoPulloutThresh,SettingKind::FloatRawPct, nullptr, &OStimConfig::autoModePulloutThreshold,   50.0f, 98.0f, 2.0f},
        };
        static const SettingItemDesc kAudioFacial[] = {
            {Str::SetEnableAudio,      SettingKind::Bool,        &OStimConfig::enableAudio,             nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetAudioVolume,      SettingKind::FloatPct,    nullptr, &OStimConfig::audioVolume,             0.0f,  1.0f, 0.05f},
            {Str::SetMoanVolume,       SettingKind::FloatPct,    nullptr, &OStimConfig::moanVolume,              0.0f,  1.0f, 0.05f},
            {Str::SetSfxVolume,        SettingKind::FloatPct,    nullptr, &OStimConfig::sfxVolume,               0.0f,  1.0f, 0.05f},
            {Str::SetMoanInterval,     SettingKind::FloatMult,   nullptr, &OStimConfig::moanIntervalScale,       0.3f,  3.0f, 0.1f},
            {Str::SetStrokeFoley,      SettingKind::Bool,        &OStimConfig::enableStrokeFoley,       nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetEnableFacial,     SettingKind::Bool,        &OStimConfig::enableFacial,            nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetUseNativeMood,    SettingKind::Bool,        &OStimConfig::useNativeMood,           nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetFacialIntensity,  SettingKind::FloatPct,    nullptr, &OStimConfig::facialIntensity,         0.2f,  1.5f, 0.1f},
            {Str::SetAutoEyeContact,   SettingKind::Bool,        &OStimConfig::enableAutoEyeContact,    nullptr, 0.0f, 0.0f, 0.0f},
        };
        static const SettingItemDesc kCameraHud[] = {
            {Str::SetFreeCamAutoStart, SettingKind::Bool,        &OStimConfig::freeCamAutoOnStart,      nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetFreeCamOrbit,     SettingKind::Bool,        &OStimConfig::freeCamStartOrbit,       nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetFreeCamSpeed,     SettingKind::FloatSpeed,  nullptr, &OStimConfig::freeCamSpeed,            0.5f, 15.0f, 0.5f},
            {Str::SetFreeCamFov,       SettingKind::FloatDeg,    nullptr, &OStimConfig::freeCamFov,             25.0f,100.0f, 5.0f},
            {Str::SetCineAutoStart,    SettingKind::Bool,        &OStimConfig::cinematicAutoOnStart,    nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetCineCutInterval,  SettingKind::FloatSec,    nullptr, &OStimConfig::cinematicCutIntervalSec, 3.0f, 30.0f, 1.0f},
            {Str::SetCineClimaxFocus,  SettingKind::Bool,        &OStimConfig::cinematicClimaxFocus,    nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetCineHandheld,     SettingKind::FloatPct,    nullptr, &OStimConfig::cinematicHandheld,       0.0f,  1.5f, 0.1f},
            {Str::SetCineWallAvoid,    SettingKind::Bool,        &OStimConfig::cinematicWallAvoid,      nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetShowExcBars,      SettingKind::Bool,        &OStimConfig::showExcitementBars,      nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetMatchBarColor,    SettingKind::Bool,        &OStimConfig::matchBarColorToGender,   nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetShowKeyHints,     SettingKind::Bool,        &OStimConfig::showKeyHints,            nullptr, 0.0f, 0.0f, 0.0f},
        };
        static const SettingItemDesc kLivingWorld[] = {
            {Str::SetLanguage, SettingKind::Bool,          &OStimConfig::enableBgNpcScenes,     nullptr, 0.0f, 0.0f, 0.0f, nullptr,
             "Фоновые сцены NPC (ONights)", "Autonomous NPC Scenes",
             "NPC сами начинают фоновые сцены рядом в городе, клубах и отелях.", "NPCs autonomously start background scenes nearby."},
            {Str::SetLanguage, SettingKind::IntCount,      nullptr, nullptr, 1.0f, 3.0f, 1.0f, &OStimConfig::bgNpcMaxThreads,
             "Макс. фоновых потоков", "Max Background Threads",
             "Сколько параллельных пар NPC могут быть активны одновременно (1..3).", "Max concurrent background NPC couples (1..3)."},
            {Str::SetLanguage, SettingKind::FloatSec,      nullptr, &OStimConfig::bgNpcSpawnIntervalSec, 10.0f, 300.0f, 5.0f, nullptr,
             "Интервал фоновых сцен", "BG Scene Check Interval",
             "Как часто проверяется запуск новой фоновой сцены NPC.", "Seconds between autonomous NPC scene checks."},
            {Str::SetLanguage, SettingKind::FloatMeters,   nullptr, &OStimConfig::bgNpcSearchRadius, 8.0f, 45.0f, 2.0f, nullptr,
             "Радиус поиска NPC (фон)", "BG NPC Search Radius",
             "Радиус поиска пар NPC для фоновых сцен вокруг игрока.", "Radius to search for background NPC pairs."},
            {Str::SetLanguage, SettingKind::Bool,          &OStimConfig::enableSocialReactions, nullptr, 0.0f, 0.0f, 0.0f, nullptr,
             "Реакции прохожих (OCrime)", "Bystander Reactions",
             "Прохожие смотрят, снимают на телефон, уходят или вызывают полицию.", "Bystanders watch, film on phones, leave, or call police."},
            {Str::SetLanguage, SettingKind::Bool,          &OStimConfig::privateMode,           nullptr, 0.0f, 0.0f, 0.0f, nullptr,
             "Приватный режим (без свидетелей)", "Private Mode (Ignore NPCs)",
             "Отключает реакции прохожих и полицию в любых локациях.", "Disables bystander reactions and police reports everywhere."},
            {Str::SetLanguage, SettingKind::Bool,          &OStimConfig::enablePoliceCrime,     nullptr, 0.0f, 0.0f, 0.0f, nullptr,
             "Розыск и штрафы полиции", "Police Wanted & Fines",
             "Жалобы свидетелей в людных местах дают звезду розыска и штраф.", "Witness reports in public grant wanted stars and fines."},
            {Str::SetLanguage, SettingKind::IntDollars,    nullptr, nullptr, 0.0f, 2000.0f, 50.0f, &OStimConfig::publicFineAmount,
             "Штраф за обществ. место", "Public Indecency Fine",
             "Сумма штрафа при жалобе свидетелей в общественном месте.", "Cash fine deducted on public indecency report."},
            {Str::SetLanguage, SettingKind::Bool,          &OStimConfig::enableAftercare,       nullptr, 0.0f, 0.0f, 0.0f, nullptr,
             "Пост-сцена (Aftercare)", "Post-Scene Aftercare",
             "Плавный переход в объятия/отдых при завершении сцены (2-й End пропускает).", "Smooth cuddle/rest transition on scene end (2nd End skips)."},
            {Str::SetLanguage, SettingKind::AftercareEnum, nullptr, nullptr, 0.0f, 4.0f, 1.0f, &OStimConfig::aftercareMode,
             "Режим пост-сцены", "Aftercare Mode",
             "Авто, Объятия, Сон/Отдых, Перекур/Релакс или Плавное одевание.", "Auto, Cuddle, Rest/Sleep, Smoke/Relax, or Gentle Redress."},
            {Str::SetLanguage, SettingKind::FloatSec,      nullptr, &OStimConfig::aftercareDurationSec, 2.5f, 30.0f, 1.0f, nullptr,
             "Длительность Aftercare", "Aftercare Duration",
             "Сколько секунд длится спокойный отдых перед выходом из сцены.", "Duration of post-scene aftercare before actor release."},
            {Str::SetLanguage, SettingKind::Bool,          &OStimConfig::enableRomanceSystem,   nullptr, 0.0f, 0.0f, 0.0f, nullptr,
             "Романтика и отношения", "Romance & Affinity",
             "Постоянная шкала отношений с каждым NPC, флирт, подарки и память.", "Persistent per-NPC affinity, lovers, flirts, and memory."},
            {Str::SetLanguage, SettingKind::Bool,          &OStimConfig::enableEconomyServices, nullptr, 0.0f, 0.0f, 0.0f, nullptr,
             "Экономика и эскорт", "Escort & Hire Economy",
             "Возможность нанимать NPC за деньги или зарабатывать самому.", "Hire NPCs for cash or earn cash as escort."},
            {Str::SetLanguage, SettingKind::Bool,          &OStimConfig::enablePrivateArchive,  nullptr, 0.0f, 0.0f, 0.0f, nullptr,
             "Личный архив и дневник", "Private Archive & Diary",
             "Ведёт статистику сцен, любимых поз, партнёров и журнал встреч.", "Tracks lifetime stats, favorite poses, and encounter diary."},
            {Str::SetLanguage, SettingKind::Bool,          &OStimConfig::archiveAutoScreenshot, nullptr, 0.0f, 0.0f, 0.0f, nullptr,
             "Авто-скриншот на память", "Auto Memory Screenshot",
             "Сохраняет скриншот в archive_shots/ при оргазме.", "Captures memory screenshot in archive_shots/ on climax."},
            {Str::SetLanguage, SettingKind::Bool,          &OStimConfig::enableAutoStrapon,     nullptr, 0.0f, 0.0f, 0.0f, nullptr,
             "Авто-страпон (F+F / OEquip)", "Auto-Equip Strapon (F+F)",
             "Автоматически экипирует страпон женскому актёру в активной роли.", "Auto-equips strapon for female actors in penetrating roles."},
            {Str::SetLanguage, SettingKind::Bool,          &OStimConfig::enableSceneProps,      nullptr, 0.0f, 0.0f, 0.0f, nullptr,
             "Пропы и аксессуары по тегам", "Tag-Driven Scene Props",
             "Прикрепляет игрушки/наручники/сигареты по тегам сцены и убирает в конце.", "Attaches toys/cuffs/props by scene tags with clean removal."},
            {Str::SetLanguage, SettingKind::Bool,          &OStimConfig::enableVehicleRocking,  nullptr, 0.0f, 0.0f, 0.0f, nullptr,
             "Раскачивание подвески авто", "Vehicle Suspension Rocking",
             "Ритмичное покачивание машины в такт скорости сцены и оргазма.", "Rhythmic vehicle rocking synced to scene speed & climax."},
            {Str::SetLanguage, SettingKind::FloatMult,     nullptr, &OStimConfig::vehicleRockingStrength, 0.0f, 2.0f, 0.1f, nullptr,
             "Сила раскачивания авто", "Vehicle Rocking Strength",
             "Множитель амплитуды раскачивания подвески автомобиля.", "Amplitude multiplier for vehicle suspension rocking."},
        };

        switch (tab) {
            case SettingsTab::GENERAL:      outCount = static_cast<int>(sizeof(kGeneral) / sizeof(kGeneral[0]));           return kGeneral;
            case SettingsTab::UNDRESSING:   outCount = static_cast<int>(sizeof(kUndressing) / sizeof(kUndressing[0]));     return kUndressing;
            case SettingsTab::ORGASM:       outCount = static_cast<int>(sizeof(kOrgasm) / sizeof(kOrgasm[0]));             return kOrgasm;
            case SettingsTab::AUTOMODE:     outCount = static_cast<int>(sizeof(kAutoMode) / sizeof(kAutoMode[0]));         return kAutoMode;
            case SettingsTab::AUDIO_FACIAL: outCount = static_cast<int>(sizeof(kAudioFacial) / sizeof(kAudioFacial[0]));   return kAudioFacial;
            case SettingsTab::CAMERA_HUD:   outCount = static_cast<int>(sizeof(kCameraHud) / sizeof(kCameraHud[0]));       return kCameraHud;
            case SettingsTab::LIVING_WORLD: outCount = static_cast<int>(sizeof(kLivingWorld) / sizeof(kLivingWorld[0]));   return kLivingWorld;
            default:                        outCount = static_cast<int>(sizeof(kGeneral) / sizeof(kGeneral[0]));           return kGeneral;
        }
    }

    // ---- Rebindable keys (KEYBINDS_MENU) ----
    static constexpr int kKeybindCount = 14;
    struct KeybindRow {
        i18n::Str            labelId;
        DWORD OStimConfig::* field;
        const char*          customRu;
        const char*          customEn;
    };
    static const KeybindRow* keybindRows() {
        using i18n::Str;
        static const KeybindRow rows[kKeybindCount] = {
            {Str::KbMenuStart,    &OStimConfig::keyMenuStart,    nullptr, nullptr},
            {Str::KbEndScene,     &OStimConfig::keyEndScene,     nullptr, nullptr},
            {Str::KbFreeCam,      &OStimConfig::keyFreeCam,      nullptr, nullptr},
            {Str::KbCinematicCam, &OStimConfig::keyCinematicCam, nullptr, nullptr},
            {Str::KbSpeedDown,    &OStimConfig::keySpeedDown,    nullptr, nullptr},
            {Str::KbSpeedUp,      &OStimConfig::keySpeedUp,      nullptr, nullptr},
            {Str::KbAlignMenu,    &OStimConfig::keyAlignMenu,    nullptr, nullptr},
            {Str::KbSearchMenu,   &OStimConfig::keySearchMenu,   nullptr, nullptr},
            {Str::KbAutoMode,     &OStimConfig::keyAutoMode,     nullptr, nullptr},
            {Str::KbPullout,      &OStimConfig::keyPullout,      nullptr, nullptr},
            {Str::KbToggleHud,    &OStimConfig::keyToggleHud,    nullptr, nullptr},
            {Str::KbToggleHud,    &OStimConfig::keyHideAllUi,    "Скрыть весь UI",          "Hide All UI"},
            {Str::KbFreeCam,      &OStimConfig::keyPhotoMode,    "Фоторежим (Стоп-кадр)",   "PhotoMode (Freeze-Frame)"},
            {Str::KbFreeCam,      &OStimConfig::keyAutoLight,    "Авто-свет / Студия",      "AutoLight / Studio"},
        };
        return rows;
    }

    static uint32_t actorAccentColor(int slot) {
        switch (slot) {
            case 0:  return col::kAccentBlue;
            case 1:  return col::kAccentPink;
            case 2:  return col::kAccentPurple;
            case 3:  return col::kAccentTeal;
            case 4:  return col::kAccentAmber;
            default: return col::kAccentGreen;
        }
    }

    static size_t utf8Codepoints(const char* s) {
        size_t n = 0;
        for (; s && *s; ++s) n += (static_cast<unsigned char>(*s) & 0xC0u) != 0x80u;
        return n;
    }

    static std::string truncateUtf8(const std::string& s, size_t maxCodepoints) {
        if (s.empty() || maxCodepoints == 0) return {};
        size_t cp = 0;
        size_t i  = 0;
        size_t cutByte = 0;
        const size_t ellipsisAt = (maxCodepoints > 3) ? (maxCodepoints - 3) : maxCodepoints;
        while (i < s.size()) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            size_t adv = 1;
            if ((c & 0x80u) == 0u)         adv = 1;
            else if ((c & 0xE0u) == 0xC0u) adv = 2;
            else if ((c & 0xF0u) == 0xE0u) adv = 3;
            else if ((c & 0xF8u) == 0xF0u) adv = 4;
            if (i + adv > s.size()) adv = s.size() - i;
            if (cp == ellipsisAt) cutByte = i;
            ++cp;
            i += adv;
            if (cp > maxCodepoints) {
                return s.substr(0, cutByte) + "...";
            }
        }
        return s;
    }

    // Returns the game window's actual client aspect ratio (so icons & logo stay 1:1 square
    // even when the game runs at 16:9 on a 21:9/32:9 monitor).
    static float getViewportAspect() {
#ifndef OSTIM_PENGVIN
        static HWND s_cachedHwnd = nullptr;
        static DWORD s_lastCheckTick = 0;
        const DWORD now = GetTickCount();
        if (!s_cachedHwnd || !IsWindow(s_cachedHwnd) || (now - s_lastCheckTick) > 2000) {
            s_lastCheckTick = now;
            const DWORD myPid = GetCurrentProcessId();
            HWND fg = GetForegroundWindow();
            DWORD fgPid = 0;
            if (fg && GetWindowThreadProcessId(fg, &fgPid) && fgPid == myPid) {
                RECT r{};
                if (GetClientRect(fg, &r) && (r.right - r.left) >= 320 && (r.bottom - r.top) >= 200) {
                    s_cachedHwnd = fg;
                }
            }
            if (!s_cachedHwnd || !IsWindow(s_cachedHwnd)) {
                struct FindCtx { DWORD pid; HWND best; long bestArea; };
                FindCtx ctx{ myPid, nullptr, 0 };
                EnumWindows([](HWND h, LPARAM lp) -> BOOL {
                    auto* c = reinterpret_cast<FindCtx*>(lp);
                    if (!IsWindowVisible(h)) return TRUE;
                    DWORD p = 0;
                    GetWindowThreadProcessId(h, &p);
                    if (p != c->pid) return TRUE;
                    RECT r{};
                    if (GetClientRect(h, &r)) {
                        const long w = r.right - r.left;
                        const long ht = r.bottom - r.top;
                        if (w >= 320 && ht >= 200 && (w * ht) > c->bestArea) {
                            c->best = h;
                            c->bestArea = w * ht;
                        }
                    }
                    return TRUE;
                }, reinterpret_cast<LPARAM>(&ctx));
                if (ctx.best) s_cachedHwnd = ctx.best;
            }
        }
        if (s_cachedHwnd && IsWindow(s_cachedHwnd)) {
            RECT r{};
            if (GetClientRect(s_cachedHwnd, &r)) {
                const int w = r.right - r.left;
                const int h = r.bottom - r.top;
                if (w >= 320 && h >= 200) {
                    return static_cast<float>(w) / static_cast<float>(h);
                }
            }
        }
#endif
        const int cx = GetSystemMetrics(SM_CXSCREEN);
        const int cy = GetSystemMetrics(SM_CYSCREEN);
        return (cx > 0 && cy > 0) ? (static_cast<float>(cx) / static_cast<float>(cy)) : (16.0f / 9.0f);
    }

    // Computes aspect-correct width for a square icon of fixed normalized height (prevents squishing on 16:9 / 21:9 / 32:9).
    static float iconWidthForHeight(float targetH) {
        return targetH / std::clamp(getViewportAspect(), 1.0f, 4.0f);
    }

    // Estimates how many UTF-8 codepoints fit in `availW` (normalized X) at `fontSize` (normalized Y).
    static size_t maxCharsForWidth(float availW, float fontSize, size_t minChars = 8) {
        const float charW = iconWidthForHeight(fontSize) * 0.52f;
        if (charW <= 1e-5f || availW <= 0.0f) return minChars;
        const int n = static_cast<int>(availW / charW);
        return static_cast<size_t>(std::clamp(n, static_cast<int>(minChars), 200));
    }

    // Converts a 16:9-reference normalized X width to the current screen's aspect ratio
    // so menus & HUD stay compact and never stretch across 21:9 / 32:9 ultrawide screens.
    static float panelWidth(float w16x9) {
        const int cx = GetSystemMetrics(SM_CXSCREEN);
        const int cy = GetSystemMetrics(SM_CYSCREEN);
        const float aspect = (cx > 0 && cy > 0) ? (static_cast<float>(cx) / static_cast<float>(cy)) : (16.0f / 9.0f);
        constexpr float kRefAspect = 16.0f / 9.0f;
        return w16x9 * (kRefAspect / std::clamp(aspect, 1.25f, 4.0f));
    }

    static void drawFrameBox(float x, float y, float w, float h, uint32_t bg, uint32_t border = col::kBorder) {
        drawRect(x, y, w, h, bg);
        const float bx = panelWidth(0.0012f);
        constexpr float by = 0.0020f;
        drawRect(x, y, w, by, border);
        drawRect(x, y + h - by, w, by, border);
        drawRect(x, y, bx, h, border);
        drawRect(x + w - bx, y, bx, h, border);
    }

    static void clampScroll(int& cursor, int& scroll, int total) {
        if (total <= 0) {
            cursor = 0;
            scroll = 0;
            return;
        }
        cursor = std::clamp(cursor, 0, total - 1);
        if (cursor < scroll) scroll = cursor;
        if (cursor >= scroll + kMaxVisibleRows) scroll = cursor - kMaxVisibleRows + 1;
        const int maxScroll = std::max(0, total - kMaxVisibleRows);
        scroll = std::clamp(scroll, 0, maxScroll);
    }

    static void stepCursor(int& cursor, int& scroll, int total, bool up, bool down) {
        if (total <= 0) return;
        if (up)   cursor = (cursor - 1 + total) % total;
        if (down) cursor = (cursor + 1) % total;
        clampScroll(cursor, scroll, total);
    }

    // Moves cursor normally, or jumps between divider-separated sections when Shift is held.
    static void stepCursorSection(int& cursor, int& scroll, int total, bool up, bool down,
                                  bool shiftDown, const int* secStarts, int secCount) {
        if (total <= 0) return;
        if (!shiftDown || (!up && !down) || secStarts == nullptr || secCount < 2) {
            stepCursor(cursor, scroll, total, up, down);
            return;
        }
        int curSec = 0;
        for (int s = secCount - 1; s >= 0; --s) {
            if (cursor >= secStarts[s]) {
                curSec = s;
                break;
            }
        }
        if (down) curSec = (curSec + 1) % secCount;
        else if (up) curSec = (curSec - 1 + secCount) % secCount;
        cursor = std::clamp(secStarts[curSec], 0, total - 1);
        clampScroll(cursor, scroll, total);
    }

    static bool isBackNavItem(const NavItemView& nav) {
        if (!nav.label.empty()) {
            const char* trLbl = i18n::translateNavLabel(nav.label.c_str());
            if (trLbl && std::strcmp(trLbl, i18n::tr(i18n::Str::NavBack)) == 0) return true;
            if (containsIgnoreCaseAscii(nav.label, "back", 4) ||
                containsIgnoreCaseAscii(nav.label, "return", 6) ||
                containsIgnoreCaseAscii(nav.label, "prev", 4)) {
                return true;
            }
        }
        if (!nav.iconPath.empty()) {
            if (containsIgnoreCaseAscii(nav.iconPath, "back", 4) ||
                containsIgnoreCaseAscii(nav.iconPath, "return", 6) ||
                containsIgnoreCaseAscii(nav.iconPath, "prev", 4)) {
                return true;
            }
        }
        return false;
    }

    static inline unsigned char toLowerAscii(unsigned char c) {
        return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + ('a' - 'A')) : c;
    }

    static bool containsIgnoreCaseAscii(const std::string& haystack, const char* needle, int needleLen) {
        if (needleLen <= 0) return true;
        const size_t nLen = static_cast<size_t>(needleLen);
        if (haystack.size() < nLen) return false;
        const size_t limit = haystack.size() - nLen;
        const unsigned char first = toLowerAscii(static_cast<unsigned char>(needle[0]));
        for (size_t i = 0; i <= limit; ++i) {
            if (toLowerAscii(static_cast<unsigned char>(haystack[i])) != first) continue;
            bool match = true;
            for (size_t j = 1; j < nLen; ++j) {
                if (toLowerAscii(static_cast<unsigned char>(haystack[i + j])) !=
                    toLowerAscii(static_cast<unsigned char>(needle[j]))) {
                    match = false;
                    break;
                }
            }
            if (match) return true;
        }
        return false;
    }

    // Plain substring test on name / id, used only for entries that have no search key.
    static bool matchesAllWordsPlain(const SceneEntryView& sc, const char* query, int queryLen) {
        int i = 0;
        while (i < queryLen) {
            while (i < queryLen && (query[i] == ' ' || query[i] == '\t')) ++i;
            const int start = i;
            while (i < queryLen && query[i] != ' ' && query[i] != '\t') ++i;
            const int len = i - start;
            if (len <= 0) continue;
            if (!containsIgnoreCaseAscii(sc.name, query + start, len) &&
                !containsIgnoreCaseAscii(sc.sceneId, query + start, len)) {
                return false;
            }
        }
        return true;
    }

    // Rows of the SEARCH_MENU list. Every query word must match the scene's search key, in any order
    // ("bed oare" finds "OARE Bed ..."): words shorter than 4 characters must start a word of the name,
    // file id or pack ("ffm" no longer hits "XFffmistress"), gender codes match their exact f/m count ("ffm" =
    // "MFF"), longer words may occur anywhere ("mist" -> "Mistress"), and bj/hj/fj/tj/cg/rcg/gb also match their
    // long forms. If expandedIdx is the first scene of an ordered sequence, the whole sequence follows it in order
    // whatever the filters, and its other scenes are not listed anywhere else. outMatched receives the number of
    // scenes that pass the filters (each once, however the list is unfolded).
    static std::vector<const SceneEntryView*> filterScenes(const UiViewState& st,
                                                           SceneCategory cat,
                                                           int packIdx,
                                                           const char* query = nullptr,
                                                           int queryLen = 0,
                                                           SceneStage stage = SceneStage::ALL,
                                                           int expandedIdx = -1,
                                                           int* outMatched = nullptr) {
        if (outMatched != nullptr) *outMatched = 0;
        std::vector<const SceneEntryView*> out;
        if (!st.allScenes || st.allScenes->empty()) return out;
        const std::vector<SceneEntryView>& all = *st.allScenes;
        const int n = static_cast<int>(all.size());
        const uint32_t bit = (cat == SceneCategory::ALL) ? 0u : (1u << static_cast<uint8_t>(cat));
        const int targetActors = (cat == SceneCategory::SOLO) ? 1 : (st.sceneActive ? st.actorCount : 0);
        const bool hasQuery = (query != nullptr && queryLen > 0);
        scene_search::QueryWord words[scene_search::kMaxQueryWords];
        const int nWords = hasQuery ? scene_search::parseQuery(query, queryLen, words, scene_search::kMaxQueryWords)
                                    : 0;
        const bool expand = (expandedIdx >= 0 && expandedIdx < n &&
                             all[static_cast<size_t>(expandedIdx)].stage == SceneStage::FIRST);

        out.reserve((packIdx > 0 || hasQuery || stage != SceneStage::ALL) ? 256 : std::min<size_t>(all.size(), 4096));
        for (int i = 0; i < n; ++i) {
            const SceneEntryView& sc = all[static_cast<size_t>(i)];
            if (packIdx > 0 && sc.packIndex != packIdx) continue;
            if (cat == SceneCategory::SOLO) {
                if (sc.actorCount != 1) continue;
            } else {
                if (targetActors > 0 && sc.actorCount != targetActors) continue;
                if (bit != 0u && (sc.categoryMask & bit) == 0u) continue;
            }
            if (stage != SceneStage::ALL && sc.stage != stage) continue;
            if (hasQuery) {
                const bool ok = sc.searchKey.empty() ? matchesAllWordsPlain(sc, query, queryLen)
                                                     : scene_search::matchesAll(sc.searchKey, words, nWords);
                if (!ok) continue;
            }
            if (outMatched != nullptr) ++*outMatched;
            if (expand && i != expandedIdx && sc.seqHeadIdx == expandedIdx) continue;  // listed under its first scene
            out.push_back(&sc);
            if (expand && i == expandedIdx) {
                int guard = 0;
                for (int j = sc.seqNextIdx; j >= 0 && j < n && guard < 255;
                     j = all[static_cast<size_t>(j)].seqNextIdx, ++guard) {
                    out.push_back(&all[static_cast<size_t>(j)]);
                }
            }
        }
        return out;
    }

    // Is this row one of the scenes listed under an expanded sequence head?
    static bool isSequenceChildRow(const UiViewState& st, const SceneEntryView& sc, int expandedIdx) {
        if (expandedIdx < 0 || !st.allScenes || expandedIdx >= static_cast<int>(st.allScenes->size())) return false;
        return sc.seqHeadIdx == expandedIdx && &sc != &(*st.allScenes)[static_cast<size_t>(expandedIdx)];
    }

    std::vector<const SceneEntryView*> filterSearchRowsLocked() const {
        return filterScenes(view_, searchCategory_, searchPackIdx_, searchQuery_, searchQueryLen_,
                            searchStage_, searchExpandedIdx_);
    }

    void resetSearchListLocked() {
        cursor_       = 0;
        scroll_       = 0;
        searchCursor_ = 0;
        searchScroll_ = 0;
    }

    // R / Shift+R: All stages -> First -> Middle -> Endings of ordered sequences.
    void cycleSearchStageLocked(int dir) {
        constexpr int nStages = static_cast<int>(SceneStage::COUNT);
        searchStage_       = static_cast<SceneStage>((static_cast<int>(searchStage_) + dir + nStages) % nStages);
        searchExpandedIdx_ = -1;
        resetSearchListLocked();
    }

    // X: on the first scene of a sequence, list the whole sequence in order under it; on it again (or on one of the
    // listed scenes) fold it back. One sequence is expanded at a time.
    void toggleSearchExpandLocked() {
        const auto rows = filterSearchRowsLocked();
        const int total = static_cast<int>(rows.size());
        if (!view_.allScenes || cursor_ < 0 || cursor_ >= total) return;
        const SceneEntryView* base = view_.allScenes->data();
        const SceneEntryView& sc   = *rows[static_cast<size_t>(cursor_)];
        const int idx = static_cast<int>(&sc - base);

        int focusIdx = -1;  // allScenes index whose row gets the cursor afterwards
        int showRows = 1;   // rows from it that should be visible
        if (searchExpandedIdx_ >= 0 && (idx == searchExpandedIdx_ || isSequenceChildRow(view_, sc, searchExpandedIdx_))) {
            focusIdx           = searchExpandedIdx_;
            searchExpandedIdx_ = -1;
        } else if (sc.stage == SceneStage::FIRST && sc.seqNextIdx >= 0) {
            searchExpandedIdx_ = idx;
            focusIdx           = idx;
            showRows           = std::max(1, sc.seqLen);
        } else {
            return;
        }

        const auto after = filterSearchRowsLocked();
        const int newTotal = static_cast<int>(after.size());
        for (int r = 0; r < newTotal; ++r) {
            if (after[static_cast<size_t>(r)] == base + focusIdx) {
                cursor_ = r;
                break;
            }
        }
        clampScroll(cursor_, scroll_, newTotal);
        // Bring the whole sequence into view while keeping its first scene visible.
        const int lastRow = cursor_ + showRows - 1;
        if (lastRow >= scroll_ + kMaxVisibleRows) {
            scroll_ = std::min(cursor_, lastRow - kMaxVisibleRows + 1);
            clampScroll(cursor_, scroll_, newTotal);
        }
        searchCursor_ = cursor_;
        searchScroll_ = scroll_;
    }

    void setSearchTypingLocked(bool typing) {
        searchTyping_ = typing;
        searchTypingAtomic_.store(typing, std::memory_order_relaxed);
    }

    void setRenamingSavedLocked(bool renaming) {
        renamingSaved_ = renaming;
        renamingSavedAtomic_.store(renaming, std::memory_order_relaxed);
    }

    void updateHighlightedActorLocked() {
        int hi = -1;
        if (view_.sceneActive && !view_.actors.empty()) {
            const int n = static_cast<int>(view_.actors.size());
            if (panel_ == UiPanel::APPEARANCE_MENU || panel_ == UiPanel::BODY_MORPH_MENU) {
                hi = std::clamp(appTargetIdx_, 0, n - 1);
            } else if (panel_ == UiPanel::ACTORS_MENU) {
                hi = std::clamp(actorsMenuTargetIdx_, 0, n - 1);
            } else if (panel_ == UiPanel::ALIGN_MENU) {
                hi = (alignActorIdx_ > 0) ? std::clamp(alignActorIdx_ - 1, 0, n - 1) : -1;
            } else if (panel_ == UiPanel::PHOTO_STUDIO_MENU && photoStudioTab_ == 0) {
                hi = std::clamp(photoActorIdx_, 0, n - 1);
            }
        }
        highlightedActorIdx_.store(hi, std::memory_order_relaxed);
    }

    void leaveSearchPanelLocked() {
        if (panel_ == UiPanel::SEARCH_MENU) {
            searchCursor_ = cursor_;
            searchScroll_ = scroll_;
        }
        setSearchTypingLocked(false);
    }

    void clearSearchQueryLocked() {
        searchQuery_[0] = '\0';
        searchQueryLen_ = 0;
        cursor_         = 0;
        scroll_         = 0;
        searchCursor_   = 0;
        searchScroll_   = 0;
    }

    void setPanelLocked(UiPanel p) {
        leaveSearchPanelLocked();
        setRenamingSavedLocked(false);
        panel_ = p;
        if (p == UiPanel::SEARCH_MENU) {
            cursor_ = searchCursor_;
            scroll_ = searchScroll_;
            const auto filtered = filterSearchRowsLocked();
            clampScroll(cursor_, scroll_, static_cast<int>(filtered.size()));
            searchCursor_ = cursor_;
            searchScroll_ = scroll_;
        } else {
            cursor_ = 0;
            scroll_ = 0;
        }
        if (p == UiPanel::ALIGN_MENU) {
            const int maxTarget = static_cast<int>(view_.alignSlots.size());
            if (alignActorIdx_ < 0 || alignActorIdx_ > maxTarget) {
                alignActorIdx_ = 0;
            }
        }
        if (p == UiPanel::APPEARANCE_MENU || p == UiPanel::BODY_MORPH_MENU) {
            const int targetCount = (view_.sceneActive && !view_.actors.empty())
                                        ? static_cast<int>(view_.actors.size())
                                        : 2;
            appTargetIdx_ = std::clamp(appTargetIdx_, 0, std::max(0, targetCount - 1));
            const int nPresets = static_cast<int>(view_.appearancePresets.size());
            selectedPresetIdx_ = (nPresets > 0) ? std::clamp(selectedPresetIdx_, 0, nPresets - 1) : 0;
        }
        if (p == UiPanel::ACTORS_MENU) {
            const int nActors = static_cast<int>(view_.actors.size());
            actorsMenuTargetIdx_ = (nActors > 0) ? std::clamp(actorsMenuTargetIdx_, 0, nActors - 1) : 0;
            const int nSaved = static_cast<int>(view_.savedChars.size());
            selectedSavedIdx_ = (nSaved > 0) ? std::clamp(selectedSavedIdx_, 0, nSaved - 1) : 0;
            const int nCast = static_cast<int>(view_.castPresets.size());
            selectedCastPresetIdx_ = (nCast > 0) ? std::clamp(selectedCastPresetIdx_, 0, nCast - 1) : 0;
        }
        updateHighlightedActorLocked();
    }

    // ---- Input Handlers (called with stateMtx_ held) ----
    void handleStartMenuInputLocked(bool up, bool down, bool left, bool right, bool select) {
        constexpr int kCount = 12;
        stepCursor(cursor_, scroll_, kCount, up, down);

        if (cursor_ == 0) {  // Cast Preset selector & quick-start (at the very top)
            const int castCount = static_cast<int>(view_.castPresets.size());
            if (castCount > 0) {
                selectedCastPresetIdx_ = std::clamp(selectedCastPresetIdx_, 0, castCount - 1);
                if (left || right) {
                    selectedCastPresetIdx_ = (selectedCastPresetIdx_ + (right ? +1 : -1) + castCount) % castCount;
                } else if (select) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::START_CAST_PRESET;
                    cmd.intValue = selectedCastPresetIdx_;
                    pushCommand(std::move(cmd));
                }
            }
            return;
        }

        if (!select) return;

        switch (cursor_) {
            case 1:
                pushCommand({UiCommandType::START_2P_SCENE});
                break;
            case 2:
                pushCommand({UiCommandType::START_3P_SCENE});
                break;
            case 3:
                pushCommand({UiCommandType::START_1P_SOLO});
                break;
            case 4:
                setPanelLocked(UiPanel::SEARCH_MENU);
                break;
            case 5:
                pushCommand({UiCommandType::SCAN_FURNITURE});
                setPanelLocked(UiPanel::FURNITURE_MENU);
                break;
            case 6:
                setPanelLocked(UiPanel::APPEARANCE_MENU);
                break;
            case 7:
                setPanelLocked(UiPanel::ACTORS_MENU);
                break;
            case 8:
                setPanelLocked(UiPanel::LIVING_WORLD_MENU);
                break;
            case 9:
                setPanelLocked(UiPanel::SETTINGS_MENU);
                break;
            case 10:
                setPanelLocked(UiPanel::KEYBINDS_MENU);
                break;
            case 11:
                pushCommand({UiCommandType::DUMP_SKELETON});
                break;
            default:
                break;
        }
    }

    // KEYBINDS_MENU: Enter on a key row -> capture mode; last row resets all to defaults.
    void handleKeybindsMenuInputLocked(bool up, bool down, bool select, bool shiftDown) {
        const int total = kKeybindCount + 1;  // +1 = "reset to defaults" row
        const int secs[2] = {0, kKeybindCount};
        stepCursorSection(cursor_, scroll_, total, up, down, shiftDown, secs, 2);
        if (!select) return;

        if (cursor_ < kKeybindCount) {
            rebindCapture_ = cursor_;  // next key press (via onKey) becomes the new bind
            return;
        }

        // Reset-to-defaults row
        OStimConfig def;
        for (int i = 0; i < kKeybindCount; ++i) {
            view_.settings.*(keybindRows()[i].field) = def.*(keybindRows()[i].field);
        }
        pushSaveConfigLocked();
    }

    // Must be called with stateMtx_ held; pushCommand locks a different mutex (cmdMtx_).
    void pushSaveConfigLocked() {
        UiCommand cmd;
        cmd.type          = UiCommandType::SAVE_CONFIG;
        cmd.configPayload = view_.settings;
        pushCommand(std::move(cmd));
    }

    void handleSceneMenuInputLocked(bool up, bool down, bool left, bool right, bool select, bool shiftDown) {
        const int  navCount      = static_cast<int>(view_.navItems.size());
        const bool compactActive = sceneMenuCompact_ && navCount > 0;
        const int  total         = compactActive ? navCount : (navCount + kSceneQuickActionCount);
        if (!compactActive && navCount > 0) {
            const int secs[2] = {0, navCount};
            stepCursorSection(cursor_, scroll_, total, up, down, shiftDown, secs, 2);
        } else {
            stepCursor(cursor_, scroll_, total, up, down);
        }

        if (cursor_ < navCount) {
            if (select) {
                const NavItemView& nav = view_.navItems[static_cast<size_t>(cursor_)];
                if (isBackNavItem(nav)) {
                    preferBackNavOnNextScene_ = true;
                    lastBackNavIcon_          = nav.iconPath;
                } else {
                    preferBackNavOnNextScene_ = false;
                    lastBackNavIcon_.clear();
                }
                UiCommand cmd;
                cmd.type   = UiCommandType::NAVIGATE_SCENE;
                cmd.strArg = nav.destinationId;
                pushCommand(std::move(cmd));
            }
            return;
        }

        const int actionIdx = cursor_ - navCount;
        if (actionIdx == 0) {  // Скорость +/-
            if (left)            pushCommand({UiCommandType::SPEED_DELTA, -1});
            else if (right || select) pushCommand({UiCommandType::SPEED_DELTA, +1});
            return;
        }
        if (actionIdx == 5) {  // Поменять роли (все N! перестановок)
            if (left || right || select) {
                UiCommand cmd{};
                cmd.type     = UiCommandType::SWAP_ROLES;
                cmd.intValue = left ? -1 : +1;
                pushCommand(std::move(cmd));
            }
            return;
        }
        if (actionIdx == 7 && (left || right)) {
            UiCommand cmd{};
            cmd.type     = UiCommandType::TOGGLE_CINEMATIC_CAM;
            cmd.intValue = left ? -1 : +1;
            pushCommand(std::move(cmd));
            return;
        }

        if (!select) return;
        switch (actionIdx) {
            case 1: setPanelLocked(UiPanel::ACTORS_MENU); break;
            case 2: pushCommand({UiCommandType::TOGGLE_UNDRESS}); break;
            case 3: pushCommand({UiCommandType::CLEAN_ACTORS}); break;
            case 4: setPanelLocked(UiPanel::APPEARANCE_MENU); break;
            case 6: pushCommand({UiCommandType::TOGGLE_FREECAM}); break;
            case 7: pushCommand({UiCommandType::TOGGLE_CINEMATIC_CAM}); break;
            case 8: setPanelLocked(UiPanel::PHOTO_STUDIO_MENU); break;
            case 9: setPanelLocked(UiPanel::ALIGN_MENU); break;
            case 10: setPanelLocked(UiPanel::SEARCH_MENU); break;
            case 11:
                pushCommand({UiCommandType::SCAN_FURNITURE});
                setPanelLocked(UiPanel::FURNITURE_MENU);
                break;
            case 12: pushCommand({UiCommandType::TOGGLE_AUTOMODE}); break;
            case 13: setPanelLocked(UiPanel::LIVING_WORLD_MENU); break;
            case 14: setPanelLocked(UiPanel::SETTINGS_MENU); break;
            case 15: setPanelLocked(UiPanel::KEYBINDS_MENU); break;
            case 16:
                pushCommand({UiCommandType::END_SCENE});
                panel_ = UiPanel::NONE;
                updateHighlightedActorLocked();
                break;
            default:
                break;
        }
    }

    void handlePhotoStudioMenuInputLocked(bool up, bool down, bool left, bool right, bool select,
                                          bool tabPrev, bool tabNext, bool shiftDown) {
        if (tabPrev || tabNext) {
            photoStudioTab_ = (photoStudioTab_ + (tabNext ? 1 : 1)) % 2;
            cursor_ = 0;
            scroll_ = 0;
            updateHighlightedActorLocked();
            return;
        }
        const int dir = right ? +1 : (left ? -1 : 0);
        const int actorCount = std::max(1, static_cast<int>(view_.actors.size()));
        photoActorIdx_ = std::clamp(photoActorIdx_, 0, actorCount - 1);
        photoLightSlot_ = std::clamp(photoLightSlot_, 0, 2);

        if (photoStudioTab_ == 0) {
            // Tab 0: PhotoMode (Freeze-Frame, Step, Roll, DoF, Facial Override)
            constexpr int kRows = 11;
            const int secs[3] = {0, 3, 8};
            stepCursorSection(cursor_, scroll_, kRows, up, down, shiftDown, secs, 3);
            if (dir == 0 && !select) return;

            switch (cursor_) {
                case 0:  // Freeze-Frame toggle
                    pushCommand({UiCommandType::TOGGLE_PHOTOMODE});
                    break;
                case 1:  // Frame Step (-0.05s / +0.05s)
                    if (dir != 0 || select) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::PHOTO_STEP_FRAME;
                        cmd.floatArg = (dir < 0) ? -0.05f : +0.05f;
                        pushCommand(std::move(cmd));
                    }
                    break;
                case 2: {  // Camera Roll (Dutch Angle)
                    UiCommand cmd{};
                    cmd.type = UiCommandType::PHOTO_ADJUST_ROLL;
                    if (select && dir == 0) {
                        cmd.boolValue = true;  // Enter resets roll to 0°
                    } else {
                        cmd.floatArg = static_cast<float>(dir) * std::clamp(view_.settings.photoModeRollStepDeg, 1.0f, 15.0f);
                    }
                    pushCommand(std::move(cmd));
                    break;
                }
                case 3: {  // Depth of Field On/Off
                    UiCommand cmd{};
                    cmd.type   = UiCommandType::PHOTO_SET_DOF;
                    cmd.subArg = 0;
                    pushCommand(std::move(cmd));
                    break;
                }
                case 4: {  // DoF Auto-Focus On/Off
                    UiCommand cmd{};
                    cmd.type   = UiCommandType::PHOTO_SET_DOF;
                    cmd.subArg = 1;
                    pushCommand(std::move(cmd));
                    break;
                }
                case 5: {  // Focus Distance (manual adjust)
                    if (dir != 0) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::PHOTO_SET_DOF;
                        cmd.subArg   = 2;
                        cmd.floatArg = static_cast<float>(dir) * 0.15f;
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                case 6: {  // DoF Blur Strength
                    if (dir != 0) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::PHOTO_SET_DOF;
                        cmd.subArg   = 3;
                        cmd.floatArg = static_cast<float>(dir) * 0.05f;
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                case 7: {  // DoF in Cinematic Director
                    UiCommand cmd{};
                    cmd.type   = UiCommandType::PHOTO_SET_DOF;
                    cmd.subArg = 4;
                    pushCommand(std::move(cmd));
                    break;
                }
                case 8: {  // Facial Override Target Actor
                    const int d = (dir != 0) ? dir : +1;
                    photoActorIdx_ = (photoActorIdx_ + d + actorCount) % actorCount;
                    updateHighlightedActorLocked();
                    break;
                }
                case 9: {  // Manual Facial Expression Preset
                    UiCommand cmd{};
                    cmd.type   = UiCommandType::PHOTO_SET_FACIAL;
                    cmd.intArg = photoActorIdx_;
                    cmd.subArg = (dir != 0) ? dir : +1;
                    pushCommand(std::move(cmd));
                    break;
                }
                case 10:  // Reset Roll & Facial Overrides
                    if (select) {
                        pushCommand({UiCommandType::PHOTO_RESET_ALL});
                    }
                    break;
                default:
                    break;
            }
        } else {
            // Tab 1: Studio Lighting (AutoLight Rig + 3 Custom Placeable Lights)
            constexpr int kRows = 12;
            const int secs[2] = {0, 6};
            stepCursorSection(cursor_, scroll_, kRows, up, down, shiftDown, secs, 2);
            if (dir == 0 && !select) return;

            switch (cursor_) {
                case 0: {  // AutoLight Mode (Off / Auto / Always On)
                    UiCommand cmd{};
                    cmd.type   = UiCommandType::LIGHT_SET_AUTO;
                    cmd.subArg = 0;
                    cmd.intArg = (dir != 0) ? dir : +1;
                    pushCommand(std::move(cmd));
                    break;
                }
                case 1: {  // Color Temperature / Aesthetic Preset
                    UiCommand cmd{};
                    cmd.type   = UiCommandType::LIGHT_SET_AUTO;
                    cmd.subArg = 1;
                    cmd.intArg = (dir != 0) ? dir : +1;
                    pushCommand(std::move(cmd));
                    break;
                }
                case 2: {  // AutoLight Brightness
                    if (dir != 0) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::LIGHT_SET_AUTO;
                        cmd.subArg   = 2;
                        cmd.floatArg = static_cast<float>(dir) * 0.15f;
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                case 3: {  // AutoLight Range
                    if (dir != 0) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::LIGHT_SET_AUTO;
                        cmd.subArg   = 3;
                        cmd.floatArg = static_cast<float>(dir) * 0.5f;
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                case 4: {  // Rim Light Strength
                    if (dir != 0) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::LIGHT_SET_AUTO;
                        cmd.subArg   = 4;
                        cmd.floatArg = static_cast<float>(dir) * 0.10f;
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                case 5: {  // Intimate / Scene Fill Toggle
                    UiCommand cmd{};
                    cmd.type   = UiCommandType::LIGHT_SET_AUTO;
                    cmd.subArg = 5;
                    pushCommand(std::move(cmd));
                    break;
                }
                case 6: {  // Custom Light Slot (1..3): Left/Right selects slot, Enter toggles ON/OFF
                    if (dir != 0) {
                        photoLightSlot_ = (photoLightSlot_ + dir + 3) % 3;
                    } else if (select) {
                        UiCommand cmd{};
                        cmd.type   = UiCommandType::LIGHT_CUSTOM_OP;
                        cmd.intArg = photoLightSlot_;
                        cmd.subArg = 0;  // toggle
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                case 7: {  // Place Selected Custom Light at Camera
                    if (select) {
                        UiCommand cmd{};
                        cmd.type   = UiCommandType::LIGHT_CUSTOM_OP;
                        cmd.intArg = photoLightSlot_;
                        cmd.subArg = 1;  // place at camera
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                case 8: {  // Snap Selected Light to Face (Enter/Left) or Scene Center (Right)
                    UiCommand cmd{};
                    cmd.type   = UiCommandType::LIGHT_CUSTOM_OP;
                    cmd.intArg = photoLightSlot_;
                    cmd.subArg = (right) ? 3 : 2;  // 2=face, 3=center
                    pushCommand(std::move(cmd));
                    break;
                }
                case 9: {  // Selected Light Color Preset
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::LIGHT_CUSTOM_OP;
                    cmd.intArg   = photoLightSlot_;
                    cmd.subArg   = 4;
                    cmd.intValue = (dir != 0) ? dir : +1;
                    pushCommand(std::move(cmd));
                    break;
                }
                case 10: {  // Selected Light Brightness & Range (Left/Right brightness; Shift+Left/Right range)
                    if (dir != 0) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::LIGHT_CUSTOM_OP;
                        cmd.intArg   = photoLightSlot_;
                        cmd.subArg   = shiftDown ? 6 : 5;
                        cmd.floatArg = static_cast<float>(dir) * (shiftDown ? 0.5f : 0.2f);
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                case 11: {  // Reset All Custom Lights
                    if (select) {
                        UiCommand cmd{};
                        cmd.type   = UiCommandType::LIGHT_CUSTOM_OP;
                        cmd.intArg = 0;
                        cmd.subArg = 7;
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                default:
                    break;
            }
        }
    }

    void handleAlignMenuInputLocked(bool up, bool down, bool left, bool right, bool select, bool shiftDown) {
        // Target 0 = All Actors (Whole Scene): 0=Target, 1=Step, 2=X, 3=Y, 4=Z, 5=Rot, 6=Reset Scene
        // Target 1..N = Actor 0..N-1:          0=Target, 1=Step, 2=X, 3=Y, 4=Z, 5=Rot, 6=Scale, 7=SoS Bend, 8=Reset, 9=Save
        const int actorCount  = std::max(1, static_cast<int>(view_.alignSlots.size()));
        const int targetCount = actorCount + 1;  // 0 = Whole Scene, 1..actorCount = per-actor
        alignActorIdx_ = std::clamp(alignActorIdx_, 0, targetCount - 1);
        alignStepIdx_  = std::clamp(alignStepIdx_, 0, kAlignStepCount - 1);

        const bool wholeScene = (alignActorIdx_ == 0);
        const int kCount      = wholeScene ? 7 : 10;
        const int secs[2]     = {0, wholeScene ? 6 : 8};
        stepCursorSection(cursor_, scroll_, kCount, up, down, shiftDown, secs, 2);

        const int dir = right ? +1 : (left ? -1 : 0);

        if (cursor_ == 0 && (dir != 0 || select)) {
            const int d = (dir != 0) ? dir : +1;
            alignActorIdx_ = (alignActorIdx_ + d + targetCount) % targetCount;
            const int newCount = (alignActorIdx_ == 0) ? 7 : 10;
            if (cursor_ >= newCount) cursor_ = newCount - 1;
            updateHighlightedActorLocked();
        } else if (cursor_ == 1 && (dir != 0 || select)) {
            const int d = (dir != 0) ? dir : +1;
            alignStepIdx_ = (alignStepIdx_ + d + kAlignStepCount) % kAlignStepCount;
        } else if (wholeScene) {
            if (cursor_ >= 2 && cursor_ <= 5 && dir != 0) {
                const int axis = cursor_ - 2;  // 0=Left/Right, 1=Fwd/Back, 2=Up/Down, 3=Rot
                float step = (axis == 3) ? kAlignRotSteps[alignStepIdx_] : kAlignPosSteps[alignStepIdx_];
                if (shiftDown) step *= (axis == 3) ? 2.0f : 5.0f;
                UiCommand cmd;
                cmd.type     = UiCommandType::SCENE_SHIFT;
                cmd.subArg   = axis;
                cmd.floatArg = step * static_cast<float>(dir);
                pushCommand(std::move(cmd));
            } else if (cursor_ == 6 && select) {
                pushCommand({UiCommandType::SCENE_SHIFT_RESET});
            }
        } else {
            const int slot = alignActorIdx_ - 1;
            if (cursor_ >= 2 && cursor_ <= 6 && dir != 0) {
                const int axis = cursor_ - 2;  // 0=X,1=Y,2=Z,3=Rot,4=Scale
                float step = kAlignPosSteps[alignStepIdx_];
                if (axis == 3) step = kAlignRotSteps[alignStepIdx_];
                if (axis == 4) step = kAlignSclSteps[alignStepIdx_];
                if (shiftDown) step *= (axis == 3 || axis == 4) ? 2.0f : 5.0f;
                UiCommand cmd;
                cmd.type     = UiCommandType::ALIGN_ADJUST;
                cmd.intArg   = slot;
                cmd.subArg   = axis;
                cmd.floatArg = step * static_cast<float>(dir);
                pushCommand(std::move(cmd));
            } else if (cursor_ == 7 && dir != 0) {
                UiCommand cmd;
                cmd.type     = UiCommandType::ALIGN_ADJUST;
                cmd.intArg   = slot;
                cmd.subArg   = 5;  // 5=SoS Bend (step 1, range -10..+9)
                cmd.floatArg = static_cast<float>(dir);
                pushCommand(std::move(cmd));
            } else if (cursor_ == 8 && select) {
                pushCommand({UiCommandType::ALIGN_RESET, slot});
            } else if (cursor_ == 9 && select) {
                pushCommand({UiCommandType::ALIGN_SAVE});
            }
        }
    }

    void handleSearchTypingKeyLocked(DWORD vk) {
        if (vk == VK_ESCAPE || vk == VK_RETURN) {
            setSearchTypingLocked(false);
            return;
        }

        if (vk == VK_DELETE) {
            if (searchQueryLen_ > 0) {
                clearSearchQueryLocked();
            }
            return;
        }

        if (vk == VK_BACK) {
            const bool ctrlDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            if (ctrlDown) {
                if (searchQueryLen_ > 0) {
                    clearSearchQueryLocked();
                }
            } else if (searchQueryLen_ > 0) {
                --searchQueryLen_;
                searchQuery_[searchQueryLen_] = '\0';
                cursor_       = 0;
                scroll_       = 0;
                searchCursor_ = 0;
                searchScroll_ = 0;
            }
            return;
        }

        // Allow scrolling filtered results even while typing
        if (vk == VK_UP || vk == VK_DOWN || vk == VK_PRIOR || vk == VK_NEXT) {
            const auto filtered = filterSearchRowsLocked();
            const int total = static_cast<int>(filtered.size());
            if (total > 0) {
                if (vk == VK_PRIOR) {
                    cursor_ = std::max(0, cursor_ - kMaxVisibleRows);
                    scroll_ = std::max(0, scroll_ - kMaxVisibleRows);
                    clampScroll(cursor_, scroll_, total);
                } else if (vk == VK_NEXT) {
                    cursor_ = std::min(total - 1, cursor_ + kMaxVisibleRows);
                    scroll_ = std::min(std::max(0, total - kMaxVisibleRows), scroll_ + kMaxVisibleRows);
                    clampScroll(cursor_, scroll_, total);
                } else {
                    stepCursor(cursor_, scroll_, total, vk == VK_UP, vk == VK_DOWN);
                }
            } else {
                cursor_ = 0;
                scroll_ = 0;
            }
            searchCursor_ = cursor_;
            searchScroll_ = scroll_;
            return;
        }

        // Map printable ASCII: A-Z, 0-9, space, '-', '_'
        char ch = 0;
        if (vk >= 'A' && vk <= 'Z') {
            ch = static_cast<char>(vk - 'A' + 'a');
        } else if (vk >= '0' && vk <= '9') {
            ch = static_cast<char>(vk);
        } else if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
            ch = static_cast<char>('0' + (vk - VK_NUMPAD0));
        } else if (vk == VK_SPACE) {
            ch = ' ';
        } else if (vk == VK_OEM_MINUS) {
            const bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            ch = shiftDown ? '_' : '-';
        } else if (vk == VK_SUBTRACT) {
            ch = '-';
        }

        if (ch != 0 && searchQueryLen_ < kSearchQueryMaxLen) {
            searchQuery_[searchQueryLen_++] = ch;
            searchQuery_[searchQueryLen_]   = '\0';
            cursor_       = 0;
            scroll_       = 0;
            searchCursor_ = 0;
            searchScroll_ = 0;
        }
    }

    void handleSearchMenuInputLocked(bool up, bool down, bool left, bool right, bool select,
                                     bool packPrev, bool packNext,
                                     bool pageUp, bool pageDown, bool jumpHome, bool jumpEnd) {
        if (packPrev || packNext) {
            const int nPacks = view_.availablePacks ? static_cast<int>(view_.availablePacks->size()) : 1;
            if (nPacks > 1) {
                searchPackIdx_     = (searchPackIdx_ + (packNext ? 1 : -1) + nPacks) % nPacks;
                searchExpandedIdx_ = -1;
                resetSearchListLocked();
            }
            return;
        }

        if (left || right) {
            constexpr int nCat = static_cast<int>(SceneCategory::COUNT);
            int cur = static_cast<int>(searchCategory_);
            cur = (cur + (right ? 1 : -1) + nCat) % nCat;
            searchCategory_    = static_cast<SceneCategory>(cur);
            searchExpandedIdx_ = -1;
            resetSearchListLocked();
            return;
        }

        const auto filtered = filterSearchRowsLocked();
        const int total = static_cast<int>(filtered.size());

        if (total > 0) {
            if (jumpHome) {
                cursor_ = 0;
                scroll_ = 0;
            } else if (jumpEnd) {
                cursor_ = total - 1;
                clampScroll(cursor_, scroll_, total);
            } else if (pageUp) {
                cursor_ = std::max(0, cursor_ - kMaxVisibleRows);
                scroll_ = std::max(0, scroll_ - kMaxVisibleRows);
                clampScroll(cursor_, scroll_, total);
            } else if (pageDown) {
                cursor_ = std::min(total - 1, cursor_ + kMaxVisibleRows);
                scroll_ = std::min(std::max(0, total - kMaxVisibleRows), scroll_ + kMaxVisibleRows);
                clampScroll(cursor_, scroll_, total);
            } else {
                stepCursor(cursor_, scroll_, total, up, down);
            }
        } else {
            cursor_ = 0;
            scroll_ = 0;
        }
        searchCursor_ = cursor_;
        searchScroll_ = scroll_;

        if (select && cursor_ >= 0 && cursor_ < total) {
            UiCommand cmd;
            cmd.type   = UiCommandType::JUMP_TO_SCENE;
            cmd.strArg = filtered[static_cast<size_t>(cursor_)]->sceneId;
            pushCommand(std::move(cmd));
            if (view_.sceneActive) {
                setPanelLocked(UiPanel::SCENE_MENU);
            }
            // When idle, stay in SEARCH_MENU until setViewState observes sceneActive==true
            // (so missing-NPC toasts don't drop the user into an empty SCENE_MENU).
        }
    }

    void handleFurnitureMenuInputLocked(bool up, bool down, bool select) {
        // Row 0: Ground, Rows 1..N: nearbyFurniture, Last row: Rescan
        const int nFurn = static_cast<int>(view_.nearbyFurniture.size());
        const int total = nFurn + 2;
        stepCursor(cursor_, scroll_, total, up, down);

        if (!select) return;
        if (cursor_ == 0) {
            pushCommand({UiCommandType::SELECT_FURNITURE, -1});
            panel_ = view_.sceneActive ? UiPanel::SCENE_MENU : UiPanel::HUD_ONLY;
        } else if (cursor_ <= nFurn) {
            const int spotIdx = view_.nearbyFurniture[static_cast<size_t>(cursor_ - 1)].spotIndex;
            pushCommand({UiCommandType::SELECT_FURNITURE, spotIdx});
            panel_ = view_.sceneActive ? UiPanel::SCENE_MENU : UiPanel::HUD_ONLY;
        } else {
            pushCommand({UiCommandType::SCAN_FURNITURE});
        }
    }

    void handleSettingsMenuInputLocked(bool up, bool down, bool left, bool right, bool select,
                                       bool tabPrev, bool tabNext, bool shiftDown) {
        if (tabPrev || tabNext) {
            constexpr int nTabs = static_cast<int>(SettingsTab::COUNT);
            int cur = static_cast<int>(settingsTab_);
            cur = (cur + (tabNext ? 1 : -1) + nTabs) % nTabs;
            settingsTab_ = static_cast<SettingsTab>(cur);
            cursor_ = 0;
            scroll_ = 0;
            return;
        }

        int itemCount = 0;
        const SettingItemDesc* items = settingsTabItems(settingsTab_, itemCount);
        const int totalRows = itemCount + 2;  // +2 footer actions: Save INI, Reset Defaults

        const int secs[2] = {0, itemCount};
        stepCursorSection(cursor_, scroll_, totalRows, up, down, shiftDown, secs, 2);
        const int dir = right ? +1 : (left ? -1 : 0);
        if (dir == 0 && !select) return;

        OStimConfig& c = view_.settings;

        if (cursor_ == itemCount) {
            if (select) {
                pushSaveConfigLocked();
            }
            return;
        }
        if (cursor_ == itemCount + 1) {
            if (select) {
                c.resetGameplayDefaults();
                i18n::applyConfigLanguage(c.language);
                pushSaveConfigLocked();
            }
            return;
        }

        if (cursor_ < 0 || cursor_ >= itemCount) return;
        const SettingItemDesc& desc = items[cursor_];

        if (desc.kind == SettingKind::Language) {
            const int curOpt  = i18n::configCodeToOptionIndex(c.language);
            const int d       = (dir != 0) ? dir : +1;
            const int nextOpt = (curOpt + d + i18n::kLangOptionCount) % i18n::kLangOptionCount;
            std::snprintf(c.language, sizeof(c.language), "%s", i18n::optionIndexToConfigCode(nextOpt));
            i18n::applyConfigLanguage(c.language);
            pushSaveConfigLocked();
            return;
        } else if (desc.kind == SettingKind::VsuMode && desc.iField != nullptr) {
            const int d = (dir != 0) ? dir : +1;
            int curVal = std::clamp(c.*(desc.iField), 0, 2);
            c.*(desc.iField) = (curVal + d + 3) % 3;
        } else if (desc.kind == SettingKind::Bool && desc.bField != nullptr) {
            c.*(desc.bField) = !(c.*(desc.bField));
        } else if ((desc.kind == SettingKind::IntCount || desc.kind == SettingKind::IntDollars ||
                    desc.kind == SettingKind::AftercareEnum) && desc.iField != nullptr) {
            const int d = (dir != 0) ? dir : +1;
            const int stepI = std::max(1, static_cast<int>(std::lround(desc.step)));
            const int loI   = static_cast<int>(std::lround(desc.minVal));
            const int hiI   = static_cast<int>(std::lround(desc.maxVal));
            int curI = c.*(desc.iField);
            if (desc.kind == SettingKind::AftercareEnum) {
                const int range = hiI - loI + 1;
                curI = loI + (((curI - loI + d) % range + range) % range);
            } else {
                curI = std::clamp(curI + stepI * d, loI, hiI);
            }
            c.*(desc.iField) = curI;
        } else if (desc.fField != nullptr) {
            const int d = (dir != 0) ? dir : +1;
            const float nextVal = std::clamp(c.*(desc.fField) + desc.step * static_cast<float>(d),
                                             desc.minVal, desc.maxVal);
            // Snap cleanly to step increments to avoid floating-point drift (e.g. 0.30000004)
            const float snapped = std::round((nextVal - desc.minVal) / desc.step) * desc.step + desc.minVal;
            c.*(desc.fField) = std::clamp(snapped, desc.minVal, desc.maxVal);
        } else {
            return;
        }

        UiCommand cmd;
        cmd.type          = UiCommandType::APPLY_SETTINGS;
        cmd.configPayload = c;
        pushCommand(std::move(cmd));
    }

    // ---- LIVING_WORLD_MENU (Block 5: 4 Tabs — World/ONights, Romance/Escort, Archive, OEquip/Vehicle) ----
    void handleLivingWorldMenuInputLocked(bool up, bool down, bool left, bool right, bool select,
                                          bool tabPrev, bool tabNext) {
        constexpr int kNumTabs = 4;
        if (tabPrev || tabNext) {
            livingWorldTab_ = (livingWorldTab_ + (tabNext ? 1 : -1) + kNumTabs) % kNumTabs;
            cursor_ = 0;
            scroll_ = 0;
            return;
        }

        if (livingWorldTab_ == 0) {
            // Tab 0: World / ONights + Social Privacy
            // Rows: 0=Auto BG Toggle, 1=Spawn BG Now, 2=Private Mode Toggle, 3=Stop All BG, 4..N=Active BG Threads
            const int bgCnt = static_cast<int>(view_.bgThreads.size());
            const int total = 4 + bgCnt;
            stepCursor(cursor_, scroll_, total, up, down);
            if (cursor_ == 0 && (select || left || right)) {
                view_.settings.enableBgNpcScenes = !view_.settings.enableBgNpcScenes;
                UiCommand cmd{};
                cmd.type = UiCommandType::APPLY_SETTINGS;
                cmd.configPayload = view_.settings;
                pushCommand(std::move(cmd));
            } else if (cursor_ == 1 && select) {
                pushCommand({UiCommandType::SPAWN_BG_SCENE});
            } else if (cursor_ == 2 && (select || left || right)) {
                pushCommand({UiCommandType::TOGGLE_PRIVATE_MODE});
            } else if (cursor_ == 3 && select) {
                pushCommand({UiCommandType::STOP_ALL_BG_SCENES});
            } else if (cursor_ >= 4 && cursor_ < total) {
                const int bgIdx = view_.bgThreads[static_cast<size_t>(cursor_ - 4)].index;
                if (select) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::JOIN_BG_SCENE;
                    cmd.intValue = bgIdx;
                    pushCommand(std::move(cmd));
                } else if (left || right) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::STOP_BG_SCENE;
                    cmd.intValue = bgIdx;
                    pushCommand(std::move(cmd));
                }
            }
        } else if (livingWorldTab_ == 1) {
            // Tab 1: Romance & Escort Economy
            // Rows: 0=Flirt, 1=Gift ($120), 2=Romantic Invite, 3=Location Pref (L/R), 4=Hire NPC, 5=Work as Escort
            constexpr int total = 6;
            stepCursor(cursor_, scroll_, total, up, down);
            if (cursor_ == 3 && (left || right || select)) {
                const int d = left ? -1 : +1;
                serviceLocPref_ = (serviceLocPref_ + d + 3) % 3;
                return;
            }
            if (!select) return;
            if (cursor_ == 0) {
                pushCommand({UiCommandType::ROMANCE_FLIRT});
            } else if (cursor_ == 1) {
                pushCommand({UiCommandType::ROMANCE_GIFT});
            } else if (cursor_ == 2) {
                UiCommand cmd{};
                cmd.type     = UiCommandType::ROMANCE_INVITE;
                cmd.intValue = serviceLocPref_;
                pushCommand(std::move(cmd));
            } else if (cursor_ == 4) {
                UiCommand cmd{};
                cmd.type     = UiCommandType::SERVICE_HIRE_NPC;
                cmd.intValue = serviceLocPref_;
                pushCommand(std::move(cmd));
            } else if (cursor_ == 5) {
                UiCommand cmd{};
                cmd.type     = UiCommandType::SERVICE_WORK_ESCORT;
                cmd.intValue = serviceLocPref_;
                pushCommand(std::move(cmd));
            }
        } else if (livingWorldTab_ == 2) {
            // Tab 2: Private Archive & Diary
            // Row 0 = Take Memory Screenshot, Rows 1..N = Diary entries (scrollable view)
            const int total = 1 + static_cast<int>(view_.archiveRecentDiary.size());
            stepCursor(cursor_, scroll_, total, up, down);
            if (cursor_ == 0 && select) {
                pushCommand({UiCommandType::TAKE_ARCHIVE_SCREENSHOT});
            }
        } else {
            // Tab 3: OEquip / Props, Vehicle Rocking & Aftercare
            // Rows: 0=Toggle Strapon A1, 1=Toggle Strapon A2, 2=Equip Toy, 3=Equip Blindfold,
            //       4=Equip Handcuffs, 5=Equip Cigarette, 6=Clear All Props, 7=Toggle Vehicle Rocking, 8=Skip Aftercare
            constexpr int total = 9;
            stepCursor(cursor_, scroll_, total, up, down);
            if (cursor_ == 7 && (select || left || right)) {
                view_.settings.enableVehicleRocking = !view_.settings.enableVehicleRocking;
                UiCommand cmd{};
                cmd.type          = UiCommandType::APPLY_SETTINGS;
                cmd.configPayload = view_.settings;
                pushCommand(std::move(cmd));
                return;
            }
            if (!select) return;
            switch (cursor_) {
                case 0: { UiCommand c{}; c.type = UiCommandType::TOGGLE_ACTOR_STRAPON; c.intValue = 0; pushCommand(std::move(c)); break; }
                case 1: { UiCommand c{}; c.type = UiCommandType::TOGGLE_ACTOR_STRAPON; c.intValue = 1; pushCommand(std::move(c)); break; }
                case 2: { UiCommand c{}; c.type = UiCommandType::EQUIP_SCENE_PROP; c.intValue = 1; c.intValue2 = 0; pushCommand(std::move(c)); break; }
                case 3: { UiCommand c{}; c.type = UiCommandType::EQUIP_SCENE_PROP; c.intValue = 2; c.intValue2 = 0; pushCommand(std::move(c)); break; }
                case 4: { UiCommand c{}; c.type = UiCommandType::EQUIP_SCENE_PROP; c.intValue = 3; c.intValue2 = 0; pushCommand(std::move(c)); break; }
                case 5: { UiCommand c{}; c.type = UiCommandType::EQUIP_SCENE_PROP; c.intValue = 4; c.intValue2 = 0; pushCommand(std::move(c)); break; }
                case 6: pushCommand({UiCommandType::CLEAR_SCENE_PROPS}); break;
                case 8: pushCommand({UiCommandType::SKIP_AFTERCARE}); break;
                default: break;
            }
        }
    }

    // ---- APPEARANCE_MENU Helpers & Input Handler ----
    enum class AppRowKind : uint8_t {
        Actor = 0,
        Nipples,
        Areolas,
        Genitals,
        GenitalPack,
        PubicHair,
        BodyMorphs,
        Remember,
        Preset,
        SaveNewPreset,
        OverwritePreset,
        DeletePreset,
        ApplyAllGender,
    };

    static int buildAppearanceRows(bool isFemale, bool hasApplyAll, AppRowKind outRows[13]) {
        int n = 0;
        outRows[n++] = AppRowKind::Actor;
        if (isFemale) {
            outRows[n++] = AppRowKind::Nipples;
            outRows[n++] = AppRowKind::Areolas;
            outRows[n++] = AppRowKind::Genitals;
            outRows[n++] = AppRowKind::GenitalPack;
            outRows[n++] = AppRowKind::PubicHair;
        } else {
            outRows[n++] = AppRowKind::Genitals;
            outRows[n++] = AppRowKind::PubicHair;
        }
        outRows[n++] = AppRowKind::BodyMorphs;
        outRows[n++] = AppRowKind::Remember;
        outRows[n++] = AppRowKind::Preset;
        outRows[n++] = AppRowKind::SaveNewPreset;
        outRows[n++] = AppRowKind::OverwritePreset;
        outRows[n++] = AppRowKind::DeletePreset;
        if (hasApplyAll) {
            outRows[n++] = AppRowKind::ApplyAllGender;
        }
        return n;
    }

    static int countSameGenderActors(const UiViewState& st, bool isFemale) {
        if (!st.sceneActive) return 0;
        int cnt = 0;
        for (const auto& a : st.actors) {
            if (a.isFemale == isFemale) ++cnt;
        }
        return cnt;
    }

    static const char* appearancePresetLabel(const AppearancePreset& p) {
        using i18n::Str;
        using i18n::tr;
        if (p.builtin) {
            switch (p.builtinId) {
                case 0:  return tr(Str::AppPresetDefault);
                case 1:  return tr(Str::AppPresetSmooth);
                case 2:  return tr(Str::AppPresetNatural);
                case 3:  return tr(Str::AppPresetFull);
                default: break;
            }
        }
        return p.name.c_str();
    }

    static const char* femaleAreolaLabel(int style, bool isPlayer) {
        using i18n::Str;
        using i18n::tr;
        switch (style) {
            case -1: return tr(isPlayer ? Str::AppAreolaNativeLucia : Str::AppAreolaAutoSkin);
            case 0:  return tr(Str::AppAreola0);
            case 1:  return tr(Str::AppAreola1);
            case 2:  return tr(Str::AppAreola2);
            case 3:  return tr(Str::AppAreola3);
            case 4:  return tr(Str::AppAreola4);
            case 5:  return tr(Str::AppAreola5);
            default: return tr(Str::AppAreolaAutoSkin);
        }
    }

    static const char* femalePackLabel(int pack, bool isPlayer) {
        using i18n::Str;
        using i18n::tr;
        if (isPlayer) return tr(Str::AppPackNativeLucia);
        switch (pack) {
            case -1: return tr(Str::AppPackAuto);
            case 0:  return tr(Str::AppPack1);
            case 1:  return tr(Str::AppPack2);
            case 2:  return tr(Str::AppPack3);
            default: return tr(Str::AppPackAuto);
        }
    }

    static const char* pubicStyleLabel(bool isFemale, int style) {
        using i18n::Str;
        using i18n::tr;
        if (isFemale) {
            switch (style) {
                case -1: return tr(Str::AppPubicAuto);
                case 0:  return tr(Str::AppPubicShaved);
                case 1:  return tr(Str::AppPubicLight);
                case 2:  return tr(Str::AppPubic3D1);
                case 3:  return tr(Str::AppPubic3D2);
                default: return tr(Str::AppPubicAuto);
            }
        }
        switch (style) {
            case -1: return tr(Str::AppPubicAuto);
            case 0:  return tr(Str::AppPubicShaved);
            case 1:  return tr(Str::AppPubic3D1);
            case 2:  return tr(Str::AppPubic3D2);
            default: return tr(Str::AppPubicAuto);
        }
    }

    void handleAppearanceMenuInputLocked(bool up, bool down, bool left, bool right, bool select,
                                         bool targetPrev, bool targetNext, bool shiftDown) {
        const bool inScene     = view_.sceneActive && !view_.actors.empty();
        const int  targetCount = inScene ? static_cast<int>(view_.actors.size()) : 2;
        appTargetIdx_          = std::clamp(appTargetIdx_, 0, std::max(0, targetCount - 1));

        auto resolveTarget = [&](bool& outFemale, bool& outPlayer, bool& outHasApplyAll,
                                 FemaleAppearance& outFem, MaleAppearance& outMale, int& outTargetSlot) {
            if (inScene) {
                const ActorHudView& a = view_.actors[static_cast<size_t>(appTargetIdx_)];
                outFemale      = a.isFemale;
                outPlayer      = a.isPlayer;
                outHasApplyAll = (countSameGenderActors(view_, a.isFemale) >= 2);
                outFem         = a.femaleApp;
                outMale        = a.maleApp;
                outTargetSlot  = appTargetIdx_;
            } else {
                outFemale      = (appTargetIdx_ == 0);
                outPlayer      = false;
                outHasApplyAll = false;
                outFem         = view_.defaultFemale;
                outMale        = view_.defaultMale;
                outTargetSlot  = outFemale ? -1 : -2;
            }
        };

        auto switchTarget = [&](int delta) {
            if (targetCount > 1) {
                appTargetIdx_ = (appTargetIdx_ + delta + targetCount) % targetCount;
            }
            updateHighlightedActorLocked();
            bool f = true, pl = false, applyAll = false;
            FemaleAppearance fa{};
            MaleAppearance   ma{};
            int slot = -1;
            resolveTarget(f, pl, applyAll, fa, ma, slot);
            AppRowKind tmpRows[13];
            const int newTotal = buildAppearanceRows(f, applyAll, tmpRows);
            clampScroll(cursor_, scroll_, newTotal);
        };

        // Q/E (or LB/RB) switches character/gender from ANY row
        if (targetPrev || targetNext) {
            switchTarget(targetNext ? +1 : -1);
            return;
        }

        bool isFemale = true, isPlayer = false, hasApplyAll = false;
        FemaleAppearance femApp{};
        MaleAppearance   maleApp{};
        int targetSlot = -1;
        resolveTarget(isFemale, isPlayer, hasApplyAll, femApp, maleApp, targetSlot);

        AppRowKind rows[13];
        const int totalRows = buildAppearanceRows(isFemale, hasApplyAll, rows);
        int secs[3] = {0, 0, 0};
        int nSecs = 1;
        for (int i = 1; i < totalRows && nSecs < 3; ++i) {
            if (rows[i] == AppRowKind::Remember || rows[i] == AppRowKind::ApplyAllGender) {
                secs[nSecs++] = i;
            }
        }
        stepCursorSection(cursor_, scroll_, totalRows, up, down, shiftDown, secs, nSecs);

        const int dir = right ? +1 : (left ? -1 : 0);
        if (dir == 0 && !select) return;
        if (cursor_ < 0 || cursor_ >= totalRows) return;

        const AppRowKind row = rows[cursor_];

        auto commitActorAppearance = [&]() {
            femApp.clamp();
            maleApp.clamp();
            if (inScene) {
                view_.actors[static_cast<size_t>(appTargetIdx_)].femaleApp = femApp;
                view_.actors[static_cast<size_t>(appTargetIdx_)].maleApp   = maleApp;
                if (view_.rememberAppearance) {
                    if (isFemale) view_.defaultFemale = femApp;
                    else          view_.defaultMale   = maleApp;
                }
            } else {
                if (isFemale) view_.defaultFemale = femApp;
                else          view_.defaultMale   = maleApp;
            }
            UiCommand cmd{};
            cmd.type     = UiCommandType::SET_ACTOR_APPEARANCE;
            cmd.intValue = targetSlot;
            cmd.femApp   = femApp;
            cmd.maleApp  = maleApp;
            pushCommand(std::move(cmd));
        };

        // Combine edited gender with current default of the other gender so saved presets are complete
        auto buildCompletePresetPayload = [&](FemaleAppearance& outF, MaleAppearance& outM) {
            outF = isFemale ? femApp : view_.defaultFemale;
            outM = isFemale ? view_.defaultMale : maleApp;
            outF.clamp();
            outM.clamp();
        };

        const int nPresets = static_cast<int>(view_.appearancePresets.size());
        if (nPresets > 0) {
            selectedPresetIdx_ = std::clamp(selectedPresetIdx_, 0, nPresets - 1);
        } else {
            selectedPresetIdx_ = 0;
        }

        switch (row) {
            case AppRowKind::Actor:
                switchTarget((dir != 0) ? dir : +1);
                break;

            case AppRowKind::Nipples:
                femApp.nipples = !femApp.nipples;
                commitActorAppearance();
                break;

            case AppRowKind::Areolas: {
                const int d = (dir != 0) ? dir : +1;
                // Cycle -1 .. 5 (7 values)
                int idx = (femApp.areolaStyle + 1 + d + 7) % 7;
                femApp.areolaStyle = idx - 1;
                commitActorAppearance();
                break;
            }

            case AppRowKind::Genitals:
                if (isFemale) femApp.genitals = !femApp.genitals;
                else          maleApp.genitals = !maleApp.genitals;
                commitActorAppearance();
                break;

            case AppRowKind::GenitalPack:
                if (isFemale && !isPlayer) {
                    const int d = (dir != 0) ? dir : +1;
                    // Cycle -1 .. 2 (4 values)
                    int idx = (femApp.genitalPack + 1 + d + 4) % 4;
                    femApp.genitalPack = idx - 1;
                    commitActorAppearance();
                }
                break;

            case AppRowKind::PubicHair: {
                const int d = (dir != 0) ? dir : +1;
                if (isFemale) {
                    // Cycle -1 .. 3 (5 values)
                    int idx = (femApp.pubicStyle + 1 + d + 5) % 5;
                    femApp.pubicStyle = idx - 1;
                } else {
                    // Cycle -1 .. 2 (4 values)
                    int idx = (maleApp.pubicStyle + 1 + d + 4) % 4;
                    maleApp.pubicStyle = idx - 1;
                }
                commitActorAppearance();
                break;
            }

            case AppRowKind::BodyMorphs:
                if (select) {
                    setPanelLocked(UiPanel::BODY_MORPH_MENU);
                }
                break;

            case AppRowKind::Remember: {
                view_.rememberAppearance = !view_.rememberAppearance;
                UiCommand cmd{};
                cmd.type      = UiCommandType::SET_REMEMBER_APPEARANCE;
                cmd.boolValue = view_.rememberAppearance;
                pushCommand(std::move(cmd));
                break;
            }

            case AppRowKind::Preset:
                if (nPresets > 0) {
                    if (dir != 0) {
                        selectedPresetIdx_ = (selectedPresetIdx_ + dir + nPresets) % nPresets;
                    } else if (select) {
                        UiCommand cmd{};
                        cmd.type      = UiCommandType::APPLY_APPEARANCE_PRESET;
                        cmd.intValue  = selectedPresetIdx_;
                        cmd.intValue2 = targetSlot;
                        pushCommand(std::move(cmd));
                    }
                }
                break;

            case AppRowKind::SaveNewPreset:
                if (select) {
                    UiCommand cmd{};
                    cmd.type = UiCommandType::SAVE_NEW_APPEARANCE_PRESET;
                    buildCompletePresetPayload(cmd.femApp, cmd.maleApp);
                    appSelectNewestPreset_ = true;
                    pushCommand(std::move(cmd));
                }
                break;

            case AppRowKind::OverwritePreset:
                if (select && nPresets > 0 && !view_.appearancePresets[static_cast<size_t>(selectedPresetIdx_)].builtin) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::OVERWRITE_APPEARANCE_PRESET;
                    cmd.intValue = selectedPresetIdx_;
                    buildCompletePresetPayload(cmd.femApp, cmd.maleApp);
                    pushCommand(std::move(cmd));
                }
                break;

            case AppRowKind::DeletePreset:
                if (select && nPresets > 0 && !view_.appearancePresets[static_cast<size_t>(selectedPresetIdx_)].builtin) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::DELETE_APPEARANCE_PRESET;
                    cmd.intValue = selectedPresetIdx_;
                    pushCommand(std::move(cmd));
                }
                break;

            case AppRowKind::ApplyAllGender:
                if (select && inScene) {
                    UiCommand cmd{};
                    cmd.type      = UiCommandType::APPLY_APPEARANCE_TO_GENDER;
                    cmd.boolValue = isFemale;
                    cmd.femApp    = femApp;
                    cmd.maleApp   = maleApp;
                    pushCommand(std::move(cmd));
                }
                break;
        }
    }

    // ---- BODY_MORPH_MENU (Advanced Appearance: Basic + All 36 Native Body Morphs) ----
    struct BodyMorphRowDesc {
        int         channelIdx;  // 0..35 (kBodyMorphChannels index), or -1 for Reset
        const char* labelRu;
        const char* labelEn;
    };

    static constexpr int kBodyMorphTotalRows    = 38;  // 36 native controls + 1 direct breast lift + 1 reset
    static constexpr int kBodyMorphSectionCount = 8;
    static constexpr int kBodyMorphSections[kBodyMorphSectionCount] = {
        0,   // Базовые (7)
        7,   // Грудь — продвин. (6)
        13,  // Таз и ягодицы (5)
        18,  // Живот и талия (3)
        21,  // Ноги (4)
        25,  // Руки и плечи (8)
        33,  // Спина и шея (4)
        37,  // Сброс (1)
    };

    static const char* bodyMorphSectionName(int rowIdx, bool ru) {
        if (rowIdx < 7)  return ru ? "Базовые"           : "Basic";
        if (rowIdx < 13) return ru ? "Грудь (продвин.)"  : "Breasts (Adv.)";
        if (rowIdx < 18) return ru ? "Таз и ягодицы"     : "Hips & Butt";
        if (rowIdx < 21) return ru ? "Живот и талия"     : "Belly & Waist";
        if (rowIdx < 25) return ru ? "Ноги"              : "Legs";
        if (rowIdx < 33) return ru ? "Руки и плечи"      : "Arms & Shoulders";
        if (rowIdx < 37) return ru ? "Спина и шея"       : "Back & Neck";
        return ru ? "Сброс" : "Reset";
    }

    static bool isBodyMorphSectionStart(int rowIdx) {
        for (int s = 1; s < kBodyMorphSectionCount; ++s) {
            if (kBodyMorphSections[s] == rowIdx) return true;
        }
        return false;
    }

    static const BodyMorphRowDesc* bodyMorphRows() {
        static constexpr BodyMorphRowDesc kRows[kBodyMorphTotalRows] = {
            // 0..6: Базовые настройки (Basic)
            {0,  "Размер груди",           "Breast Size"},
            {1,  "Высота посадки груди",   "Breast Height"},
            {kBreastLiftChannelIdx, "Подтяжка груди (лифт)", "Breast Lift (Perky)"},
            {13, "Ширина таза / бёдер",    "Hip Width"},
            {17, "Размер ягодиц",          "Butt Size"},
            {11, "Талия (бока)",           "Waist / Love Handles"},
            {8,  "Живот",                  "Belly Fat"},
            // 6..11: Грудь — продвинутые (Breasts & Chest)
            {2,  "Расстояние груди",       "Breast Spacing"},
            {3,  "Округлость груди",       "Breast Roundness"},
            {4,  "Ложбинка (декольте)",    "Cleavage"},
            {5,  "Высота грудной клетки",  "Chest Height"},
            {6,  "Жир грудной клетки",     "Chest Fat"},
            {7,  "Мышцы груди",            "Chest Muscle"},
            // 12..16: Таз и ягодицы (Hips & Butt)
            {14, "Высота бёдер",           "Hip Height"},
            {15, "Жир таза / бёдер",       "Hip Fat"},
            {16, "Мышцы таза",             "Hip Muscle"},
            {18, "Жир ягодиц",             "Butt Fat"},
            {19, "Мышцы ягодиц",           "Butt Muscle"},
            // 17..19: Живот и талия (Belly & Waist)
            {10, "Округлость живота",      "Belly Roundness"},
            {9,  "Пресс (мышцы живота)",   "Belly Muscle"},
            {12, "Мышцы боков",            "Love Handles Muscle"},
            // 20..23: Ноги (Legs)
            {20, "Жир бёдер (ног)",        "Thigh Fat"},
            {21, "Мышцы бёдер (ног)",      "Thigh Muscle"},
            {22, "Жир икр",                "Calf Fat"},
            {23, "Мышцы икр",              "Calf Muscle"},
            // 24..31: Руки и плечи (Arms & Shoulders)
            {24, "Жир плеч",               "Shoulder Fat"},
            {25, "Мышцы плеч",             "Shoulder Muscle"},
            {26, "Жир верха рук",          "Upper Arm Fat"},
            {27, "Мышцы верха рук",        "Upper Arm Muscle"},
            {28, "Бицепс",                 "Biceps"},
            {29, "Трицепс",                "Triceps"},
            {30, "Жир предплечий",         "Forearm Fat"},
            {31, "Мышцы предплечий",       "Forearm Muscle"},
            // 32..35: Спина и шея (Back & Neck)
            {32, "Жир спины",              "Back Fat"},
            {33, "Мышцы спины",            "Back Muscle"},
            {34, "Жир шеи",                "Neck Fat"},
            {35, "Мышцы шеи",              "Neck Muscle"},
            // 36: Сброс
            {-1, "Сбросить форму",         "Reset Body Morphs"},
        };
        return kRows;
    }

    void handleBodyMorphMenuInputLocked(bool up, bool down, bool left, bool right, bool select,
                                        bool targetPrev, bool targetNext, bool shiftDown) {
        const bool inScene     = view_.sceneActive && !view_.actors.empty();
        const int  targetCount = inScene ? static_cast<int>(view_.actors.size()) : 1;
        appTargetIdx_          = std::clamp(appTargetIdx_, 0, std::max(0, targetCount - 1));

        if (inScene && (targetPrev || targetNext) && targetCount > 1) {
            appTargetIdx_ = (appTargetIdx_ + (targetNext ? +1 : -1) + targetCount) % targetCount;
            updateHighlightedActorLocked();
            return;
        }

        stepCursorSection(cursor_, scroll_, kBodyMorphTotalRows, up, down, shiftDown,
                          kBodyMorphSections, kBodyMorphSectionCount);

        const int dir = right ? +1 : (left ? -1 : 0);
        if (dir == 0 && !select) return;
        if (cursor_ < 0 || cursor_ >= kBodyMorphTotalRows) return;

        const int targetSlot = inScene ? appTargetIdx_ : -1;  // -1 = player ped outside scene
        const BodyMorphRowDesc& desc = bodyMorphRows()[cursor_];
        float* targetMorphs = inScene
            ? view_.actors[static_cast<size_t>(appTargetIdx_)].bodyMorphs
            : view_.playerBodyMorphs;

        if (desc.channelIdx < 0) {
            if (select) {
                for (int i = 0; i < kBodyMorphChannelCount; ++i) {
                    targetMorphs[i] = 0.0f;
                }
                UiCommand cmd{};
                cmd.type     = UiCommandType::SET_ACTOR_BODY_MORPH;
                cmd.intValue = targetSlot;
                cmd.subArg   = -1;
                cmd.floatArg = 0.0f;
                pushCommand(std::move(cmd));
            }
            return;
        }

        if (dir == 0) return;
        const float step = shiftDown ? 0.20f : 0.05f;
        const float curVal = targetMorphs[desc.channelIdx];
        float nextVal = std::clamp(curVal + step * static_cast<float>(dir), -2.0f, 2.0f);
        nextVal = std::round(nextVal * 20.0f) / 20.0f;
        if (std::fabs(nextVal) < 0.001f) nextVal = 0.0f;
        targetMorphs[desc.channelIdx] = nextVal;

        UiCommand cmd{};
        cmd.type     = UiCommandType::SET_ACTOR_BODY_MORPH;
        cmd.intValue = targetSlot;
        cmd.subArg   = desc.channelIdx;
        cmd.floatArg = nextVal;
        pushCommand(std::move(cmd));
    }

    // ---- ACTORS_MENU Helpers & Input Handler ----
    enum class ActorsRowKind : uint8_t {
        CastPreset = 0,
        ApplyCastPreset,
        SaveCastPreset,
        RenameCastPreset,
        DeleteCastPreset,
        SceneChar,
        Save1to1,
        SavePlayer1to1,
        RemoveFromScene,
        ReturnPlayer,
        SavedChar,
        ToggleSavedGender,
        ReplaceSelected,
        AddToScene,
        RenameSaved,
        DeleteSaved,
    };

    static int buildActorsRows(bool inScene, bool playerHidden, ActorsRowKind outRows[16]) {
        int n = 0;
        // Top group: Scene Cast Presets (at the very top for convenience!)
        outRows[n++] = ActorsRowKind::CastPreset;
        if (inScene) {
            outRows[n++] = ActorsRowKind::ApplyCastPreset;
            outRows[n++] = ActorsRowKind::SaveCastPreset;
        }
        outRows[n++] = ActorsRowKind::RenameCastPreset;
        outRows[n++] = ActorsRowKind::DeleteCastPreset;

        if (inScene) {
            outRows[n++] = ActorsRowKind::SceneChar;
            outRows[n++] = ActorsRowKind::Save1to1;
            outRows[n++] = ActorsRowKind::RemoveFromScene;
            if (playerHidden) {
                outRows[n++] = ActorsRowKind::ReturnPlayer;
            }
            outRows[n++] = ActorsRowKind::SavedChar;
            outRows[n++] = ActorsRowKind::ToggleSavedGender;
            outRows[n++] = ActorsRowKind::ReplaceSelected;
            outRows[n++] = ActorsRowKind::AddToScene;
            outRows[n++] = ActorsRowKind::RenameSaved;
            outRows[n++] = ActorsRowKind::DeleteSaved;
        } else {
            outRows[n++] = ActorsRowKind::SavePlayer1to1;
            outRows[n++] = ActorsRowKind::SavedChar;
            outRows[n++] = ActorsRowKind::ToggleSavedGender;
            outRows[n++] = ActorsRowKind::RenameSaved;
            outRows[n++] = ActorsRowKind::DeleteSaved;
        }
        return n;
    }

    void handleActorsRenameKeyLocked(DWORD vk) {
        if (vk == VK_ESCAPE) {
            setRenamingSavedLocked(false);
            renamingCastPreset_ = false;
            return;
        }
        if (vk == VK_RETURN) {
            // Trim whitespace before submitting
            std::string trimmed(renameBuf_, static_cast<size_t>(renameBufLen_));
            while (!trimmed.empty() && trimmed.front() == ' ') trimmed.erase(trimmed.begin());
            while (!trimmed.empty() && trimmed.back() == ' ') trimmed.pop_back();
            if (renamingCastPreset_) {
                const int nCast = static_cast<int>(view_.castPresets.size());
                if (!trimmed.empty() && nCast > 0 && selectedCastPresetIdx_ >= 0 && selectedCastPresetIdx_ < nCast) {
                    view_.castPresets[static_cast<size_t>(selectedCastPresetIdx_)].name = trimmed;
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::RENAME_CAST_PRESET;
                    cmd.intValue = selectedCastPresetIdx_;
                    cmd.strArg   = trimmed;
                    pushCommand(std::move(cmd));
                }
            } else {
                const int nSaved = static_cast<int>(view_.savedChars.size());
                if (!trimmed.empty() && nSaved > 0 && selectedSavedIdx_ >= 0 && selectedSavedIdx_ < nSaved) {
                    view_.savedChars[static_cast<size_t>(selectedSavedIdx_)].name = trimmed;
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::RENAME_SAVED_CHARACTER;
                    cmd.intValue = selectedSavedIdx_;
                    cmd.strArg   = trimmed;
                    pushCommand(std::move(cmd));
                }
            }
            setRenamingSavedLocked(false);
            renamingCastPreset_ = false;
            return;
        }
        if (vk == VK_DELETE) {
            renameBuf_[0] = '\0';
            renameBufLen_ = 0;
            return;
        }
        if (vk == VK_BACK) {
            const bool ctrlDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            if (ctrlDown) {
                renameBuf_[0] = '\0';
                renameBufLen_ = 0;
            } else if (renameBufLen_ > 0) {
                // Pop one full UTF-8 codepoint cleanly
                int pos = renameBufLen_ - 1;
                while (pos > 0 && (static_cast<unsigned char>(renameBuf_[pos]) & 0xC0u) == 0x80u) {
                    --pos;
                }
                renameBufLen_ = pos;
                renameBuf_[renameBufLen_] = '\0';
            }
            return;
        }

        // Map printable ASCII: A-Z (with Shift/CapsLock), 0-9, Space, '-', '_'
        char ch = 0;
        if (vk >= 'A' && vk <= 'Z') {
            const bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            const bool capsOn    = (GetKeyState(VK_CAPITAL) & 0x0001) != 0;
            const bool upper     = (shiftDown != capsOn);
            ch = upper ? static_cast<char>(vk) : static_cast<char>(vk - 'A' + 'a');
        } else if (vk >= '0' && vk <= '9') {
            ch = static_cast<char>(vk);
        } else if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
            ch = static_cast<char>('0' + (vk - VK_NUMPAD0));
        } else if (vk == VK_SPACE) {
            ch = ' ';
        } else if (vk == VK_OEM_MINUS) {
            const bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            ch = shiftDown ? '_' : '-';
        } else if (vk == VK_SUBTRACT) {
            ch = '-';
        }

        if (ch != 0 && renameBufLen_ < kRenameBufMaxLen) {
            renameBuf_[renameBufLen_++] = ch;
            renameBuf_[renameBufLen_]   = '\0';
        }
    }

    void handleActorsMenuInputLocked(bool up, bool down, bool left, bool right, bool select,
                                     bool targetPrev, bool targetNext, bool shiftDown) {
        const bool inScene    = view_.sceneActive && !view_.actors.empty();
        const int  actorCount = static_cast<int>(view_.actors.size());
        const int  savedCount = static_cast<int>(view_.savedChars.size());
        const int  castCount  = static_cast<int>(view_.castPresets.size());

        if (actorCount > 0) {
            actorsMenuTargetIdx_ = std::clamp(actorsMenuTargetIdx_, 0, actorCount - 1);
        } else {
            actorsMenuTargetIdx_ = 0;
        }
        if (savedCount > 0) {
            selectedSavedIdx_ = std::clamp(selectedSavedIdx_, 0, savedCount - 1);
        } else {
            selectedSavedIdx_ = 0;
        }
        if (castCount > 0) {
            selectedCastPresetIdx_ = std::clamp(selectedCastPresetIdx_, 0, castCount - 1);
        } else {
            selectedCastPresetIdx_ = 0;
        }

        // Q/E (or LB/RB) switches scene character from ANY row
        if (inScene && (targetPrev || targetNext)) {
            if (actorCount > 1) {
                actorsMenuTargetIdx_ = (actorsMenuTargetIdx_ + (targetNext ? +1 : -1) + actorCount) % actorCount;
                updateHighlightedActorLocked();
            }
            return;
        }

        ActorsRowKind rows[16];
        const int totalRows = buildActorsRows(inScene, view_.playerHiddenForScene, rows);
        int secs[3] = {0, 0, 0};
        int nSecs = 1;
        for (int i = 1; i < totalRows && nSecs < 3; ++i) {
            if (rows[i] == ActorsRowKind::SceneChar ||
                rows[i] == ActorsRowKind::SavePlayer1to1 ||
                rows[i] == ActorsRowKind::SavedChar) {
                secs[nSecs++] = i;
            }
        }
        stepCursorSection(cursor_, scroll_, totalRows, up, down, shiftDown, secs, nSecs);

        const int dir = right ? +1 : (left ? -1 : 0);
        if (dir == 0 && !select) return;
        if (cursor_ < 0 || cursor_ >= totalRows) return;

        const ActorsRowKind row = rows[cursor_];
        switch (row) {
            case ActorsRowKind::CastPreset:
                if (castCount > 0) {
                    if (dir != 0) {
                        selectedCastPresetIdx_ = (selectedCastPresetIdx_ + dir + castCount) % castCount;
                    } else if (select && inScene) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::APPLY_CAST_PRESET;
                        cmd.intValue = selectedCastPresetIdx_;
                        pushCommand(std::move(cmd));
                    }
                }
                break;

            case ActorsRowKind::ApplyCastPreset:
                if (select && inScene && castCount > 0) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::APPLY_CAST_PRESET;
                    cmd.intValue = selectedCastPresetIdx_;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::SaveCastPreset:
                if (select && inScene) {
                    actorsSelectNewestCastPreset_ = true;
                    pushCommand({UiCommandType::SAVE_CAST_PRESET});
                }
                break;

            case ActorsRowKind::RenameCastPreset:
                if (select && castCount > 0) {
                    const std::string& curName = view_.castPresets[static_cast<size_t>(selectedCastPresetIdx_)].name;
                    const size_t copyLen = std::min<size_t>(curName.size(), static_cast<size_t>(kRenameBufMaxLen));
                    std::memcpy(renameBuf_, curName.data(), copyLen);
                    renameBuf_[copyLen] = '\0';
                    renameBufLen_ = static_cast<int>(copyLen);
                    renamingCastPreset_ = true;
                    setRenamingSavedLocked(true);
                }
                break;

            case ActorsRowKind::DeleteCastPreset:
                if (select && castCount > 0) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::DELETE_CAST_PRESET;
                    cmd.intValue = selectedCastPresetIdx_;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::SceneChar:
                if (inScene && actorCount > 1) {
                    const int d = (dir != 0) ? dir : +1;
                    actorsMenuTargetIdx_ = (actorsMenuTargetIdx_ + d + actorCount) % actorCount;
                    updateHighlightedActorLocked();
                }
                break;

            case ActorsRowKind::Save1to1:
                if (select && inScene) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::SAVE_ACTOR_CHARACTER;
                    cmd.intValue = actorsMenuTargetIdx_;
                    actorsSelectNewestSaved_ = true;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::SavePlayer1to1:
                if (select && !inScene) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::SAVE_ACTOR_CHARACTER;
                    cmd.intValue = -1;
                    actorsSelectNewestSaved_ = true;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::RemoveFromScene:
                if (select && inScene && actorCount > 1) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::REMOVE_SCENE_ACTOR;
                    cmd.intValue = actorsMenuTargetIdx_;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::ReturnPlayer:
                if (select && inScene && view_.playerHiddenForScene) {
                    pushCommand({UiCommandType::RESTORE_PLAYER_TO_SCENE});
                }
                break;

            case ActorsRowKind::SavedChar:
                if (savedCount > 1 && (dir != 0 || select)) {
                    const int d = (dir != 0) ? dir : +1;
                    selectedSavedIdx_ = (selectedSavedIdx_ + d + savedCount) % savedCount;
                }
                break;

            case ActorsRowKind::ToggleSavedGender:
                if (savedCount > 0 && (dir != 0 || select)) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::TOGGLE_SAVED_CHAR_GENDER;
                    cmd.intValue = selectedSavedIdx_;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::ReplaceSelected:
                if (select && inScene && savedCount > 0) {
                    UiCommand cmd{};
                    cmd.type      = UiCommandType::REPLACE_SCENE_ACTOR;
                    cmd.intValue  = actorsMenuTargetIdx_;
                    cmd.intValue2 = selectedSavedIdx_;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::AddToScene:
                if (select && inScene && savedCount > 0 && actorCount < 8) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::ADD_SAVED_ACTOR_TO_SCENE;
                    cmd.intValue = selectedSavedIdx_;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::RenameSaved:
                if (select && savedCount > 0) {
                    const std::string& curName = view_.savedChars[static_cast<size_t>(selectedSavedIdx_)].name;
                    const size_t copyLen = std::min<size_t>(curName.size(), static_cast<size_t>(kRenameBufMaxLen));
                    std::memcpy(renameBuf_, curName.data(), copyLen);
                    renameBuf_[copyLen] = '\0';
                    renameBufLen_ = static_cast<int>(copyLen);
                    renamingCastPreset_ = false;
                    setRenamingSavedLocked(true);
                }
                break;

            case ActorsRowKind::DeleteSaved:
                if (select && savedCount > 0) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::DELETE_SAVED_CHARACTER;
                    cmd.intValue = selectedSavedIdx_;
                    pushCommand(std::move(cmd));
                }
                break;
        }
    }

    // ========================================================================
    //  2D Rendering Routines (uiScriptMain fiber ONLY)
    // ========================================================================

    // 1. HUD_ONLY: Top-Right OStim Excitement Bars + Scene Info Card (scales cleanly for 1P-8P)
    void drawExcitementHud(const UiViewState& st, ULONGLONG nowMs, bool compactHud = false) {
        const int nActors = std::min<int>(static_cast<int>(st.actors.size()), 8);
        const bool compact = (nActors >= 4);
        const float w = panelWidth(compactHud ? 0.195f : 0.290f);
        const float x = 1.0f - w - panelWidth(0.014f);
        const float y = 0.028f;
        const float headerH = 0.052f;
        const float rowH    = compact ? 0.028f : 0.034f;
        const float padB    = 0.008f;
        const float h       = headerH + static_cast<float>(std::max(1, nActors)) * rowH + padB;
        const float padX    = panelWidth(0.008f);

        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);
        drawRect(x, y, w, 0.0032f, col::kAccentPink);

        // Scene title + speed badge
        const size_t titleMaxChars = maxCharsForWidth(w - padX * 2.0f, 0.0142f, 12);
        const std::string title = truncateUtf8(st.sceneTitle.empty() ? st.sceneId : st.sceneTitle, titleMaxChars);
        drawText(title.c_str(), x + padX, y + 0.007f, 0.0142f, col::kTextPrimary, 0);

        char metaBuf[128];
        std::snprintf(metaBuf, sizeof(metaBuf), "%dP • S%d/%d (%.2fx)",
                      std::max(1, st.actorCount), st.speedIndex + 1, std::max(1, st.speedCount), st.speedMultiplier);
        drawText(metaBuf, x + padX, y + 0.027f, 0.0118f, col::kTextSecondary, 0);

        // Compact right-aligned badges: AutoMode / FreeCam / Cinematic-POV / Edging / Furniture
        float badgeX = x + w - panelWidth(0.007f);
        const float badgeGap = panelWidth(0.004f);
        if (st.autoModeActive) {
            const float bw = panelWidth(0.034f);
            badgeX -= bw;
            drawRect(badgeX, y + 0.026f, bw, 0.017f, 0x22C55E38u);
            drawText(i18n::tr(i18n::Str::BadgeAuto), badgeX + bw * 0.5f, y + 0.027f, 0.0108f, col::kAccentGreen, 1);
            badgeX -= badgeGap;
        }
        if (st.freeCamActive) {
            const float bw = panelWidth(0.042f);
            badgeX -= bw;
            drawRect(badgeX, y + 0.026f, bw, 0.017f, 0x3B82F638u);
            drawText(i18n::tr(i18n::Str::BadgeCam), badgeX + bw * 0.5f, y + 0.027f, 0.0108f, col::kAccentBlue, 1);
            badgeX -= badgeGap;
        } else if (st.cinematicCamMode != 0) {
            const float bw = panelWidth(0.042f);
            badgeX -= bw;
            const bool isPov = (st.cinematicCamMode == 2);
            drawRect(badgeX, y + 0.026f, bw, 0.017f, isPov ? 0xA855F740u : 0xEC489940u);
            char cb[24];
            if (isPov) {
                std::snprintf(cb, sizeof(cb), "%s %d", i18n::tr(i18n::Str::BadgePov), st.cinematicPovIdx + 1);
            } else if (!st.cinematicShotTag.empty()) {
                std::snprintf(cb, sizeof(cb), "%s", st.cinematicShotTag.c_str());
            } else {
                std::snprintf(cb, sizeof(cb), "%s", i18n::tr(i18n::Str::BadgeCine));
            }
            drawText(cb, badgeX + bw * 0.5f, y + 0.027f, 0.0105f, isPov ? col::kAccentPurple : col::kAccentPink, 1);
            badgeX -= badgeGap;
        }
        if (st.photoFrozen) {
            const float bw = panelWidth(0.044f);
            badgeX -= bw;
            drawRect(badgeX, y + 0.026f, bw, 0.017f, 0x14B8A644u);
            drawText("FREEZE", badgeX + bw * 0.5f, y + 0.027f, 0.0102f, col::kAccentTeal, 1);
            badgeX -= badgeGap;
        }
        if (st.dofEnabled && (st.freeCamActive || (st.cinematicCamMode == 1 && st.dofDirectorEnabled))) {
            const float bw = panelWidth(0.028f);
            badgeX -= bw;
            drawRect(badgeX, y + 0.026f, bw, 0.017f, 0xA855F738u);
            drawText("DoF", badgeX + bw * 0.5f, y + 0.027f, 0.0102f, col::kAccentPurple, 1);
            badgeX -= badgeGap;
        }
        if (st.activeLightCount > 0) {
            const float bw = panelWidth(0.036f);
            badgeX -= bw;
            drawRect(badgeX, y + 0.026f, bw, 0.017f, 0xF59E0B38u);
            char lbuf[16];
            std::snprintf(lbuf, sizeof(lbuf), "L:%d", st.activeLightCount);
            drawText(lbuf, badgeX + bw * 0.5f, y + 0.027f, 0.0102f, col::kAccentAmber, 1);
            badgeX -= badgeGap;
        }
        if (st.edgingActive) {
            const float bw = panelWidth(0.038f);
            badgeX -= bw;
            drawRect(badgeX, y + 0.026f, bw, 0.017f, 0xF59E0B38u);
            drawText(i18n::tr(i18n::Str::BadgeEdge), badgeX + bw * 0.5f, y + 0.027f, 0.0105f, col::kAccentAmber, 1);
            badgeX -= badgeGap;
        }
        if (!st.furnitureLabel.empty()) {
            drawText(st.furnitureLabel.c_str(), badgeX, y + 0.027f, 0.0108f, col::kAccentAmber, 2);
        }

        drawRect(x + padX, y + headerH - 0.004f, w - padX * 2.0f, 0.0014f, col::kSeparator);

        // Actor Excitement Bars (OstimBar)
        const float pulse   = 0.5f + 0.5f * std::sin(static_cast<float>(nowMs % 100000ULL) * 0.009f);
        const float txtSize = compact ? 0.0110f : 0.0118f;
        const float barYOff = compact ? 0.0150f : 0.0180f;
        const float bh      = compact ? 0.0085f : 0.0098f;
        for (int i = 0; i < nActors; ++i) {
            const ActorHudView& a = st.actors[static_cast<size_t>(i)];
            const float ry = y + headerH + static_cast<float>(i) * rowH;
            const float pct = std::clamp(a.excitement, 0.0f, 100.0f);
            const uint32_t barCol = st.settings.matchBarColorToGender
                                        ? (a.isFemale ? col::kAccentPink : col::kAccentBlue)
                                        : actorAccentColor(a.slotIndex);

            const size_t actorMaxChars = maxCharsForWidth(
                w - padX * 2.0f - iconWidthForHeight(txtSize) * 5.2f - 0.006f, txtSize, 10);
            const std::string actorName = truncateUtf8(
                a.label.empty()
                    ? (std::string(i18n::tr(i18n::Str::ActorLabel)) + " " + std::to_string(a.slotIndex))
                    : a.label, actorMaxChars);
            drawText(actorName.c_str(), x + padX, ry + 0.0015f, txtSize, col::kTextPrimary, 0);

            char pctBuf[48];
            if (a.isClimaxing) {
                std::snprintf(pctBuf, sizeof(pctBuf), "%s %.0f%%", i18n::tr(i18n::Str::ClimaxPeak), pct);
            } else if (a.isAfterglow) {
                std::snprintf(pctBuf, sizeof(pctBuf), "%s %.0f%%", i18n::tr(i18n::Str::BadgeAfterglow), pct);
            } else {
                std::snprintf(pctBuf, sizeof(pctBuf), "%.0f%%", pct);
            }
            const uint32_t pctCol = (a.isClimaxing || pct >= 90.0f)
                                        ? col::kAccentPink
                                        : (a.isAfterglow ? col::kAccentPurple : col::kTextSecondary);
            drawText(pctBuf, x + w - padX, ry + 0.0015f, txtSize, pctCol, 2);

            const float bx = x + padX;
            const float by = ry + barYOff;
            const float bw = w - padX * 2.0f;
            drawRect(bx, by, bw, bh, col::kBarTrackBg);
            if (pct > 0.2f) {
                const float fillW = bw * (pct / 100.0f);
                drawRect(bx, by, fillW, bh, barCol);

                // Climax glow pulse when >= 85% or climaxing
                if (a.isClimaxing || pct >= 85.0f) {
                    const uint32_t glowAlpha = static_cast<uint32_t>(40.0f + pulse * 145.0f);
                    const uint32_t glowCol   = 0xFFFFFF00u | (glowAlpha & 0xFFu);
                    drawRect(bx, by, fillW, bh, glowCol);
                    drawRect(bx - 0.0015f, by - 0.0020f, fillW + 0.0030f, bh + 0.0040f,
                             (barCol & 0xFFFFFF00u) | ((glowAlpha / 2u) & 0xFFu));
                }
            }
        }
    }

    // Context-aware 65% Hotkey Strip (Bottom Center):
    //   Top bar    = mode-specific controls for the currently active camera (POV / Director / FreeCam / Normal)
    //   Bottom bar = general in-scene controls
    void drawHotkeyStrip(const UiViewState& st) {
        using i18n::Str;
        using i18n::tr;
        const KeyHintLabels& k = st.keyHints;
        const bool ru = (i18n::getLang() == i18n::Lang::RU);

        // ---- 1. Active-Mode Context Bar (right above general strip) ----
        char ctxStrip[320] = {};
        uint32_t ctxAccent = col::kAccentTeal;
        if (st.photoFrozen) {
            ctxAccent = col::kAccentTeal;
            std::snprintf(ctxStrip, sizeof(ctxStrip),
                          ru ? "ФОТОРЕЖИМ (СТОП-КАДР):  [,/.] Кадр ±0.05с  [N/M] Крен (0 Сброс)  [Shift+%s] Студия  [%s] Скрыть UI  [%s] Продолжить"
                             : "PHOTOMODE (FROZEN):  [,/.] Step ±0.05s  [N/M] Roll (0 Reset)  [Shift+%s] Studio  [%s] Hide UI  [%s] Resume",
                          k.autoLight.c_str(), k.hideAllUi.c_str(), k.photoMode.c_str());
        } else if (st.freeCamActive) {
            ctxAccent = col::kAccentTeal;
            std::snprintf(ctxStrip, sizeof(ctxStrip),
                          ru ? "FreeCam:  [WASD] Полёт  [Q/E] Верх/Низ  [N/M] Крен (0 Сброс)  [Tab] Орбита  [Колёсико/[ ]] Зум  [%s] Фото  [%s] Выход"
                             : "FreeCam:  [WASD] Move  [Q/E] Up/Down  [N/M] Roll (0 Reset)  [Tab] Orbit  [Wheel/[ ]] Zoom  [%s] Photo  [%s] Exit",
                          k.photoMode.c_str(), k.freeCam.c_str());
        } else if (st.cinematicCamMode == 1) {
            ctxAccent = col::kAccentPurple;
            std::snprintf(ctxStrip, sizeof(ctxStrip),
                          ru ? "КИНО (Director):  [Tab] Сменить ракурс  [Колёсико / [ ]] Зум  [%s] Фото  [%s] Свет  [%s / Shift+%s] Камера"
                             : "DIRECTOR:  [Tab] Next Shot  [Wheel / [ ]] Zoom  [%s] Photo  [%s] Light  [%s / Shift+%s] Camera",
                          k.photoMode.c_str(), k.autoLight.c_str(), k.cinematicCam.c_str(), k.cinematicCam.c_str());
        } else if (st.cinematicCamMode == 2) {
            ctxAccent = col::kAccentPink;
            std::snprintf(ctxStrip, sizeof(ctxStrip),
                          ru ? "POV %d:  [Мышь] Осмотр  [Колёсико / [ ]] Зум (FOV)  [%s] Фото  [%s / Shift+%s] След./Пред. камера"
                             : "POV %d:  [Mouse] Look  [Wheel / [ ]] Zoom (FOV)  [%s] Photo  [%s / Shift+%s] Next/Prev Cam",
                          st.cinematicPovIdx + 1, k.photoMode.c_str(), k.cinematicCam.c_str(), k.cinematicCam.c_str());
        } else {
            ctxAccent = col::kTextDim;
            std::snprintf(ctxStrip, sizeof(ctxStrip),
                          ru ? "Камера:  [%s] POV/Кино  [%s] FreeCam  [%s] Фоторежим  [%s] Свет (Shift+%s Студия)"
                             : "Camera:  [%s] POV/Director  [%s] FreeCam  [%s] PhotoMode  [%s] Light (Shift+%s Studio)",
                          k.cinematicCam.c_str(), k.freeCam.c_str(), k.photoMode.c_str(), k.autoLight.c_str(), k.autoLight.c_str());
        }

        if (st.edgingActive) {
            const size_t curLen = std::strlen(ctxStrip);
            if (curLen + 1 < sizeof(ctxStrip)) {
                std::snprintf(ctxStrip + curLen, sizeof(ctxStrip) - curLen,
                              ru ? "   |   [%s] Кончить (96%% стоп)"
                                 : "   |   [%s] Manual Climax (96%% hold)",
                              k.pullout.c_str());
            }
        }
        if (st.aftercareActive) {
            const size_t curLen = std::strlen(ctxStrip);
            if (curLen + 1 < sizeof(ctxStrip)) {
                std::snprintf(ctxStrip + curLen, sizeof(ctxStrip) - curLen,
                              ru ? "   |   Aftercare: %s (%.0fs) [%s] Пропуск"
                                 : "   |   Aftercare: %s (%.0fs) [%s] Skip",
                              st.aftercareModeLabel.c_str(), st.aftercareRemainingSec, k.endScene.c_str());
            }
        } else if (st.socialIsPublic && (st.socialWatching > 0 || st.socialFilming > 0 || st.socialFleeing > 0)) {
            const size_t curLen = std::strlen(ctxStrip);
            if (curLen + 1 < sizeof(ctxStrip)) {
                std::snprintf(ctxStrip + curLen, sizeof(ctxStrip) - curLen,
                              ru ? "   |   Свидетели: %d см / %d съёмка / %d бегут"
                                 : "   |   Bystanders: %d watch / %d film / %d flee",
                              st.socialWatching, st.socialFilming, st.socialFleeing);
            }
        }

        const float ctxPad   = iconWidthForHeight(0.024f) * 1.8f;
        const float ctxTextW = static_cast<float>(utf8Codepoints(ctxStrip)) * iconWidthForHeight(0.0110f) * 0.72f;
        const float ctxW     = std::clamp(ctxTextW + ctxPad, panelWidth(0.16f), 0.96f);
        constexpr float ctxH = 0.024f;
        const float ctxX     = 0.5f - ctxW * 0.5f;
        constexpr float ctxY = 0.935f;
        drawFrameBox(ctxX, ctxY, ctxW, ctxH, 0x0D1117D8u, col::kBorder);
        drawRect(ctxX + panelWidth(0.001f), ctxY + 0.002f, panelWidth(0.0024f), ctxH - 0.004f, ctxAccent);
        drawText(ctxStrip, 0.5f, ctxY + 0.0045f, 0.0110f, col::kTextPrimary, 1);

        // ---- 2. General Scene Controls Bar (Bottom Center) ----
        char strip[384];
        std::snprintf(strip, sizeof(strip),
                      "[%s] %s  [%s] %s  [%s] FreeCam  [%s][%s] %s  [%s] %s  [%s] %s  [%s] %s  [%s] %s  [%s] HUD  [%s] %s  [%s] %s",
                      k.menuStart.c_str(), tr(Str::HudMenu),
                      k.cinematicCam.c_str(), tr(Str::HudCine),
                      k.freeCam.c_str(),
                      k.speedDown.c_str(), k.speedUp.c_str(), tr(Str::HudSpeed),
                      k.alignMenu.c_str(), tr(Str::HudAlign),
                      k.searchMenu.c_str(), tr(Str::HudSearch),
                      k.autoMode.c_str(), tr(Str::HudAuto),
                      k.pullout.c_str(), tr(Str::HudPullout),
                      k.toggleHud.c_str(),
                      k.hideAllUi.c_str(), ru ? "Скрыть UI" : "Hide UI",
                      k.endScene.c_str(), tr(Str::HudStop));

        const float pad   = iconWidthForHeight(0.026f) * 1.8f;
        const float textW = static_cast<float>(utf8Codepoints(strip)) * iconWidthForHeight(0.0114f) * 0.72f;
        const float w     = std::clamp(textW + pad, panelWidth(0.22f), 0.96f);
        constexpr float h = 0.026f;
        const float x     = 0.5f - w * 0.5f;
        constexpr float y = 0.963f;
        drawFrameBox(x, y, w, h, 0x0D1117CCu, col::kBorder);
        drawText(strip, 0.5f, y + 0.0052f, 0.0114f, col::kTextSecondary, 1);
    }

    // Panel Header Helper
    void drawPanelHeader(float x, float y, float w, float headerH,
                         const char* title, const char* subtitle, uint32_t accent = col::kAccentPink) {
        drawRect(x, y, w, headerH, col::kHeaderBg);
        drawRect(x, y, w, 0.0034f, accent);

        const int logoTex = iconCache_.getLogo();
        float textX = x + 0.012f;
        if (logoTex >= 0) {
            // Keep logo strictly above the speed bar (SCENE_MENU headerH=0.072) and header bottom on all aspect ratios (16:9 / 21:9 / 32:9).
            const float logoH = (headerH >= 0.068f) ? 0.036f : std::max(0.024f, headerH - 0.018f);
            const float logoW = iconWidthForHeight(logoH);
            const float logoY = (headerH >= 0.068f) ? (y + 0.010f) : (y + (headerH - logoH) * 0.5f);
            drawImage(logoTex, x + 0.010f, logoY, logoW, logoH, 0.95f);
            textX = x + 0.010f + logoW + 0.008f;
        }
        drawText(title, textX, y + 0.010f, 0.0185f, col::kTextPrimary, 0);
        if (subtitle && subtitle[0] != '\0') {
            drawText(subtitle, textX, y + 0.033f, 0.0128f, col::kTextSecondary, 0);
        }
        drawRect(x, y + headerH - 0.0014f, w, 0.0014f, col::kSeparator);
    }

    // Scrollbar Helper
    static void drawScrollbar(float x, float y, float h, int scroll, int visible, int total) {
        if (total <= visible || total <= 0) return;
        const float sw = panelWidth(0.0035f);
        drawRect(x, y, sw, h, 0x1F293799u);
        const float thumbH = std::max(0.020f, h * (static_cast<float>(visible) / static_cast<float>(total)));
        const float maxScroll = static_cast<float>(std::max(1, total - visible));
        const float thumbY = y + (h - thumbH) * (static_cast<float>(scroll) / maxScroll);
        drawRect(x, thumbY, sw, thumbH, col::kAccentPink);
    }

    // 2. START_MENU
    void drawStartMenu(const UiViewState& st, int cursor, int castPresetIdx) {
        const float x = panelWidth(0.018f);
        constexpr float y = 0.045f;
        const float w = panelWidth(0.340f);
        constexpr float headerH = 0.056f;
        constexpr float rowH    = 0.034f;
        constexpr float footerH = 0.030f;
        constexpr int   kRows   = 12;
        constexpr float h       = headerH + kRows * rowH + footerH + 0.012f;

        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);

        using i18n::Str;
        using i18n::tr;
        const int packCount = (st.availablePacks && st.availablePacks->size() > 1)
                                  ? static_cast<int>(st.availablePacks->size() - 1)
                                  : 1;
        char sub[160];
        std::snprintf(sub, sizeof(sub), tr(Str::StartSubFmt),
                      st.loadedSceneCount, packCount,
                      st.engineReady ? tr(Str::EngineReady) : tr(Str::EngineWaiting));
        drawPanelHeader(x, y, w, headerH, "OStimGTA", sub);

        char npcHint[96];
        if (st.hasNearestNpc) {
            std::snprintf(npcHint, sizeof(npcHint), "%.1f%s • %s",
                          st.nearestNpcDist, tr(Str::UnitMeters),
                          st.nearestNpcFemale ? tr(Str::GenderFemale) : tr(Str::GenderMale));
        } else {
            std::snprintf(npcHint, sizeof(npcHint), "%s", tr(Str::NoNpcNearby));
        }

        char npc3pHint[64];
        if (st.nearbyAdultNpcCount >= 2) {
            std::snprintf(npc3pHint, sizeof(npc3pHint), "3P • %d NPC", st.nearbyAdultNpcCount);
        } else {
            std::snprintf(npc3pHint, sizeof(npc3pHint), tr(Str::Need2NpcFmt), st.nearbyAdultNpcCount);
        }

        char catalogHint[48];
        std::snprintf(catalogHint, sizeof(catalogHint), tr(Str::CatalogCountFmt), st.loadedSceneCount);

        char furnHint[48];
        std::snprintf(furnHint, sizeof(furnHint), tr(Str::FurnNearbyFmt), st.nearbyFurniture.size());

        char savedHint[32];
        if (!st.savedChars.empty()) {
            std::snprintf(savedHint, sizeof(savedHint), "%zu ▸", st.savedChars.size());
        } else {
            std::snprintf(savedHint, sizeof(savedHint), "▸");
        }

        const bool ru = (i18n::getLang() == i18n::Lang::RU);
        const int castCount = static_cast<int>(st.castPresets.size());
        const int safeCast  = (castCount > 0) ? std::clamp(castPresetIdx, 0, castCount - 1) : 0;
        char castHint[96];
        if (castCount > 0) {
            const auto& cp = st.castPresets[static_cast<size_t>(safeCast)];
            std::snprintf(castHint, sizeof(castHint), "◄ %s (%dP) ►",
                          truncateUtf8(cp.name, 14).c_str(), cp.actorCount);
        } else {
            std::snprintf(castHint, sizeof(castHint), "%s", ru ? "Нет пресетов" : "No presets");
        }

        char worldHint[64];
        std::snprintf(worldHint, sizeof(worldHint), "$%d • %zu BG ▸", st.walletCash, st.bgThreads.size());

        struct StartRow {
            const char* title;
            const char* rightBadge;
            uint32_t    badgeCol;
            const char* icon;
        };
        const StartRow rows[kRows] = {
            {ru ? "Пресет состава" : "Cast Preset",   castHint, castCount > 0 ? col::kAccentPurple : col::kTextDim, ""},
            {tr(Str::Start2P),           npcHint,     st.hasNearestNpc ? col::kAccentGreen : col::kTextDim, "OStim/symbols/gender_mf"},
            {tr(Str::Start3P),           npc3pHint,   (st.nearbyAdultNpcCount >= 2) ? col::kAccentPurple : col::kTextDim, "OStim/symbols/gender_mff"},
            {tr(Str::Start1P),           "1P",        col::kAccentBlue,  "OStim/symbols/gender_f"},
            {tr(Str::StartCatalog),      catalogHint, col::kAccentPurple, ""},
            {tr(Str::StartFurniture),    furnHint,    col::kAccentAmber, "OStim/positional/squatting_f"},
            {tr(Str::StartAppearance),   "▸",         col::kAccentPink,  ""},
            {tr(Str::StartSavedChars),   savedHint,   col::kAccentPink,  ""},
            {ru ? "Живой мир и геймплей" : "Living World", worldHint, col::kAccentGreen, ""},
            {tr(Str::StartSettings),     "INI",       col::kTextSecondary, ""},
            {tr(Str::StartKeybinds),     "KEY",       col::kAccentTeal, ""},
            {tr(Str::StartDumpSkeleton), "DEBUG",     col::kAccentTeal, ""},
        };

        const float listY = y + headerH + 0.006f;
        for (int i = 0; i < kRows; ++i) {
            const float ry = listY + static_cast<float>(i) * rowH;
            const bool sel = (i == cursor);
            if (sel) {
                drawRect(x + 0.006f, ry + 0.002f, w - 0.012f, rowH - 0.004f, col::kAccentPinkSoft);
                drawRect(x + 0.006f, ry + 0.002f, 0.0032f, rowH - 0.004f, col::kAccentPink);
            }

            const int tex = iconCache_.get(rows[i].icon);
            float tx = x + 0.014f;
            if (tex >= 0) {
                constexpr float iconH = 0.025f;
                const float iconW = iconWidthForHeight(iconH);
                drawImage(tex, x + 0.013f, ry + (rowH - iconH) * 0.5f, iconW, iconH, sel ? 1.0f : 0.80f);
                tx = x + 0.013f + iconW + 0.007f;
            }
            drawText(rows[i].title, tx, ry + 0.010f, 0.0140f,
                     sel ? col::kTextPrimary : col::kTextSecondary, 0);
            drawText(rows[i].rightBadge, x + w - 0.012f, ry + 0.011f, 0.0122f, rows[i].badgeCol, 2);
        }

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        char startFoot[160];
        std::snprintf(startFoot, sizeof(startFoot), tr(Str::StartFooter), st.keyHints.menuStart.c_str());
        drawText(startFoot, x + 0.010f, fy + 0.007f, 0.0115f, col::kTextDim, 0);
    }

    // 3. SCENE_MENU (Main OStim In-Scene Navigation Panel)
    void drawSceneMenu(const UiViewState& st, int cursor, int scroll, bool compactMode) {
        const int  navCount      = static_cast<int>(st.navItems.size());
        const bool compactActive = compactMode && navCount > 0;
        const float x = panelWidth(0.018f);
        constexpr float y = 0.045f;
        const float w = panelWidth(compactActive ? 0.255f : 0.385f);
        constexpr float headerH = 0.070f;
        constexpr float rowH    = 0.033f;
        constexpr float footerH = 0.028f;

        const int  total         = compactActive ? navCount : (navCount + kSceneQuickActionCount);
        clampScroll(cursor, scroll, total);
        const int  visible       = std::min(total, kMaxVisibleRows);
        const bool hasDivider    = (!compactActive && navCount > 0 && scroll < navCount && (scroll + visible) > navCount);
        constexpr float sepGap   = 0.009f;
        const float listH        = static_cast<float>(std::max(1, visible)) * rowH + (hasDivider ? sepGap : 0.0f) + 0.010f;
        const float h            = headerH + listH + footerH;

        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);

        using i18n::Str;
        using i18n::tr;
        const float titleAvailW = w - (0.010f + iconWidthForHeight(0.036f) + 0.008f) - 0.010f;
        const std::string title = truncateUtf8(st.sceneTitle.empty() ? st.sceneId : st.sceneTitle,
                                               maxCharsForWidth(titleAvailW, 0.0185f, 12));
        char sub[160];
        std::snprintf(sub, sizeof(sub), "%s  •  S%d/%d (%.2fx)",
                      st.furnitureLabel.empty() ? tr(Str::OnGround) : st.furnitureLabel.c_str(),
                      st.speedIndex + 1, std::max(1, st.speedCount), st.speedMultiplier);
        drawPanelHeader(x, y, w, headerH, title.c_str(), sub);

        // Speed segmented progress bar inside header
        const int segs = std::clamp(st.speedCount, 1, 6);
        const float barX = x + 0.012f;
        const float barY = y + headerH - 0.014f;
        const float barW = w - 0.024f;
        const float gap  = 0.004f;
        const float segW = (barW - gap * static_cast<float>(segs - 1)) / static_cast<float>(segs);
        for (int s = 0; s < segs; ++s) {
            const uint32_t sc = (s <= st.speedIndex) ? col::kAccentPink : col::kBarTrackBg;
            drawRect(barX + static_cast<float>(s) * (segW + gap), barY, segW, 0.0055f, sc);
        }

        // Scrollable rows: Navigations + Quick Actions
        const KeyHintLabels& k = st.keyHints;
        char speedVal[48];
        std::snprintf(speedVal, sizeof(speedVal), "◄ S%d/%d (%.2fx) ►",
                      st.speedIndex + 1, std::max(1, st.speedCount), st.speedMultiplier);

        const float listY = y + headerH + 0.005f;
        for (int vi = 0; vi < visible; ++vi) {
            const int idx = scroll + vi;
            if (idx >= total) break;
            const float sepOff = (hasDivider && idx >= navCount) ? sepGap : 0.0f;
            const float ry = listY + static_cast<float>(vi) * rowH + sepOff;
            const bool sel = (idx == cursor);

            if (hasDivider && idx == navCount) {
                drawRect(x + 0.010f, ry - sepGap * 0.5f - 0.0007f, w - 0.020f, 0.0014f, col::kSeparator);
            }

            if (sel) {
                drawRect(x + 0.006f, ry + 0.0015f, w - 0.016f, rowH - 0.003f, col::kAccentPinkSoft);
                drawRect(x + 0.006f, ry + 0.0015f, 0.0032f, rowH - 0.003f, col::kAccentPink);
            }

            if (idx < navCount) {
                const NavItemView& nav = st.navItems[static_cast<size_t>(idx)];
                const int tex = iconCache_.get(nav.iconPath);
                float tx = x + 0.015f;
                if (tex >= 0) {
                    constexpr float iconH = 0.023f;
                    const float iconW = iconWidthForHeight(iconH);
                    drawImage(tex, x + 0.013f, ry + (rowH - iconH) * 0.5f, iconW, iconH, sel ? 1.0f : 0.85f);
                    tx = x + 0.013f + iconW + 0.007f;
                } else {
                    drawRect(x + 0.014f, ry + 0.010f, 0.008f, 0.013f,
                             nav.isTransition ? col::kAccentBlue : col::kAccentPink);
                    tx = x + 0.028f;
                }
                const std::string& rawLbl = nav.label.empty() ? nav.destinationId : nav.label;
                const char* dispLbl = i18n::translateNavLabel(rawLbl.c_str());
                drawText(dispLbl, tx, ry + 0.008f, 0.0140f,
                         sel ? col::kTextPrimary : col::kTextSecondary, 0);
                drawText("▸", x + w - 0.016f, ry + 0.007f, 0.0150f,
                         sel ? col::kAccentPink : col::kTextDim, 2);
            } else {
                const int act = idx - navCount;
                const char* label = "";
                std::string rightTxt;
                uint32_t    rightCol = col::kTextSecondary;
                uint32_t    labelCol = sel ? col::kTextPrimary : col::kTextSecondary;

                switch (act) {
                    case 0:
                        label = tr(Str::SceneSpeedAdjust);
                        rightTxt = speedVal;
                        rightCol = col::kAccentPink;
                        break;
                    case 1: {
                        label = tr(Str::SceneActors);
                        char actBuf[32];
                        std::snprintf(actBuf, sizeof(actBuf), "[%dP] ▸", std::max(1, st.actorCount));
                        rightTxt = actBuf;
                        rightCol = col::kAccentPink;
                        break;
                    }
                    case 2:
                        label = tr(Str::SceneUndressToggle);
                        rightTxt = st.actorsUndressed ? tr(Str::StateUndressed) : tr(Str::StateDressed);
                        rightCol = st.actorsUndressed ? col::kAccentPink : col::kTextDim;
                        break;
                    case 3:
                        label = tr(Str::SceneCleanActors);
                        rightTxt = "✦";
                        rightCol = col::kAccentTeal;
                        break;
                    case 4:
                        label = tr(Str::SceneAppearance);
                        rightTxt = "▸";
                        rightCol = col::kAccentPink;
                        break;
                    case 5:
                        label = tr(Str::SceneSwapRoles);
                        if (st.rolePermTotal > 1) {
                            char permBuf[32];
                            std::snprintf(permBuf, sizeof(permBuf), "◂ %d/%d ▸",
                                          st.rolePermIndex + 1, st.rolePermTotal);
                            rightTxt = permBuf;
                        } else {
                            rightTxt = "⇄";
                        }
                        rightCol = col::kAccentBlue;
                        break;
                    case 6:
                        label = tr(Str::SceneFreeCam);
                        rightTxt = st.freeCamActive ? (std::string(tr(Str::On)) + " (" + k.freeCam + ")") : ("(" + k.freeCam + ")");
                        rightCol = st.freeCamActive ? col::kAccentGreen : col::kTextDim;
                        break;
                    case 7:
                        label = tr(Str::SceneCinematicCam);
                        if (st.cinematicCamMode == 1) {
                            rightTxt = std::string(tr(Str::BadgeCine)) + " (" + k.cinematicCam + ")";
                            rightCol = col::kAccentPink;
                        } else if (st.cinematicCamMode == 2) {
                            rightTxt = std::string(tr(Str::BadgePov)) + " " + std::to_string(st.cinematicPovIdx + 1) + " (" + k.cinematicCam + ")";
                            rightCol = col::kAccentPurple;
                        } else {
                            rightTxt = std::string(tr(Str::Off)) + " (" + k.cinematicCam + ")";
                            rightCol = col::kTextDim;
                        }
                        break;
                    case 8: {
                        const bool ru = (i18n::getLang() == i18n::Lang::RU);
                        label = ru ? "Фоторежим и Свет (Студия)" : "PhotoMode & Studio Lighting";
                        if (st.photoFrozen) {
                            rightTxt = "FREEZE (" + k.photoMode + ") ▸";
                            rightCol = col::kAccentTeal;
                        } else if (st.activeLightCount > 0) {
                            rightTxt = "L:" + std::to_string(st.activeLightCount) + " (" + k.photoMode + "/" + k.autoLight + ") ▸";
                            rightCol = col::kAccentAmber;
                        } else {
                            rightTxt = "(" + k.photoMode + "/" + k.autoLight + ") ▸";
                            rightCol = col::kAccentTeal;
                        }
                        break;
                    }
                    case 9:
                        label = tr(Str::SceneAlign);
                        rightTxt = "(" + k.alignMenu + ") ▸";
                        rightCol = col::kAccentBlue;
                        break;
                    case 10:
                        label = tr(Str::SceneSearch);
                        rightTxt = "(" + k.searchMenu + ") ▸";
                        rightCol = col::kAccentPurple;
                        break;
                    case 11:
                        label = tr(Str::SceneFurniture);
                        rightTxt = "▸";
                        rightCol = col::kAccentAmber;
                        break;
                    case 12:
                        label = tr(Str::SceneAutoMode);
                        rightTxt = st.autoModeActive
                                       ? (std::string(tr(Str::On)) + " (" + k.autoMode + ")")
                                       : (std::string(tr(Str::Off)) + " (" + k.autoMode + ")");
                        rightCol = st.autoModeActive ? col::kAccentGreen : col::kTextDim;
                        break;
                    case 13: {
                        const bool isRu = (i18n::getLang() == i18n::Lang::RU);
                        label = isRu ? "Живой мир / Пропы / Архив" : "Living World / Props / Archive";
                        rightTxt = st.settings.privateMode ? (isRu ? "ПРИВАТ ▸" : "PRIVATE ▸") : "▸";
                        rightCol = col::kAccentGreen;
                        break;
                    }
                    case 14:
                        label = tr(Str::StartSettings);
                        rightTxt = "INI ▸";
                        rightCol = col::kTextSecondary;
                        break;
                    case 15:
                        label = tr(Str::StartKeybinds);
                        rightTxt = "KEY ▸";
                        rightCol = col::kAccentTeal;
                        break;
                    case 16:
                        label = tr(Str::SceneEnd);
                        rightTxt = "(" + k.endScene + ")";
                        rightCol = col::kAccentRed;
                        labelCol = sel ? col::kAccentRed : 0xFCA5A5FFu;
                        break;
                    default:
                        break;
                }
                drawText(truncateUtf8(label, 38).c_str(), x + 0.012f, ry + 0.008f, 0.0132f, labelCol, 0);
                drawText(rightTxt.c_str(), x + w - 0.012f, ry + 0.0085f, 0.0114f, rightCol, 2);
            }
        }

        drawScrollbar(x + w - 0.006f, listY, listH - 0.010f, scroll, visible, total);

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        const bool ru = (i18n::getLang() == i18n::Lang::RU);
        char foot[128];
        if (compactActive) {
            std::snprintf(foot, sizeof(foot),
                          ru ? "Enter Выбор  Tab Полное  %d/%d" : "Enter Select  Tab Full  %d/%d",
                          cursor + 1, std::max(1, total));
        } else {
            std::snprintf(foot, sizeof(foot),
                          ru ? "Shift+↑/↓ Группа  Tab Компакт  %d/%d" : "Shift+↑/↓ Group  Tab Compact  %d/%d",
                          cursor + 1, std::max(1, total));
        }
        drawText(foot, x + 0.008f, fy + 0.0065f, 0.0105f, col::kTextDim, 0);
    }

    // 4. ALIGN_MENU (Whole-Scene Move & Per-Actor 6-DOF Position Editor)
    void drawAlignMenu(const UiViewState& st, int cursor, int targetIdx, int stepIdx) {
        const bool wholeScene = (targetIdx <= 0);
        const int  safeStep   = std::clamp(stepIdx, 0, kAlignStepCount - 1);
        const int  rowCount   = wholeScene ? 7 : 10;

        const float x = panelWidth(0.018f);
        constexpr float y = 0.045f;
        const float w = panelWidth(0.295f);
        constexpr float headerH = 0.056f;
        constexpr float rowH    = 0.036f;
        constexpr float footerH = 0.030f;
        const float h           = headerH + static_cast<float>(rowCount) * rowH + footerH + 0.012f;

        using i18n::Str;
        using i18n::tr;
        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);
        drawPanelHeader(x, y, w, headerH, tr(Str::AlignTitle),
                        tr(Str::AlignSubtitle), wholeScene ? col::kAccentTeal : col::kAccentBlue);

        const char* uM = tr(Str::UnitMeters);
        char stepBuf[48];
        std::snprintf(stepBuf, sizeof(stepBuf), "◄ %.3f%s / %.0f° ►",
                      kAlignPosSteps[safeStep], uM, kAlignRotSteps[safeStep]);

        constexpr int kMaxRows = 10;
        char        valBuf[kMaxRows][64]{};
        const char* labels[kMaxRows]{};

        if (wholeScene) {
            auto nz = [](float v) { return (std::fabs(v) < 5e-4f) ? 0.0f : v; };
            auto nr = [](float v) { return (std::fabs(v) < 5e-2f) ? 0.0f : v; };
            std::snprintf(valBuf[0], sizeof(valBuf[0]), "◄ %s ►", tr(Str::AlignAllScene));
            std::snprintf(valBuf[1], sizeof(valBuf[1]), "%s", stepBuf);
            std::snprintf(valBuf[2], sizeof(valBuf[2]), "◄ %+.3f %s ►", nz(st.sceneShiftX), uM);
            std::snprintf(valBuf[3], sizeof(valBuf[3]), "◄ %+.3f %s ►", nz(st.sceneShiftY), uM);
            std::snprintf(valBuf[4], sizeof(valBuf[4]), "◄ %+.3f %s ►", nz(st.sceneShiftZ), uM);
            std::snprintf(valBuf[5], sizeof(valBuf[5]), "◄ %+.1f° ►",  nr(st.sceneShiftRot));
            std::snprintf(valBuf[6], sizeof(valBuf[6]), "[Enter]");

            labels[0] = tr(Str::AlignActor);
            labels[1] = tr(Str::AlignStep);
            labels[2] = tr(Str::AlignOffsetX);
            labels[3] = tr(Str::AlignOffsetY);
            labels[4] = tr(Str::AlignOffsetZ);
            labels[5] = tr(Str::AlignRotation);
            labels[6] = tr(Str::AlignResetScene);
        } else {
            const int actorSlot = targetIdx - 1;
            AlignSlotView slot{};
            if (!st.alignSlots.empty()) {
                const size_t safeIdx = static_cast<size_t>(
                    std::clamp(actorSlot, 0, static_cast<int>(st.alignSlots.size()) - 1));
                slot = st.alignSlots[safeIdx];
            } else {
                slot.label = std::string(tr(Str::ActorLabel)) + " 0";
            }

            const std::string fallbackActor = std::string(tr(Str::ActorLabel)) + " " + std::to_string(actorSlot);
            std::snprintf(valBuf[0], sizeof(valBuf[0]), "◄ %s ►",
                          slot.label.empty() ? fallbackActor.c_str() : slot.label.c_str());
            std::snprintf(valBuf[1], sizeof(valBuf[1]), "%s", stepBuf);
            std::snprintf(valBuf[2], sizeof(valBuf[2]), "◄ %+.3f %s ►", slot.offsetX, uM);
            std::snprintf(valBuf[3], sizeof(valBuf[3]), "◄ %+.3f %s ►", slot.offsetY, uM);
            std::snprintf(valBuf[4], sizeof(valBuf[4]), "◄ %+.3f %s ►", slot.offsetZ, uM);
            std::snprintf(valBuf[5], sizeof(valBuf[5]), "◄ %+.1f° ►",  slot.rotation);
            std::snprintf(valBuf[6], sizeof(valBuf[6]), "◄ %.2fx ►",   slot.scale);
            if (slot.sosBend <= -10) {
                std::snprintf(valBuf[7], sizeof(valBuf[7]), "◄ %s ►", tr(Str::AlignSosFlaccid));
            } else {
                std::snprintf(valBuf[7], sizeof(valBuf[7]), "◄ %+d ►", slot.sosBend);
            }
            std::snprintf(valBuf[8], sizeof(valBuf[8]), "[Enter]");
            std::snprintf(valBuf[9], sizeof(valBuf[9]), "[Enter]");

            labels[0] = tr(Str::AlignActor);
            labels[1] = tr(Str::AlignStep);
            labels[2] = tr(Str::AlignOffsetX);
            labels[3] = tr(Str::AlignOffsetY);
            labels[4] = tr(Str::AlignOffsetZ);
            labels[5] = tr(Str::AlignRotation);
            labels[6] = tr(Str::AlignScale);
            labels[7] = tr(Str::AlignSosBend);
            labels[8] = tr(Str::AlignReset);
            labels[9] = tr(Str::AlignSave);
        }

        const int sepRow = wholeScene ? 6 : 8;
        const uint32_t accent = wholeScene ? col::kAccentTeal : col::kAccentBlue;
        const uint32_t selBg  = wholeScene ? 0x14B8A638u : 0x3B82F638u;

        const float listY = y + headerH + 0.006f;
        for (int i = 0; i < rowCount; ++i) {
            const float ry = listY + static_cast<float>(i) * rowH;
            const bool sel = (i == cursor);
            if (i == sepRow) {
                drawRect(x + 0.010f, ry - 0.001f, w - 0.020f, 0.0014f, col::kSeparator);
            }
            if (sel) {
                drawRect(x + 0.006f, ry + 0.002f, w - 0.012f, rowH - 0.004f, selBg);
                drawRect(x + 0.006f, ry + 0.002f, 0.0032f, rowH - 0.004f, accent);
            }
            uint32_t vc = sel ? accent : col::kTextPrimary;
            if (wholeScene) {
                if (i == 0) vc = col::kAccentTeal;
                else if (i == 6) vc = col::kAccentAmber;
            } else {
                if (i == 9) vc = col::kAccentGreen;
                else if (i == 8) vc = col::kAccentAmber;
            }
            drawText(labels[i], x + 0.014f, ry + 0.009f, 0.0140f,
                     sel ? col::kTextPrimary : col::kTextSecondary, 0);
            drawText(valBuf[i], x + w - 0.014f, ry + 0.009f, 0.0135f, vc, 2);
        }

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        drawText(tr(Str::AlignFooter),
                 x + 0.010f, fy + 0.007f, 0.0115f, col::kTextDim, 0);
    }

    // 5. SEARCH_MENU (5,000+ Scene Categorized, Pack-Filtered & Text-Searchable Browser)
    void drawSearchMenu(const UiViewState& st, int cursor, int scroll, SceneCategory cat, int packIdx,
                        const char* searchQuery, int searchQueryLen, bool searchTyping, ULONGLONG nowMs,
                        SceneStage stage = SceneStage::ALL, int expandedIdx = -1) {
        const float x = panelWidth(0.018f);
        constexpr float y = 0.045f;
        const float w = panelWidth(0.320f);
        constexpr float headerH    = 0.052f;
        constexpr float searchBarH = 0.028f;
        constexpr float tabsH      = 0.028f;
        constexpr float packBarH   = 0.026f;
        constexpr float stageBarH  = 0.026f;
        constexpr float rowH       = 0.032f;
        constexpr float footerH    = 0.028f;

        const int nPacks = st.availablePacks ? static_cast<int>(st.availablePacks->size()) : 0;
        const int safePackIdx = (nPacks > 0) ? std::clamp(packIdx, 0, nPacks - 1) : 0;

        int found = 0;  // scenes matching the filters (rows of an unfolded sequence that do not match excluded)
        const auto filtered = filterScenes(st, cat, safePackIdx, searchQuery, searchQueryLen, stage, expandedIdx,
                                           &found);
        const int total   = static_cast<int>(filtered.size());
        clampScroll(cursor, scroll, total);
        const int visible = std::min(std::max(1, total), kMaxVisibleRows);
        const float listH = static_cast<float>(visible) * rowH + 0.010f;
        const float h     = headerH + searchBarH + tabsH + packBarH + stageBarH + listH + footerH;

        using i18n::Str;
        using i18n::tr;
        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);

        char sub[160];
        if (st.sceneActive) {
            std::snprintf(sub, sizeof(sub), tr(Str::SearchSubActiveFmt),
                          categoryLabel(cat), found, std::max(1, st.actorCount));
        } else {
            std::snprintf(sub, sizeof(sub), tr(Str::SearchSubIdleFmt),
                          categoryLabel(cat), found);
        }
        drawPanelHeader(x, y, w, headerH, tr(Str::SearchTitle), sub, col::kAccentPurple);

        // Text Search Bar right under Header
        const float sy = y + headerH + 0.004f;
        const float sbH = searchBarH - 0.005f;
        const uint32_t sbBg     = searchTyping ? 0x1F2937F0u : col::kFooterBg;
        const uint32_t sbBorder = searchTyping ? col::kAccentPink
                                               : (searchQueryLen > 0 ? col::kAccentPurple : col::kBorder);
        drawFrameBox(x + 0.008f, sy, w - 0.016f, sbH, sbBg, sbBorder);
        drawRect(x + 0.008f, sy, 0.0030f, sbH,
                 searchTyping ? col::kAccentPink : (searchQueryLen > 0 ? col::kAccentPurple : col::kTextDim));

        char searchLeft[128];
        uint32_t searchLeftCol = col::kTextDim;
        if (searchTyping) {
            const bool blink = ((nowMs / 450ULL) % 2ULL) == 0ULL;
            std::snprintf(searchLeft, sizeof(searchLeft), "%s: %s%s",
                          tr(Str::SearchLabel), searchQuery, blink ? "_" : " ");
            searchLeftCol = col::kTextPrimary;
        } else if (searchQueryLen > 0) {
            std::snprintf(searchLeft, sizeof(searchLeft), "%s: %s", tr(Str::SearchLabel), searchQuery);
            searchLeftCol = col::kAccentPink;
        } else {
            std::snprintf(searchLeft, sizeof(searchLeft), "%s", tr(Str::SearchPlaceholder));
            searchLeftCol = col::kTextDim;
        }
        drawText(searchLeft, x + 0.016f, sy + 0.0045f, 0.0124f, searchLeftCol, 0);

        char searchRight[64];
        uint32_t searchRightCol = col::kTextSecondary;
        if (searchTyping) {
            std::snprintf(searchRight, sizeof(searchRight), tr(Str::SearchMatchesTypingFmt), found);
            searchRightCol = (found == 0 && searchQueryLen > 0) ? col::kAccentRed : col::kAccentPink;
        } else if (searchQueryLen > 0) {
            std::snprintf(searchRight, sizeof(searchRight), tr(Str::SearchMatchesClearFmt), found);
            searchRightCol = (found == 0) ? col::kAccentRed : col::kAccentPurple;
        } else {
            std::snprintf(searchRight, sizeof(searchRight), tr(Str::SearchTotalFmt), found);
            searchRightCol = col::kTextDim;
        }
        drawText(searchRight, x + w - 0.015f, sy + 0.0052f, 0.0110f, searchRightCol, 2);

        // Category Tabs bar
        const float ty = y + headerH + searchBarH + 0.003f;
        constexpr int nTabs = static_cast<int>(SceneCategory::COUNT);
        const float tabW = (w - 0.012f) / static_cast<float>(nTabs);
        for (int t = 0; t < nTabs; ++t) {
            const SceneCategory sc = static_cast<SceneCategory>(t);
            const bool active = (sc == cat);
            const float tx = x + 0.006f + static_cast<float>(t) * tabW;
            drawRect(tx + 0.001f, ty, tabW - 0.002f, tabsH - 0.006f,
                     active ? col::kTabActiveBg : col::kTabInactiveBg);
            if (active) {
                drawRect(tx + 0.001f, ty + tabsH - 0.0085f, tabW - 0.002f, 0.0025f, col::kAccentPink);
            }
            drawText(categoryLabel(sc), tx + tabW * 0.5f, ty + 0.0045f, 0.0096f,
                     active ? col::kTextPrimary : col::kTextSecondary, 1);
        }

        // Compact Pack Filter Bar right under Category Tabs
        const float py = y + headerH + searchBarH + tabsH + 0.002f;
        drawRect(x + 0.006f, py, w - 0.012f, packBarH - 0.004f, col::kFooterBg);
        drawRect(x + 0.006f, py, 0.0028f, packBarH - 0.004f,
                 (safePackIdx > 0) ? col::kAccentTeal : col::kAccentPurple);

        // "◄ Пак: OARE — 12 (289) ►": scenes found with the current query/filters, the pack's total in parentheses
        char packLeft[128];
        if (nPacks > 0) {
            const PackOptionView& pk = (*st.availablePacks)[static_cast<size_t>(safePackIdx)];
            const char* pkLbl = pk.name.empty() ? tr(Str::CatAll) : pk.label.c_str();
            std::snprintf(packLeft, sizeof(packLeft), tr(Str::SearchPackFmt),
                          pkLbl, found, pk.sceneCount);
        } else {
            std::snprintf(packLeft, sizeof(packLeft), tr(Str::SearchPackFallbackFmt),
                          tr(Str::CatAll), found, st.loadedSceneCount);
        }
        drawText(truncateUtf8(packLeft, 28).c_str(), x + 0.013f, py + 0.0040f, 0.0108f,
                 (safePackIdx > 0) ? col::kAccentTeal : col::kTextPrimary, 0);
        drawText(tr(Str::SearchPackHint), x + w - 0.010f, py + 0.0048f, 0.0096f,
                 col::kTextDim, 2);

        // Stage filter tabs (R): All / Endings / First / Middle
        const float gy = y + headerH + searchBarH + tabsH + packBarH + 0.001f;
        constexpr int nStages = static_cast<int>(SceneStage::COUNT);
        const float stW = (w - 0.012f) / static_cast<float>(nStages);
        for (int t = 0; t < nStages; ++t) {
            const SceneStage sg = static_cast<SceneStage>(t);
            const bool active = (sg == stage);
            const float tx = x + 0.006f + static_cast<float>(t) * stW;
            drawRect(tx + 0.001f, gy, stW - 0.002f, stageBarH - 0.006f, active ? 0x14B8A655u : col::kTabInactiveBg);
            if (active) {
                drawRect(tx + 0.001f, gy + stageBarH - 0.0085f, stW - 0.002f, 0.0025f, col::kAccentTeal);
            }
            drawText(stageLabel(sg), tx + stW * 0.5f, gy + 0.0040f, 0.0108f,
                     active ? col::kTextPrimary : col::kTextSecondary, 1);
        }

        const float listY = y + headerH + searchBarH + tabsH + packBarH + stageBarH + 0.004f;
        if (total == 0) {
            if (stage != SceneStage::ALL &&
                !filterScenes(st, cat, safePackIdx, searchQuery, searchQueryLen).empty()) {
                drawText(tr(Str::SearchEmptyStage), x + w * 0.5f, listY + 0.009f, 0.0130f, col::kTextDim, 1);
            } else if (searchQueryLen > 0) {
                char emptyMsg[160];
                std::snprintf(emptyMsg, sizeof(emptyMsg), tr(Str::SearchEmptyQueryFmt), searchQuery);
                drawText(emptyMsg, x + w * 0.5f, listY + 0.009f, 0.0130f, col::kTextDim, 1);
            } else {
                drawText(tr(Str::SearchEmptyFilter),
                         x + w * 0.5f, listY + 0.009f, 0.0130f, col::kTextDim, 1);
            }
        } else {
            const bool showPackTag = (safePackIdx == 0);
            for (int vi = 0; vi < visible; ++vi) {
                const int idx = scroll + vi;
                if (idx >= total) break;
                const SceneEntryView& sc = *filtered[static_cast<size_t>(idx)];
                const float ry = listY + static_cast<float>(vi) * rowH;
                const bool sel = (idx == cursor);
                // Scenes of an expanded sequence are listed indented under its first scene
                const bool  seqChild = isSequenceChildRow(st, sc, expandedIdx);
                const float ix       = x + (seqChild ? 0.031f : 0.013f);

                if (seqChild) {
                    drawRect(x + 0.019f, ry, 0.0016f, rowH, col::kAccentTeal);
                }
                if (sel) {
                    drawRect(x + 0.006f, ry + 0.0015f, w - 0.016f, rowH - 0.003f, 0xA855F738u);
                    drawRect(x + 0.006f, ry + 0.0015f, 0.0032f, rowH - 0.003f, col::kAccentPurple);
                }

                const int tex = iconCache_.get(sc.iconPath);
                constexpr float iconH = 0.023f;
                const float iconW = iconWidthForHeight(iconH);
                const float tx = ix + std::max(iconW, 0.016f) + 0.007f;
                if (tex >= 0) {
                    drawImage(tex, ix, ry + (rowH - iconH) * 0.5f, iconW, iconH, sel ? 1.0f : 0.80f);
                } else {
                    // Crisp category/actor fallback glyph when icon texture isn't loaded
                    uint32_t gCol = col::kAccentBlue;
                    const char* glyph = "•";
                    if (sc.categoryMask & (1u << static_cast<uint8_t>(SceneCategory::SEX))) {
                        gCol = col::kAccentPink;
                        glyph = "♥";
                    } else if (sc.categoryMask & (1u << static_cast<uint8_t>(SceneCategory::ORAL))) {
                        gCol = col::kAccentPurple;
                        glyph = "♦";
                    } else if (sc.categoryMask & (1u << static_cast<uint8_t>(SceneCategory::FURNITURE))) {
                        gCol = col::kAccentAmber;
                        glyph = "■";
                    } else if (sc.categoryMask & (1u << static_cast<uint8_t>(SceneCategory::FOREPLAY))) {
                        gCol = col::kAccentTeal;
                        glyph = "✦";
                    } else if (sc.actorCount == 1) {
                        gCol = col::kAccentBlue;
                        glyph = "1";
                    } else if (sc.actorCount >= 3) {
                        gCol = col::kAccentPurple;
                        glyph = "+";
                    }
                    drawRect(ix, ry + 0.0060f, 0.016f, 0.021f, (gCol & 0xFFFFFF00u) | 0x30u);
                    drawText(glyph, ix + 0.008f, ry + 0.0080f, 0.0122f, gCol, 1);
                }

                // Right badges: [Pack] (when Pack: All) + [XP] + optional furniture + position in an ordered
                // sequence ("3/5": 1 = first scene, 5/5 = ending)
                char tag[112];
                const char* pkStr = sc.modpack.empty() ? "OStim" : sc.modpack.c_str();
                const char* furnStr = i18n::translateFurnitureType(sc.furnitureType.c_str());
                const bool hasFurn = (furnStr && furnStr[0] != '\0');
                if (showPackTag) {
                    if (hasFurn) {
                        std::snprintf(tag, sizeof(tag), "[%s] [%dP] %s",
                                      pkStr, sc.actorCount, furnStr);
                    } else {
                        std::snprintf(tag, sizeof(tag), "[%s] [%dP]", pkStr, sc.actorCount);
                    }
                } else {
                    if (hasFurn) {
                        std::snprintf(tag, sizeof(tag), "[%dP] • %s", sc.actorCount, furnStr);
                    } else {
                        std::snprintf(tag, sizeof(tag), "[%dP]", sc.actorCount);
                    }
                }
                const bool inSeq = (sc.seqPos > 0 && sc.seqLen > 0);
                if (inSeq) {
                    const size_t tl = std::strlen(tag);
                    std::snprintf(tag + tl, sizeof(tag) - tl, "  %d/%d", sc.seqPos, sc.seqLen);
                }

                // Name; "[+]" / "[-]" marks the first scene of a sequence (X unfolds / folds it).
                // Cut only where it would run into the tag on the right (widths estimated: no text metrics API).
                const float nameCharW = iconWidthForHeight(0.0120f) * 0.54f;
                const float tagCharW  = iconWidthForHeight(0.0104f) * 0.54f;
                const float tagLeft   = (x + w - 0.012f) - static_cast<float>(utf8Codepoints(tag)) * tagCharW;
                const float room      = tagLeft - 0.009f - tx;
                const size_t maxNameChars =
                    static_cast<size_t>(std::clamp(room / std::max(nameCharW, 1e-4f), 8.0f, 200.0f));
                const std::string& baseName = sc.name.empty() ? sc.sceneId : sc.name;
                std::string nm;
                if (sc.stage == SceneStage::FIRST && !seqChild) {
                    const bool open = (st.allScenes && expandedIdx >= 0 &&
                                       expandedIdx < static_cast<int>(st.allScenes->size()) &&
                                       &sc == &(*st.allScenes)[static_cast<size_t>(expandedIdx)]);
                    nm = std::string(open ? "[-] " : "[+] ") + truncateUtf8(baseName, maxNameChars > 4u ? maxNameChars - 4u : 4u);
                } else {
                    nm = truncateUtf8(baseName, maxNameChars);
                }
                drawText(nm.c_str(), tx, ry + 0.008f, 0.0120f,
                         sel ? col::kTextPrimary : col::kTextSecondary, 0);
                uint32_t tagCol = col::kTextDim;
                if (hasFurn) {
                    tagCol = col::kAccentAmber;
                } else if (sc.actorCount >= 3) {
                    tagCol = col::kAccentPurple;
                } else if (sc.actorCount == 1) {
                    tagCol = col::kAccentBlue;
                } else if (showPackTag) {
                    tagCol = col::kTextSecondary;
                }
                drawText(tag, x + w - 0.012f, ry + 0.0085f, 0.0104f, tagCol, 2);
            }
            drawScrollbar(x + w - 0.007f, listY, listH - 0.010f, scroll, visible, total);
        }

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        char foot[160];
        if (searchTyping) {
            std::snprintf(foot, sizeof(foot), "%s", tr(Str::SearchFooterTyping));
        } else if (searchQueryLen > 0) {
            std::snprintf(foot, sizeof(foot), tr(Str::SearchFooterQueryFmt),
                          total > 0 ? (cursor + 1) : 0, total);
        } else {
            std::snprintf(foot, sizeof(foot), tr(Str::SearchFooterDefaultFmt),
                          total > 0 ? (cursor + 1) : 0, total);
        }
        drawText(foot, x + 0.008f, fy + 0.0065f, 0.0096f, searchTyping ? col::kAccentPink : col::kTextDim, 0);
    }

    // 6. FURNITURE_MENU
    void drawFurnitureMenu(const UiViewState& st, int cursor, int scroll) {
        const float x = panelWidth(0.018f);
        constexpr float y = 0.045f;
        const float w = panelWidth(0.265f);
        constexpr float headerH = 0.056f;
        constexpr float rowH    = 0.036f;
        constexpr float footerH = 0.030f;

        const int nFurn   = static_cast<int>(st.nearbyFurniture.size());
        const int total   = nFurn + 2;
        const int visible = std::min(total, kMaxVisibleRows);
        const float listH = static_cast<float>(visible) * rowH + 0.010f;
        const float h     = headerH + listH + footerH;

        using i18n::Str;
        using i18n::tr;
        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);
        char sub[96];
        std::snprintf(sub, sizeof(sub), tr(Str::FurnSubFmt), nFurn);
        drawPanelHeader(x, y, w, headerH, tr(Str::FurnTitle), sub, col::kAccentAmber);

        const char* uM = tr(Str::UnitMeters);
        const float listY = y + headerH + 0.005f;
        for (int vi = 0; vi < visible; ++vi) {
            const int idx = scroll + vi;
            if (idx >= total) break;
            const float ry = listY + static_cast<float>(vi) * rowH;
            const bool sel = (idx == cursor);

            if (sel) {
                drawRect(x + 0.006f, ry + 0.002f, w - 0.016f, rowH - 0.004f, 0xF59E0B38u);
                drawRect(x + 0.006f, ry + 0.002f, 0.0032f, rowH - 0.004f, col::kAccentAmber);
            }

            if (idx == 0) {
                drawText(tr(Str::FurnGroundPos), x + 0.014f, ry + 0.009f, 0.0140f,
                         sel ? col::kTextPrimary : col::kTextSecondary, 0);
                char zeroDist[24];
                std::snprintf(zeroDist, sizeof(zeroDist), "0.0%s", uM);
                drawText(zeroDist, x + w - 0.016f, ry + 0.0095f, 0.0125f, col::kAccentGreen, 2);
            } else if (idx <= nFurn) {
                const FurnitureSpotView& f = st.nearbyFurniture[static_cast<size_t>(idx - 1)];
                const char* locName = i18n::translateFurnitureType(f.type.c_str());
                char leftBuf[96];
                std::snprintf(leftBuf, sizeof(leftBuf), "%s (%s)",
                              (locName && locName[0]) ? locName : f.type.c_str(), f.type.c_str());
                char distBuf[32];
                std::snprintf(distBuf, sizeof(distBuf), "%.1f%s", f.distanceMeters, uM);
                drawText(leftBuf, x + 0.014f, ry + 0.009f, 0.0138f,
                         sel ? col::kTextPrimary : col::kTextSecondary, 0);
                drawText(distBuf, x + w - 0.016f, ry + 0.0095f, 0.0125f, col::kAccentAmber, 2);
            } else {
                drawText(tr(Str::FurnRescan), x + 0.014f, ry + 0.009f, 0.0138f,
                         sel ? col::kAccentBlue : col::kTextSecondary, 0);
            }
        }

        drawScrollbar(x + w - 0.007f, listY, listH - 0.010f, scroll, visible, total);

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        drawText(tr(Str::FurnFooter),
                 x + 0.010f, fy + 0.007f, 0.0115f, col::kTextDim, 0);
    }

    // 7. SETTINGS_MENU (Categorized 6-Tab OStim MCM-Style Configuration)
    void drawSettingsMenu(const UiViewState& st, int cursor, int scroll, SettingsTab tab) {
        const float x = panelWidth(0.018f);
        constexpr float y = 0.045f;
        const float w = panelWidth(0.335f);
        constexpr float headerH = 0.056f;
        constexpr float tabsH   = 0.030f;
        constexpr float rowH    = 0.034f;
        constexpr float footerH = 0.030f;

        int itemCount = 0;
        const SettingItemDesc* items = settingsTabItems(tab, itemCount);
        const int totalRows = itemCount + 2;  // +2: Save INI, Reset Defaults
        clampScroll(cursor, scroll, totalRows);

        const int visible = std::min(totalRows, kMaxVisibleRows);
        const float listH = static_cast<float>(visible) * rowH + 0.010f;
        const bool isRu = (i18n::getLang() == i18n::Lang::RU);
        const char* curDesc = nullptr;
        if (cursor >= 0 && cursor < itemCount) {
            const SettingItemDesc& cd = items[cursor];
            if (cd.customDescRu && cd.customDescEn) {
                curDesc = isRu ? cd.customDescRu : cd.customDescEn;
            } else {
                curDesc = i18n::settingDesc(cd.labelId);
            }
        }
        const float descH = (curDesc != nullptr) ? 0.030f : 0.0f;
        const float h     = headerH + tabsH + listH + descH + footerH;

        using i18n::Str;
        using i18n::tr;
        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);

        char sub[160];
        std::snprintf(sub, sizeof(sub), tr(Str::SettingsSubFmt),
                      settingsTabLabel(tab), itemCount);
        drawPanelHeader(x, y, w, headerH, tr(Str::SettingsTitle), sub, col::kAccentTeal);

        // 7-Tab Bar matching SEARCH_MENU visual style
        const float ty = y + headerH + 0.004f;
        constexpr int nTabs = static_cast<int>(SettingsTab::COUNT);
        const float tabW = (w - 0.016f) / static_cast<float>(nTabs);
        for (int t = 0; t < nTabs; ++t) {
            const SettingsTab stTab = static_cast<SettingsTab>(t);
            const bool active = (stTab == tab);
            const float tx = x + 0.008f + static_cast<float>(t) * tabW;
            drawRect(tx + 0.001f, ty, tabW - 0.002f, tabsH - 0.006f,
                     active ? 0x14B8A655u : col::kTabInactiveBg);
            if (active) {
                drawRect(tx + 0.001f, ty + tabsH - 0.0085f, tabW - 0.002f, 0.0025f, col::kAccentTeal);
            }
            drawText(settingsTabLabel(stTab), tx + tabW * 0.5f, ty + 0.0045f, 0.0102f,
                     active ? col::kTextPrimary : col::kTextSecondary, 1);
        }

        const OStimConfig& c = st.settings;
        auto boolTxt = [](bool v) { return i18n::tr(v ? i18n::Str::On : i18n::Str::Off); };
        auto boolCol = [](bool v) { return v ? col::kAccentGreen : col::kTextDim; };

        const float listY = y + headerH + tabsH + 0.004f;
        for (int vi = 0; vi < visible; ++vi) {
            const int idx = scroll + vi;
            if (idx >= totalRows) break;
            const float ry = listY + static_cast<float>(vi) * rowH;
            const bool sel = (idx == cursor);

            if (idx == itemCount) {
                drawRect(x + 0.010f, ry - 0.001f, w - 0.020f, 0.0014f, col::kSeparator);
            }
            if (sel) {
                drawRect(x + 0.006f, ry + 0.0015f, w - 0.016f, rowH - 0.003f, 0x14B8A638u);
                drawRect(x + 0.006f, ry + 0.0015f, 0.0032f, rowH - 0.003f, col::kAccentTeal);
            }

            if (idx == itemCount) {
                drawText(tr(Str::SettingsSaveIni), x + 0.014f, ry + 0.008f, 0.0136f,
                         sel ? col::kTextPrimary : col::kTextSecondary, 0);
                drawText("[Enter]", x + w - 0.016f, ry + 0.0085f, 0.0130f, col::kAccentGreen, 2);
                continue;
            }
            if (idx == itemCount + 1) {
                drawText(tr(Str::SettingsResetDefaults), x + 0.014f, ry + 0.008f, 0.0136f,
                         sel ? col::kTextPrimary : col::kTextSecondary, 0);
                drawText("[Enter]", x + w - 0.016f, ry + 0.0085f, 0.0130f, col::kAccentAmber, 2);
                continue;
            }

            const SettingItemDesc& desc = items[idx];
            char val[64] = {};
            uint32_t vc = col::kAccentTeal;

            if (desc.kind == SettingKind::Language) {
                i18n::formatLanguageSettingValue(c.language, val, sizeof(val));
                vc = col::kAccentPink;
            } else if (desc.kind == SettingKind::VsuMode && desc.iField != nullptr) {
                const int mv = std::clamp(c.*(desc.iField), 0, 2);
                const char* mTxt = (mv == 1) ? tr(Str::VsuStaged)
                                 : (mv == 2) ? tr(Str::VsuBottomOnly)
                                             : tr(Str::VsuOff);
                std::snprintf(val, sizeof(val), "◄ %s ►", mTxt);
                vc = (mv == 0) ? col::kTextDim : col::kAccentPink;
            } else if (desc.kind == SettingKind::Bool && desc.bField != nullptr) {
                const bool bv = c.*(desc.bField);
                std::snprintf(val, sizeof(val), "%s", boolTxt(bv));
                vc = boolCol(bv);
            } else if (desc.kind == SettingKind::IntCount && desc.iField != nullptr) {
                std::snprintf(val, sizeof(val), "◄ %d ►", c.*(desc.iField));
            } else if (desc.kind == SettingKind::IntDollars && desc.iField != nullptr) {
                std::snprintf(val, sizeof(val), "◄ $%d ►", c.*(desc.iField));
                vc = col::kAccentAmber;
            } else if (desc.kind == SettingKind::AftercareEnum && desc.iField != nullptr) {
                const int m = std::clamp(c.*(desc.iField), 0, 4);
                static const char* kEnModes[5] = {"Auto", "Cuddle", "Sleep", "Smoke", "Redress"};
                static const char* kRuModes[5] = {"Авто", "Объятия", "Сон", "Перекур", "Одевание"};
                std::snprintf(val, sizeof(val), "◄ %s ►", isRu ? kRuModes[m] : kEnModes[m]);
                vc = col::kAccentPink;
            } else if (desc.fField != nullptr) {
                const float fv = c.*(desc.fField);
                switch (desc.kind) {
                    case SettingKind::FloatPct:
                        std::snprintf(val, sizeof(val), "◄ %d%% ►", static_cast<int>(std::lround(fv * 100.0f)));
                        break;
                    case SettingKind::FloatRawPct:
                        std::snprintf(val, sizeof(val), "◄ %.0f%% ►", fv);
                        break;
                    case SettingKind::FloatMult:
                        std::snprintf(val, sizeof(val), "◄ %.1fx ►", fv);
                        break;
                    case SettingKind::FloatSec:
                        std::snprintf(val, sizeof(val), "◄ %.1f%s ►", fv, tr(Str::UnitSec));
                        break;
                    case SettingKind::FloatMeters:
                        std::snprintf(val, sizeof(val), "◄ %.0f%s ►", fv, tr(Str::UnitMeters));
                        break;
                    case SettingKind::FloatSpeed:
                        std::snprintf(val, sizeof(val), "◄ %.1f %s ►", fv, tr(Str::UnitMetersPerSec));
                        break;
                    case SettingKind::FloatDeg:
                        std::snprintf(val, sizeof(val), "◄ %.0f° ►", fv);
                        break;
                    case SettingKind::FloatRate:
                        std::snprintf(val, sizeof(val), "◄ %.2f%s ►", fv, tr(Str::UnitPerSec));
                        break;
                    default:
                        std::snprintf(val, sizeof(val), "◄ %.2f ►", fv);
                        break;
                }
            }

            const char* lblTxt = (desc.customRu && desc.customEn)
                                     ? (isRu ? desc.customRu : desc.customEn)
                                     : tr(desc.labelId);
            drawText(lblTxt, x + 0.014f, ry + 0.008f, 0.0136f,
                     sel ? col::kTextPrimary : col::kTextSecondary, 0);
            drawText(val, x + w - 0.016f, ry + 0.0085f, 0.0130f, vc, 2);
        }

        drawScrollbar(x + w - 0.007f, listY, listH - 0.010f, scroll, visible, totalRows);

        if (curDesc != nullptr) {
            const float dy = y + h - footerH - descH;
            drawRect(x, dy, w, descH, 0x0F172AE6u);
            drawRect(x, dy, w, 0.0014f, col::kSeparator);
            drawText(curDesc, x + 0.010f, dy + 0.0075f, 0.0108f, col::kTextSecondary, 0);
        }

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        drawText(tr(Str::SettingsFooter),
                 x + 0.010f, fy + 0.007f, 0.0115f, col::kTextDim, 0);
    }

    // KEYBINDS_MENU: list of rebindable keys + their current key labels, with inline capture prompt.
    void drawKeybindsMenu(const UiViewState& st, int cursor, int scroll, int rebindCap) {
        const float x = panelWidth(0.018f);
        constexpr float y = 0.045f;
        const float w = panelWidth(0.285f);
        constexpr float headerH = 0.056f;
        constexpr float rowH    = 0.034f;
        constexpr float footerH = 0.030f;

        const int total   = kKeybindCount + 1;  // +reset row
        const int visible = std::min(total, kMaxVisibleRows);
        const float listH = static_cast<float>(visible) * rowH + 0.010f;
        const float h     = headerH + listH + footerH;

        using i18n::Str;
        using i18n::tr;
        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);
        drawPanelHeader(x, y, w, headerH, tr(Str::KeybindsTitle),
                        tr(Str::KeybindsSubtitle), col::kAccentTeal);

        const OStimConfig& c = st.settings;
        const float listY = y + headerH + 0.005f;
        for (int vi = 0; vi < visible; ++vi) {
            const int idx = scroll + vi;
            if (idx >= total) break;
            const float ry = listY + static_cast<float>(vi) * rowH;
            const bool sel = (idx == cursor);

            if (idx == kKeybindCount) {
                drawRect(x + 0.010f, ry - 0.001f, w - 0.020f, 0.0014f, col::kSeparator);
            }
            if (sel) {
                drawRect(x + 0.006f, ry + 0.0015f, w - 0.016f, rowH - 0.003f, 0x14B8A638u);
                drawRect(x + 0.006f, ry + 0.0015f, 0.0032f, rowH - 0.003f, col::kAccentTeal);
            }

            if (idx < kKeybindCount) {
                const auto& kr = keybindRows()[idx];
                const DWORD vk = c.*(kr.field);
                const bool capturing = (rebindCap == idx);
                const std::string keyLbl = capturing ? std::string(tr(Str::KbPressKey))
                                                     : ("[ " + OStimConfig::vkToShortLabel(vk) + " ]");
                const char* rowLbl = kr.customRu
                                         ? ((i18n::getLang() == i18n::Lang::RU) ? kr.customRu : kr.customEn)
                                         : tr(kr.labelId);
                drawText(rowLbl, x + 0.014f, ry + 0.008f, 0.0136f,
                         sel ? col::kTextPrimary : col::kTextSecondary, 0);
                drawText(keyLbl.c_str(), x + w - 0.016f, ry + 0.0085f, 0.0130f,
                         capturing ? col::kAccentAmber : (sel ? col::kTextPrimary : col::kAccentTeal), 2);
            } else {
                drawText(tr(Str::KbResetDefaults), x + 0.014f, ry + 0.008f, 0.0136f,
                         sel ? col::kTextPrimary : col::kTextSecondary, 0);
                drawText("[Enter]", x + w - 0.016f, ry + 0.0085f, 0.0130f, col::kAccentGreen, 2);
            }
        }

        drawScrollbar(x + w - 0.007f, listY, listH - 0.010f, scroll, visible, total);

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        const char* footer = (rebindCap >= 0) ? tr(Str::KbFooterCapture) : tr(Str::KbFooterDefault);
        drawText(footer, x + 0.010f, fy + 0.007f, 0.0115f, col::kTextDim, 0);
    }

    // 8. APPEARANCE_MENU (Appearance / Anatomy Customizer & Presets)
    void drawAppearanceMenu(const UiViewState& st, int cursor, int scroll, int targetIdx, int presetIdx) {
        using i18n::Str;
        using i18n::tr;

        const bool inScene     = st.sceneActive && !st.actors.empty();
        const int  targetCount = inScene ? static_cast<int>(st.actors.size()) : 2;
        const int  safeTarget  = std::clamp(targetIdx, 0, std::max(0, targetCount - 1));

        bool             isFemale    = true;
        bool             isPlayer    = false;
        bool             isDressed   = false;
        bool             hasApplyAll = false;
        FemaleAppearance femApp{};
        MaleAppearance   maleApp{};
        std::string      targetLabel;

        if (inScene) {
            const ActorHudView& a = st.actors[static_cast<size_t>(safeTarget)];
            isFemale    = a.isFemale;
            isPlayer    = a.isPlayer;
            isDressed   = !a.isUndressed;
            hasApplyAll = (countSameGenderActors(st, isFemale) >= 2);
            femApp      = a.femaleApp;
            maleApp     = a.maleApp;

            char tbuf[128];
            const std::string fallbackNm = std::string(tr(Str::ActorLabel)) + " " + std::to_string(safeTarget + 1);
            std::snprintf(tbuf, sizeof(tbuf), "[%d/%d] %s",
                          safeTarget + 1, targetCount,
                          a.label.empty() ? fallbackNm.c_str() : a.label.c_str());
            targetLabel = tbuf;
        } else {
            isFemale    = (safeTarget == 0);
            isPlayer    = false;
            isDressed   = false;
            hasApplyAll = false;
            femApp      = st.defaultFemale;
            maleApp     = st.defaultMale;
            targetLabel = tr(isFemale ? Str::AppTargetFemale : Str::AppTargetMale);
        }

        AppRowKind rows[13];
        const int totalRows = buildAppearanceRows(isFemale, hasApplyAll, rows);
        clampScroll(cursor, scroll, totalRows);

        const int nPresets = static_cast<int>(st.appearancePresets.size());
        const int safePreset = (nPresets > 0) ? std::clamp(presetIdx, 0, nPresets - 1) : 0;
        const AppearancePreset* curPreset = (nPresets > 0) ? &st.appearancePresets[static_cast<size_t>(safePreset)] : nullptr;
        const bool isBuiltinPreset = (curPreset != nullptr && curPreset->builtin);

        const float x            = panelWidth(0.018f);
        constexpr float y        = 0.045f;
        const float w            = panelWidth(0.355f);
        constexpr float headerH  = 0.056f;
        constexpr float rowH     = 0.032f;
        constexpr float descBoxH = 0.054f;
        constexpr float footerH  = 0.030f;

        const int visible  = std::min(totalRows, kMaxVisibleRows);
        const float listH  = static_cast<float>(visible) * rowH + 0.012f;
        const float h      = headerH + listH + descBoxH + footerH;

        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);
        drawPanelHeader(x, y, w, headerH, tr(Str::AppTitle),
                        tr(inScene ? Str::AppSubInScene : Str::AppSubDefault), col::kAccentPink);

        auto boolTxt = [](bool v) { return i18n::tr(v ? i18n::Str::On : i18n::Str::Off); };
        auto boolCol = [](bool v) { return v ? col::kAccentGreen : col::kTextDim; };

        const float listY = y + headerH + 0.006f;
        for (int vi = 0; vi < visible; ++vi) {
            const int idx = scroll + vi;
            if (idx >= totalRows) break;
            const AppRowKind rk = rows[idx];
            const float ry = listY + static_cast<float>(vi) * rowH;
            const bool sel = (idx == cursor);

            if (rk == AppRowKind::Remember || rk == AppRowKind::ApplyAllGender) {
                drawRect(x + 0.010f, ry - 0.001f, w - 0.020f, 0.0014f, col::kSeparator);
            }
            if (sel) {
                drawRect(x + 0.006f, ry + 0.0015f, w - 0.016f, rowH - 0.003f, col::kAccentPinkSoft);
                drawRect(x + 0.006f, ry + 0.0015f, 0.0032f, rowH - 0.003f, col::kAccentPink);
            }

            const char* lbl = "";
            char val[128] = {};
            uint32_t lblCol = sel ? col::kTextPrimary : col::kTextSecondary;
            uint32_t valCol = sel ? col::kTextPrimary : col::kAccentPink;

            switch (rk) {
                case AppRowKind::Actor:
                    lbl = tr(Str::AppRowActor);
                    std::snprintf(val, sizeof(val), "◄ %s ►", targetLabel.c_str());
                    valCol = isFemale ? col::kAccentPink : col::kAccentBlue;
                    break;

                case AppRowKind::Nipples:
                    lbl = tr(Str::AppRowNipples);
                    std::snprintf(val, sizeof(val), "%s", boolTxt(femApp.nipples));
                    valCol = boolCol(femApp.nipples);
                    break;

                case AppRowKind::Areolas:
                    lbl = tr(Str::AppRowAreolas);
                    std::snprintf(val, sizeof(val), "◄ %s ►", femaleAreolaLabel(femApp.areolaStyle, isPlayer));
                    valCol = col::kAccentPink;
                    break;

                case AppRowKind::Genitals: {
                    const bool gv = isFemale ? femApp.genitals : maleApp.genitals;
                    lbl = tr(Str::AppRowGenitals);
                    std::snprintf(val, sizeof(val), "%s", boolTxt(gv));
                    valCol = boolCol(gv);
                    break;
                }

                case AppRowKind::GenitalPack:
                    lbl = tr(Str::AppRowGenitalPack);
                    if (isPlayer) {
                        std::snprintf(val, sizeof(val), "%s", femalePackLabel(femApp.genitalPack, true));
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        std::snprintf(val, sizeof(val), "◄ %s ►", femalePackLabel(femApp.genitalPack, false));
                        valCol = col::kAccentPink;
                    }
                    break;

                case AppRowKind::PubicHair: {
                    const int ps = isFemale ? femApp.pubicStyle : maleApp.pubicStyle;
                    lbl = tr(Str::AppRowPubicHair);
                    std::snprintf(val, sizeof(val), "◄ %s ►", pubicStyleLabel(isFemale, ps));
                    valCol = isFemale ? col::kAccentPink : col::kAccentBlue;
                    break;
                }

                case AppRowKind::BodyMorphs: {
                    const bool ru = (i18n::getLang() == i18n::Lang::RU);
                    lbl = ru ? "Продвинутая внешность" : "Advanced Body Morphs";
                    std::snprintf(val, sizeof(val), "▸");
                    valCol = col::kAccentPurple;
                    break;
                }

                case AppRowKind::Remember:
                    lbl = tr(Str::AppRowRemember);
                    std::snprintf(val, sizeof(val), "%s", boolTxt(st.rememberAppearance));
                    valCol = boolCol(st.rememberAppearance);
                    break;

                case AppRowKind::Preset:
                    lbl = tr(Str::AppRowPreset);
                    if (curPreset) {
                        std::snprintf(val, sizeof(val), "◄ %s ►",
                                      truncateUtf8(appearancePresetLabel(*curPreset), 24).c_str());
                        valCol = curPreset->builtin ? col::kAccentTeal : col::kAccentPurple;
                    } else {
                        std::snprintf(val, sizeof(val), "-");
                        valCol = col::kTextDim;
                    }
                    break;

                case AppRowKind::SaveNewPreset:
                    lbl = tr(Str::AppRowSaveNewPreset);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    valCol = col::kAccentGreen;
                    break;

                case AppRowKind::OverwritePreset:
                    lbl = tr(Str::AppRowOverwritePreset);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    if (isBuiltinPreset || !curPreset) {
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        valCol = col::kAccentAmber;
                    }
                    break;

                case AppRowKind::DeletePreset:
                    lbl = tr(Str::AppRowDeletePreset);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    if (isBuiltinPreset || !curPreset) {
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        valCol = col::kAccentRed;
                    }
                    break;

                case AppRowKind::ApplyAllGender:
                    lbl = tr(isFemale ? Str::AppRowApplyAllF : Str::AppRowApplyAllM);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    valCol = isFemale ? col::kAccentPink : col::kAccentBlue;
                    break;
            }

            drawText(lbl, x + 0.014f, ry + 0.007f, 0.0132f, lblCol, 0);
            drawText(val, x + w - 0.016f, ry + 0.0075f, 0.0126f, valCol, 2);
        }

        drawScrollbar(x + w - 0.007f, listY, listH - 0.010f, scroll, visible, totalRows);

        // Description & contextual note box above footer
        const float descY = y + headerH + listH;
        drawRect(x, descY, w, descBoxH, 0x11161DC8u);
        drawRect(x + 0.008f, descY, w - 0.016f, 0.0014f, col::kSeparator);

        const AppRowKind curRow = (cursor >= 0 && cursor < totalRows) ? rows[cursor] : AppRowKind::Actor;
        char descLine1[256] = {};
        if (curRow == AppRowKind::Preset && curPreset != nullptr) {
            std::snprintf(descLine1, sizeof(descLine1), "%s: %s %s, %s | %s: %s, %s",
                          tr(Str::GenderShortF),
                          tr(Str::AppRowNipples), boolTxt(curPreset->female.nipples),
                          pubicStyleLabel(true, curPreset->female.pubicStyle),
                          tr(Str::GenderShortM),
                          boolTxt(curPreset->male.genitals),
                          pubicStyleLabel(false, curPreset->male.pubicStyle));
        } else {
            const char* d = "";
            switch (curRow) {
                case AppRowKind::Actor:           d = tr(Str::AppDescActor); break;
                case AppRowKind::Nipples:         d = tr(Str::AppDescNipples); break;
                case AppRowKind::Areolas:         d = tr(Str::AppDescAreolas); break;
                case AppRowKind::Genitals:        d = tr(Str::AppDescGenitals); break;
                case AppRowKind::GenitalPack:     d = tr(Str::AppDescGenitalPack); break;
                case AppRowKind::PubicHair:       d = tr(Str::AppDescPubicHair); break;
                case AppRowKind::BodyMorphs:
                    d = (i18n::getLang() == i18n::Lang::RU)
                            ? "Настройка пропорций тела: базовые (грудь, таз, ягодицы) и продвинутые"
                            : "Adjust body proportions: basic (chest, hips, butt) and advanced morphs";
                    break;
                case AppRowKind::Remember:        d = tr(Str::AppDescRemember); break;
                case AppRowKind::SaveNewPreset:   d = tr(Str::AppDescSaveNew); break;
                case AppRowKind::OverwritePreset: d = tr(Str::AppDescOverwrite); break;
                case AppRowKind::DeletePreset:    d = tr(Str::AppDescDelete); break;
                case AppRowKind::ApplyAllGender:  d = tr(isFemale ? Str::AppDescApplyAllF : Str::AppDescApplyAllM); break;
                default: break;
            }
            std::snprintf(descLine1, sizeof(descLine1), "%s", d);
        }
        drawText(truncateUtf8(descLine1, 68).c_str(), x + 0.012f, descY + 0.008f, 0.0116f, col::kTextPrimary, 0);

        const char* noteLine2 = nullptr;
        if (curRow == AppRowKind::GenitalPack && isFemale && isPlayer) {
            noteLine2 = tr(Str::AppNoteLuciaNative);
        } else if ((curRow == AppRowKind::OverwritePreset || curRow == AppRowKind::DeletePreset) && isBuiltinPreset) {
            noteLine2 = tr(Str::AppNoteBuiltinLocked);
        } else if (inScene && isDressed) {
            noteLine2 = tr(Str::AppNoteDressed);
        }
        if (noteLine2 && noteLine2[0] != '\0') {
            drawText(truncateUtf8(noteLine2, 68).c_str(), x + 0.012f, descY + 0.029f, 0.0112f, col::kAccentAmber, 0);
        }

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        drawText(tr(Str::AppFooter), x + 0.010f, fy + 0.007f, 0.0112f, col::kTextDim, 0);
    }

    // 8b. BODY_MORPH_MENU (Advanced Body Proportions: Basic Group + All Native Groups)
    void drawBodyMorphMenu(const UiViewState& st, int cursor, int scroll, int targetIdx) {
        using i18n::Str;
        using i18n::tr;
        const bool ru          = (i18n::getLang() == i18n::Lang::RU);
        const bool inScene     = st.sceneActive && !st.actors.empty();
        const int  targetCount = inScene ? static_cast<int>(st.actors.size()) : 1;
        const int  safeTarget  = std::clamp(targetIdx, 0, std::max(0, targetCount - 1));

        float morphs[kBodyMorphChannelCount] = {};
        std::string targetLabel;
        if (inScene) {
            const ActorHudView& a = st.actors[static_cast<size_t>(safeTarget)];
            std::memcpy(morphs, a.bodyMorphs, sizeof(morphs));
            char tbuf[128];
            const std::string fallbackNm = std::string(tr(Str::ActorLabel)) + " " + std::to_string(safeTarget + 1);
            std::snprintf(tbuf, sizeof(tbuf), "[%d/%d] %s",
                          safeTarget + 1, targetCount,
                          a.label.empty() ? fallbackNm.c_str() : a.label.c_str());
            targetLabel = tbuf;
        } else {
            std::memcpy(morphs, st.playerBodyMorphs, sizeof(morphs));
            targetLabel = ru ? "Игрок" : "Player";
        }

        const BodyMorphRowDesc* rows = bodyMorphRows();
        clampScroll(cursor, scroll, kBodyMorphTotalRows);

        const float x            = panelWidth(0.018f);
        constexpr float y        = 0.045f;
        const float w            = panelWidth(0.355f);
        constexpr float headerH  = 0.056f;
        constexpr float rowH     = 0.032f;
        constexpr float sepGap   = 0.009f;
        constexpr float footerH  = 0.030f;

        const int visible = std::min(kBodyMorphTotalRows - scroll, kMaxVisibleRows);
        int dividerCount = 0;
        for (int vi = 1; vi < visible; ++vi) {
            if (isBodyMorphSectionStart(scroll + vi)) ++dividerCount;
        }
        const float listH = static_cast<float>(visible) * rowH + static_cast<float>(dividerCount) * sepGap + 0.012f;
        const float h     = headerH + listH + footerH;

        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);
        char sub[160];
        std::snprintf(sub, sizeof(sub), "%s  •  %s",
                      targetLabel.c_str(),
                      bodyMorphSectionName(cursor, ru));
        drawPanelHeader(x, y, w, headerH,
                        ru ? "Продвинутая внешность" : "Advanced Appearance",
                        sub, col::kAccentPurple);

        const float listY = y + headerH + 0.006f;
        float sepOff = 0.0f;
        for (int vi = 0; vi < visible; ++vi) {
            const int idx = scroll + vi;
            if (idx >= kBodyMorphTotalRows) break;
            if (vi > 0 && isBodyMorphSectionStart(idx)) {
                sepOff += sepGap;
                const float sepY = listY + static_cast<float>(vi) * rowH + sepOff - sepGap * 0.5f - 0.0007f;
                drawRect(x + 0.010f, sepY, w - 0.020f, 0.0014f, col::kSeparator);
            }
            const float ry = listY + static_cast<float>(vi) * rowH + sepOff;
            const bool sel = (idx == cursor);

            if (sel) {
                drawRect(x + 0.006f, ry + 0.0015f, w - 0.016f, rowH - 0.003f, 0xA855F738u);
                drawRect(x + 0.006f, ry + 0.0015f, 0.0032f, rowH - 0.003f, col::kAccentPurple);
            }

            const BodyMorphRowDesc& desc = rows[idx];
            const char* lbl = ru ? desc.labelRu : desc.labelEn;
            char val[48] = {};
            uint32_t lblCol = sel ? col::kTextPrimary : col::kTextSecondary;
            uint32_t valCol = col::kTextSecondary;

            if (desc.channelIdx < 0) {
                std::snprintf(val, sizeof(val), "[Enter]");
                valCol = col::kAccentAmber;
            } else {
                const float v = morphs[desc.channelIdx];
                const int pct = static_cast<int>(std::lround(v * 100.0f));
                if (pct > 0) {
                    std::snprintf(val, sizeof(val), "◄ +%d%% ►", pct);
                    valCol = col::kAccentPink;
                } else if (pct < 0) {
                    std::snprintf(val, sizeof(val), "◄ %d%% ►", pct);
                    valCol = col::kAccentBlue;
                } else {
                    std::snprintf(val, sizeof(val), "◄ 0%% ►");
                    valCol = col::kTextDim;
                }
            }
            drawText(lbl, x + 0.014f, ry + 0.007f, 0.0130f, lblCol, 0);
            drawText(val, x + w - 0.016f, ry + 0.0075f, 0.0124f, valCol, 2);
        }

        drawScrollbar(x + w - 0.007f, listY, listH - 0.010f, scroll, visible, kBodyMorphTotalRows);

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        drawText(ru ? "Shift+↑/↓ Группа  ◄/► ±5% (Shift ±20%)  Q/E Актёр  Esc"
                    : "Shift+↑/↓ Group  ◄/► ±5% (Shift ±20%)  Q/E Actor  Esc",
                 x + 0.008f, fy + 0.007f, 0.0102f, col::kTextDim, 0);
    }

    // 9. ACTORS_MENU (Scene Cast Presets + Scene Characters & Saved 1:1 Characters)
    void drawActorsMenu(const UiViewState& st, int cursor, int scroll,
                        int targetIdx, int savedIdx, int castPresetIdx,
                        bool renaming, bool renamingCast, const char* renameBuf, ULONGLONG nowMs) {
        using i18n::Str;
        using i18n::tr;
        const bool ru = (i18n::getLang() == i18n::Lang::RU);

        const bool inScene    = st.sceneActive && !st.actors.empty();
        const int  actorCount = static_cast<int>(st.actors.size());
        const int  savedCount = static_cast<int>(st.savedChars.size());
        const int  castCount  = static_cast<int>(st.castPresets.size());
        const int  safeTarget = (actorCount > 0) ? std::clamp(targetIdx, 0, actorCount - 1) : 0;
        const int  safeSaved  = (savedCount > 0) ? std::clamp(savedIdx, 0, savedCount - 1) : 0;
        const int  safeCast   = (castCount > 0)  ? std::clamp(castPresetIdx, 0, castCount - 1) : 0;

        ActorsRowKind rows[16];
        const int totalRows = buildActorsRows(inScene, st.playerHiddenForScene, rows);
        clampScroll(cursor, scroll, totalRows);

        const float x            = panelWidth(0.018f);
        constexpr float y        = 0.045f;
        const float w            = panelWidth(0.355f);
        constexpr float headerH  = 0.056f;
        constexpr float rowH     = 0.032f;
        constexpr float descBoxH = 0.052f;
        constexpr float footerH  = 0.030f;

        const int   visible = std::min(totalRows, kMaxVisibleRows);
        const float listH   = static_cast<float>(visible) * rowH + 0.012f;
        const float h       = headerH + listH + descBoxH + footerH;

        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);

        char sub[160];
        if (inScene) {
            std::snprintf(sub, sizeof(sub), tr(Str::ActorsSubInSceneFmt), actorCount, savedCount);
        } else {
            std::snprintf(sub, sizeof(sub), tr(Str::ActorsSubIdleFmt), savedCount);
        }
        drawPanelHeader(x, y, w, headerH,
                        tr(inScene ? Str::ActorsTitleInScene : Str::ActorsTitleSaved),
                        sub, col::kAccentPink);

        const float listY = y + headerH + 0.006f;
        for (int vi = 0; vi < visible; ++vi) {
            const int idx = scroll + vi;
            if (idx >= totalRows) break;
            const ActorsRowKind rk = rows[idx];
            const float ry = listY + static_cast<float>(vi) * rowH;
            const bool sel = (idx == cursor);

            if (rk == ActorsRowKind::SceneChar ||
                rk == ActorsRowKind::SavePlayer1to1 ||
                rk == ActorsRowKind::SavedChar) {
                drawRect(x + 0.010f, ry - 0.001f, w - 0.020f, 0.0014f, col::kSeparator);
            }
            if (sel) {
                drawRect(x + 0.006f, ry + 0.0015f, w - 0.016f, rowH - 0.003f, col::kAccentPinkSoft);
                drawRect(x + 0.006f, ry + 0.0015f, 0.0032f, rowH - 0.003f, col::kAccentPink);
            }

            const char* lbl = "";
            char val[160] = {};
            uint32_t lblCol = sel ? col::kTextPrimary : col::kTextSecondary;
            uint32_t valCol = sel ? col::kTextPrimary : col::kAccentPink;

            switch (rk) {
                case ActorsRowKind::CastPreset:
                    lbl = ru ? "Пресет состава" : "Cast Preset";
                    if (castCount > 0) {
                        const auto& cp = st.castPresets[static_cast<size_t>(safeCast)];
                        const std::string nm = truncateUtf8(cp.name, 16);
                        std::snprintf(val, sizeof(val), "◄ [%d/%d] %s (%dP) ►",
                                      safeCast + 1, castCount, nm.c_str(), cp.actorCount);
                        valCol = col::kAccentPurple;
                    } else {
                        std::snprintf(val, sizeof(val), "%s", ru ? "Нет пресетов" : "No presets");
                        valCol = col::kTextDim;
                    }
                    break;

                case ActorsRowKind::ApplyCastPreset:
                    lbl = ru ? "Загрузить состав" : "Spawn Cast Preset";
                    std::snprintf(val, sizeof(val), "[Enter]");
                    if (castCount == 0) {
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        valCol = col::kAccentTeal;
                    }
                    break;

                case ActorsRowKind::SaveCastPreset:
                    lbl = ru ? "Сохранить текущий состав" : "Save Current Cast";
                    std::snprintf(val, sizeof(val), "[Enter]");
                    valCol = col::kAccentGreen;
                    break;

                case ActorsRowKind::RenameCastPreset:
                    lbl = ru ? "Переименовать пресет" : "Rename Cast Preset";
                    if (renaming && renamingCast) {
                        const bool blink = ((nowMs / 450ULL) % 2ULL) == 0ULL;
                        std::snprintf(val, sizeof(val), "[ %s%s ]",
                                      renameBuf ? renameBuf : "", blink ? "_" : " ");
                        lblCol = col::kAccentPink;
                        valCol = col::kTextPrimary;
                    } else {
                        std::snprintf(val, sizeof(val), "[Enter]");
                        if (castCount == 0) {
                            lblCol = col::kTextDim;
                            valCol = col::kTextDim;
                        } else {
                            valCol = col::kAccentAmber;
                        }
                    }
                    break;

                case ActorsRowKind::DeleteCastPreset:
                    lbl = ru ? "Удалить пресет" : "Delete Cast Preset";
                    std::snprintf(val, sizeof(val), "[Enter]");
                    if (castCount == 0) {
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        valCol = col::kAccentRed;
                    }
                    break;

                case ActorsRowKind::SceneChar: {
                    lbl = tr(Str::ActorsRowSceneChar);
                    const ActorHudView& a = st.actors[static_cast<size_t>(safeTarget)];
                    const std::string fallbackNm = std::string(tr(Str::ActorLabel)) + " " + std::to_string(safeTarget + 1);
                    const std::string nm = truncateUtf8(a.label.empty() ? fallbackNm : a.label, 24);
                    std::snprintf(val, sizeof(val), "◄ [%d/%d] %s ►",
                                  safeTarget + 1, actorCount, nm.c_str());
                    valCol = a.isFemale ? col::kAccentPink : col::kAccentBlue;
                    break;
                }

                case ActorsRowKind::Save1to1:
                    lbl = tr(Str::ActorsRowSave1to1);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    valCol = col::kAccentGreen;
                    break;

                case ActorsRowKind::SavePlayer1to1:
                    lbl = tr(Str::ActorsRowSavePlayer1to1);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    valCol = col::kAccentGreen;
                    break;

                case ActorsRowKind::RemoveFromScene:
                    lbl = tr(Str::ActorsRowRemoveFromScene);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    if (actorCount <= 1) {
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        valCol = col::kAccentRed;
                    }
                    break;

                case ActorsRowKind::ReturnPlayer:
                    lbl = tr(Str::ActorsRowReturnPlayer);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    valCol = col::kAccentTeal;
                    break;

                case ActorsRowKind::SavedChar:
                    lbl = tr(Str::ActorsRowSavedChar);
                    if (savedCount > 0) {
                        const auto& sc = st.savedChars[static_cast<size_t>(safeSaved)];
                        const std::string nm = truncateUtf8(sc.name, 20);
                        std::snprintf(val, sizeof(val), "◄ [%d/%d] %s (%s) ►",
                                      safeSaved + 1, savedCount, nm.c_str(),
                                      tr(sc.isFemale ? Str::GenderShortF : Str::GenderShortM));
                        valCol = sc.isFemale ? col::kAccentPink : col::kAccentBlue;
                    } else {
                        std::snprintf(val, sizeof(val), "%s", tr(Str::ActorsNoSaved));
                        valCol = col::kTextDim;
                    }
                    break;

                case ActorsRowKind::ToggleSavedGender:
                    lbl = (i18n::getLang() == i18n::Lang::RU) ? "Пол персонажа" : "Character Gender";
                    if (savedCount > 0) {
                        const auto& sc = st.savedChars[static_cast<size_t>(safeSaved)];
                        std::snprintf(val, sizeof(val), "◄ %s ►",
                                      tr(sc.isFemale ? Str::GenderFemale : Str::GenderMale));
                        valCol = sc.isFemale ? col::kAccentPink : col::kAccentBlue;
                    } else {
                        std::snprintf(val, sizeof(val), "—");
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    }
                    break;

                case ActorsRowKind::ReplaceSelected:
                    lbl = tr(Str::ActorsRowReplaceSelected);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    if (savedCount == 0) {
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        valCol = col::kAccentBlue;
                    }
                    break;

                case ActorsRowKind::AddToScene:
                    lbl = tr(Str::ActorsRowAddToScene);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    if (savedCount == 0 || actorCount >= 8) {
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        valCol = col::kAccentPurple;
                    }
                    break;

                case ActorsRowKind::RenameSaved:
                    lbl = tr(Str::ActorsRowRenameSaved);
                    if (renaming && !renamingCast) {
                        const bool blink = ((nowMs / 450ULL) % 2ULL) == 0ULL;
                        std::snprintf(val, sizeof(val), "[ %s%s ]",
                                      renameBuf ? renameBuf : "", blink ? "_" : " ");
                        lblCol = col::kAccentPink;
                        valCol = col::kTextPrimary;
                    } else {
                        std::snprintf(val, sizeof(val), "[Enter]");
                        if (savedCount == 0) {
                            lblCol = col::kTextDim;
                            valCol = col::kTextDim;
                        } else {
                            valCol = col::kAccentAmber;
                        }
                    }
                    break;

                case ActorsRowKind::DeleteSaved:
                    lbl = tr(Str::ActorsRowDeleteSaved);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    if (savedCount == 0) {
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        valCol = col::kAccentRed;
                    }
                    break;
            }

            drawText(lbl, x + 0.014f, ry + 0.007f, 0.0132f, lblCol, 0);
            drawText(val, x + w - 0.016f, ry + 0.0075f, 0.0124f, valCol, 2);
        }

        drawScrollbar(x + w - 0.007f, listY, listH - 0.010f, scroll, visible, totalRows);

        // Description & contextual note box above footer
        const float descY = y + headerH + listH;
        drawRect(x, descY, w, descBoxH, 0x11161DC8u);
        drawRect(x + 0.008f, descY, w - 0.016f, 0.0014f, col::kSeparator);

        const ActorsRowKind curRow = (cursor >= 0 && cursor < totalRows) ? rows[cursor] : rows[0];
        const char* desc1 = "";
        const char* note2 = nullptr;

        if (renaming) {
            desc1 = tr(Str::ActorsRenamePrompt);
        } else {
            switch (curRow) {
                case ActorsRowKind::CastPreset:
                    if (castCount > 0) {
                        desc1 = st.castPresets[static_cast<size_t>(safeCast)].actorsDesc.c_str();
                        if (!desc1 || !desc1[0]) {
                            desc1 = ru ? "◄/► выбор пресета • Enter загрузить состав в сцену"
                                       : "◄/► pick preset • Enter spawn cast into scene";
                        }
                    } else {
                        desc1 = ru ? "Сохраните текущий состав сцены с настройками всех актёров"
                                   : "Save current scene cast with all actors' settings";
                    }
                    break;
                case ActorsRowKind::ApplyCastPreset:
                    desc1 = ru ? "Заменить текущих участников сцены на состав из выбранного пресета"
                               : "Replace current scene actors with the selected cast preset";
                    break;
                case ActorsRowKind::SaveCastPreset:
                    desc1 = ru ? "Запомнить всех текущих участников сцены 1:1 (без сохранения по отдельности)"
                               : "Save all current scene actors 1:1 as a reusable cast preset";
                    break;
                case ActorsRowKind::RenameCastPreset:
                    desc1 = ru ? "Переименовать выбранный пресет состава"
                               : "Rename the selected cast preset";
                    break;
                case ActorsRowKind::DeleteCastPreset:
                    desc1 = ru ? "Удалить выбранный пресет состава"
                               : "Delete the selected cast preset";
                    break;
                case ActorsRowKind::SceneChar:       desc1 = tr(Str::ActorsDescSceneChar); break;
                case ActorsRowKind::Save1to1:        desc1 = tr(Str::ActorsDescSave1to1); break;
                case ActorsRowKind::SavePlayer1to1:  desc1 = tr(Str::ActorsDescSavePlayer1to1); break;
                case ActorsRowKind::RemoveFromScene: desc1 = tr(Str::ActorsDescRemoveFromScene); break;
                case ActorsRowKind::ReturnPlayer:    desc1 = tr(Str::ActorsDescReturnPlayer); break;
                case ActorsRowKind::SavedChar:       desc1 = tr(Str::ActorsDescSavedChar); break;
                case ActorsRowKind::ToggleSavedGender:
                    desc1 = (i18n::getLang() == i18n::Lang::RU)
                                ? "Переключить пол (М/Ж) и сохранить (исправляет VicePeds 1.0.x)"
                                : "Toggle character gender (M/F) and save (fixes VicePeds 1.0.x)";
                    break;
                case ActorsRowKind::ReplaceSelected: desc1 = tr(Str::ActorsDescReplaceSelected); break;
                case ActorsRowKind::AddToScene:      desc1 = tr(Str::ActorsDescAddToScene); break;
                case ActorsRowKind::RenameSaved:     desc1 = tr(Str::ActorsDescRenameSaved); break;
                case ActorsRowKind::DeleteSaved:     desc1 = tr(Str::ActorsDescDeleteSaved); break;
            }
            if (curRow == ActorsRowKind::RemoveFromScene && actorCount <= 1) {
                note2 = tr(Str::ActorsNoteMinOne);
            } else if (curRow == ActorsRowKind::AddToScene && actorCount >= 8) {
                note2 = tr(Str::ActorsNoteMaxActors);
            } else if (savedCount == 0 &&
                       (curRow == ActorsRowKind::ReplaceSelected || curRow == ActorsRowKind::AddToScene ||
                        curRow == ActorsRowKind::RenameSaved || curRow == ActorsRowKind::DeleteSaved)) {
                note2 = tr(Str::ActorsNoSaved);
            }
        }
        drawText(truncateUtf8(desc1, 68).c_str(), x + 0.012f, descY + 0.008f, 0.0116f,
                 renaming ? col::kAccentPink : col::kTextPrimary, 0);
        if (note2 && note2[0] != '\0') {
            drawText(truncateUtf8(note2, 68).c_str(), x + 0.012f, descY + 0.029f, 0.0112f, col::kAccentAmber, 0);
        }

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        const char* footStr = renaming ? tr(Str::ActorsFooterRename)
                                       : tr(inScene ? Str::ActorsFooterInScene : Str::ActorsFooterIdle);
        drawText(footStr, x + 0.010f, fy + 0.007f, 0.0112f,
                 renaming ? col::kAccentPink : col::kTextDim, 0);
    }

    // 3D -> 2D Highlighted Actor Head Marker (capsule + gender accent + downward pointer ▼)
    static void drawHeadMarker(const HeadMarkerView& hm) {
        if (!hm.visible) return;
        const uint32_t accent = hm.isFemale ? 0xFF4F8BFFu : 0x4FA8FFFFu;  // #FF4F8B (F) / #4FA8FF (M)
        const std::string lbl = truncateUtf8(hm.label, 28);

        // Estimate capsule width from UTF-8 codepoint count
        size_t cpCount = 0;
        for (size_t i = 0; i < lbl.size(); ) {
            const unsigned char c = static_cast<unsigned char>(lbl[i]);
            size_t adv = 1;
            if ((c & 0xE0u) == 0xC0u)      adv = 2;
            else if ((c & 0xF0u) == 0xE0u) adv = 3;
            else if ((c & 0xF8u) == 0xF0u) adv = 4;
            i += adv;
            ++cpCount;
        }
        const float boxW = std::clamp(0.036f + static_cast<float>(cpCount) * 0.0068f, 0.090f, 0.210f);
        constexpr float boxH     = 0.028f;
        constexpr float arrowGap = 0.013f;

        const float bx = std::clamp(hm.sx - boxW * 0.5f, 0.010f, 0.990f - boxW);
        const float by = std::clamp(hm.sy - boxH - arrowGap, 0.012f, 0.940f - boxH);

        drawFrameBox(bx, by, boxW, boxH, 0x0D1117DCu, col::kBorder);
        // Left & bottom gender-colored accent bars
        drawRect(bx, by, 0.0032f, boxH, accent);
        drawRect(bx, by + boxH - 0.0024f, boxW, 0.0024f, accent);

        drawText(lbl.c_str(), bx + boxW * 0.5f + 0.0015f, by + 0.0055f, 0.0132f, col::kTextPrimary, 1);

        // Crisp downward pointer ▼ right below the capsule pointing to actor's head
        const float ax = std::clamp(hm.sx, bx + 0.010f, bx + boxW - 0.010f);
        const float ay = by + boxH - 0.0015f;
        drawText("▼", ax + 0.0008f, ay + 0.0012f, 0.0155f, 0x000000CCu, 1);
        drawText("▼", ax, ay, 0.0155f, accent, 1);
    }

    // 11. LIVING_WORLD_MENU (Block 5: Multi-Thread, Social/Privacy, Romance/Escort, Archive, OEquip/Vehicle)
    void drawLivingWorldMenu(const UiViewState& st, int cursor, int scroll, int tab, int serviceLoc) {
        const bool ru = (i18n::getLang() == i18n::Lang::RU);
        const float x = panelWidth(0.018f);
        constexpr float y = 0.045f;
        const float w = panelWidth(0.385f);
        constexpr float headerH = 0.056f;
        constexpr float tabsH   = 0.030f;
        constexpr float infoH   = 0.052f;
        constexpr float rowH    = 0.034f;
        constexpr float footerH = 0.030f;

        struct LwRow {
            std::string left;
            std::string right;
            uint32_t    rightCol = col::kAccentTeal;
        };
        std::vector<LwRow> rows;
        std::string infoLine1, infoLine2;

        if (tab == 0) {
            char b1[128], b2[128];
            std::snprintf(b1, sizeof(b1), ru ? "Фоновые пары: %zu/%d   |   Приватность: %s"
                                             : "BG Couples: %zu/%d   |   Privacy: %s",
                          st.bgThreads.size(), st.settings.bgNpcMaxThreads,
                          st.settings.privateMode ? (ru ? "ВКЛ" : "ON") : (st.socialIsPublic ? (ru ? "ПУБЛИЧНО" : "PUBLIC") : (ru ? "ВНУТРИ" : "INDOOR")));
            std::snprintf(b2, sizeof(b2), ru ? "Свидетели: %d см, %d съёмка, %d бегут   |   Розыск: %d*"
                                             : "Witnesses: %d watch, %d film, %d flee   |   Wanted: %d*",
                          st.socialWatching, st.socialFilming, st.socialFleeing, st.socialWantedStars);
            infoLine1 = b1;
            infoLine2 = b2;

            rows.push_back({ru ? "Авто-сцены NPC (ONights)" : "Autonomous NPC Scenes (ONights)",
                            st.settings.enableBgNpcScenes ? (ru ? "ВКЛ" : "ON") : (ru ? "ВЫКЛ" : "OFF"),
                            st.settings.enableBgNpcScenes ? col::kAccentGreen : col::kTextDim});
            rows.push_back({ru ? "Запустить фоновую сцену NPC рядом" : "Spawn Nearby Background NPC Scene", "[Enter]", col::kAccentPink});
            rows.push_back({ru ? "Приватный режим (игнор прохожих)" : "Private Mode (Ignore Bystanders)",
                            st.settings.privateMode ? (ru ? "ВКЛ" : "ON") : (ru ? "ВЫКЛ" : "OFF"),
                            st.settings.privateMode ? col::kAccentGreen : col::kAccentAmber});
            rows.push_back({ru ? "Остановить все фоновые сцены" : "Stop All Background Scenes",
                            std::to_string(st.bgThreads.size()), col::kAccentRed});
            for (const auto& bg : st.bgThreads) {
                char lbuf[96], rbuf[64];
                std::snprintf(lbuf, sizeof(lbuf), "#%d: %s (%dP, %.0fm)",
                              bg.index + 1, truncateUtf8(bg.sceneName.empty() ? "Scene" : bg.sceneName, 20).c_str(),
                              bg.actorCount, bg.distMeters);
                std::snprintf(rbuf, sizeof(rbuf), "%s", ru ? "Enter Войти / ◄► Стоп" : "Enter Join / ◄► Stop");
                rows.push_back({lbuf, rbuf, col::kAccentPurple});
            }
        } else if (tab == 1) {
            char b1[128], b2[128];
            if (st.hasNearestNpc) {
                std::snprintf(b1, sizeof(b1), "%s  •  %s (%d)  •  %d %s",
                              truncateUtf8(st.nearestNpcName.empty() ? "NPC" : st.nearestNpcName, 18).c_str(),
                              st.nearestNpcTier.empty() ? "Stranger" : st.nearestNpcTier.c_str(),
                              st.nearestNpcAffinity, st.nearestNpcEncounters, ru ? "встр." : "enc.");
            } else {
                std::snprintf(b1, sizeof(b1), "%s", ru ? "Подойдите ближе к взрослому NPC" : "Move closer to an adult NPC");
            }
            std::snprintf(b2, sizeof(b2), ru ? "Кошелёк: $%d   |   Заработано: $%d   |   Контракт: %s"
                                             : "Wallet: $%d   |   Earned: $%d   |   Contract: %s",
                          st.walletCash, st.totalEarned,
                          st.activeContractLabel.empty() ? "-" : st.activeContractLabel.c_str());
            infoLine1 = b1;
            infoLine2 = b2;

            static const char* kLocEn[3] = {"Current Spot", "Nearest Bed", "Nearest Vehicle"};
            static const char* kLocRu[3] = {"Текущее место", "Ближ. кровать", "Ближ. авто"};
            const int loc = std::clamp(serviceLoc, 0, 2);

            rows.push_back({ru ? "Флиртовать с ближайшим NPC" : "Flirt with Nearest NPC", "+12", col::kAccentPink});
            rows.push_back({ru ? "Подарить подарок NPC" : "Give Gift to Nearest NPC", "-$120 / +22", col::kAccentAmber});
            rows.push_back({ru ? "Пригласить (OStim On Demand)" : "Romantic Invite (On Demand)",
                            st.nearestNpcAffinity >= 25 ? (ru ? "Готов ▸" : "Ready ▸") : (ru ? "Нужно 25+" : "Need 25+"),
                            st.nearestNpcAffinity >= 25 ? col::kAccentGreen : col::kTextDim});
            rows.push_back({ru ? "Локация для встречи" : "Preferred Location",
                            std::string("◄ ") + (ru ? kLocRu[loc] : kLocEn[loc]) + " ►", col::kAccentBlue});
            char hireBuf[32], workBuf[32];
            std::snprintf(hireBuf, sizeof(hireBuf), "-$%d", st.nearestNpcHirePrice);
            std::snprintf(workBuf, sizeof(workBuf), "+$%d+", st.nearestNpcEscortPay);
            rows.push_back({ru ? "Нанять NPC (OProstitution)" : "Hire NPC for Cash", hireBuf, col::kAccentAmber});
            rows.push_back({ru ? "Заработать эскортом" : "Work as Escort for Cash", workBuf, col::kAccentGreen});
        } else if (tab == 2) {
            char b1[128], b2[128];
            std::snprintf(b1, sizeof(b1), ru ? "Сцен: %d  •  Оргазмов: %d  •  Время: %d мин  •  Фото: %d"
                                             : "Scenes: %d  •  Climaxes: %d  •  Time: %d min  •  Shots: %d",
                          st.archiveTotalScenes, st.archiveTotalClimaxes, st.archiveTotalMinutes, st.archiveShotsCaptured);
            std::snprintf(b2, sizeof(b2), ru ? "Топ: %s  |  Мебель: %s  |  Партнёр: %s"
                                             : "Fav: %s  |  Furn: %s  |  Partner: %s",
                          truncateUtf8(st.archiveFavScene.empty() ? "-" : st.archiveFavScene, 14).c_str(),
                          st.archiveFavFurniture.empty() ? "-" : st.archiveFavFurniture.c_str(),
                          truncateUtf8(st.archiveFavPartner.empty() ? "-" : st.archiveFavPartner, 12).c_str());
            infoLine1 = b1;
            infoLine2 = b2;

            rows.push_back({ru ? "Сделать скриншот на память сейчас" : "Capture Memory Screenshot Now", "[Enter]", col::kAccentPink});
            for (const auto& d : st.archiveRecentDiary) {
                char lbuf[96], rbuf[64];
                std::snprintf(lbuf, sizeof(lbuf), "%s — %s",
                              truncateUtf8(d.partners, 16).c_str(),
                              truncateUtf8(d.sceneName, 18).c_str());
                std::snprintf(rbuf, sizeof(rbuf), "%s (%ds, %d★)", d.furnitureType.c_str(), d.durationSec, d.climaxes);
                rows.push_back({lbuf, rbuf, col::kTextSecondary});
            }
        } else {
            char b1[128], b2[128];
            std::snprintf(b1, sizeof(b1), ru ? "Экипировано (OEquip): %s" : "Equipped (OEquip): %s",
                          truncateUtf8(st.equippedPropsSummary.empty() ? "None" : st.equippedPropsSummary, 34).c_str());
            std::snprintf(b2, sizeof(b2), ru ? "Авто-сцена: %s   |   Aftercare: %s"
                                             : "Vehicle Scene: %s   |   Aftercare: %s",
                          st.sceneOnVehicle ? (ru ? "ДА" : "YES") : (ru ? "НЕТ" : "NO"),
                          st.aftercareActive ? st.aftercareModeLabel.c_str() : "-");
            infoLine1 = b1;
            infoLine2 = b2;

            const bool s1 = (st.actorStraponMask & 1u) != 0;
            const bool s2 = (st.actorStraponMask & 2u) != 0;
            rows.push_back({ru ? "Страпон — Актёр 1" : "Toggle Strapon — Actor 1", s1 ? (ru ? "ВКЛ" : "ON") : (ru ? "ВЫКЛ" : "OFF"), s1 ? col::kAccentPink : col::kTextDim});
            rows.push_back({ru ? "Страпон — Актёр 2" : "Toggle Strapon — Actor 2", s2 ? (ru ? "ВКЛ" : "ON") : (ru ? "ВЫКЛ" : "OFF"), s2 ? col::kAccentPink : col::kTextDim});
            rows.push_back({ru ? "Выдать проп: Игрушка (Toy)" : "Equip Prop: Toy / Vibrator", "[Enter]", col::kAccentPurple});
            rows.push_back({ru ? "Выдать проп: Повязка на глаза" : "Equip Prop: Blindfold", "[Enter]", col::kAccentPurple});
            rows.push_back({ru ? "Выдать проп: Наручники" : "Equip Prop: Handcuffs", "[Enter]", col::kAccentPurple});
            rows.push_back({ru ? "Выдать проп: Сигарета" : "Equip Prop: Cigarette", "[Enter]", col::kAccentAmber});
            rows.push_back({ru ? "Снять все пропы и страпоны" : "Clear All Scene Props", "[Enter]", col::kAccentRed});
            rows.push_back({ru ? "Раскачивание подвески авто" : "Vehicle Suspension Rocking",
                            st.settings.enableVehicleRocking ? (ru ? "ВКЛ" : "ON") : (ru ? "ВЫКЛ" : "OFF"),
                            st.settings.enableVehicleRocking ? col::kAccentGreen : col::kTextDim});
            rows.push_back({ru ? "Пропустить активный Aftercare" : "Skip Active Aftercare",
                            st.aftercareActive ? (ru ? "АКТИВЕН" : "ACTIVE") : "-",
                            st.aftercareActive ? col::kAccentAmber : col::kTextDim});
        }

        const int totalRows = static_cast<int>(rows.size());
        clampScroll(cursor, scroll, std::max(1, totalRows));
        const int visible = std::min(std::max(1, totalRows), kMaxVisibleRows);
        const float listH = static_cast<float>(visible) * rowH + 0.010f;
        const float h     = headerH + tabsH + infoH + listH + footerH;

        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);
        drawPanelHeader(x, y, w, headerH,
                        ru ? "Живой мир (Блок 5)" : "Living World (Block 5)",
                        ru ? "ONights • OCrime • Aftercare • Романтика • Архив • OEquip • Авто"
                           : "ONights • OCrime • Aftercare • Romance • Archive • OEquip • Vehicles",
                        col::kAccentGreen);

        static const char* kTabsEn[4] = {"World", "Romance", "Archive", "OEquip"};
        static const char* kTabsRu[4] = {"Мир/NPC", "Романтика", "Архив", "Пропы"};
        const float ty = y + headerH + 0.004f;
        const float tabW = (w - 0.016f) / 4.0f;
        for (int t = 0; t < 4; ++t) {
            const bool active = (t == tab);
            const float tx = x + 0.008f + static_cast<float>(t) * tabW;
            drawRect(tx + 0.001f, ty, tabW - 0.002f, tabsH - 0.006f,
                     active ? 0x22C55E44u : col::kTabInactiveBg);
            if (active) {
                drawRect(tx + 0.001f, ty + tabsH - 0.0085f, tabW - 0.002f, 0.0025f, col::kAccentGreen);
            }
            drawText(ru ? kTabsRu[t] : kTabsEn[t], tx + tabW * 0.5f, ty + 0.0045f, 0.0114f,
                     active ? col::kTextPrimary : col::kTextSecondary, 1);
        }

        // Info summary card
        const float iy = y + headerH + tabsH + 0.003f;
        drawRect(x + 0.008f, iy, w - 0.016f, infoH - 0.004f, 0x111827CCu);
        drawText(infoLine1.c_str(), x + 0.014f, iy + 0.006f, 0.0118f, col::kTextPrimary, 0);
        drawText(infoLine2.c_str(), x + 0.014f, iy + 0.025f, 0.0110f, col::kTextSecondary, 0);

        const float listY = iy + infoH + 0.002f;
        for (int vi = 0; vi < visible && (scroll + vi) < totalRows; ++vi) {
            const int idx = scroll + vi;
            const float ry = listY + static_cast<float>(vi) * rowH;
            const bool sel = (idx == cursor);
            if (sel) {
                drawRect(x + 0.006f, ry + 0.0015f, w - 0.016f, rowH - 0.003f, 0x22C55E30u);
                drawRect(x + 0.006f, ry + 0.0015f, 0.0032f, rowH - 0.003f, col::kAccentGreen);
            }
            drawText(rows[static_cast<size_t>(idx)].left.c_str(), x + 0.014f, ry + 0.008f, 0.0130f,
                     sel ? col::kTextPrimary : col::kTextSecondary, 0);
            drawText(rows[static_cast<size_t>(idx)].right.c_str(), x + w - 0.014f, ry + 0.0085f, 0.0118f,
                     rows[static_cast<size_t>(idx)].rightCol, 2);
        }

        drawScrollbar(x + w - 0.006f, listY, listH - 0.010f, scroll, visible, totalRows);

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        drawText(ru ? "Q/E Вкладка   Enter Действие   ◄► Выбор   Esc Назад"
                    : "Q/E Tab   Enter Action   ◄► Adjust   Esc Back",
                 x + 0.010f, fy + 0.007f, 0.0115f, col::kTextDim, 0);
    }

    static const char* lightPresetLabel(int p, bool ru) {
        switch (p) {
            case 1: return ru ? "Тёплый закат (3200K)" : "Warm Sunset (3200K)";
            case 2: return ru ? "Vice Неон (Pink/Cyan)" : "Vice Neon (Pink/Cyan)";
            case 3: return ru ? "Лунный свет (7200K)" : "Moonlight (7200K)";
            case 4: return ru ? "Свеча (2400K)" : "Candlelight (2400K)";
            default: return ru ? "Нейтральный (5600K)" : "Neutral Studio (5600K)";
        }
    }

    static const char* lightModeLabel(int m, bool ru) {
        switch (m) {
            case 0: return ru ? "Выкл" : "Off";
            case 2: return ru ? "Всегда Вкл" : "Always On";
            default: return ru ? "Авто (Ночь/Интерьер)" : "Auto (Night/Interior)";
        }
    }

    static const char* facialPresetLabel(int p, bool ru) {
        switch (p) {
            case 1:  return ru ? "Нейтральное" : "Neutral";
            case 2:  return ru ? "Удовольствие" : "Pleasure";
            case 3:  return ru ? "Интенсивное" : "Intense";
            case 4:  return ru ? "Кульминация" : "Climax";
            case 5:  return ru ? "Ахегао" : "Ahegao";
            case 6:  return ru ? "Послевкусие" : "Afterglow";
            case 7:  return ru ? "Поцелуй" : "Kiss";
            case 8:  return ru ? "Открытый рот" : "Open Mouth";
            case 9:  return ru ? "Смущение" : "Shy";
            case 10: return ru ? "Улыбка" : "Smile";
            default: return ru ? "Авто (Сцена)" : "Auto (Scene)";
        }
    }

    // 10. PHOTO_STUDIO_MENU — 2-Tab PhotoMode (Freeze/Roll/DoF/Facial) & Studio Lighting Toolkit
    void drawPhotoStudioMenu(const UiViewState& st, int cursor, int scroll,
                             int tab, int actorIdx, int lightSlot) {
        const bool ru = (i18n::getLang() == i18n::Lang::RU);
        const int totalRows = (tab == 0) ? 11 : 12;
        clampScroll(cursor, scroll, totalRows);

        const float x = panelWidth(0.018f);
        constexpr float y = 0.045f;
        const float w = panelWidth(0.360f);
        constexpr float headerH = 0.056f;
        constexpr float tabsH   = 0.030f;
        constexpr float rowH    = 0.032f;
        constexpr float footerH = 0.030f;

        const int visible = std::min(totalRows, kMaxVisibleRows);
        const float listH = static_cast<float>(visible) * rowH + 0.010f;
        const float h     = headerH + tabsH + listH + footerH;

        const uint32_t accent = (tab == 0) ? col::kAccentTeal : col::kAccentAmber;
        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);

        char sub[128];
        if (tab == 0) {
            std::snprintf(sub, sizeof(sub),
                          ru ? "%s  •  Крен %.0f°  •  Фокус %.2fм" : "%s  •  Roll %.0f°  •  Focus %.2fm",
                          st.photoFrozen ? (ru ? "СТОП-КАДР" : "FROZEN") : (ru ? "Живая сцена" : "Live Scene"),
                          st.cameraRollDeg, st.dofFocusDist);
        } else {
            std::snprintf(sub, sizeof(sub),
                          ru ? "Активно ламп: %d  •  %02d:00 (%s)" : "Active Lights: %d  •  %02d:00 (%s)",
                          st.activeLightCount, st.autoLightHour,
                          st.autoLightInterior ? (ru ? "Интерьер" : "Interior") : (ru ? "Улица" : "Outdoor"));
        }
        drawPanelHeader(x, y, w, headerH,
                        ru ? "Фоторежим и Студийный Свет" : "PhotoMode & Studio Lighting",
                        sub, accent);

        // 2-Tab Bar (Q / E)
        const float ty = y + headerH + 0.004f;
        const float tabW = (w - 0.016f) * 0.5f;
        const char* tabNames[2] = {
            ru ? "Фото / DoF / Мимика" : "Photo / DoF / Facial",
            ru ? "Свет и Лампы (1–3)"  : "Lighting & Custom (1–3)"
        };
        for (int t = 0; t < 2; ++t) {
            const bool active = (t == tab);
            const float tx = x + 0.008f + static_cast<float>(t) * tabW;
            const uint32_t tAccent = (t == 0) ? col::kAccentTeal : col::kAccentAmber;
            const uint32_t tBg     = active ? ((t == 0) ? 0x14B8A655u : 0xF59E0B55u) : col::kTabInactiveBg;
            drawRect(tx + 0.001f, ty, tabW - 0.002f, tabsH - 0.006f, tBg);
            if (active) {
                drawRect(tx + 0.001f, ty + tabsH - 0.0085f, tabW - 0.002f, 0.0025f, tAccent);
            }
            drawText(tabNames[t], tx + tabW * 0.5f, ty + 0.005f, 0.0114f,
                     active ? col::kTextPrimary : col::kTextSecondary, 1);
        }

        auto boolTxt = [](bool v) { return i18n::tr(v ? i18n::Str::On : i18n::Str::Off); };
        auto boolCol = [](bool v) { return v ? col::kAccentGreen : col::kTextDim; };

        const int actorCount = std::max(1, static_cast<int>(st.actors.size()));
        const int safeActor  = std::clamp(actorIdx, 0, actorCount - 1);
        const int safeSlot   = std::clamp(lightSlot, 0, 2);

        const float listY = y + headerH + tabsH + 0.004f;
        for (int vi = 0; vi < visible; ++vi) {
            const int idx = scroll + vi;
            if (idx >= totalRows) break;
            const float ry = listY + static_cast<float>(vi) * rowH;
            const bool sel = (idx == cursor);

            if ((tab == 0 && (idx == 3 || idx == 8)) || (tab == 1 && idx == 6)) {
                drawRect(x + 0.010f, ry - 0.001f, w - 0.020f, 0.0014f, col::kSeparator);
            }
            if (sel) {
                drawRect(x + 0.006f, ry + 0.0015f, w - 0.016f, rowH - 0.003f,
                         (tab == 0) ? 0x14B8A638u : 0xF59E0B38u);
                drawRect(x + 0.006f, ry + 0.0015f, 0.0032f, rowH - 0.003f, accent);
            }

            const char* lbl = "";
            char val[96] = {};
            uint32_t vc = accent;

            if (tab == 0) {
                switch (idx) {
                    case 0:
                        lbl = ru ? "Стоп-кадр (Freeze-Frame)" : "Freeze-Frame PhotoMode";
                        std::snprintf(val, sizeof(val), "%s (%s)", boolTxt(st.photoFrozen), st.keyHints.photoMode.c_str());
                        vc = boolCol(st.photoFrozen);
                        break;
                    case 1:
                        lbl = ru ? "Шаг кадра (±0.05с)" : "Frame Step (±0.05s)";
                        std::snprintf(val, sizeof(val), "%s", st.photoFrozen ? "◄ -0.05s | +0.05s ►" : (ru ? "(Вкл. стоп-кадр)" : "(Freeze first)"));
                        vc = st.photoFrozen ? col::kAccentTeal : col::kTextDim;
                        break;
                    case 2:
                        lbl = ru ? "Крен камеры (Dutch Angle)" : "Camera Roll (Dutch Angle)";
                        std::snprintf(val, sizeof(val), "◄ %+.0f° ►  [Enter=0]", st.cameraRollDeg);
                        vc = (std::fabs(st.cameraRollDeg) > 0.5f) ? col::kAccentPink : col::kTextSecondary;
                        break;
                    case 3:
                        lbl = ru ? "Глубина резкости (DoF)" : "Depth of Field (DoF)";
                        std::snprintf(val, sizeof(val), "%s", boolTxt(st.dofEnabled));
                        vc = boolCol(st.dofEnabled);
                        break;
                    case 4:
                        lbl = ru ? "Автофокус на глаза актёра" : "DoF Auto-Focus on Eyes";
                        std::snprintf(val, sizeof(val), "%s", boolTxt(st.dofAutoFocus));
                        vc = boolCol(st.dofAutoFocus);
                        break;
                    case 5:
                        lbl = ru ? "Дистанция фокуса" : "Focus Distance";
                        if (st.dofAutoFocus) {
                            std::snprintf(val, sizeof(val), "%s %.2f m", ru ? "Авто:" : "Auto:", st.dofFocusDist);
                            vc = col::kTextSecondary;
                        } else {
                            std::snprintf(val, sizeof(val), "◄ %.2f m ►", st.dofManualDist);
                            vc = col::kAccentTeal;
                        }
                        break;
                    case 6:
                        lbl = ru ? "Сила размытия (Апертура)" : "DoF Blur Strength";
                        std::snprintf(val, sizeof(val), "◄ %d%% ►", static_cast<int>(std::lround(st.dofStrength * 100.0f)));
                        vc = col::kAccentPurple;
                        break;
                    case 7:
                        lbl = ru ? "DoF в режиме Кино (Director)" : "DoF in Cinematic Director";
                        std::snprintf(val, sizeof(val), "%s", boolTxt(st.dofDirectorEnabled));
                        vc = boolCol(st.dofDirectorEnabled);
                        break;
                    case 8: {
                        lbl = ru ? "Актёр (Ручная мимика)" : "Actor (Manual Facial)";
                        const std::string aName = (safeActor < static_cast<int>(st.actors.size()) && !st.actors[safeActor].label.empty())
                                                      ? st.actors[safeActor].label
                                                      : (std::string(i18n::tr(i18n::Str::ActorLabel)) + " " + std::to_string(safeActor + 1));
                        std::snprintf(val, sizeof(val), "◄ [%d/%d] %s ►", safeActor + 1, actorCount,
                                      truncateUtf8(aName, 16).c_str());
                        vc = col::kAccentPink;
                        break;
                    }
                    case 9: {
                        lbl = ru ? "Выражение лица" : "Facial Expression";
                        const int ep = (safeActor < 8) ? st.actorFacialPreset[safeActor] : 0;
                        std::snprintf(val, sizeof(val), "◄ %s ►", facialPresetLabel(ep, ru));
                        vc = (ep == 0) ? col::kTextSecondary : col::kAccentPink;
                        break;
                    }
                    case 10:
                        lbl = ru ? "Сбросить крен и мимику" : "Reset Roll & Facial Overrides";
                        std::snprintf(val, sizeof(val), "[Enter]");
                        vc = col::kAccentAmber;
                        break;
                    default:
                        break;
                }
            } else {
                const auto& cl = st.customLights[safeSlot];
                switch (idx) {
                    case 0:
                        lbl = ru ? "Режим AutoLight" : "AutoLight Mode";
                        std::snprintf(val, sizeof(val), "◄ %s ►", lightModeLabel(st.autoLightMode, ru));
                        vc = (st.autoLightMode == 0) ? col::kTextDim : col::kAccentGreen;
                        break;
                    case 1:
                        lbl = ru ? "Цветовая температура / Стиль" : "Color Temperature / Preset";
                        std::snprintf(val, sizeof(val), "◄ %s ►", lightPresetLabel(st.autoLightPreset, ru));
                        vc = col::kAccentAmber;
                        break;
                    case 2:
                        lbl = ru ? "Яркость FaceLight" : "FaceLight Brightness";
                        std::snprintf(val, sizeof(val), "◄ %.2fx ►", st.autoLightIntensity);
                        vc = col::kAccentAmber;
                        break;
                    case 3:
                        lbl = ru ? "Радиус освещения" : "Light Range";
                        std::snprintf(val, sizeof(val), "◄ %.1f m ►", st.autoLightRange);
                        vc = col::kAccentAmber;
                        break;
                    case 4:
                        lbl = ru ? "Контровой свет (RimLight)" : "RimLight Strength";
                        std::snprintf(val, sizeof(val), "◄ %d%% ►", static_cast<int>(std::lround(st.autoLightRimStrength * 100.0f)));
                        vc = col::kAccentTeal;
                        break;
                    case 5:
                        lbl = ru ? "Заполняющий свет сцены" : "Intimate / Scene Fill";
                        std::snprintf(val, sizeof(val), "%s", boolTxt(st.autoLightCrotchFill));
                        vc = boolCol(st.autoLightCrotchFill);
                        break;
                    case 6:
                        lbl = ru ? "Слот ручной лампы (Enter Вкл)" : "Custom Light Slot (Enter Toggle)";
                        std::snprintf(val, sizeof(val), "◄ #%d [%s] ►", safeSlot + 1, boolTxt(cl.enabled));
                        vc = cl.enabled ? col::kAccentGreen : col::kTextDim;
                        break;
                    case 7:
                        lbl = ru ? "Поставить лампу в камеру" : "Place Light at Camera";
                        std::snprintf(val, sizeof(val), "[Enter]");
                        vc = col::kAccentTeal;
                        break;
                    case 8:
                        lbl = ru ? "Привязать к лицу / центру" : "Snap to Face / Center";
                        std::snprintf(val, sizeof(val), ru ? "◄ Лицо | Центр ►" : "◄ Face | Center ►");
                        vc = col::kAccentBlue;
                        break;
                    case 9:
                        lbl = ru ? "Цвет ручной лампы" : "Slot Color Preset";
                        std::snprintf(val, sizeof(val), "◄ %s ►", lightPresetLabel(cl.preset, ru));
                        vc = col::kAccentPink;
                        break;
                    case 10:
                        lbl = ru ? "Яркость / Радиус (Shift)" : "Brightness / Range (Shift)";
                        std::snprintf(val, sizeof(val), "◄ %.1fx / %.1fm ►", cl.intensity, cl.range);
                        vc = col::kAccentAmber;
                        break;
                    case 11:
                        lbl = ru ? "Выключить все ручные лампы" : "Reset All Custom Lights";
                        std::snprintf(val, sizeof(val), "[Enter]");
                        vc = col::kAccentRed;
                        break;
                    default:
                        break;
                }
            }

            drawText(lbl, x + 0.012f, ry + 0.008f, 0.0130f,
                     sel ? col::kTextPrimary : col::kTextSecondary, 0);
            drawText(val, x + w - 0.012f, ry + 0.0085f, 0.0118f, vc, 2);
        }

        drawScrollbar(x + w - 0.006f, listY, listH - 0.010f, scroll, visible, totalRows);

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        drawText(ru ? "Q/E Вкладка   ◄/► Значение   Enter Действие   Backspace Назад"
                    : "Q/E Tab   ◄/► Adjust   Enter Action   Backspace Back",
                 x + 0.010f, fy + 0.007f, 0.0108f, col::kTextDim, 0);
    }

    static void drawStatusBanner(const std::string& msg) {
        const float w = panelWidth(0.32f);
        constexpr float h = 0.032f;
        const float x = 0.5f - w * 0.5f;
        constexpr float y = 0.025f;
        drawFrameBox(x, y, w, h, 0x0D1117E8u, col::kAccentPink);
        drawText(msg.c_str(), 0.5f, y + 0.0065f, 0.0140f, col::kTextPrimary, 1);
    }

    // ---- Synchronized State ----
    mutable std::mutex    stateMtx_;
    UiViewState           view_;
    UiPanel               panel_          = UiPanel::NONE;
    int                   cursor_         = 0;
    int                   scroll_         = 0;
    int                   alignActorIdx_  = 0;  // 0 = All Actors (Whole Scene), 1..N = Actor 0..N-1
    int                   alignStepIdx_   = 2;  // Default 0.05m / 15°
    SceneCategory         searchCategory_ = SceneCategory::ALL;
    int                   searchPackIdx_  = 0;  // 0 = "Все"
    SceneStage            searchStage_    = SceneStage::ALL;  // R: stage filter
    int                   searchExpandedIdx_ = -1;  // X: allScenes index of the expanded sequence head (-1 = none)
    char                  searchQuery_[kSearchQueryCap] = {};
    int                   searchQueryLen_ = 0;
    bool                  searchTyping_   = false;
    std::atomic<bool>     searchTypingAtomic_{false};
    int                   searchCursor_   = 0;
    int                   searchScroll_   = 0;
    SettingsTab           settingsTab_           = SettingsTab::GENERAL;
    int                   livingWorldTab_        = 0;
    int                   serviceLocPref_        = 0;
    int                   rebindCapture_         = -1; // >=0: capturing a new key for keybindRows()[idx]
    int                   appTargetIdx_          = 0;
    int                   selectedPresetIdx_     = 0;
    bool                  appSelectNewestPreset_ = false;
    int                   actorsMenuTargetIdx_         = 0;
    int                   selectedSavedIdx_            = 0;
    bool                  actorsSelectNewestSaved_     = false;
    int                   selectedCastPresetIdx_       = 0;
    bool                  actorsSelectNewestCastPreset_= false;
    bool                  renamingSaved_               = false;
    bool                  renamingCastPreset_          = false;
    bool                  sceneMenuCompact_            = false;
    int                   photoStudioTab_              = 0;  // 0=PhotoMode/DoF/Facial, 1=Studio Lighting
    int                   photoActorIdx_               = 0;
    int                   photoLightSlot_              = 0;
    bool                  allUiHidden_                 = false;
    std::atomic<bool>     allUiHiddenAtomic_{false};
    bool                  preferBackNavOnNextScene_    = false;
    std::string           lastBackNavIcon_;
    std::atomic<bool>     renamingSavedAtomic_{false};
    char                  renameBuf_[kRenameBufCap] = {};
    int                   renameBufLen_            = 0;
    std::atomic<int>      highlightedActorIdx_{-1};

    mutable std::mutex    headMarkerMtx_;
    HeadMarkerView        headMarker_{};

    std::mutex            cmdMtx_;
    std::deque<UiCommand> cmdQueue_;

    // Used exclusively on uiScriptMain fiber
    IconCache             iconCache_;
};

}  // namespace ostim::ui
