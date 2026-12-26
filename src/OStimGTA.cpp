// src/OStimGTA.cpp — OStimGTA.asi (v5.0.0) for Grand Theft Auto VI (1.0.2.1 / VODKA / ViceHook)
//
// Architecture:
//   - Fiber 1 (scriptMain): Config/Graph/Audio/Alignment loading, OStimThread simulation,
//     MetaPed undress/redress, FacialEngine, FreeCam, FurnitureScanner, and UiCommand dispatch.
//   - Fiber 2 (uiScriptMain): Pure 2D ViceHook overlay rendering via UiOverlay (ZERO native calls).
//   - Lazy Pose Hook (0x04DA5740): Installed only on first scene start or skeleton dump via
//     process-persistent chainable VirtualAlloc trampoline (reload-safe, coexists with Kerosene & BodyDetails).
//   - Persistent IAT Keyboard Filter: Blocks menu/FreeCam keys from reaching vodka.exe / SDL3.dll.
//
// 65% Keyboard Right-Hand Defaults (configurable in OStimGTA.ini):
//   ;  (Tap)         : Open Start Menu (idle) / Toggle Scene Menu (in-scene)
//   ;  (Hold >= 1s)  : Start 1P Solo scene immediately (when idle)
//   Right Alt + ;    : Dump live player crSkeleton JSON (OStimGTA_skeleton_dump.json)
//   End              : End active scene cleanly (in-scene)
//   '                : Toggle FreeCam FreeFly <-> Off (in-scene; Tab/O = Orbit, Z/X or [/] = FOV, Shift/Ctrl = Speed)
//   , / .            : Speed down / up (in-scene)
//   /                : Toggle Move & Position Editor (whole scene + per-actor 6-DOF, in-scene)
//   K                : Toggle Scene Search Browser (in-scene)
//   L                : Toggle AutoMode AI Director (in-scene)
//   P                : Pullout / Climax action (in-scene)
//   -                : Toggle HUD visibility (in-scene)

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "main.h"
#include "nativecaller.h"
#include "natives.h"
#include "hook_stub.h"
#include "config.h"
#include "i18n.h"
#include "oanim.h"
#include "skeleton_engine.h"
#include "cloth_pose_hook.h"
#include "smh_hooks.h"
#include "hair_bald_fix.h"
#include <unordered_map>
#include "json_mini.h"
#include "ostim_graph.h"
#include "ostim_alignment.h"
#include "ostim_furniture.h"
#include "ostim_thread.h"
#include "freecam.h"
#include "cinematic_cam.h"
#include "cam_perframe_hook.h"
#include "scene_lighting.h"
#include "photomode.h"
#include "saved_characters.h"
#include "vicepeds_compat.h"
#include "undress_metaped.h"
#include "physiology_engine.h"
#include "facial_engine.h"
#include "facial_expressions.h"
#include "audio_engine.h"
#include "multithread_manager.h"
#include "social_reactions.h"
#include "aftercare_engine.h"
#include "romance_economy.h"
#include "archive_tracker.h"
#include "equip_props.h"
#include "ui_overlay.h"
#include "external_api.h"

namespace {

using namespace ostim;

// ============================================================================
//  Module State & Subsystems
// ============================================================================
static HMODULE              g_module = nullptr;
static std::atomic<bool>    g_stopping{false};
static std::atomic<bool>    g_sceneActive{false};
static std::atomic<bool>    g_freeCamActive{false};
static std::atomic<bool>    g_cineCamActive{false};
static std::atomic<bool>    g_photoFrozen{false};
static std::atomic<bool>    g_hudVisible{true};

// Atomic copies of configured keybindings for lock-free keyboardHandler / kb_filter access
struct AtomicKeyMap {
    std::atomic<DWORD> menuStart{VK_OEM_1};
    std::atomic<DWORD> endScene{VK_END};
    std::atomic<DWORD> freeCam{VK_OEM_7};
    std::atomic<DWORD> speedDown{VK_OEM_COMMA};
    std::atomic<DWORD> speedUp{VK_OEM_PERIOD};
    std::atomic<DWORD> alignMenu{VK_OEM_2};
    std::atomic<DWORD> searchMenu{'K'};
    std::atomic<DWORD> autoMode{'L'};
    std::atomic<DWORD> pullout{'P'};
    std::atomic<DWORD> toggleHud{VK_OEM_MINUS};
    std::atomic<DWORD> cinematicCam{'C'};
    std::atomic<DWORD> hideAllUi{'H'};
    std::atomic<DWORD> photoMode{'J'};
    std::atomic<DWORD> autoLight{'U'};

    void loadFrom(const OStimConfig& c) {
        menuStart.store(c.keyMenuStart, std::memory_order_relaxed);
        endScene.store(c.keyEndScene, std::memory_order_relaxed);
        freeCam.store(c.keyFreeCam, std::memory_order_relaxed);
        speedDown.store(c.keySpeedDown, std::memory_order_relaxed);
        speedUp.store(c.keySpeedUp, std::memory_order_relaxed);
        alignMenu.store(c.keyAlignMenu, std::memory_order_relaxed);
        searchMenu.store(c.keySearchMenu, std::memory_order_relaxed);
        autoMode.store(c.keyAutoMode, std::memory_order_relaxed);
        pullout.store(c.keyPullout, std::memory_order_relaxed);
        toggleHud.store(c.keyToggleHud, std::memory_order_relaxed);
        cinematicCam.store(c.keyCinematicCam, std::memory_order_relaxed);
        hideAllUi.store(c.keyHideAllUi, std::memory_order_relaxed);
        photoMode.store(c.keyPhotoMode, std::memory_order_relaxed);
        autoLight.store(c.keyAutoLight, std::memory_order_relaxed);
    }
};

static AtomicKeyMap         g_keys;

// Tap vs Hold (>= 1.0s) state for keyMenuStart (';')
static std::atomic<ULONGLONG> g_menuKeyDownTick{0};
static std::atomic<bool>      g_menuKeyHoldFired{false};

// Lightweight hotkey signals from keyboardHandler -> scriptMain
static std::atomic<bool>    g_sigToggleFreeCamOrbit{false};
static std::atomic<int>     g_sigFreeCamFovStep{0};
static std::atomic<int>     g_sigFreeCamRollStep{0};
static std::atomic<bool>    g_sigFreeCamRollReset{false};
static std::atomic<bool>    g_sigCineNextShot{false};
static std::atomic<int>     g_sigCineFovStep{0};
static std::atomic<bool>    g_sigOpenStartMenu{false};
static std::atomic<bool>    g_sigToggleAlignMenu{false};
static std::atomic<bool>    g_sigToggleSearchMenu{false};
static std::atomic<bool>    g_sigTogglePhotoStudio{false};
static std::atomic<bool>    g_needLangRefresh{false};
static bool                 g_hasLastGtaLang = false;
static uint32_t             g_lastGtaLangVal = 0u;

// Menu nav auto-repeat (own accelerated key-repeat, independent of the OS repeat delay/rate)
static std::atomic<DWORD>     g_navRepeatKey{0};
static std::atomic<ULONGLONG> g_navRepeatStartMs{0};
static std::atomic<ULONGLONG> g_navRepeatNextMs{0};

// Core engines (owned/mutated exclusively by scriptMain fiber except shutdown in DllMain)
static OStimConfig                  g_cfg;
static AppearancePresetStore        g_appearancePresets;
static SavedCharacterStore          g_savedChars;
static SceneCastPresetStore         g_castPresets;
static GraphTable                   g_graph;
static AlignmentDB                  g_alignDB;
static OAnimCache                   g_animCache;
static skel::SkeletonManager        g_skelMgr;
static OStimThread                  g_thread;
static FreeCam                      g_freeCam;
static SceneZoomCam                 g_sceneZoomCam;
static CinematicCam                 g_cineCam;
static SceneLighting                g_lighting;
static PhotoMode                    g_photoMode;
static FacialEngine                 g_facial;
static face_expr::Library           g_exprLib;
static face_expr::Director          g_exprDirector;
static_assert(face_driver::kMaxActors == skel::kMaxActors, "face and skeleton actor limits must match");
static AudioEngine                  g_audio;
static phys_rt::PhysiologyDriver    g_phys;
static MultiThreadManager           g_multiThread;
static SocialReactionsManager       g_social;
static AftercareEngine              g_aftercare;
static RomanceEconomyStore          g_romance;
static PrivateArchiveStore          g_archive;
static EquipPropsManager            g_equipProps;
static VehicleSuspensionDriver      g_vehSusp;
static std::string                  g_lastEncounterShotPath;
static ui::UiOverlay                g_ui;

static std::string                  g_gameDir;
static std::string                  g_dllDir;
static std::string                  g_alignPath;
static bool                         g_engineReady            = false;
static bool                         g_poseHookInstalled      = false;
static bool                         g_poseHookChained        = false;
static bool                         g_hairColHookOk          = false;
static bool                         g_exprHookOk             = false;
static bool                         g_exprHookChained        = false;
static bool                         g_manualUndressOverride  = false;
static bool                         g_scriptedSceneCamMode   = false;
static bool                         g_viewDirty              = true;

// Hidden player state when player is replaced or removed from an active scene
static bool                         g_playerHiddenForScene     = false;
static Vector3                      g_hiddenPlayerSavedPos{};
static float                        g_hiddenPlayerSavedHeading = 0.0f;

// World NPCs replaced or removed during an active scene (kept hidden/frozen at savedPos until scene ends)
static std::vector<Ped>             g_hiddenSceneNpcs;

// Cached immutable scene catalog & pack list (shared_ptr -> zero per-frame copies), furniture & nearby NPC probe
static std::shared_ptr<const std::vector<ui::SceneEntryView>> g_sceneCatalog;
static std::shared_ptr<const std::vector<ui::PackOptionView>> g_availablePacks;
static std::vector<FurnitureSpot>                             g_scannedFurniture;
static FurnitureSpot                   g_selectedFurniture{};
static bool                            g_hasSelectedFurniture = false;

static bool                            g_hasNearestNpc       = false;
static Ped                             g_nearestNpc{};
static float                           g_nearestNpcDist      = 0.0f;
static bool                            g_nearestNpcFemale    = true;
static int                             g_nearbyAdultNpcCount = 0;

// Status banner (shown in top-center UI overlay)
static std::string                     g_statusBanner;
static ULONGLONG                       g_statusBannerUntilMs = 0;

// ============================================================================
//  Logging & Path Utilities
// ============================================================================
static void logf(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    const std::string line = std::string("[OStimGTA] ") + buf;
    logLine(line.c_str());
}

static std::string dirOfModule(HMODULE mod) {
    char path[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameA(mod, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return {};
    std::string s(path, n);
    const size_t slash = s.find_last_of("\\/");
    if (slash != std::string::npos) s.resize(slash);
    return s;
}

// VISE hot-reload shadow-copies plugins/<name>.asi into plugins/.vise-hot/<hash>_<name>.asi.
// Strip a trailing ".vise-hot" segment so config, assets, and saves stay in plugins/.
static std::string normalizePluginDir(std::string dir) {
    while (dir.size() > 3 && (dir.back() == '\\' || dir.back() == '/')) dir.pop_back();
    const size_t slash = dir.find_last_of("\\/");
    if (slash != std::string::npos && slash + 1 < dir.size()) {
        std::string leaf = dir.substr(slash + 1);
        for (char& c : leaf) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        if (leaf == ".vise-hot") {
            dir.resize(slash);
        }
    }
    return dir;
}

static const char* detectModLoaderHost() {
#ifdef OSTIM_PENGVIN
    return "PengVIn";
#else
    if (GetModuleHandleW(L"vise_core.dll") != nullptr) {
        return "VISE (ViceHook compat)";
    }
    HMODULE vh = GetModuleHandleW(L"ViceHook.dll");
    if (vh != nullptr && GetProcAddress(vh, "vise_compat_vicehook_init") != nullptr) {
        return "VISE (ViceHook compat)";
    }
    return "ViceHook";
#endif
}

static void ensureDirRecursive(const std::string& dir) {
    if (dir.empty()) return;
    size_t pos = 0;
    while ((pos = dir.find_first_of("\\/", pos + 1)) != std::string::npos) {
        const std::string sub = dir.substr(0, pos);
        if (sub.size() > 2) CreateDirectoryA(sub.c_str(), nullptr);
    }
    CreateDirectoryA(dir.c_str(), nullptr);
}

static void setBanner(const std::string& msg, ULONGLONG durationMs = 3500ULL, bool alsoNotify = false) {
    g_statusBanner        = msg;
    g_statusBannerUntilMs = GetTickCount64() + durationMs;
    g_viewDirty           = true;
    if (alsoNotify && !msg.empty()) {
        showNotification(msg.c_str());
    }
}

static std::string translateFurnitureTypeLoc(const std::string& fType) {
    const std::string f = strutil::canonicalFurniture(fType);
    if (f.empty()) return "";
    return i18n::translateFurnitureType(f.c_str());
}

static std::atomic<bool>      g_searchMenuOpen{false};
static std::atomic<bool>      g_settingsMenuOpen{false};
static std::atomic<bool>      g_appearanceMenuOpen{false};
static std::atomic<bool>      g_actorsMenuOpen{false};
static std::atomic<bool>      g_livingWorldMenuOpen{false};
static std::atomic<bool>      g_photoStudioMenuOpen{false};

// ============================================================================
//  Custom Key Predicate for Persistent IAT Filter
// ============================================================================
static bool kbFilterCustomPred(int vk) {
    const auto mode = hooks::kb_filter::getMode();
    if (hooks::kb_filter::hasMode(mode, hooks::kb_filter::FilterMode::FreeCamKeys)) {
        // Swallow Orbit toggle, FOV & Camera Roll keys while FreeCam is actively controlling camera
        if (vk == VK_TAB || vk == 'O' || vk == VK_OEM_4 || vk == VK_OEM_6 ||
            vk == 'N' || vk == 'M' || vk == '0') return true;
        if (static_cast<DWORD>(vk) == g_keys.freeCam.load(std::memory_order_relaxed)) return true;
    }
    if (g_cineCamActive.load(std::memory_order_relaxed) &&
        !hooks::kb_filter::hasMode(mode, hooks::kb_filter::FilterMode::MenuKeys)) {
        if (vk == VK_TAB || vk == 'O' || vk == VK_OEM_4 || vk == VK_OEM_6 ||
            static_cast<DWORD>(vk) == g_keys.cinematicCam.load(std::memory_order_relaxed)) {
            return true;
        }
    }
    if (hooks::kb_filter::hasMode(mode, hooks::kb_filter::FilterMode::SceneActive)) {
        // Prevent GTA weapon wheel / quick-draw / weapon hotkeys from pulling out a gun mid-scene
        // (even when SCENE_MENU is open and the user presses Tab for compact mode!)
        if (vk == VK_TAB || (vk >= '0' && vk <= '9')) {
            return true;
        }
        const DWORD k = static_cast<DWORD>(vk);
        if (k == g_keys.photoMode.load(std::memory_order_relaxed) ||
            k == g_keys.autoLight.load(std::memory_order_relaxed)) {
            return true;
        }
    }
    if (hooks::kb_filter::hasMode(mode, hooks::kb_filter::FilterMode::MenuKeys)) {
        const DWORD k = static_cast<DWORD>(vk);
        if (k == g_keys.menuStart.load(std::memory_order_relaxed) ||
            k == g_keys.alignMenu.load(std::memory_order_relaxed) ||
            k == g_keys.searchMenu.load(std::memory_order_relaxed) ||
            k == g_keys.freeCam.load(std::memory_order_relaxed) ||
            k == g_keys.cinematicCam.load(std::memory_order_relaxed) ||
            k == g_keys.autoMode.load(std::memory_order_relaxed) ||
            k == g_keys.pullout.load(std::memory_order_relaxed) ||
            k == g_keys.toggleHud.load(std::memory_order_relaxed) ||
            k == g_keys.hideAllUi.load(std::memory_order_relaxed) ||
            k == g_keys.photoMode.load(std::memory_order_relaxed) ||
            k == g_keys.autoLight.load(std::memory_order_relaxed)) {
            return true;
        }
        if (g_searchMenuOpen.load(std::memory_order_relaxed)) {
            if (vk == 'Q' || vk == 'E' || vk == 'F' || vk == VK_OEM_2 || vk == VK_TAB ||
                vk == VK_DELETE || vk == VK_PRIOR || vk == VK_NEXT ||
                vk == VK_HOME || vk == VK_END || vk == 'R' || vk == 'X') {
                return true;
            }
        }
        if (g_settingsMenuOpen.load(std::memory_order_relaxed)) {
            if (vk == 'Q' || vk == 'E') {
                return true;
            }
        }
        if (g_appearanceMenuOpen.load(std::memory_order_relaxed)) {
            if (vk == 'Q' || vk == 'E') {
                return true;
            }
        }
        if (g_actorsMenuOpen.load(std::memory_order_relaxed)) {
            if (vk == 'Q' || vk == 'E') {
                return true;
            }
        }
        if (g_livingWorldMenuOpen.load(std::memory_order_relaxed)) {
            if (vk == 'Q' || vk == 'E') {
                return true;
            }
        }
        if (g_photoStudioMenuOpen.load(std::memory_order_relaxed)) {
            if (vk == 'Q' || vk == 'E') {
                return true;
            }
        }
    }
    return false;
}

static std::atomic<int>       g_menuOpenEnvState{-1};
static std::atomic<ULONGLONG> g_menuClosedAtMs{0};

static void syncKbFilterMode() {
    const ui::UiPanel curPanel = g_ui.currentPanel();
    const bool menuOpen = g_ui.isMenuOpen();
    const bool textInput = menuOpen && g_ui.isTextInputActive();
    g_searchMenuOpen.store(curPanel == ui::UiPanel::SEARCH_MENU, std::memory_order_relaxed);
    g_settingsMenuOpen.store(curPanel == ui::UiPanel::SETTINGS_MENU, std::memory_order_relaxed);
    g_appearanceMenuOpen.store(curPanel == ui::UiPanel::APPEARANCE_MENU, std::memory_order_relaxed);
    g_actorsMenuOpen.store(curPanel == ui::UiPanel::ACTORS_MENU, std::memory_order_relaxed);
    g_livingWorldMenuOpen.store(curPanel == ui::UiPanel::LIVING_WORLD_MENU, std::memory_order_relaxed);
    g_photoStudioMenuOpen.store(curPanel == ui::UiPanel::PHOTO_STUDIO_MENU, std::memory_order_relaxed);
    hooks::kb_filter::FilterMode mode = hooks::kb_filter::FilterMode::None;
    const bool blindNav = g_ui.isBlindSceneNavActive();
    if (menuOpen || blindNav) {
        mode = mode | hooks::kb_filter::FilterMode::MenuKeys;
    }
    if (textInput) {
        mode = mode | hooks::kb_filter::FilterMode::AllKeys;
    }
    if (g_freeCam.isActive()) {
        mode = mode | hooks::kb_filter::FilterMode::FreeCamKeys;
    }
    const bool sceneNow = g_sceneActive.load(std::memory_order_relaxed);
    hair_fix::setSceneActive(sceneNow);
    if (sceneNow || g_cineCam.isActive()) {
        mode = mode | hooks::kb_filter::FilterMode::SceneActive;
    }
    hooks::kb_filter::setMode(mode);

    // Capture mouse wheel for scene zoom (both Normal-Mode SceneZoomCam and FreeCam)
    // whenever a scene or FreeCam is active (including while an OStim menu is open)
    // and the game window is foreground.
    bool wantWheel = false;
    if (g_sceneActive.load(std::memory_order_relaxed) || g_freeCam.isActive()) {
        HWND fg = GetForegroundWindow();
        DWORD fgPid = 0;
        if (fg != nullptr && GetWindowThreadProcessId(fg, &fgPid) != 0 && fgPid == GetCurrentProcessId()) {
            wantWheel = true;
        }
    }
    hooks::kb_filter::setWheelCapture(wantWheel);

    // Publish __OSTIMGTA_MENU_OPEN for sibling ViceHook mods (e.g. BodyDetails) with a 150ms
    // close grace window so the Enter/Esc keystroke closing OStim's menu never bleeds through.
    const ULONGLONG nowMs = GetTickCount64();
    bool envOpen = menuOpen;
    if (menuOpen) {
        g_menuClosedAtMs.store(0ULL, std::memory_order_relaxed);
    } else if (g_menuOpenEnvState.load(std::memory_order_relaxed) == 1) {
        ULONGLONG closedAt = g_menuClosedAtMs.load(std::memory_order_relaxed);
        if (closedAt == 0ULL) {
            g_menuClosedAtMs.store(nowMs, std::memory_order_relaxed);
            closedAt = nowMs;
        }
        if ((nowMs - closedAt) < 150ULL) {
            envOpen = true;
        }
    }
    const int wantEnv = envOpen ? 1 : 0;
    if (g_menuOpenEnvState.exchange(wantEnv, std::memory_order_relaxed) != wantEnv) {
        SetEnvironmentVariableA("__OSTIMGTA_MENU_OPEN", wantEnv ? "1" : "0");
    }
}

// ============================================================================
//  Scene Catalog Builder (for SEARCH_MENU)
// ============================================================================
static uint32_t classifySceneCategories(const SceneNode& n) {
    uint32_t mask = 0u;
    auto setCat = [&](ui::SceneCategory c) {
        mask |= (1u << static_cast<uint8_t>(c));
    };

    if (n.actorCount() == 1) setCat(ui::SceneCategory::SOLO);
    if (!n.furnitureType.empty()) setCat(ui::SceneCategory::FURNITURE);
    if (n.isIdle() || n.isIntro()) setCat(ui::SceneCategory::IDLE);

    auto hasToken = [&](std::initializer_list<const char*> toks) -> bool {
        for (const char* tk : toks) {
            if (n.id.find(tk) != std::string::npos) return true;
            for (const auto& t : n.tags) {
                if (t.find(tk) != std::string::npos) return true;
            }
            for (const auto& ac : n.actions) {
                if (ac.type.find(tk) != std::string::npos) return true;
                if (const ActionDef* ad = g_graph.findAction(ac.type)) {
                    if (ad->id.find(tk) != std::string::npos) return true;
                    for (const auto& at : ad->tags) {
                        if (at.find(tk) != std::string::npos) return true;
                    }
                }
            }
        }
        return false;
    };

    const bool isOral = hasToken({
        "oral", "blowjob", "fellatio", "cunnilingus", "anilingus",
        "licking", "sucking", "facesit", "deepthroat", "69"
    });
    const bool isSex = hasToken({
        "vaginalsex", "analsex", "intercourse", "penetration", "tribbing",
        "grinding", "cowgirl", "doggy", "missionary", "riding", "reversecowgirl", "prone"
    });
    const bool isForeplay = hasToken({
        "foreplay", "kiss", "fondl", "handjob", "fingering", "rubbing",
        "cuddle", "hug", "massage", "boobjob", "footjob", "thighjob",
        "spank", "masturbat", "undress", "teas", "holding"
    });

    if (isOral) setCat(ui::SceneCategory::ORAL);
    if (isSex)  setCat(ui::SceneCategory::SEX);
    if (isForeplay || (!n.isIdle() && !isOral && !isSex && !n.actions.empty())) {
        setCat(ui::SceneCategory::FOREPLAY);
    }

    return mask;
}

static std::string pickSceneIcon(const SceneNode& n) {
    for (const auto& nav : n.navigations) {
        if (!nav.icon.empty()) return nav.icon;
    }
    if (n.actorCount() == 1) {
        if (!n.actors.empty() && n.actors[0].intendedSex == "male") return "OStim/symbols/gender_m";
        return "OStim/symbols/gender_f";
    }
    if (n.actorCount() == 3 && n.actors.size() >= 3) {
        int males = 0;
        int females = 0;
        for (int i = 0; i < 3; ++i) {
            if (n.actors[static_cast<size_t>(i)].intendedSex == "male") ++males;
            else if (n.actors[static_cast<size_t>(i)].intendedSex == "female") ++females;
        }
        if (females == 3) return "OStim/symbols/gender_fff";
        if (males == 3)   return "OStim/symbols/gender_mmm";
        if (males == 2)   return "OStim/symbols/gender_mmf";
        return "OStim/symbols/gender_mff";
    }
    if (n.actors.size() >= 2) {
        const bool f0 = (n.actors[0].intendedSex == "female");
        const bool f1 = (n.actors[1].intendedSex == "female");
        if (f0 && f1) return "OStim/symbols/gender_ff";
        if (!f0 && !f1 && n.actors[0].intendedSex == "male" && n.actors[1].intendedSex == "male") {
            return "OStim/symbols/gender_mm";
        }
        return "OStim/symbols/gender_mf";
    }
    return "OStim/symbols/gender_mf";
}

static void buildSceneCatalog() {
    auto catalog = std::make_shared<std::vector<ui::SceneEntryView>>();
    const auto allPlayable = g_graph.searchNodes(0, "", "");
    catalog->reserve(allPlayable.size());

    std::map<std::string, int> packCounts;
    for (const SceneNode* n : allPlayable) {
        if (!n || n->isTransition || !n->hasAnimation || n->actorCount() <= 0) continue;
        ui::SceneEntryView ev{};
        ev.sceneId       = n->id;
        ev.name          = n->displayName.empty() ? n->id : n->displayName;
        ev.modpack       = n->modpack.empty() ? std::string("OStim") : n->modpack;
        ev.iconPath      = pickSceneIcon(*n);
        ev.actorCount    = n->actorCount();
        ev.furnitureType = n->furnitureType;
        ev.categoryMask  = classifySceneCategories(*n);
        ev.searchKey     = scene_search::buildKey(ev.name, n->fileStem.empty() ? n->id : n->fileStem, ev.modpack);
        if (n->seqPos > 0 && n->seqLen >= 2) {
            ev.seqPos = n->seqPos;
            ev.seqLen = n->seqLen;
            ev.stage  = (n->seqPos == 1) ? ui::SceneStage::FIRST
                      : (n->seqPos >= n->seqLen) ? ui::SceneStage::LAST : ui::SceneStage::MIDDLE;
        }
        ++packCounts[ev.modpack];
        catalog->push_back(std::move(ev));
    }

    // Build dynamic sorted pack list: "" (All), then "OStim" (if present), then alphabetical pack names
    auto packs = std::make_shared<std::vector<ui::PackOptionView>>();
    packs->reserve(packCounts.size() + 1);
    packs->push_back(ui::PackOptionView{"", "", static_cast<int>(catalog->size())});

    auto itOStim = packCounts.find("OStim");
    if (itOStim != packCounts.end()) {
        packs->push_back(ui::PackOptionView{itOStim->first, itOStim->first, itOStim->second});
    }

    std::vector<std::string> otherPacks;
    otherPacks.reserve(packCounts.size());
    for (const auto& kv : packCounts) {
        if (kv.first == "OStim") continue;
        otherPacks.push_back(kv.first);
    }
    std::sort(otherPacks.begin(), otherPacks.end(), [](const std::string& a, const std::string& b) {
        const std::string la = strutil::toLower(a);
        const std::string lb = strutil::toLower(b);
        if (la != lb) return la < lb;
        return a < b;
    });
    for (const std::string& pk : otherPacks) {
        packs->push_back(ui::PackOptionView{pk, pk, packCounts[pk]});
    }

    std::unordered_map<std::string, int> packIdxMap;
    packIdxMap.reserve(packs->size() * 2 + 4);
    for (size_t i = 1; i < packs->size(); ++i) {
        packIdxMap[(*packs)[i].name] = static_cast<int>(i);
    }
    for (ui::SceneEntryView& ev : *catalog) {
        auto it = packIdxMap.find(ev.modpack);
        ev.packIndex = (it != packIdxMap.end()) ? it->second : 0;
    }

    // Ordered "Next" sequences (GraphTable::linkSequences): scenes of one sequence share a name; keep them together
    // and in order (X-1, X-2, ...). seqHeadIdx temporarily holds the pre-sort index of the first scene as group key.
    std::unordered_map<std::string, int> idxOf;
    idxOf.reserve(catalog->size() * 2 + 4);
    for (size_t i = 0; i < catalog->size(); ++i) idxOf[(*catalog)[i].sceneId] = static_cast<int>(i);
    for (ui::SceneEntryView& ev : *catalog) {
        const SceneNode* n = (ev.seqPos > 0) ? g_graph.findNode(ev.sceneId) : nullptr;
        auto it = n ? idxOf.find(n->seqHead) : idxOf.end();
        ev.seqHeadIdx = (it != idxOf.end()) ? it->second : -1;
    }
    std::sort(catalog->begin(), catalog->end(),
              [](const ui::SceneEntryView& a, const ui::SceneEntryView& b) {
                  if (a.actorCount != b.actorCount) return a.actorCount < b.actorCount;
                  if (a.name != b.name) return a.name < b.name;
                  if (a.seqHeadIdx != b.seqHeadIdx) return a.seqHeadIdx < b.seqHeadIdx;
                  if (a.seqPos != b.seqPos) return a.seqPos < b.seqPos;
                  return a.sceneId < b.sceneId;
              });
    idxOf.clear();
    for (size_t i = 0; i < catalog->size(); ++i) idxOf[(*catalog)[i].sceneId] = static_cast<int>(i);
    int stageCounts[4] = {};
    std::map<std::string, std::pair<int, int>> orderedPerPack;  // pack -> (ordered, total)
    for (ui::SceneEntryView& ev : *catalog) {
        ev.seqHeadIdx = -1;
        ev.seqNextIdx = -1;
        const SceneNode* n = (ev.seqPos > 0) ? g_graph.findNode(ev.sceneId) : nullptr;
        if (n != nullptr) {
            auto h = idxOf.find(n->seqHead);
            auto x = n->seqNext.empty() ? idxOf.end() : idxOf.find(n->seqNext);
            ev.seqHeadIdx = (h != idxOf.end()) ? h->second : -1;
            ev.seqNextIdx = (x != idxOf.end()) ? x->second : -1;
        }
        if (ev.seqHeadIdx < 0) {  // sequence head missing from the catalog: treat the scene as unordered
            ev.stage  = ui::SceneStage::ALL;
            ev.seqPos = 0;
            ev.seqLen = 0;
        }
        ++stageCounts[static_cast<int>(ev.stage) & 3];
        auto& pp = orderedPerPack[ev.modpack];
        ++pp.second;
        if (ev.stage != ui::SceneStage::ALL) ++pp.first;
    }
    std::string perPack;
    for (const auto& kv : orderedPerPack) {
        if (!perPack.empty()) perPack += ", ";
        perPack += kv.first + "=" + std::to_string(kv.second.first) + "/" + std::to_string(kv.second.second);
    }
    logf("Scene order: %zu Next-sequences, first=%d middle=%d last=%d, unordered=%d; ordered per pack: %s",
         g_graph.loadStats().sequences, stageCounts[1], stageCounts[2], stageCounts[3], stageCounts[0],
         perPack.c_str());

    g_sceneCatalog   = std::move(catalog);
    g_availablePacks = std::move(packs);
}

// ============================================================================
//  Nearby Adult NPC Scanner & Smart Start Node Selection
// ============================================================================
struct NearbyNpcCandidate {
    Ped   ped{};
    float distSq   = 0.0f;
    float dist     = 0.0f;
    bool  isFemale = true;
};

static std::vector<NearbyNpcCandidate> gatherNearbyAdultNpcs(float maxRadius = 12.0f) {
    std::vector<NearbyNpcCandidate> out;
    const Ped player = nat::playerPedId();
    if (!safety::isAdultLivingHumanPed(player)) return out;

    const Vector3 pPos = nat::getEntityCoords(player);
    const float maxDistSq = maxRadius * maxRadius;

    nat::forEachNearbyPed(player, [&](Entity e) {
        if (e == player) return;
        if (!nat::isEntityVisible(e)) return;  // Skip hidden/invisible peds (e.g. VicePeds's tucked-away original protagonist)
        if (!safety::isAdultLivingHumanPed(e)) return;
        const Vector3 cPos = nat::getEntityCoords(e);
        const float dx = cPos.x - pPos.x;
        const float dy = cPos.y - pPos.y;
        const float dz = cPos.z - pPos.z;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 <= maxDistSq) {
            NearbyNpcCandidate c{};
            c.ped      = e;
            c.distSq   = d2;
            c.dist     = std::sqrt(d2);
            c.isFemale = vicepeds::isPedFemaleSmart(e);
            out.push_back(c);
        }
    });

    std::sort(out.begin(), out.end(), [](const NearbyNpcCandidate& a, const NearbyNpcCandidate& b) {
        return a.distSq < b.distSq;
    });
    return out;
}

static void refreshNearestAdultNpc(float maxRadius = 12.0f) {
    g_hasNearestNpc       = false;
    g_nearestNpc          = Ped{};
    g_nearestNpcDist      = 0.0f;
    g_nearestNpcFemale    = true;
    g_nearbyAdultNpcCount = 0;

    const auto cands = gatherNearbyAdultNpcs(maxRadius);
    g_nearbyAdultNpcCount = static_cast<int>(cands.size());
    if (!cands.empty()) {
        g_hasNearestNpc    = true;
        g_nearestNpc       = cands[0].ped;
        g_nearestNpcDist   = cands[0].dist;
        g_nearestNpcFemale = cands[0].isFemale;
    }
}

static void rescanFurniture(bool notify) {
    const Ped player = nat::playerPedId();
    if (!nat::doesEntityExist(player)) return;
    g_scannedFurniture = FurnitureScanner::scanNearby(player, g_cfg.furnitureSearchRadius);
    g_viewDirty = true;
    if (notify) {
        const size_t furnCount = (g_scannedFurniture.size() > 1) ? (g_scannedFurniture.size() - 1) : 0;
        char buf[96];
        std::snprintf(buf, sizeof(buf), i18n::tr(i18n::Str::MsgFurnFoundFmt), furnCount);
        setBanner(buf, 2500ULL, false);
    }
}

static const SceneNode* pickBestStartNodeBySexes(const std::vector<bool>& isFemales, const std::string& furnType) {
    const int nActors = static_cast<int>(isFemales.size());
    if (nActors <= 0) return nullptr;

    std::vector<std::string> actorSexes;
    actorSexes.reserve(isFemales.size());
    for (bool f : isFemales) {
        actorSexes.push_back(f ? "female" : "male");
    }

    auto pickFromList = [&](const std::vector<const SceneNode*>& list) -> const SceneNode* {
        if (list.empty()) return nullptr;
        int bestScore = -100000;
        std::vector<const SceneNode*> bestPool;

        for (const SceneNode* n : list) {
            if (!n || n->isTransition || !n->hasAnimation) continue;
            if (n->actorCount() != nActors) continue;

            int score = 0;
            bool sexExact = true;
            for (int i = 0; i < nActors; ++i) {
                const std::string& want = n->actors[static_cast<size_t>(i)].intendedSex;
                if (!want.empty() && want != actorSexes[static_cast<size_t>(i)]) {
                    sexExact = false;
                }
            }
            if (sexExact)             score += 100;
            if (n->isIntro())         score += 40;
            if (n->isIdle())          score += 25;
            if (!n->noRandomSelection) score += 15;

            if (score > bestScore) {
                bestScore = score;
                bestPool.clear();
                bestPool.push_back(n);
            } else if (score == bestScore) {
                bestPool.push_back(n);
            }
        }
        if (bestPool.empty()) return nullptr;
        return bestPool[rng::nextIndex(bestPool.size())];
    };

    const SceneNode* chosen = pickFromList(g_graph.getNodesFor(nActors, furnType));
    if (!chosen && !furnType.empty()) {
        chosen = pickFromList(g_graph.getNodesFor(nActors, ""));
    }
    if (!chosen) {
        chosen = g_graph.getRandomStartNode(nActors, furnType);
    }
    return chosen;
}

static const SceneNode* pickBestStartNode(const std::vector<Ped>& peds, const std::string& furnType) {
    std::vector<bool> isFemales;
    isFemales.reserve(peds.size());
    for (const Ped& p : peds) {
        isFemales.push_back(vicepeds::isPedFemaleSmart(p));
    }
    return pickBestStartNodeBySexes(isFemales, furnType);
}

// ============================================================================
//  Lazy Pose Hook Installation & Skeleton Dump
// ============================================================================
static bool ensurePoseHookReady() {
    if (!g_engineReady) return false;
    if (g_poseHookInstalled) return true;
    bool chained     = false;
    bool hairColOk   = false;
    bool exprOk      = false;
    bool exprChained = false;
    if (!skel::ensurePoseHookInstalled(&chained, &hairColOk, &face_driver::onExprProcessAll, &exprOk, &exprChained)) {
        logf("ERROR: ensurePoseHookInstalled() failed!");
        return false;
    }
    g_poseHookInstalled = true;
    g_poseHookChained   = chained;
    g_hairColHookOk     = hairColOk;
    g_exprHookOk        = exprOk;
    g_exprHookChained   = exprChained;
    face_driver::setEnabled(g_cfg.enableFacial && g_cfg.useNativeMood && g_exprHookOk);
    logf("SkeletonPose hook installed lazily (chained=%d hairCol=%d expr=%d exprChained=%d)",
         chained ? 1 : 0, hairColOk ? 1 : 0, exprOk ? 1 : 0, exprChained ? 1 : 0);
    if (g_cfg.hairClothFix > 0) {
        logf("HairCloth: hairClothFix=%d, active mode=%d (0 = hook refused)", g_cfg.hairClothFix,
             cloth::installForEngine(g_cfg.hairClothFix));
    }
    // Strand-hair head-tilt baldness fixer (ShieldStrong physics mode — keeps GPU smh_sim active).
    const bool hairBaldFixOk = hair_fix::install(skel::g_base);
    logf("HairPovCull: installed=%d", hairBaldFixOk ? 1 : 0);
    return true;
}

static void dumpPlayerSkeleton() {
    if (!g_engineReady) {
        setBanner(i18n::tr(i18n::Str::MsgEngineNotReadyDump), 4000ULL, true);
        return;
    }
    const Ped player = nat::playerPedId();
    if (!nat::doesEntityExist(player)) {
        setBanner(i18n::tr(i18n::Str::MsgPlayerNotFoundDump), 3500ULL, true);
        return;
    }

    const std::string outDir = !g_dllDir.empty() ? g_dllDir
                             : (!g_gameDir.empty() ? (g_gameDir + "\\mods") : std::string("."));
    ensureDirRecursive(outDir);
    const std::string outPath = outDir + "\\OStimGTA_skeleton_dump.json";

    int boneCount = 0;
    const bool ok = skel::dumpSkeletonToJson(player, outPath, &boneCount);
    if (ok) {
        char msg[192];
        std::snprintf(msg, sizeof(msg), i18n::tr(i18n::Str::MsgSkeletonSavedFmt), boneCount);
        logf("Skeleton dump OK: %d bones -> %s", boneCount, outPath.c_str());
        setBanner(msg, 5000ULL, true);
    } else {
        logf("Skeleton dump FAILED -> %s", outPath.c_str());
        setBanner(i18n::tr(i18n::Str::MsgSkeletonSaveErr), 4000ULL, true);
    }
}

// Ctrl+Shift+F8: records the game's own local transforms of pelvis/thigh/arm helper bones on the player, outside
// scenes, 10 times a second for up to 180 s, to OStimGTA_pose_rec.csv. Used to learn how RAGE expressions drive the
// RB_/BM_/MH_ helpers that lockSoftTissueBones pins to bind during scenes.
// Bone probe: Ctrl+Shift+F9 steps through bone groups; the current group is lifted 6 cm in scenes.
static void tickBoneProbe() {
    struct Group { const char* label; const char* pat[6]; };
    static const Group kGroups[] = {
        {"OFF", {}},
        {"BM_pelvis* (front/rear/L/R)", {"bm_pelvis", "bm_l_pelvis", "bm_r_pelvis"}},
        {"MH_*Hip*", {"mh_l_hip", "mh_r_hip"}},
        {"GM_L01_C_Pelvis*", {"gm_l01_c_pelvis"}},
        {"GM_U01_C_Pelvis*", {"gm_u01_c_pelvis"}},
        {"GM_L01 thighs", {"gm_l01_l_thigh", "gm_l01_r_thigh"}},
        {"RB_*Thigh*/RB_*Hip", {"rb_l_thigh", "rb_r_thigh", "rb_l_hip", "rb_r_hip"}},
        {"BM/MH butt", {"bm_l_butt", "bm_r_butt", "mh_l_butt", "mh_r_butt"}},
        {"SKEL_Pelvis only", {"=skel_pelvis"}},
        {"SEC_* (all)", {"sec_"}},
        {"GM_* (all others)", {"gm_"}},
        {"head helpers (PH/FACIAL/MH head)", {"ph_head", "mh_head", "facial_", "fb_"}},
    };
    constexpr int kN = static_cast<int>(sizeof(kGroups) / sizeof(kGroups[0]));
    static int  cur = 0;
    static bool wasDown = false;
    const bool down = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) &&
                      (GetAsyncKeyState(VK_F9) & 0x8000);
    const bool pressed = down && !wasDown;
    wasDown = down;
    if (!pressed) return;
    cur = (cur + 1) % kN;
    skel::g_boneProbe.skelObj.store(0, std::memory_order_release);
    if (cur == 0) { showNotification("Щуп костей: выкл"); logf("BoneProbe: off"); return; }
    skel::SkelView sv{};
    std::vector<skel::BoneInfo> all;
    if (!skel::openSkeleton(nat::playerPedId(), sv) || !skel::readFullBindPose(sv, all)) {
        showNotification("Щуп: скелет игрока не найден");
        return;
    }
    int c = 0, slotless = 0;
    std::string names, missing;
    for (const skel::BoneInfo& bi : all) {
        std::string lo = bi.name;
        for (char& ch : lo) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        bool hit = false;
        for (const char* p : kGroups[cur].pat) {
            if (!p) break;
            if (p[0] == '=') hit = hit || lo == (p + 1);
            else hit = hit || lo.rfind(p, 0) == 0;
        }
        if (!hit) continue;
        if (bi.slotIndex < 0 || bi.slotIndex >= sv.n) { ++slotless; missing += " " + bi.name; continue; }
        if (c >= 96) break;
        skel::g_boneProbe.slot[c++] = static_cast<int16_t>(bi.slotIndex);
        names += " " + bi.name;
    }
    skel::g_boneProbe.count.store(c, std::memory_order_release);
    skel::g_boneProbe.skelObj.store(sv.obj, std::memory_order_release);
    char msg[256];
    std::snprintf(msg, sizeof(msg), "Щуп %d/%d: %s (%d костей, %d без слота)", cur, kN - 1, kGroups[cur].label, c, slotless);
    showNotification(msg);
    logf("BoneProbe %d: %s | moved:%s | no slot:%s", cur, kGroups[cur].label, names.c_str(), missing.c_str());
}

// Anatomy equipped on one actor is still streaming for a while; equipping another actor in that window (adding or
// swapping a scene member) can leave the first one's nipples/areolas never loaded. Re-apply those recent actors.
static std::unordered_map<uint64_t, ULONGLONG> g_anatomyAtMs;
static void noteAnatomy(Ped ped) { g_anatomyAtMs[ped.a] = GetTickCount64(); }
static void refreshRecentAnatomy(Ped newPed) {
    if (!g_cfg.applyAnatomy) return;
    const ULONGLONG now = GetTickCount64();
    const auto actors = g_thread.actors();  // copy: re-applying waits
    for (const auto& a : actors) {
        if (a.ped == newPed || !a.undressed || !nat::doesEntityExist(a.ped)) continue;
        const auto it = g_anatomyAtMs.find(a.ped.a);
        if (it == g_anatomyAtMs.end() || now - it->second > 20000ULL) continue;
        logf("Anatomy: re-applying ped %016llX (equipped %llu ms before a scene member change)",
             static_cast<unsigned long long>(a.ped.a), static_cast<unsigned long long>(now - it->second));
        applyPedAppearanceLive(a.ped, a.isFemale, a.isPlayer, a.femaleApp, a.maleApp);
        noteAnatomy(a.ped);
    }
}

static void tickPoseRecorder(ULONGLONG nowMs) {
    // Every SKEL_/RB_/BM_/MH_/GM_/SEC_ bone of the player (facial FB_/FACIAL_ and props left out).
    static bool      wasDown = false, on = false;
    static ULONGLONG startMs = 0, nextMs = 0;
    static FILE*     f       = nullptr;
    static std::vector<int> slots;
    static int       rows    = 0;
    static FILE*     fc      = nullptr;  // collider recording
    static uint32_t  lastColFrame = 0;
    static std::vector<std::string> colBoneNames;

    const bool down = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) &&
                      (GetAsyncKeyState(VK_F8) & 0x8000);
    // With poseRecord=true in the ini the recording also starts by itself, once, 10 s after a female player is readable.
    static bool      autoDone  = false;
    static ULONGLONG autoReady = 0;
    bool autoStart = false;
    if (g_cfg.poseRecord && !autoDone && !on && !g_thread.isActive()) {
        skel::SkelView probe{};
        const Ped pp = nat::playerPedId();
        if (g_engineReady && nat::doesEntityExist(pp) && !nat::isPedMale(pp) && skel::openSkeleton(pp, probe)) {
            if (autoReady == 0) autoReady = nowMs;
            if (nowMs - autoReady >= 10000ULL) { autoStart = true; autoDone = true; }
        } else {
            autoReady = 0;
        }
    }
    const bool pressed = (down && !wasDown) || autoStart;
    wasDown = down;
    if (down && !on) logf("PoseRec: key seen");

    auto stop = [&](const char* why) {
        hair::g_colRec.cped.store(0, std::memory_order_release);
        if (fc) std::fclose(fc);
        fc = nullptr;
        if (f) std::fclose(f);
        f  = nullptr;
        on = false;
        logf("PoseRec: stopped (%s), rows=%d", why, rows);
        showNotification(("Запись поз остановлена: " + std::to_string(rows) + " строк").c_str());
    };

    if (pressed && on) { stop("key"); return; }
    if (pressed && !on) {
        if (!g_engineReady || g_thread.isActive() || g_dllDir.empty()) {
            showNotification("Запись поз: только вне сцены");
            return;
        }
        const Ped player = nat::playerPedId();
        skel::SkelView sv{};
        if (!nat::doesEntityExist(player) || !skel::openSkeleton(player, sv)) {
            showNotification("Запись поз: скелет игрока не найден");
            return;
        }
        const std::string path = g_dllDir + "\\OStimGTA_pose_rec.csv";
        if (fopen_s(&f, path.c_str(), "w") != 0) f = nullptr;
        if (!f) { showNotification("Запись поз: не удалось открыть файл"); return; }
        std::fprintf(f, "ms");
        std::vector<skel::BoneInfo> all;
        slots.clear();
        if (skel::readFullBindPose(sv, all)) {
            for (const skel::BoneInfo& bi : all) {
                std::string lo = bi.name;
                for (char& c : lo) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                const bool want = lo.rfind("skel_", 0) == 0 || lo.rfind("rb_", 0) == 0 || lo.rfind("bm_", 0) == 0 ||
                                  lo.rfind("mh_", 0) == 0 || lo.rfind("gm_", 0) == 0 || lo.rfind("sec_", 0) == 0;
                if (!want || bi.slotIndex < 0 || bi.slotIndex >= sv.n) continue;
                slots.push_back(bi.slotIndex);
                const char* nm = lo.c_str();
                std::fprintf(f, ",%s.qx,%s.qy,%s.qz,%s.qw,%s.tx,%s.ty,%s.tz", nm, nm, nm, nm, nm, nm, nm);
            }
        }
        const int found = static_cast<int>(slots.size());

        // Hair colliders + skeleton object-space bones, both read inside the hair hook (same instant).
        {
            hair::ColRec& cr = hair::g_colRec;
            cr.cped.store(0, std::memory_order_release);
            cr.boneCount = 0;
            colBoneNames.clear();
            for (const skel::BoneInfo& bi : all) {
                std::string lo = bi.name;
                for (char& c : lo) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (lo.rfind("skel_", 0) != 0 || lo.find("finger") != std::string::npos || lo.find("toe") != std::string::npos) continue;
                if (bi.slotIndex < 0 || bi.slotIndex >= sv.n || cr.boneCount >= hair::ColRec::kMaxBones) continue;
                cr.boneSlot[cr.boneCount++] = static_cast<int16_t>(bi.slotIndex);
                colBoneNames.push_back(lo);
            }
            cr.skelBuf = sv.buf;
            cr.nSlots  = sv.n;
            cr.comps   = 0;
            const std::string cpath = g_dllDir + "\\OStimGTA_collider_rec.csv";
            if (fopen_s(&fc, cpath.c_str(), "w") != 0) fc = nullptr;
            if (fc) {
                std::fprintf(fc, "ms,comp,count");
                for (int c = 0; c < hair::ColRec::kMaxCols; ++c)
                    std::fprintf(fc, ",c%d.type,c%d.s0,c%d.s1,c%d.s2,c%d.px,c%d.py,c%d.pz,c%d.qx,c%d.qy,c%d.qz,c%d.qw", c, c, c, c, c, c, c, c, c, c, c);
                for (const std::string& nm : colBoneNames)
                    std::fprintf(fc, ",%s.qx,%s.qy,%s.qz,%s.qw,%s.px,%s.py,%s.pz", nm.c_str(), nm.c_str(), nm.c_str(), nm.c_str(), nm.c_str(), nm.c_str(), nm.c_str());
                std::fprintf(fc, "\n");
                lastColFrame = cr.frame;
                cr.cped.store(skel::resolvePed(player), std::memory_order_release);
            }
        }
        const int kN    = static_cast<int>(all.size());
        std::fprintf(f, "\n");
        on = true; rows = 0; startMs = nowMs; nextMs = nowMs;
        logf("PoseRec: started, %d/%d bones -> %s", found, kN, path.c_str());
        showNotification(("Запись поз началась (" + std::to_string(found) + " костей). Ctrl+Shift+F8 — стоп").c_str());
        return;
    }
    if (!on) return;
    if (g_thread.isActive()) { stop("scene started"); return; }
    if (nowMs - startMs > 180000ULL) { stop("180 s"); return; }
    if (nowMs < nextMs) return;
    nextMs = nowMs + 150ULL;

    if (fc) {
        hair::ColRec& cr = hair::g_colRec;
        const uint32_t s0 = cr.seq.load(std::memory_order_acquire);
        if ((s0 & 1u) == 0 && cr.frame != lastColFrame) {
            static hair::Collider cols[hair::ColRec::kMaxComps][hair::ColRec::kMaxCols];
            static float bones[hair::ColRec::kMaxBones][8];
            int counts[hair::ColRec::kMaxComps] = {};
            const int comps = std::min(cr.comps, hair::ColRec::kMaxComps);
            std::memcpy(cols, cr.cols, sizeof(cols));
            std::memcpy(bones, cr.bones, sizeof(bones));
            std::memcpy(counts, cr.colCount, sizeof(counts));
            const uint32_t fr = cr.frame;
            std::atomic_thread_fence(std::memory_order_acquire);
            if (cr.seq.load(std::memory_order_relaxed) == s0) {
                lastColFrame = fr;
                for (int ci = 0; ci < comps; ++ci) {
                    std::fprintf(fc, "%llu,%d,%d", static_cast<unsigned long long>(nowMs - startMs), ci, counts[ci]);
                    for (int c = 0; c < hair::ColRec::kMaxCols; ++c) {
                        if (c >= counts[ci]) { std::fprintf(fc, ",,,,,,,,,,,"); continue; }
                        const hair::Collider& k = cols[ci][c];
                        std::fprintf(fc, ",%u,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f", k.typeBits & 0x3Fu, k.shape[0], k.shape[1],
                                     k.shape[2], k.pos[0], k.pos[1], k.pos[2], k.rot[0], k.rot[1], k.rot[2], k.rot[3]);
                    }
                    for (size_t b = 0; b < colBoneNames.size(); ++b)
                        std::fprintf(fc, ",%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f", bones[b][0], bones[b][1], bones[b][2], bones[b][3],
                                     bones[b][4], bones[b][5], bones[b][6]);
                    std::fprintf(fc, "\n");
                }
            }
        }
    }

    skel::SkelView sv{};
    if (!skel::openSkeleton(nat::playerPedId(), sv)) return;
    std::fprintf(f, "%llu", static_cast<unsigned long long>(nowMs - startMs));
    for (size_t i = 0; i < slots.size(); ++i) {
        float v[8] = {};
        if (slots[i] >= sv.n || !hooks::guardedPeek(sv.buf + static_cast<size_t>(slots[i]) * 48, v, sizeof(v))) {
            std::fprintf(f, ",,,,,,,");
            continue;
        }
        std::fprintf(f, ",%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f", v[0], v[1], v[2], v[3], v[4], v[5], v[6]);
    }
    std::fprintf(f, "\n");
    ++rows;
}

// Writes the skeleton dump once when the file is missing (the offline animation audit reads it).
// At most one attempt per load: waits for a player skeleton that stayed readable for 5 s, outside scenes.
static void tickAutoSkeletonDump(ULONGLONG nowMs) {
    static bool        s_done       = false;
    static ULONGLONG   s_nextMs     = 0;
    static ULONGLONG   s_readySince = 0;
    if (s_done || !g_engineReady || nowMs < s_nextMs) return;
    s_nextMs = nowMs + 1000ULL;

    const std::string outPath = g_dllDir + "\\OStimGTA_skeleton_dump.json";
    if (g_dllDir.empty() || GetFileAttributesA(outPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        s_done = true;
        return;
    }
    const Ped player = nat::playerPedId();
    skel::SkelView sv{};
    if (g_thread.isActive() || !nat::doesEntityExist(player) || !skel::openSkeleton(player, sv)) {
        s_readySince = 0;
        return;
    }
    if (s_readySince == 0) s_readySince = nowMs;
    if (nowMs - s_readySince < 5000ULL) return;

    s_done = true;
    const std::string tmpPath = outPath + ".tmp";
    int boneCount = 0;
    if (skel::dumpSkeletonToJson(player, tmpPath, &boneCount) && MoveFileExA(tmpPath.c_str(), outPath.c_str(), 0)) {
        logf("Skeleton dump (automatic) OK: %d bones -> %s", boneCount, outPath.c_str());
    } else {
        DeleteFileA(tmpPath.c_str());
        logf("Skeleton dump (automatic) FAILED -> %s (no retry until the next load)", outPath.c_str());
    }
}

// ============================================================================
//  Block 5 Living World Helpers (Romance Key, Location Pref, OEquip Sync)
// ============================================================================
static std::string makeNpcKeyForPed(Ped ped, const std::string& customName = {}) {
    const uint64_t model = nat::doesEntityExist(ped) ? nat::getEntityModel(ped) : 0ULL;
    return RomanceEconomyStore::makeNpcKey(model, customName);
}

static std::string makeNpcDisplayName(bool isFemale, const std::string& customName = {}) {
    if (!customName.empty()) return customName;
    const bool ru = (i18n::getLang() == i18n::Lang::RU);
    return isFemale ? (ru ? "Партнёр (Ж)" : "Partner (F)")
                    : (ru ? "Партнёр (М)" : "Partner (M)");
}

static void applyPreferredLocationFurniture(ServiceLocationPref pref, Ped leadPed) {
    if (!nat::doesEntityExist(leadPed)) return;
    if (pref == ServiceLocationPref::CurrentSpot) {
        g_hasSelectedFurniture = false;
        g_selectedFurniture    = FurnitureSpot{};
        return;
    }
    const float scanR = std::max(g_cfg.furnitureSearchRadius, 12.0f);
    g_scannedFurniture = FurnitureScanner::scanNearby(leadPed, scanR);
    for (const FurnitureSpot& fs : g_scannedFurniture) {
        if (!fs.valid || fs.type == "none") continue;
        if (pref == ServiceLocationPref::Vehicle && fs.isVehicle) {
            g_selectedFurniture    = fs;
            g_hasSelectedFurniture = true;
            return;
        }
        if (pref == ServiceLocationPref::NearestBed &&
            (fs.type == "bed" || fs.type == "bench" || fs.type == "chair")) {
            g_selectedFurniture    = fs;
            g_hasSelectedFurniture = true;
            return;
        }
    }
}

static void syncMainThreadEquipProps(const SceneNode* node) {
    if (!g_thread.isActive()) return;
    std::vector<Ped>  peds;
    std::vector<bool> females;
    const auto& acts = g_thread.actors();
    peds.reserve(acts.size());
    females.reserve(acts.size());
    for (const auto& a : acts) {
        peds.push_back(a.ped);
        females.push_back(a.isFemale);
    }
    g_equipProps.syncForSceneNode(
        node, peds, females,
        g_cfg.enableAutoStrapon, g_cfg.enableSceneProps,
        [](Ped p, bool active) { g_skelMgr.setActorStraponActive(p, active); });
}

// ============================================================================
//  OStimThread Integration Callbacks
// ============================================================================
static ThreadCallbacks makeThreadCallbacks(uint8_t threadGroupId = 0) {
    ThreadCallbacks cb{};

    cb.onPlayAnim = [threadGroupId](int actorSlot, Ped ped, const std::string& animStem,
                                    float phaseSec, float speed, bool looping, bool crossfade) {
        if (!ensurePoseHookReady()) return;
        std::shared_ptr<const OAnimClip> clip = g_animCache.get(animStem);
        if (!clip) {
            logf("WARN: Missing .oanim clip '%s', falling back to built-in test pose", animStem.c_str());
            static std::shared_ptr<const OAnimClip> s_fallback = OAnimClip::makeBuiltinTestPose();
            clip = s_fallback;
        }
        const contacts::Track* track = nullptr;
        if (threadGroupId == 0) {
            const SceneNode* node = g_thread.currentNode();
            track = node ? contacts::find(node->id, g_thread.speedIndex()) : nullptr;
        }
        if (!g_skelMgr.setActorAnim(actorSlot, ped, clip, phaseSec, speed, looping, crossfade, track, threadGroupId)) {
            logf("WARN: setActorAnim failed for grp=%u slot=%d clip=%s",
                 static_cast<unsigned>(threadGroupId), actorSlot, animStem.c_str());
        }
    };

    cb.onSetPlaybackSpeed = [threadGroupId](float playbackSpeed) {
        g_skelMgr.setThreadActorsSpeed(threadGroupId, playbackSpeed);
    };

    cb.onReleaseAnim = [threadGroupId](Ped ped) {
        if (threadGroupId == 0) {
            const auto& actors = g_thread.actors();
            for (int i = 0; i < static_cast<int>(actors.size()) && i < face_driver::kMaxActors; ++i) {
                if (actors[static_cast<size_t>(i)].ped == ped) {
                    face_driver::clearActor(i);
                    break;
                }
            }
        }
        g_skelMgr.clearActor(ped);
        g_facial.clearActor(ped);
        g_exprDirector.clearActor(ped);
    };

    static bool s_vpUndressWarnedThisScene = false;
    cb.onUndress = [threadGroupId](Ped ped, uint32_t stripMask, bool fullStrip,
                                   const FemaleAppearance& femApp, const MaleAppearance& maleApp) {
        if (!g_cfg.autoUndress && !g_cfg.undressAtStart && !g_manualUndressOverride) return;
        if (threadGroupId == 0 && vicepeds::isCustomPed(ped)) {
            if (g_manualUndressOverride || !s_vpUndressWarnedThisScene) {
                s_vpUndressWarnedThisScene = true;
                const char* msg = (i18n::getLang() == i18n::Lang::RU)
                                      ? "VicePeds: персонажи не раздеваются — нужна раздетая модель (.character)"
                                      : "VicePeds: custom characters cannot be undressed — use a nude .character model";
                setBanner(msg, 4500ULL, false);
            }
        }
        undressPed(ped, stripMask, fullStrip, g_cfg.applyAnatomy, &femApp, &maleApp);
        noteAnatomy(ped);
    };

    cb.onUndressVsu = [](Ped ped, vsu::UndressStage stage, bool bottomOnly,
                         const FemaleAppearance& femApp, const MaleAppearance& maleApp) {
        if (!g_cfg.autoUndress && !g_cfg.undressAtStart && !g_manualUndressOverride) return;
        if (vicepeds::isCustomPed(ped)) {
            if (g_manualUndressOverride || !s_vpUndressWarnedThisScene) {
                s_vpUndressWarnedThisScene = true;
                const char* msg = (i18n::getLang() == i18n::Lang::RU)
                                      ? "VicePeds: персонажи не раздеваются — нужна раздетая модель (.character)"
                                      : "VicePeds: custom characters cannot be undressed — use a nude .character model";
                setBanner(msg, 4500ULL, false);
            }
        }
        undressPedVsuStage(ped, stage, bottomOnly, g_cfg.applyAnatomy, &femApp, &maleApp);
        noteAnatomy(ped);
    };

    cb.onClimaxEvent = [](int actorIdx, Ped actorPed, bool actorIsFemale,
                          int partnerIdx, Ped partnerPed, uint8_t penisTargetMode,
                          bool isPullout, bool isFacial, bool isChest, bool isBack,
                          bool isThigh, bool partnerOral, float climaxDurSec) {
        phys_rt::ClimaxEventInfo ev{};
        ev.actorIdx        = actorIdx;
        ev.actorPed        = actorPed;
        ev.actorIsFemale   = actorIsFemale;
        ev.partnerIdx      = partnerIdx;
        ev.partnerPed      = partnerPed;
        ev.penisTargetMode = penisTargetMode;
        ev.isPullout       = isPullout;
        ev.isFacialTagged  = isFacial;
        ev.isChestTagged   = isChest;
        ev.isBackTagged    = isBack;
        ev.isThighTagged   = isThigh;
        ev.partnerOral     = partnerOral;
        ev.climaxDurSec    = climaxDurSec;

        Vector3 facePos{}, faceFwd{}, faceUp{};
        bool hasFace = false;
        Vector3 torsoPos{}, pelvisPos{};
        bool hasBody = false;
        if (partnerPed.valid() && nat::doesEntityExist(partnerPed)) {
            hasFace = g_skelMgr.getActorFacePoseWorld(partnerPed, facePos, faceFwd, faceUp);
            const Vector3 pBase = nat::getEntityCoords(partnerPed);
            pelvisPos = pBase;
            torsoPos  = Vector3{pBase.x, pBase.y, pBase.z + 0.24f};
            hasBody   = true;
        }
        g_phys.onClimaxEvent(ev,
                             hasFace ? &facePos   : nullptr,
                             hasBody ? &torsoPos  : nullptr,
                             hasBody ? &pelvisPos : nullptr);
    };

    cb.onRedress = [](Ped ped) {
        s_vpUndressWarnedThisScene = false;
        redressPed(ped);
    };

    cb.onApplyAppearance = [](Ped ped, bool isFemale, bool isPlayer,
                              const FemaleAppearance& femApp, const MaleAppearance& maleApp) {
        noteAnatomy(ped);
        return applyPedAppearanceLive(ped, isFemale, isPlayer, femApp, maleApp);
    };

    cb.onFacialUpdate = [threadGroupId](Ped ped, const std::string& exprName, float excitement,
                                        float speed, float lookPitch, float lookYaw) {
        if (threadGroupId != 0) {
            // Lightweight facial update for autonomous background NPC scenes (never collides with main FaceEngine slots)
            if (!g_cfg.enableFacial) return;
            const float normSpd = std::clamp((speed - 0.5f) / 2.5f, 0.0f, 1.0f);
            const FacialPoseOut fp = g_facial.updateActor(
                ped, 0.05f, exprName, "", 0.0f,
                excitement, normSpd, lookPitch, lookYaw, false, false,
                0.0f, nullptr, vicepeds::isPedFemaleSmart(ped), false, 1.0f, -1.0f);
            g_skelMgr.setActorFacial(ped, fp.jawOpen, fp.eyePitch, fp.eyeYaw, fp.blink, fp.brow,
                                     fp.tongueOut, false, 0.0f, false, false,
                                     skel::PenisTargetMode::None, false,
                                     excitement * 0.01f, 1.0f, false, false, false, true);
            return;
        }
        const auto& actorsEarly = g_thread.actors();
        const ThreadActorState* actEarly = nullptr;
        for (const auto& a : actorsEarly) {
            if (a.ped == ped) { actEarly = &a; break; }
        }
        constexpr uint32_t kLowerSlotMask = (1u << (32 - 30)) | (1u << (52 - 30)) |
                                            (1u << (53 - 30)) | (1u << (54 - 30));
        const bool lowerUndressed = vicepeds::isCustomPed(ped) ||
                                    (actEarly && (actEarly->undressed || ((actEarly->strippedMask & kLowerSlotMask) != 0u))) ||
                                    ostim::isPedLowerUndressedCached(ped);
        if (!g_cfg.enableFacial) {
            face_driver::setEnabled(false);
            g_facial.clearActor(ped);
            g_exprDirector.clearActor(ped);
            g_skelMgr.setActorFacial(ped, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, false,
                                     0.0f, false, false, skel::PenisTargetMode::None, false,
                                     0.0f, 1.0f, false, false, false, lowerUndressed);
            return;
        }
        // Generic excitement tiers delegate to FacialEngine Layer 4 smooth curve (and allow Layer 2 events);
        // explicit scene/action overrides (climax, openmouth, tongue, kissing, penetrated, stimulated, etc.) override Layer 1.
        std::string overrideExpr;
        if (!exprName.empty() &&
            exprName != "neutral" &&
            exprName != "sensual" &&
            exprName != "pleasure_high" &&
            exprName.rfind("tier_", 0) != 0) {
            overrideExpr = exprName;
        }
        const float normSpeed = std::clamp((speed - 0.5f) / 2.5f, 0.0f, 1.0f);

        // Locate actor slot & Drive native Rockstar FaceEngine (44 DOFs via crExpressions::ProcessAll)
        int actorIdx = -1;
        const ThreadActorState* act = nullptr;
        const auto& actors = g_thread.actors();
        for (int i = 0; i < static_cast<int>(actors.size()); ++i) {
            if (actors[static_cast<size_t>(i)].ped == ped) {
                actorIdx = i;
                act      = &actors[static_cast<size_t>(i)];
                break;
            }
        }

        // PhotoMode Manual Facial Expression Override (works live even while scene is frozen!)
        const auto manualPreset = (actorIdx >= 0) ? g_photoMode.actorExpr(actorIdx) : photo_math::ManualExprPreset::Auto;
        const bool hasManualExpr = (manualPreset != photo_math::ManualExprPreset::Auto);
        const photo_math::ManualExprMapping manualMap = hasManualExpr
                                                            ? photo_math::mapManualExpr(manualPreset, act ? act->isFemale : true)
                                                            : photo_math::ManualExprMapping{};

        float effExcitement = excitement;
        float effSpeed      = speed;
        float effNormSpeed  = normSpeed;
        if (hasManualExpr && manualMap.isOverride) {
            overrideExpr  = manualMap.facialToken;
            effExcitement = manualMap.excitement;
            effSpeed      = manualMap.speed;
            effNormSpeed  = std::clamp((manualMap.speed - 0.5f) / 2.5f, 0.0f, 1.0f);
        }

        // OStim JSON expressions (nullptr = nothing loaded, switched off, or manual PhotoMode override active)
        const face_driver::ExprLayer* exprLayer = nullptr;
        if (!hasManualExpr && g_cfg.useJsonExpressions && act && !g_exprLib.empty()) {
            face_expr::Request rq{};
            rq.isFemale   = act->isFemale;
            rq.isClimaxing = act->isClimaxing;
            rq.excitement = effExcitement;
            rq.speed01    = effNormSpeed;
            rq.underlying = g_exprLib.underlyingFor(g_thread.currentNode(), actorIdx, act->actionExpr,
                                                    [](const std::string& t) { return g_graph.findAction(t); });
            rq.overrideExpr = g_exprLib.forSet(act->roleExpr);
            exprLayer = &g_exprDirector.update(ped, rq, g_exprLib, GetTickCount64());
        }

        const bool wantFaceEngine = g_cfg.useNativeMood && g_exprHookOk &&
                                    act != nullptr && actorIdx >= 0 && actorIdx < face_driver::kMaxActors;
        const std::string exprLow = strutil::toLower(overrideExpr);
        const bool isGeoOral = (actorIdx >= 0 && actorIdx < face_driver::kMaxActors) &&
                               skel::isGeoOralGiver(actorIdx);
        const bool isOralGiverExpr = hasManualExpr
                                         ? (manualMap.oralOpen > 0.5f)
                                         : ((act && act->isGivingOral) || isGeoOral ||
                                            exprLow == "openmouth" || exprLow == "blowjob" ||
                                            exprLow == "oral" || exprLow == "deepthroating" ||
                                            exprLow == "tongue" || exprLow == "licking");
        const bool isOralReceiver  = hasManualExpr ? false : (act && act->isReceivingOral);
        const bool effClimaxing    = hasManualExpr ? (manualMap.faceMoodId == 3) : (act && act->isClimaxing);
        const bool effAfterglow    = hasManualExpr ? (manualMap.faceMoodId == 8) : (act && act->isAfterglow);
        const bool effKissing      = hasManualExpr ? (manualMap.faceMoodId == 7) : (act && act->isKissing);
        const bool effAhegao       = hasManualExpr ? manualMap.enableAhegao : g_cfg.enableClimaxAhegao;
        float targetOralJawExtra   = 0.0f;

        face_driver::FaceMood mood = face_driver::FaceMood::Slow;
        float oralOpen = 0.0f;
        if (wantFaceEngine) {
            face_driver::setEnabled(true);

            if (hasManualExpr) {
                mood               = static_cast<face_driver::FaceMood>(manualMap.faceMoodId);
                oralOpen           = manualMap.oralOpen;
                targetOralJawExtra = manualMap.oralJawExtra;
            } else if ((act && act->isClimaxing) || exprLow == "climax" || exprLow == "orgasm") {
                mood = face_driver::FaceMood::Climax;
            } else if (isOralGiverExpr) {
                mood               = act->isFemale ? face_driver::FaceMood::OralFemaleGiver : face_driver::FaceMood::OralMaleGiver;
                oralOpen           = 1.0f;
                targetOralJawExtra = act->isFemale ? 1.0f : 0.35f;
            } else if (isOralReceiver) {
                mood = face_driver::FaceMood::OralReceiver;
            } else if ((act && act->isKissing) || exprLow == "kissing" || exprLow == "kiss") {
                mood = face_driver::FaceMood::Kiss;
            } else if ((act && act->isAfterglow) || exprLow == "afterglow") {
                mood = face_driver::FaceMood::Afterglow;
            } else if (act && act->isIdlePose && effExcitement < 20.0f) {
                mood = face_driver::FaceMood::Idle;
            } else if (effNormSpeed > 0.65f || effExcitement > 70.0f) {
                mood = face_driver::FaceMood::Fast;
            } else {
                mood = face_driver::FaceMood::Slow;
            }
        } else {
            if (!g_cfg.useNativeMood) {
                face_driver::setEnabled(false);
            }
            if (hasManualExpr) {
                targetOralJawExtra = manualMap.oralJawExtra;
            } else if (isOralGiverExpr) {
                targetOralJawExtra = (act && !act->isFemale) ? 0.35f : 1.0f;
            }
        }

        // Auto Partner Eye Contact: organically tracks the best in-FOV partner's eyes when scene JSON
        // did not author an explicit look offset and actor is not mid-climax or kissing.
        float effLookPitch  = lookPitch;
        float effLookYaw    = lookYaw;
        bool  eyeGazeLocked = (act && act->hasExplicitLook);
        if (g_cfg.enableAutoEyeContact && act && !act->hasExplicitLook &&
            !effClimaxing && !effKissing && actors.size() >= 2) {
            Vector3 myEye{}, myFwd{}, myUp{};
            if (g_skelMgr.getActorFacePoseWorld(ped, myEye, myFwd, myUp)) {
                const float hP[3] = {myEye.x, myEye.y, myEye.z};
                const float hF[3] = {myFwd.x, myFwd.y, myFwd.z};
                const float hU[3] = {myUp.x,  myUp.y,  myUp.z};
                float bestScore = 1e30f;
                float bestPitch = 0.0f, bestYaw = 0.0f;
                bool  foundTarget = false;
                const bool isPovMode = (g_cineCam.mode() == CineMode::FirstPersonPOV);
                const int  povIdx    = isPovMode ? g_cineCam.povActorIdx() : -1;
                const Vector3 povCamPos = isPovMode ? nat::getFinalRenderedCamCoord() : Vector3{};
                for (int pi = 0; pi < static_cast<int>(actors.size()); ++pi) {
                    if (pi == actorIdx) continue;
                    Vector3 pEye{}, pFwd{}, pUp{};
                    if (!g_skelMgr.getActorFacePoseWorld(actors[static_cast<size_t>(pi)].ped, pEye, pFwd, pUp)) continue;
                    // In First-Person POV, aim at the live POV camera for the POV actor so eye contact
                    // hits the viewer's lens directly despite the +11.5cm near-plane clearance offset.
                    const Vector3 tgtEye = (isPovMode && pi == povIdx) ? povCamPos : pEye;
                    const float tP[3] = {tgtEye.x, tgtEye.y, tgtEye.z};
                    float ecPitch = 0.0f, ecYaw = 0.0f;
                    if (!face_driver::computeAutoEyeContact(hP, hF, hU, tP, ecPitch, ecYaw)) continue;
                    const float dx = tgtEye.x - myEye.x;
                    const float dy = tgtEye.y - myEye.y;
                    const float dz = tgtEye.z - myEye.z;
                    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                    const float fwdDot = (dist > 1e-4f)
                                             ? ((dx * myFwd.x + dy * myFwd.y + dz * myFwd.z) / dist)
                                             : 0.0f;
                    // Prefer partners directly in front of the face (high fwdDot) over side-by-side partners,
                    // with strong priority for Actor 0 (or the active POV actor) in 3P+ scenes.
                    const bool isPrimary = (isPovMode ? (pi == povIdx) : (pi == 0));
                    const float score = (1.5f - std::clamp(fwdDot, 0.0f, 1.0f)) * dist * (isPrimary ? 0.35f : 1.0f);
                    if (score < bestScore) {
                        bestScore   = score;
                        bestPitch   = ecPitch;
                        bestYaw     = ecYaw;
                        foundTarget = true;
                    }
                }
                if (foundTarget) {
                    effLookPitch  = bestPitch;
                    effLookYaw    = bestYaw;
                    eyeGazeLocked = true;
                }
            }
        }

        const float climaxProg01 = hasManualExpr
                                       ? manualMap.climaxProgress01
                                       : ((act && act->isClimaxing && g_thread.climaxDurationSec() > 0.1f)
                                              ? std::clamp(1.0f - act->climaxTimer / g_thread.climaxDurationSec(), 0.0f, 1.0f)
                                              : -1.0f);

        const auto ptMode = act ? static_cast<skel::PenisTargetMode>(act->penisTargetMode)
                                : skel::PenisTargetMode::None;
        const Ped ptPed = (act && act->penisTargetSlot >= 0 && act->penisTargetSlot < static_cast<int>(actors.size()))
                              ? actors[static_cast<size_t>(act->penisTargetSlot)].ped
                              : Ped{};
        g_skelMgr.setActorPenisTarget(ped, ptPed);
        const FacialPoseOut fp = g_facial.updateActor(
            ped, 0.05f, overrideExpr, "", 0.0f,
            effExcitement, effNormSpeed, effLookPitch, effLookYaw, g_cfg.useNativeMood, wantFaceEngine,
            targetOralJawExtra, exprLayer,
            act ? act->isFemale : true, effAhegao,
            act ? act->stamina : 1.0f, climaxProg01);
        const bool eyeGazeActive = eyeGazeLocked || (effClimaxing && effAhegao);
        if (wantFaceEngine && actorIdx >= 0 && act) {
            // Forward resolved smooth eyePitch/eyeYaw (Auto-Eye Contact / scene gaze / climax eye-roll)
            // directly into FaceEngine's native kDofEyeLookL/R (0x1DD10849 / 0x64495675) Vec2 DOFs!
            const uintptr_t skelObj = g_skelMgr.getActorSkelObj(ped);
            const ULONGLONG nowMs = GetTickCount64();
            const ULONGLONG effClimaxStartMs =
                (hasManualExpr && effClimaxing) ? (nowMs > 1800ULL ? (nowMs - 1800ULL) : 1ULL) : act->climaxStartMs;
            const ULONGLONG effAfterglowStartMs =
                (hasManualExpr && effAfterglow) ? (nowMs > 1000ULL ? (nowMs - 1000ULL) : 1ULL) : act->afterglowStartMs;
            face_driver::updateActor(actorIdx, skelObj, act->isFemale, mood, oralOpen,
                                     effExcitement * 0.01f, effSpeed, g_cfg.facialIntensity, exprLayer,
                                     effClimaxStartMs, g_thread.climaxDurationSec(),
                                     effAfterglowStartMs, g_thread.afterglowDurationSec(),
                                     act->stamina, effAhegao,
                                     fp.eyeYaw, fp.eyePitch, eyeGazeActive);
        }
        g_skelMgr.setActorFacial(ped, fp.jawOpen, fp.eyePitch, fp.eyeYaw, fp.blink, fp.brow,
                                 fp.tongueOut, fp.moodDrivesJaw, fp.oralJawExtra,
                                 isOralGiverExpr, isOralReceiver, ptMode, effKissing,
                                 effExcitement * 0.01f, act ? act->stamina : 1.0f,
                                 effClimaxing, effAfterglow,
                                 eyeGazeActive, lowerUndressed);
    };

    cb.onPlaySound = [threadGroupId](const std::string& category, Vector3 pos, bool isFemale) {
        // Trigger brief facial reaction & FaceEngine vocal pulse on the exact speaking actor (main thread only)
        if (threadGroupId == 0 && g_cfg.enableFacial &&
            (category == "moan" || category == "moan_muffled" || category == "spank" ||
             category == "climax" || category == "kiss" || category == "laugh")) {
            const auto& actors = g_thread.actors();
            int   bestIdx    = -1;
            float bestDistSq = 1e30f;
            for (int i = 0; i < static_cast<int>(actors.size()); ++i) {
                const auto& a = actors[static_cast<size_t>(i)];
                if (a.isFemale != isFemale || !nat::doesEntityExist(a.ped)) continue;
                const Vector3 ap = nat::getEntityCoords(a.ped);
                const float dx = ap.x - pos.x, dy = ap.y - pos.y, dz = ap.z - pos.z;
                const float d2 = dx * dx + dy * dy + dz * dz;
                if (bestIdx < 0 || d2 < bestDistSq) {
                    bestDistSq = d2;
                    bestIdx    = i;
                }
            }
            if (bestIdx >= 0) {
                const Ped targetPed = actors[static_cast<size_t>(bestIdx)].ped;
                if (category == "moan" || category == "moan_muffled" || category == "spank" || category == "climax") {
                    const float dur = (category == "climax") ? 2.5f : ((category == "spank") ? 0.55f : 0.85f);
                    g_facial.triggerEvent(targetPed, (category == "moan_muffled") ? "moan" : category, dur);
                }
                if (g_cfg.useJsonExpressions) {
                    g_exprDirector.triggerEvent(targetPed, (category == "moan_muffled") ? "moan" : category, g_exprLib);
                }
                if (bestIdx < face_driver::kMaxActors) {
                    face_driver::VocalKind vk = face_driver::VocalKind::None;
                    if (category == "moan" || category == "moan_muffled") vk = face_driver::VocalKind::Moan;
                    else if (category == "climax")                        vk = face_driver::VocalKind::Climax;
                    else if (category == "kiss")                          vk = face_driver::VocalKind::Kiss;
                    else if (category == "laugh")                         vk = face_driver::VocalKind::Laugh;
                    if (vk != face_driver::VocalKind::None) {
                        g_facial.onVocalTrigger(bestIdx, vk);
                    }
                }
            }
        }

        if (!g_cfg.enableAudio || !g_audio.isReady()) return;

        std::string audioCat = category;
        float pitchScale = 1.0f;
        if (category == "moan") {
            audioCat = isFemale ? "moan_f" : "moan_m";
        } else if (category == "moan_muffled") {
            audioCat   = isFemale ? "moan_f" : "moan_m";
            pitchScale = 0.88f;
        } else if (category == "climax") {
            audioCat = isFemale ? "climax_f" : "climax_m";
        }

        Vector3 camPos{};
        float   camYawRad = 0.0f;
        if (g_freeCam.isActive()) {
            camPos    = g_freeCam.getCamPos();
            camYawRad = g_freeCam.getCamYawRad();
        } else {
            camPos = nat::getFinalRenderedCamCoord();
            const Vector3 camRot = nat::getFinalRenderedCamRot(2);
            camYawRad = g_freeCam.rotIsDegrees() ? (camRot.z * FreeCam::kDeg2Rad) : camRot.z;
        }

        g_audio.playCategory(audioCat, pos, camPos, camYawRad, pitchScale);
    };

    cb.onNotify = [](const std::string& msg) {
        setBanner(msg, 3500ULL, true);
    };

    cb.onQueryActorRoot = [](Ped ped, float outTargetChar[3], float outRootBindT[3]) -> bool {
        return g_skelMgr.queryAndSyncActorRoot(ped, outTargetChar, outRootBindT);
    };

    cb.onSetSosBend = [](Ped ped, int sosBend) {
        g_skelMgr.setActorSosBend(ped, sosBend);
    };

    cb.onSetScale = [](Ped ped, float scale) {
        g_skelMgr.setActorScale(ped, scale);
    };

    cb.onReadBodySize = [](Ped ped) -> float {
        return skel::readPedBodySizeByHandle(ped);
    };

    cb.onWriteBodySize = [](Ped ped, float scale) -> bool {
        return skel::writePedBodySizeByHandle(ped, scale);
    };

    cb.onQueryActorBindMetrics = [](Ped ped, float& outHeadH, float& outMouthH, float& outHipToSole) -> bool {
        return g_skelMgr.getActorBindMetrics(ped, outHeadH, outMouthH, outHipToSole);
    };

    cb.onSetScaleParams = [](Ped ped, float entityScale, float actorScale, float sceneScale, float alignScale) {
        g_skelMgr.setActorScaleParams(ped, entityScale, actorScale, sceneScale, alignScale);
    };

    cb.onSetActorSceneTransform = [](Ped ped, float offX, float offY, float offZ, float yawRad) {
        g_skelMgr.setActorSceneTransform(ped, offX, offY, offZ, yawRad);
    };

    cb.onQuerySceneMinBodyZ = [threadGroupId](float& outMinZ) -> bool {
        return skel::querySceneMinBodyZ(outMinZ, threadGroupId);
    };

    cb.onUpdateHairFloors = [threadGroupId](const ActorFloorDef* floors, int count) {
        if (threadGroupId != 0) return;
        if (!floors || count <= 0) {
            g_skelMgr.clearHairFloors();
            return;
        }
        Ped peds[hair::kMaxActors]{};
        hair::Floor hf[hair::kMaxActors]{};
        const int n = (count < hair::kMaxActors) ? count : hair::kMaxActors;
        for (int i = 0; i < n; ++i) {
            peds[i]         = floors[i].ped;
            hf[i].point[0]  = floors[i].point[0];
            hf[i].point[1]  = floors[i].point[1];
            hf[i].point[2]  = floors[i].point[2];
            hf[i].normal[0] = floors[i].normal[0];
            hf[i].normal[1] = floors[i].normal[1];
            hf[i].normal[2] = floors[i].normal[2];
        }
        g_skelMgr.updateHairFloors(peds, hf, n);
    };

    cb.onReapplyExprs = [](Ped ped, const std::vector<SavedCharacterExpr>& exprs) {
        reapplySavedExprs(ped, exprs);
    };

    cb.onDeleteSpawnedPed = [](Ped ped) {
        forgetSavedWardrobe(ped);
        if (nat::doesEntityExist(ped)) {
            nat::deletePed(&ped);
        }
    };

    if (threadGroupId == 0) {
        cb.onNodeEntered = [](const SceneNode* node) {
            syncMainThreadEquipProps(node);
            if (g_cfg.enablePrivateArchive && node) {
                const std::string title = node->displayName.empty() ? node->id : node->displayName;
                g_archive.recordSceneUsage(title, g_thread.furniture().type);
            }
        };

        cb.onClimax = [](int /*actorIdx*/, Ped /*ped*/, const std::string& actorName) {
            if (g_cfg.enablePrivateArchive && g_cfg.archiveAutoScreenshot && !g_cfg.dataDir.empty()) {
                std::string shotPath;
                if (g_archive.captureMemoryScreenshot(g_cfg.dataDir, actorName, shotPath)) {
                    g_lastEncounterShotPath = shotPath;
                }
            }
        };
    }

    return cb;
}

// ============================================================================
//  Hidden Player Management & 3D -> 2D Highlighted Actor Head Marker
// ============================================================================
static void hidePlayerAtSceneCenter(Ped player, Vector3 savedPos, float savedHeading) {
    g_playerHiddenForScene     = true;
    g_hiddenPlayerSavedPos     = savedPos;
    g_hiddenPlayerSavedHeading = savedHeading;
    if (nat::doesEntityExist(player)) {
        nat::setEntityVisible(player, false);
        nat::setEntityCollision(player, false, false, false);
        nat::freezeEntityPosition(player, true);
        nat::setEntityInvincible(player, true);
        nat::setEntityCoords(player, g_thread.anchorPos(), false, false, false, false, -1.0f);
        nat::setEntityVelocity(player, {0.0f, 0.0f, 0.0f});
    }
}

static void restoreHiddenPlayer(bool restoreSavedPos) {
    if (!g_playerHiddenForScene) return;
    const Ped player = nat::playerPedId();
    if (nat::doesEntityExist(player)) {
        if (restoreSavedPos && g_cfg.resetPositionOnEnd) {
            float gZ = g_hiddenPlayerSavedPos.z - 0.95f;
            nat::getGroundZAndNormal({g_hiddenPlayerSavedPos.x, g_hiddenPlayerSavedPos.y,
                                      g_hiddenPlayerSavedPos.z + 0.5f}, gZ);
            nat::setEntityCoords(player, {g_hiddenPlayerSavedPos.x, g_hiddenPlayerSavedPos.y, gZ},
                                 false, false, false, false, -1.0f);
            nat::setEntityHeading(player, g_hiddenPlayerSavedHeading);
        }
        nat::setEntityVisible(player, true);
        nat::freezeEntityPosition(player, false);
        nat::setEntityCollision(player, true, true, false);
        nat::setEntityInvincible(player, false);
        nat::setPedCanRagdoll(player, true);
        nat::setPedCanRagdollFromPlayerImpact(player, true);
        nat::setBlockingOfNonTemporaryEvents(player, false);
        nat::setPedKeepTask(player, false);
        nat::setPedCanUseAutoConversationLookat(player, true);
        nat::clearPedTasksImmediately(player);
        nat::setEntityVelocity(player, {0.0f, 0.0f, 0.0f});
    }
    g_playerHiddenForScene = false;
}

static void trackHiddenSceneNpc(Ped ped) {
    if (!nat::doesEntityExist(ped)) return;
    for (const Ped existing : g_hiddenSceneNpcs) {
        if (existing == ped) return;
    }
    g_hiddenSceneNpcs.push_back(ped);
}

static void restoreHiddenSceneNpcs() {
    for (const Ped p : g_hiddenSceneNpcs) {
        if (!nat::doesEntityExist(p)) continue;
        nat::setEntityVisible(p, true);
        nat::freezeEntityPosition(p, false);
        nat::setEntityCollision(p, true, true, false);
        nat::setEntityInvincible(p, false);
        nat::setPedCanRagdoll(p, true);
        nat::setPedCanRagdollFromPlayerImpact(p, true);
        nat::setBlockingOfNonTemporaryEvents(p, false);
        nat::setPedKeepTask(p, false);
        nat::setPedCanUseAutoConversationLookat(p, true);
        nat::clearPedTasksImmediately(p);
        nat::setEntityVelocity(p, {0.0f, 0.0f, 0.0f});
    }
    g_hiddenSceneNpcs.clear();
}

static void updateHeadMarker() {
    const int idx = g_ui.getHighlightedActorIndex();
    if (idx < 0 || !g_thread.isActive() || idx >= g_thread.actorCount()) {
        g_ui.setHeadMarker({});
        return;
    }

    Ped ped{};
    bool isPlayer = false;
    bool isFemale = true;
    std::string name;
    FemaleAppearance femApp{};
    MaleAppearance   maleApp{};
    if (!g_thread.getActorInfo(idx, ped, isPlayer, isFemale, name, femApp, maleApp) ||
        !nat::doesEntityExist(ped)) {
        g_ui.setHeadMarker({});
        return;
    }

    Vector3 headPos{};
    if (!g_skelMgr.getActorHeadWorldPos(ped, headPos)) {
        const Vector3 ec = nat::getEntityCoords(ped);
        headPos = {ec.x, ec.y, ec.z + 0.75f};
    }
    const Vector3 target{headPos.x, headPos.y, headPos.z + 0.25f};

    g_freeCam.ensureRotationUnits();
    const Vector3 camPos = nat::getFinalRenderedCamCoord();
    const Vector3 camRot = nat::getFinalRenderedCamRot(2);
    float fovDeg         = nat::getFinalRenderedCamFov();
    if (!std::isfinite(camPos.x + camPos.y + camPos.z + camRot.x + camRot.y + camRot.z)) {
        g_ui.setHeadMarker({});
        return;
    }
    if (!std::isfinite(fovDeg) || fovDeg < 10.0f || fovDeg > 140.0f) {
        fovDeg = 55.0f;
    }

    const float k     = g_freeCam.rotIsDegrees() ? FreeCam::kDeg2Rad : 1.0f;
    const float pitch = camRot.x * k;
    const float roll  = camRot.y * k;
    const float yaw   = camRot.z * k;

    const float cp = std::cos(pitch), sp = std::sin(pitch);
    const float cy = std::cos(yaw),   sy = std::sin(yaw);
    const float cr = std::cos(roll),  sr = std::sin(roll);

    // GTA camera basis (rotOrder = 2): forward = (-sin(yaw)*cos(pitch), cos(yaw)*cos(pitch), sin(pitch))
    const float fwd[3]    = {-sy * cp, cy * cp, sp};
    const float right0[3] = {cy, sy, 0.0f};
    const float up0[3]    = {sy * sp, -cy * sp, cp};
    const float right[3]  = {
        right0[0] * cr + up0[0] * sr,
        right0[1] * cr + up0[1] * sr,
        right0[2] * cr + up0[2] * sr
    };
    const float up[3] = {
        up0[0] * cr - right0[0] * sr,
        up0[1] * cr - right0[1] * sr,
        up0[2] * cr - right0[2] * sr
    };

    const float dx = target.x - camPos.x;
    const float dy = target.y - camPos.y;
    const float dz = target.z - camPos.z;

    const float camZ = dx * fwd[0]   + dy * fwd[1]   + dz * fwd[2];
    if (camZ <= 0.08f) {
        g_ui.setHeadMarker({});
        return;
    }
    const float camX = dx * right[0] + dy * right[1] + dz * right[2];
    const float camY = dx * up[0]    + dy * up[1]    + dz * up[2];

    const int cx = GetSystemMetrics(SM_CXSCREEN);
    const int cyScr = GetSystemMetrics(SM_CYSCREEN);
    const float aspect = (cx > 0 && cyScr > 0)
                             ? std::clamp(static_cast<float>(cx) / static_cast<float>(cyScr), 1.0f, 4.0f)
                             : (16.0f / 9.0f);

    const float tanHalfY = std::tan(fovDeg * 0.5f * FreeCam::kDeg2Rad);
    const float tanHalfX = tanHalfY * aspect;
    if (tanHalfY <= 1e-4f || tanHalfX <= 1e-4f) {
        g_ui.setHeadMarker({});
        return;
    }

    const float ndcX = camX / (camZ * tanHalfX);
    const float ndcY = camY / (camZ * tanHalfY);
    const float rawSx = 0.5f + 0.5f * ndcX;
    const float rawSy = 0.5f - 0.5f * ndcY;
    if (!std::isfinite(rawSx) || !std::isfinite(rawSy) ||
        rawSx < -0.1f || rawSx > 1.1f || rawSy < -0.1f || rawSy > 1.1f) {
        g_ui.setHeadMarker({});
        return;
    }

    char lbl[96];
    std::snprintf(lbl, sizeof(lbl), "[%d/%d] %s", idx + 1, g_thread.actorCount(), name.c_str());

    ui::HeadMarkerView hm{};
    hm.visible  = true;
    hm.sx       = std::clamp(rawSx, 0.04f, 0.96f);
    hm.sy       = std::clamp(rawSy, 0.04f, 0.96f);
    hm.isFemale = isFemale;
    hm.label    = lbl;
    g_ui.setHeadMarker(hm);
}

// ============================================================================
//  Scene Start / Stop Helpers
// ============================================================================
// Build live world-space actor pose context for Cinematic Camera Director & First-Person POV
static cine_math::ShotContext buildCineShotContext() {
    cine_math::ShotContext ctx{};
    const Vector3 anchor = g_thread.isActive()
                               ? g_thread.anchorPos()
                               : nat::getEntityCoords(nat::playerPedId());
    ctx.sceneCenter     = {anchor.x, anchor.y, anchor.z};
    ctx.sceneHeadingRad = g_thread.isActive()
                              ? g_thread.anchorHeadingRad()
                              : (nat::getEntityHeading(nat::playerPedId()) * FreeCam::kDeg2Rad);
    if (!g_thread.isActive()) return ctx;

    const auto& actors = g_thread.actors();
    ctx.actorCount     = std::min(static_cast<int>(actors.size()), 8);
    ctx.isOral         = g_thread.isCurrentSceneOral();
    ctx.isKiss         = g_thread.isCurrentSceneKiss();
    ctx.climaxActorIdx = g_thread.climaxingActorIndex();
    ctx.anyClimax      = (ctx.climaxActorIdx >= 0);
    ctx.anyAfterglow   = g_thread.isAnyActorAfterglow();
    ctx.normSpeed01    = (g_thread.speedCount() > 1)
                             ? std::clamp(static_cast<float>(g_thread.speedIndex()) /
                                              static_cast<float>(g_thread.speedCount() - 1),
                                          0.0f, 1.0f)
                             : 0.35f;
    if (ctx.anyClimax && g_thread.climaxDurationSec() > 0.1f) {
        const auto& ca = actors[static_cast<size_t>(ctx.climaxActorIdx)];
        ctx.climaxProgress01 = std::clamp(1.0f - ca.climaxTimer / g_thread.climaxDurationSec(), 0.0f, 1.0f);
    }

    for (int i = 0; i < ctx.actorCount; ++i) {
        const ThreadActorState& a = actors[static_cast<size_t>(i)];
        cine_math::ActorPoseBrief& b = ctx.actors[i];
        b.isFemale    = a.isFemale;
        b.isClimaxing = a.isClimaxing;
        b.isAfterglow = a.isAfterglow;
        Vector3 eye{}, fwd{}, up{}, hip{};
        if (g_skelMgr.getActorFacePoseWorld(a.ped, eye, fwd, up, &hip)) {
            b.valid   = true;
            b.eyePos  = {eye.x, eye.y, eye.z};
            b.faceFwd = {fwd.x, fwd.y, fwd.z};
            b.faceUp  = {up.x, up.y, up.z};
            b.hipPos  = {hip.x, hip.y, hip.z};
        } else if (nat::doesEntityExist(a.ped)) {
            const Vector3 p = nat::getEntityCoords(a.ped);
            const float h   = nat::getEntityHeading(a.ped) * FreeCam::kDeg2Rad;
            b.valid   = true;
            b.eyePos  = {p.x, p.y, p.z + 0.62f};
            b.faceFwd = {-std::sin(h), std::cos(h), 0.0f};
            b.faceUp  = {0.0f, 0.0f, 1.0f};
            b.hipPos  = {p.x, p.y, p.z};
        }
    }
    return ctx;
}

static void stopActiveScene(bool redress) {
    const bool wasAftercare = g_aftercare.isActive();
    std::vector<Ped> releasedPeds;

    if (g_thread.isActive()) {
        const auto& acts        = g_thread.actors();
        const int   actorCount  = static_cast<int>(acts.size());
        const float elapsedSec  = g_thread.sceneElapsedSec();
        const int   climaxes    = g_thread.totalClimaxCount();
        const std::string furnT = g_thread.furniture().type;
        const std::string sceneT = g_thread.currentNode()
                                       ? (g_thread.currentNode()->displayName.empty()
                                              ? g_thread.currentNode()->id
                                              : g_thread.currentNode()->displayName)
                                       : std::string("Unknown");

        std::vector<std::string> partnerNames;
        for (const auto& a : acts) {
            if (a.ped.valid()) releasedPeds.push_back(a.ped);
            if (!a.isPlayer) {
                partnerNames.push_back(a.name);
                if (g_cfg.enableRomanceSystem && elapsedSec >= 3.0f) {
                    const std::string key = makeNpcKeyForPed(a.ped, a.name);
                    g_romance.recordEncounter(key, a.name, a.isFemale, climaxes, elapsedSec);
                }
            }
        }

        if (g_romance.hasActiveContract()) {
            std::string contractMsg;
            g_romance.completeActiveContract(climaxes, elapsedSec, &contractMsg);
            if (!contractMsg.empty()) {
                setBanner(contractMsg, 4000ULL, true);
            }
        }
        g_romance.saveIfDirty();

        if (g_cfg.enablePrivateArchive && elapsedSec >= 2.0f) {
            g_archive.recordCompletedEncounter(partnerNames, sceneT, furnT, actorCount,
                                               static_cast<int>(elapsedSec), climaxes,
                                               g_lastEncounterShotPath);
            g_archive.saveIfDirty();
        }
        g_lastEncounterShotPath.clear();
    }

    g_equipProps.clearAll([](Ped p, bool active) { g_skelMgr.setActorStraponActive(p, active); });
    g_vehSusp.reset();
    g_social.clearAll();

    if (g_freeCam.isActive()) {
        g_freeCam.disable();
        g_freeCamActive.store(false, std::memory_order_relaxed);
    }
    if (g_cineCam.isActive()) {
        g_cineCam.stop();
        g_cineCamActive.store(false, std::memory_order_relaxed);
    }
    g_skelMgr.clearPovHideHead();
    hair_fix::setPovHideHairSkelObj(0);
    if (g_sceneZoomCam.isActive()) {
        g_sceneZoomCam.disable();
    }
    hooks::kb_filter::setWheelCapture(false);
    hooks::kb_filter::consumeWheelDelta();
    if (g_thread.isActive()) {
        g_thread.stop(redress);
    }
    if (wasAftercare) {
        g_aftercare.applyPostReleaseScenario(releasedPeds);
    }
    g_aftercare.reset();

    restoreHiddenPlayer(true);
    restoreHiddenSceneNpcs();
    nat::hidePedWeaponForCutscene(nat::playerPedId(), false);
    if (g_scriptedSceneCamMode) {
        nat::setScriptedSceneMode(false);
        g_scriptedSceneCamMode = false;
    }
    g_photoMode.resetOnSceneEnd();
    g_lighting.resetOnSceneEnd();
    g_photoFrozen.store(false, std::memory_order_relaxed);
    g_skelMgr.setAllActorsPaused(false);
    // Clear ONLY thread group 0 so parallel background ONights threads (groups 1..3) keep running!
    g_skelMgr.clearThreadActors(0);
    g_facial.clearAll();
    g_exprDirector.clearAll();
    g_audio.stopAll();
    g_phys.onSceneEnded();
    g_ui.setHeadMarker({});
    g_sceneActive.store(false, std::memory_order_relaxed);
    setSceneActiveEnv(false);
    g_ui.closeMenu();
    syncKbFilterMode();
    g_viewDirty = true;
}

static void requestEndActiveScene() {
    if (!g_thread.isActive()) return;
    if (g_aftercare.isActive()) {
        g_aftercare.skip();
        stopActiveScene(g_cfg.redressOnEnd);
        return;
    }
    if (g_cfg.enableAftercare) {
        const auto reqMode = static_cast<AftercareMode>(std::clamp(g_cfg.aftercareMode, 0, 4));
        if (g_aftercare.begin(g_thread, g_graph, reqMode, g_cfg.aftercareDurationSec, g_cfg.redressOnEnd)) {
            const bool ru = (i18n::getLang() == i18n::Lang::RU);
            char msg[160];
            std::snprintf(msg, sizeof(msg),
                          ru ? "Завершение: %s (нажмите End ещё раз для пропуска)"
                             : "Aftercare: %s (press End again to skip)",
                          AftercareEngine::modeLabel(g_aftercare.resolvedMode()));
            setBanner(msg, 3500ULL, false);
            g_viewDirty = true;
            return;
        }
    }
    stopActiveScene(g_cfg.redressOnEnd);
}

static void publishUiViewState();

static bool startSceneWithPeds(std::vector<Ped> peds, const SceneNode* explicitNode, bool preserveSlotOrder = false) {
    if (!g_engineReady) {
        setBanner(i18n::tr(i18n::Str::MsgEngineRequired), 4500ULL, true);
        return false;
    }
    if (g_graph.playableSceneCount() == 0) {
        setBanner(i18n::tr(i18n::Str::MsgNoScenesLoaded), 4500ULL, true);
        return false;
    }
    if (!ensurePoseHookReady()) {
        setBanner(i18n::tr(i18n::Str::MsgPoseHookErr), 4500ULL, true);
        return false;
    }

    // Strict adult-only filter on every ped
    for (const Ped& p : peds) {
        if (!safety::isAdultLivingHumanPed(p)) {
            setBanner(i18n::tr(i18n::Str::MsgAdultOnlyBlocked), 3500ULL, true);
            return false;
        }
    }

    // Order MF 2P scenes with Male in slot 0 and Female in slot 1 unless explicit scene slot ordering was matched
    if (!preserveSlotOrder && peds.size() == 2) {
        const bool p0Male = !vicepeds::isPedFemaleSmart(peds[0]);
        const bool p1Male = !vicepeds::isPedFemaleSmart(peds[1]);
        if (!p0Male && p1Male) {
            std::swap(peds[0], peds[1]);
        }
    }

    // Auto-clear stale furniture selection if player moved far away or entity despawned
    if (g_hasSelectedFurniture && g_selectedFurniture.valid) {
        const Vector3 leadPos = nat::getEntityCoords(peds[0]);
        const float dx = leadPos.x - g_selectedFurniture.pos.x;
        const float dy = leadPos.y - g_selectedFurniture.pos.y;
        const float dz = leadPos.z - g_selectedFurniture.pos.z;
        const bool entGone = g_selectedFurniture.entity.valid() &&
                             !nat::doesEntityExist(g_selectedFurniture.entity);
        if (entGone || (dx * dx + dy * dy + dz * dz) > 100.0f) {
            g_hasSelectedFurniture = false;
            g_selectedFurniture    = FurnitureSpot{};
        }
    }

    FurnitureSpot autoFurnSpot{};
    const FurnitureSpot* furnPtr = (g_hasSelectedFurniture && g_selectedFurniture.valid)
                                       ? &g_selectedFurniture
                                       : nullptr;
    if (!furnPtr && g_cfg.autoUseFurniture) {
        const auto nearbyFurn = FurnitureScanner::scanNearby(peds[0], g_cfg.furnitureSearchRadius);
        for (const FurnitureSpot& fs : nearbyFurn) {
            if (fs.valid && fs.type != "none") {
                autoFurnSpot = fs;
                furnPtr      = &autoFurnSpot;
                break;
            }
        }
    }
    const std::string furnType = furnPtr ? furnPtr->type : "";

    const SceneNode* startNode = explicitNode;
    if (!startNode || !startNode->hasAnimation || startNode->actorCount() != static_cast<int>(peds.size())) {
        startNode = pickBestStartNode(peds, furnType);
    }
    if (!startNode) {
        setBanner(i18n::tr(i18n::Str::MsgNoCompatScene), 3500ULL, true);
        return false;
    }

    const bool ok = g_thread.start(peds, furnPtr, startNode, g_graph, g_alignDB, makeThreadCallbacks());
    if (!ok) {
        return false;
    }

    g_sceneActive.store(true, std::memory_order_relaxed);
    nat::setScriptedSceneMode(true);
    g_scriptedSceneCamMode = true;

    if (g_cfg.enableAutoModeDefault && !g_thread.isAutoMode()) {
        g_thread.toggleAutoMode();
    }
    if (g_cfg.freeCamAutoOnStart) {
        if (g_sceneZoomCam.isActive()) {
            g_sceneZoomCam.disable();
        }
        g_freeCam.setSpeed(g_cfg.freeCamSpeed);
        g_freeCam.setFov(g_cfg.freeCamFov);
        if (g_freeCam.enable(g_thread.anchorPos(), g_thread.anchorHeadingRad())) {
            g_freeCam.setOrbit(g_cfg.freeCamStartOrbit);
            g_freeCamActive.store(true, std::memory_order_relaxed);
        }
    } else if (g_cfg.cinematicAutoOnStart) {
        if (g_sceneZoomCam.isActive()) {
            g_sceneZoomCam.disable();
        }
        g_freeCam.ensureRotationUnits();
        g_cineCam.applyConfig(g_cfg);
        if (g_cineCam.startDirector(buildCineShotContext(), g_freeCam.rotIsDegrees())) {
            g_cineCamActive.store(true, std::memory_order_relaxed);
        }
    } else {
        // Default on scene start: First-Person POV on Actor 0 (POV 1)
        if (g_sceneZoomCam.isActive()) {
            g_sceneZoomCam.disable();
        }
        g_freeCam.ensureRotationUnits();
        g_cineCam.applyConfig(g_cfg);
        if (g_cineCam.startPOV(0, buildCineShotContext(), g_freeCam.rotIsDegrees())) {
            g_cineCamActive.store(true, std::memory_order_relaxed);
            const auto& actors = g_thread.actors();
            if (!actors.empty()) {
                g_skelMgr.setPovHideHeadPed(actors[0].ped);
                hair_fix::setPovHideHairSkelObj(g_skelMgr.getActorSkelObj(actors[0].ped));
            }
        }
    }

    // Publish fresh scene navs/autoMode state immediately so UiOverlay transitions to SCENE_MENU
    // (when Auto-Mode is OFF) before syncKbFilterMode() updates the IAT keyboard filter.
    publishUiViewState();
    syncKbFilterMode();
    g_viewDirty = false;
    logf("Scene started: id='%s' actors=%zu furn='%s'",
         startNode->id.c_str(), peds.size(), furnType.c_str());
    return true;
}

static bool start1PSolo(const SceneNode* explicitNode = nullptr) {
    const Ped player = nat::playerPedId();
    if (!safety::isAdultLivingHumanPed(player)) {
        setBanner(i18n::tr(i18n::Str::MsgPlayerNotReady), 3000ULL, true);
        return false;
    }
    return startSceneWithPeds({player}, explicitNode, false);
}

// Multi-actor launcher supporting 1P through skel::kMaxActors (8P).
// Matches player + nearest valid adult NPCs within radius to scene actors' intendedSex
// with graceful fallback to nearest remaining adult NPCs when exact gender mix isn't present.
static bool startMultiActorScene(int actorCount, const SceneNode* explicitNode = nullptr, float radius = 12.0f) {
    if (actorCount < 1 || actorCount > skel::kMaxActors) {
        char msg[128];
        std::snprintf(msg, sizeof(msg), i18n::tr(i18n::Str::MsgUnsupportedActorsFmt),
                      actorCount, skel::kMaxActors);
        setBanner(msg, 3500ULL, true);
        return false;
    }
    if (actorCount == 1) {
        return start1PSolo(explicitNode);
    }

    const Ped player = nat::playerPedId();
    if (!safety::isAdultLivingHumanPed(player)) {
        setBanner(i18n::tr(i18n::Str::MsgPlayerNotReady), 3000ULL, true);
        return false;
    }

    const auto candidates = gatherNearbyAdultNpcs(radius);
    g_nearbyAdultNpcCount = static_cast<int>(candidates.size());
    if (!candidates.empty()) {
        g_hasNearestNpc    = true;
        g_nearestNpc       = candidates[0].ped;
        g_nearestNpcDist   = candidates[0].dist;
        g_nearestNpcFemale = candidates[0].isFemale;
    }

    const int neededNpcs = actorCount - 1;
    if (static_cast<int>(candidates.size()) < neededNpcs) {
        const int missing = neededNpcs - static_cast<int>(candidates.size());
        char msg[160];
        const i18n::Lang lang = i18n::getLang();
        if (lang == i18n::Lang::KO || lang == i18n::Lang::JA ||
            lang == i18n::Lang::ZH_CN || lang == i18n::Lang::ZH_TW) {
            std::snprintf(msg, sizeof(msg), i18n::tr(i18n::Str::MsgNeedMoreNpcsFmt),
                          actorCount, radius, missing);
        } else {
            std::snprintf(msg, sizeof(msg), i18n::tr(i18n::Str::MsgNeedMoreNpcsFmt),
                          missing, radius, actorCount);
        }
        setBanner(msg, 3800ULL, true);
        return false;
    }

    // Smart slot assignment by intendedSex when launching an explicit scene
    if (explicitNode && explicitNode->actorCount() == actorCount) {
        std::vector<Ped>  assigned(static_cast<size_t>(actorCount));
        std::vector<bool> slotFilled(static_cast<size_t>(actorCount), false);
        std::vector<bool> candUsed(candidates.size(), false);

        const std::string playerSex = vicepeds::isPedFemaleSmart(player) ? "female" : "male";

        // 1. Place player in the first slot matching player's sex, else first unspecified slot, else slot 0
        int playerSlot = -1;
        for (int s = 0; s < actorCount; ++s) {
            if (explicitNode->actors[static_cast<size_t>(s)].intendedSex == playerSex) {
                playerSlot = s;
                break;
            }
        }
        if (playerSlot < 0) {
            for (int s = 0; s < actorCount; ++s) {
                if (explicitNode->actors[static_cast<size_t>(s)].intendedSex.empty()) {
                    playerSlot = s;
                    break;
                }
            }
        }
        if (playerSlot < 0) playerSlot = 0;
        assigned[static_cast<size_t>(playerSlot)]   = player;
        slotFilled[static_cast<size_t>(playerSlot)] = true;

        // 2. Fill remaining slots that specify intendedSex with the nearest matching-sex NPC
        for (int s = 0; s < actorCount; ++s) {
            if (slotFilled[static_cast<size_t>(s)]) continue;
            const std::string& want = explicitNode->actors[static_cast<size_t>(s)].intendedSex;
            if (want.empty()) continue;
            for (size_t c = 0; c < candidates.size(); ++c) {
                if (candUsed[c]) continue;
                const char* cSex = candidates[c].isFemale ? "female" : "male";
                if (want == cSex) {
                    assigned[static_cast<size_t>(s)]   = candidates[c].ped;
                    slotFilled[static_cast<size_t>(s)] = true;
                    candUsed[c]                        = true;
                    break;
                }
            }
        }

        // 3. Fallback: fill any remaining slots with the closest unused adult NPCs
        for (int s = 0; s < actorCount; ++s) {
            if (slotFilled[static_cast<size_t>(s)]) continue;
            for (size_t c = 0; c < candidates.size(); ++c) {
                if (candUsed[c]) continue;
                assigned[static_cast<size_t>(s)]   = candidates[c].ped;
                slotFilled[static_cast<size_t>(s)] = true;
                candUsed[c]                        = true;
                break;
            }
        }

        return startSceneWithPeds(std::move(assigned), explicitNode, true);
    }

    // Generic multi-actor start (no explicit node): take player + nearest (actorCount-1) NPCs,
    // ordered Male-first to match OStim MF / MMF / MFF conventions.
    std::vector<Ped> peds;
    peds.reserve(static_cast<size_t>(actorCount));
    peds.push_back(player);
    for (int i = 0; i < neededNpcs; ++i) {
        peds.push_back(candidates[static_cast<size_t>(i)].ped);
    }
    std::stable_sort(peds.begin(), peds.end(), [](const Ped& a, const Ped& b) {
        const bool aMale = !vicepeds::isPedFemaleSmart(a);
        const bool bMale = !vicepeds::isPedFemaleSmart(b);
        return aMale && !bMale;
    });
    return startSceneWithPeds(std::move(peds), nullptr, true);
}

static bool start2PNearest(const SceneNode* explicitNode = nullptr) {
    return startMultiActorScene(2, explicitNode, g_cfg.npcSearchRadius);
}

static void togglePhotoModeFreeze() {
    if (!g_thread.isActive()) return;
    const bool ru = (i18n::getLang() == i18n::Lang::RU);
    if (!g_photoMode.isFrozen()) {
        // Remember current camera so exiting Freeze-Frame restores it seamlessly
        if (g_freeCam.isActive()) {
            g_photoMode.rememberPrevCam(PhotoMode::PrevCamKind::FreeCam, 0);
        } else if (g_cineCam.isActive()) {
            const auto kind = (g_cineCam.mode() == CineMode::FirstPersonPOV)
                                  ? PhotoMode::PrevCamKind::Pov
                                  : PhotoMode::PrevCamKind::Director;
            g_photoMode.rememberPrevCam(kind, g_cineCam.povActorIdx());
        } else {
            g_photoMode.rememberPrevCam(PhotoMode::PrevCamKind::None, 0);
        }

        // Freeze scene animation + soft-tissue physics without freezing engine or camera
        g_thread.setPaused(true);
        g_skelMgr.setAllActorsPaused(true);
        g_photoMode.setFrozen(true);
        g_photoFrozen.store(true, std::memory_order_relaxed);

        // Inherit exact live camera pose/FOV/roll into FreeCam with zero jump
        if (!g_freeCam.isActive()) {
            g_freeCam.ensureRotationUnits();
            const Vector3 camPos = nat::getFinalRenderedCamCoord();
            const Vector3 camRot = nat::getFinalRenderedCamRot(2);
            const float   camFov = nat::getFinalRenderedCamFov();
            const float   k      = g_freeCam.rotIsDegrees() ? FreeCam::kDeg2Rad : 1.0f;

            if (g_cineCam.isActive()) {
                g_cineCam.stop();
                g_cineCamActive.store(false, std::memory_order_relaxed);
            }
            g_skelMgr.clearPovHideHead();
            hair_fix::setPovHideHairSkelObj(0);
            if (g_sceneZoomCam.isActive()) {
                g_sceneZoomCam.disable();
            }
            g_freeCam.setSpeed(g_cfg.freeCamSpeed);
            if (g_freeCam.enableFromPose(camPos, camRot.z * k, camRot.x * k, camRot.y * k,
                                         camFov, g_thread.anchorPos())) {
                g_freeCamActive.store(true, std::memory_order_relaxed);
            }
        }
        setBanner(ru ? "Фоторежим: Стоп-кадр (, / . — шаг, N / M — крен, 0 — сброс)"
                     : "PhotoMode: Frozen (, / . step, N / M roll, 0 reset)",
                  3200ULL, false);
    } else {
        g_thread.setPaused(false);
        g_skelMgr.setAllActorsPaused(false);
        g_photoMode.setFrozen(false);
        g_photoFrozen.store(false, std::memory_order_relaxed);

        const auto prev = g_photoMode.prevCamKind();
        if (prev == PhotoMode::PrevCamKind::None) {
            if (g_freeCam.isActive()) {
                g_freeCam.disable();
                g_freeCamActive.store(false, std::memory_order_relaxed);
            }
        } else if (prev == PhotoMode::PrevCamKind::Director) {
            if (g_freeCam.isActive()) {
                g_freeCam.disable();
                g_freeCamActive.store(false, std::memory_order_relaxed);
            }
            g_freeCam.ensureRotationUnits();
            if (g_cineCam.startDirector(buildCineShotContext(), g_freeCam.rotIsDegrees())) {
                g_cineCamActive.store(true, std::memory_order_relaxed);
            }
        } else if (prev == PhotoMode::PrevCamKind::Pov) {
            if (g_freeCam.isActive()) {
                g_freeCam.disable();
                g_freeCamActive.store(false, std::memory_order_relaxed);
            }
            g_freeCam.ensureRotationUnits();
            if (g_cineCam.startPOV(g_photoMode.prevPovActor(), buildCineShotContext(), g_freeCam.rotIsDegrees())) {
                g_cineCamActive.store(true, std::memory_order_relaxed);
            }
        }
        setBanner(ru ? "Воспроизведение продолжено" : "Playback resumed", 2000ULL, false);
    }
    syncKbFilterMode();
    g_viewDirty = true;
}

static void applyAllConfigToEngines() {
    i18n::applyConfigLanguage(g_cfg.language);
    g_keys.loadFrom(g_cfg);
    g_thread.applyConfig(g_cfg);
    g_multiThread.applyConfig(g_cfg);
    if (g_thread.isActive()) {
        syncMainThreadEquipProps(g_thread.currentNode());
    }
    g_audio.setMuted(!g_cfg.enableAudio);
    g_audio.setVolume(g_cfg.audioVolume);
    g_audio.setMoanVolume(g_cfg.moanVolume);
    g_audio.setSfxVolume(g_cfg.sfxVolume);
    g_facial.setIntensity(g_cfg.facialIntensity);
    face_driver::setEnabled(g_cfg.enableFacial && g_cfg.useNativeMood && g_exprHookOk);
    g_freeCam.setSpeed(g_cfg.freeCamSpeed);
    g_freeCam.setFov(g_cfg.freeCamFov);
    g_cineCam.applyConfig(g_cfg);
    g_lighting.applyConfig(g_cfg);
    g_photoMode.applyConfig(g_cfg);
    skel::g_enablePenetrationAim.store(g_cfg.enablePenetrationAim, std::memory_order_relaxed);
    skel::g_enableContactIK.store(g_cfg.enableContactIK, std::memory_order_relaxed);
    skel::g_useContactTracks.store(g_cfg.useContactTracks, std::memory_order_relaxed);
    skel::g_enableHeadIK.store(g_cfg.enableHeadIK, std::memory_order_relaxed);
    skel::g_enableLegIK.store(g_cfg.enableLegIK, std::memory_order_relaxed);
    skel::g_enableBodyPhysics.store(g_cfg.enableBodyPhysics, std::memory_order_relaxed);
    skel::g_bodyPhysicsStrength.store(std::clamp(g_cfg.bodyPhysicsStrength, 0.0f, 2.0f), std::memory_order_relaxed);
    skel::g_enableBreathingAndSpasms.store(g_cfg.enableBreathingAndSpasms, std::memory_order_relaxed);
    ppa::g_enabled.store(g_cfg.enablePPA, std::memory_order_relaxed);
    ppa::g_strength.store(std::clamp(g_cfg.ppaStrength, 0.0f, 2.0f), std::memory_order_relaxed);
    g_phys.applyConfig(g_cfg);
    hair_fix::g_enabled.store(false, std::memory_order_relaxed);
}

// Resolves an index from the Actors Menu Saved Characters list (user-saved entries in g_savedChars only).
static const SavedCharacter* resolveSelectableChar(int idx, SavedCharacter& /*scratch*/) {
    if (idx < 0) return nullptr;
    return g_savedChars.get(static_cast<size_t>(idx));
}

// Computes horizontal camera-relative right/forward unit vectors so whole-scene movement
// ("Left/Right", "Forward/Back") always matches what the user sees on screen in every camera mode.
static void getActiveCamHorizontalBasis(float& outRightX, float& outRightY,
                                        float& outFwdX,   float& outFwdY) {
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    float yaw = 0.0f;
    bool  haveYaw = false;

    if (g_freeCam.isActive()) {
        yaw = g_freeCam.getCamYawRad();
        haveYaw = std::isfinite(yaw);
    } else if (g_cineCam.isActive()) {
        const auto& cp = g_cineCam.currentPose();
        if (cp.hasBasis) {
            const float hx  = cp.camFwd.x;
            const float hy  = cp.camFwd.y;
            const float len = std::sqrt(hx * hx + hy * hy);
            if (std::isfinite(len) && len > 1e-3f) {
                outFwdX   = hx / len;
                outFwdY   = hy / len;
                outRightX =  outFwdY;
                outRightY = -outFwdX;
                return;
            }
        }
        yaw = cp.yawRad;
        haveYaw = std::isfinite(yaw);
    } else {
        g_freeCam.ensureRotationUnits();
        const Vector3 gpRot = nat::getGameplayCamRot(2);
        if (std::isfinite(gpRot.z)) {
            yaw = g_freeCam.rotIsDegrees() ? (gpRot.z * kDegToRad) : gpRot.z;
            haveYaw = true;
        }
    }

    if (!haveYaw) {
        yaw = g_thread.isActive() ? g_thread.anchorHeadingRad() : 0.0f;
        if (!std::isfinite(yaw)) yaw = 0.0f;
    }
    const float sy = std::sin(yaw);
    const float cy = std::cos(yaw);
    outFwdX   = -sy;
    outFwdY   =  cy;
    outRightX =  cy;
    outRightY =  sy;
}

// ============================================================================
//  UiCommand Dispatcher (runs exclusively on scriptMain fiber)
// ============================================================================
static void processUiCommands() {
    std::vector<ui::UiCommand> cmds;
    g_ui.drainCommands(cmds);
    if (cmds.empty()) return;

    for (const ui::UiCommand& cmd : cmds) {
        switch (cmd.type) {
            case ui::UiCommandType::START_2P_SCENE:
                start2PNearest(nullptr);
                break;

            case ui::UiCommandType::START_3P_SCENE:
                startMultiActorScene(3, nullptr, g_cfg.npcSearchRadius);
                break;

            case ui::UiCommandType::START_1P_SOLO:
                start1PSolo(nullptr);
                break;

            case ui::UiCommandType::START_CAST_PRESET: {
                if (g_thread.isActive() || cmd.intValue < 0) break;
                const SceneCastPreset* pr = g_castPresets.get(static_cast<size_t>(cmd.intValue));
                if (!pr || pr->actors.empty()) break;

                const Ped playerPed = nat::playerPedId();
                if (!nat::doesEntityExist(playerPed)) break;
                const Vector3 playerPos = nat::getEntityCoords(playerPed);
                const float   playerHdg = nat::getEntityHeading(playerPed);
                const float   playerRad = playerHdg * FreeCam::kDeg2Rad;

                std::vector<bool> sexes;
                sexes.reserve(pr->actors.size());
                for (const auto& sc : pr->actors) sexes.push_back(sc.isFemale);
                const std::string furnType = (g_hasSelectedFurniture && g_selectedFurniture.valid)
                                                 ? g_selectedFurniture.type
                                                 : "";
                const SceneNode* startNode = pickBestStartNodeBySexes(sexes, furnType);
                if (!startNode) {
                    setBanner(i18n::tr(i18n::Str::MsgNoCompatScene), 3500ULL, true);
                    break;
                }

                std::vector<Ped> peds;
                peds.reserve(pr->actors.size());
                std::vector<OStimThread::NewCastActorSpec> specs;
                specs.reserve(pr->actors.size());
                std::vector<Ped> newlySpawned;
                bool usedPlayer = false;
                bool spawnOk    = true;

                for (const SavedCharacter& sc : pr->actors) {
                    OStimThread::NewCastActorSpec sp{};
                    sp.customName = sc.name;
                    sp.femaleApp  = sc.femaleApp;
                    sp.maleApp    = sc.maleApp;
                    sp.exprs      = sc.exprs;

                    if (sc.isPlayer && !usedPlayer && safety::isAdultLivingHumanPed(playerPed)) {
                        sp.ped            = playerPed;
                        sp.spawnedByOStim = false;
                        usedPlayer        = true;
                    } else {
                        Ped newPed{};
                        if (!spawnSavedCharacter1to1(sc, playerPos, playerRad, newPed)) {
                            spawnOk = false;
                            break;
                        }
                        sp.ped            = newPed;
                        sp.spawnedByOStim = true;
                        newlySpawned.push_back(newPed);
                    }
                    peds.push_back(sp.ped);
                    specs.push_back(std::move(sp));
                }

                if (!spawnOk || !startSceneWithPeds(peds, startNode, true)) {
                    for (Ped p : newlySpawned) {
                        forgetSavedWardrobe(p);
                        if (nat::doesEntityExist(p)) nat::deletePed(&p);
                    }
                    if (!spawnOk) {
                        setBanner(i18n::tr(i18n::Str::MsgCharSpawnErr), 3200ULL, true);
                    }
                    publishUiViewState();
                    g_viewDirty = false;
                    break;
                }

                if (!usedPlayer) {
                    hidePlayerAtSceneCenter(playerPed, playerPos, playerHdg);
                }

                std::vector<OStimThread::ReplacedActorInfo> oldActors;
                g_thread.replaceAllActors(specs, nullptr, oldActors);
                for (const auto& sp : specs) {
                    refreshRecentAnatomy(sp.ped);
                }
                const bool ru = (i18n::getLang() == i18n::Lang::RU);
                char msg[160];
                std::snprintf(msg, sizeof(msg),
                              ru ? "Запущен пресет состава: %s" : "Started cast preset: %s",
                              pr->name.c_str());
                setBanner(msg, 3000ULL, true);
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::END_SCENE:
                requestEndActiveScene();
                break;

            case ui::UiCommandType::NAVIGATE_SCENE: {
                if (!g_thread.isActive()) break;
                bool navigated = false;
                if (const SceneNode* navSrc = g_thread.navigationSourceNode()) {
                    const std::string want = strutil::toLower(cmd.strArg);
                    for (size_t i = 0; i < navSrc->navigations.size(); ++i) {
                        if (navSrc->navigations[i].destination == want ||
                            navSrc->navigations[i].rawDestination == want) {
                            navigated = g_thread.navigateOptionFrom(navSrc, i);
                            break;
                        }
                    }
                }
                if (!navigated) {
                    if (const SceneNode* dst = g_graph.findNode(cmd.strArg)) {
                        g_thread.navigateTo(dst);
                    }
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::JUMP_TO_SCENE: {
                const SceneNode* target = g_graph.findNode(cmd.strArg);
                if (!target || !target->hasAnimation) break;
                if (g_thread.isActive()) {
                    if (target->actorCount() == g_thread.actorCount()) {
                        g_thread.navigateTo(target);
                    } else {
                        char msg[128];
                        std::snprintf(msg, sizeof(msg), i18n::tr(i18n::Str::MsgSceneRequiresActorsFmt),
                                      target->displayName.c_str(), target->actorCount(), g_thread.actorCount());
                        setBanner(msg, 3000ULL, true);
                    }
                } else {
                    startMultiActorScene(target->actorCount(), target, g_cfg.npcSearchRadius);
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::SPEED_DELTA:
                if (g_thread.isActive()) {
                    if (cmd.intArg > 0) g_thread.speedUp();
                    else if (cmd.intArg < 0) g_thread.speedDown();
                    g_viewDirty = true;
                }
                break;

            case ui::UiCommandType::TOGGLE_UNDRESS:
                if (g_thread.isActive()) {
                    g_manualUndressOverride = true;
                    g_thread.toggleAllUndress();
                    g_manualUndressOverride = false;
                    for (const auto& a : g_thread.actors()) {
                        if (vicepeds::isCustomPed(a.ped)) {
                            const char* msg = (i18n::getLang() == i18n::Lang::RU)
                                                  ? "VicePeds: персонажи не раздеваются — нужна раздетая модель (.character)"
                                                  : "VicePeds: custom characters cannot be undressed — use a nude .character model";
                            setBanner(msg, 4500ULL, false);
                            break;
                        }
                    }
                    g_viewDirty = true;
                }
                break;

            case ui::UiCommandType::CLEAN_ACTORS: {
                if (g_thread.isActive()) {
                    const auto& acts = g_thread.actors();
                    for (size_t i = 0; i < acts.size(); ++i) {
                        g_phys.cleanPed(acts[i].ped, /*resetInflation=*/true);
                        skel::requestSoftMorphRecapture(static_cast<int>(i), 300ULL);
                    }
                }
                g_phys.cleanPed(nat::playerPedId(), /*resetInflation=*/true);
                g_phys.cleanAllTracked(/*resetInflation=*/true);
                setBanner(i18n::tr(i18n::Str::MsgActorsCleaned), 3000ULL, false);
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::SWAP_ROLES:
                if (g_thread.isActive() && g_thread.actorCount() >= 2) {
                    g_thread.swapActors(cmd.intValue < 0 ? -1 : 1);
                    const ThreadSnapshot snap = g_thread.getSnapshot();
                    std::string order;
                    for (size_t i = 0; i < snap.actors.size(); ++i) {
                        if (i > 0) order += ", ";
                        order += snap.actors[i].name;
                    }
                    char msg[256];
                    if (snap.rolePermTotal > 1 && !order.empty()) {
                        std::snprintf(msg, sizeof(msg), "%s (%d/%d: %s)",
                                      i18n::tr(i18n::Str::MsgThreadSwapped),
                                      snap.rolePermIndex + 1, snap.rolePermTotal,
                                      order.c_str());
                    } else {
                        std::snprintf(msg, sizeof(msg), "%s", i18n::tr(i18n::Str::MsgThreadSwapped));
                    }
                    setBanner(msg, 3500ULL, true);
                    publishUiViewState();
                    g_viewDirty = false;
                }
                break;

            case ui::UiCommandType::TOGGLE_FREECAM:
                if (g_freeCam.isActive()) {
                    g_freeCam.disable();
                    g_freeCamActive.store(false, std::memory_order_relaxed);
                    setBanner(i18n::tr(i18n::Str::MsgFreeCamOff), 2000ULL, false);
                } else {
                    if (g_cineCam.isActive()) {
                        g_cineCam.stop();
                        g_cineCamActive.store(false, std::memory_order_relaxed);
                    }
                    g_skelMgr.clearPovHideHead();
                    hair_fix::setPovHideHairSkelObj(0);
                    if (g_sceneZoomCam.isActive()) {
                        g_sceneZoomCam.disable();
                    }
                    g_freeCam.setSpeed(g_cfg.freeCamSpeed);
                    g_freeCam.setFov(g_cfg.freeCamFov);
                    const Vector3 center = g_thread.isActive()
                                               ? g_thread.anchorPos()
                                               : nat::getEntityCoords(nat::playerPedId());
                    const float hdg = g_thread.isActive()
                                          ? g_thread.anchorHeadingRad()
                                          : (nat::getEntityHeading(nat::playerPedId()) * FreeCam::kDeg2Rad);
                    if (g_freeCam.enable(center, hdg)) {
                        g_freeCam.setOrbit(g_cfg.freeCamStartOrbit);
                        g_freeCamActive.store(true, std::memory_order_relaxed);
                        g_ui.closeMenu();
                        setBanner(i18n::tr(g_cfg.freeCamStartOrbit
                                               ? i18n::Str::MsgFreeCamOrbitHint
                                               : i18n::Str::MsgFreeCamFreeFlyHint),
                                  2800ULL, false);
                    }
                }
                syncKbFilterMode();
                g_viewDirty = true;
                break;

            case ui::UiCommandType::TOGGLE_CINEMATIC_CAM:
                if (g_thread.isActive()) {
                    if (g_freeCam.isActive()) {
                        g_freeCam.disable();
                        g_freeCamActive.store(false, std::memory_order_relaxed);
                    }
                    if (g_sceneZoomCam.isActive()) {
                        g_sceneZoomCam.disable();
                    }
                    g_freeCam.ensureRotationUnits();
                    g_cineCam.applyConfig(g_cfg);
                    const cine_math::ShotContext ctx = buildCineShotContext();
                    const int dir = (cmd.intValue < 0) ? -1 : +1;
                    const CineMode nextMode = g_cineCam.cycleMode(ctx, g_freeCam.rotIsDegrees(), dir);
                    g_cineCamActive.store(nextMode != CineMode::Off, std::memory_order_relaxed);
                    if (nextMode == CineMode::Director) {
                        setBanner(i18n::tr(i18n::Str::MsgCineDirectorOn), 2800ULL, false);
                    } else if (nextMode == CineMode::FirstPersonPOV) {
                        const int pIdx = g_cineCam.povActorIdx();
                        const auto& actors = g_thread.actors();
                        const std::string aName = (pIdx >= 0 && pIdx < static_cast<int>(actors.size()))
                                                      ? actors[static_cast<size_t>(pIdx)].name
                                                      : ("Actor " + std::to_string(pIdx + 1));
                        char pb[160];
                        std::snprintf(pb, sizeof(pb), i18n::tr(i18n::Str::MsgCinePovFmt), aName.c_str());
                        setBanner(pb, 2800ULL, false);
                    } else {
                        setBanner(i18n::tr(i18n::Str::MsgCineOff), 2000ULL, false);
                    }
                    syncKbFilterMode();
                    g_viewDirty = true;
                }
                break;

            case ui::UiCommandType::TOGGLE_AUTOMODE:
                if (g_thread.isActive()) {
                    g_thread.toggleAutoMode();
                    g_viewDirty = true;
                }
                break;

            case ui::UiCommandType::TRIGGER_PULLOUT:
                if (g_thread.isActive()) {
                    // If the current scene has an explicit pullout/cum transition, switch to it
                    // AND still trigger climax so OCum/OInflation/audio/archive climax events fire.
                    g_thread.triggerPullout(/*allowIdleFallback=*/false);
                    g_thread.triggerClimax(0);
                    g_viewDirty = true;
                }
                break;

            case ui::UiCommandType::SCAN_FURNITURE:
                rescanFurniture(true);
                break;

            case ui::UiCommandType::SELECT_FURNITURE: {
                if (cmd.intArg < 0 || cmd.intArg >= static_cast<int>(g_scannedFurniture.size())) {
                    g_hasSelectedFurniture = false;
                    g_selectedFurniture    = FurnitureSpot{};
                    if (g_thread.isActive() && !g_scannedFurniture.empty()) {
                        g_thread.setFurniture(g_scannedFurniture[0]);
                    }
                    setBanner(i18n::tr(i18n::Str::MsgSurfaceGround), 2500ULL, false);
                } else {
                    g_selectedFurniture    = g_scannedFurniture[static_cast<size_t>(cmd.intArg)];
                    g_hasSelectedFurniture = g_selectedFurniture.valid;
                    if (g_thread.isActive() && g_selectedFurniture.valid) {
                        g_thread.setFurniture(g_selectedFurniture);
                    }
                    const std::string fLoc = translateFurnitureTypeLoc(g_selectedFurniture.type);
                    setBanner(std::string(i18n::tr(i18n::Str::MsgFurnitureSelected)) +
                                  (fLoc.empty() ? g_selectedFurniture.label : fLoc),
                              2800ULL, false);
                }
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::ALIGN_ADJUST: {
                if (!g_thread.isActive() || !g_thread.currentNode()) break;
                const int slot = cmd.intArg;
                if (slot < 0 || slot >= g_thread.actorCount()) break;
                ActorAlign a = g_alignDB.get(g_thread.comboKey(), g_thread.currentNode()->id, slot);
                switch (cmd.subArg) {
                    case 0: a.x = std::clamp(a.x + cmd.floatArg, -3.0f, 3.0f); break;
                    case 1: a.y = std::clamp(a.y + cmd.floatArg, -3.0f, 3.0f); break;
                    case 2: a.z = std::clamp(a.z + cmd.floatArg, -2.0f, 2.0f); break;
                    case 3: {
                        a.rotDeg += cmd.floatArg;
                        while (a.rotDeg >  180.0f) a.rotDeg -= 360.0f;
                        while (a.rotDeg < -180.0f) a.rotDeg += 360.0f;
                        break;
                    }
                    case 4: a.scale = std::clamp(a.scale + cmd.floatArg, 0.70f, 1.30f); break;
                    case 5: {
                        const int step = (cmd.floatArg >= 0.0f) ? 1 : -1;
                        const int baseBend = g_thread.baseSosBendForActor(slot);
                        a.sosBendOffset = std::clamp(a.sosBendOffset + step, -10 - baseBend, 9 - baseBend);
                        break;
                    }
                    default: break;
                }
                g_thread.applyAlignment(slot, a);
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::ALIGN_RESET: {
                if (!g_thread.isActive() || !g_thread.currentNode()) break;
                const std::string& combo   = g_thread.comboKey();
                const std::string& sceneId = g_thread.currentNode()->id;
                if (cmd.intArg < 0) {
                    g_alignDB.resetScene(combo, sceneId);
                    for (int i = 0; i < g_thread.actorCount(); ++i) {
                        g_thread.applyAlignment(i, ActorAlign{});
                    }
                } else if (cmd.intArg < g_thread.actorCount()) {
                    g_alignDB.reset(combo, sceneId, cmd.intArg);
                    g_thread.applyAlignment(cmd.intArg, ActorAlign{});
                }
                setBanner(i18n::tr(i18n::Str::MsgAlignReset), 2000ULL, false);
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::ALIGN_SAVE: {
                if (!g_alignPath.empty() && g_alignDB.save(g_alignPath)) {
                    setBanner(i18n::tr(i18n::Str::MsgAlignSaved), 3000ULL, true);
                } else {
                    setBanner(i18n::tr(i18n::Str::MsgAlignSaveErr), 3000ULL, true);
                }
                break;
            }

            case ui::UiCommandType::SCENE_SHIFT: {
                if (!g_thread.isActive() || !g_thread.currentNode()) break;
                float rx = 1.0f, ry = 0.0f, fx = 0.0f, fy = 1.0f;
                getActiveCamHorizontalBasis(rx, ry, fx, fy);
                const float d = cmd.floatArg;
                switch (cmd.subArg) {
                    case 0: g_thread.shiftSceneWorld(rx * d, ry * d, 0.0f, 0.0f); break;  // Left / Right
                    case 1: g_thread.shiftSceneWorld(fx * d, fy * d, 0.0f, 0.0f); break;  // Forward / Back
                    case 2: g_thread.shiftSceneWorld(0.0f, 0.0f, d, 0.0f); break;         // Up / Down
                    case 3: g_thread.shiftSceneWorld(0.0f, 0.0f, 0.0f, d); break;         // Rotation (deg)
                    default: break;
                }
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::SCENE_SHIFT_RESET: {
                if (!g_thread.isActive()) break;
                g_thread.resetScenePosition();
                setBanner(i18n::tr(i18n::Str::MsgScenePosReset), 2000ULL, false);
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::APPLY_SETTINGS:
            case ui::UiCommandType::SAVE_CONFIG: {
                const OStimConfig& p = cmd.configPayload;

                // Gameplay
                std::snprintf(g_cfg.language, sizeof(g_cfg.language), "%s", p.language[0] ? p.language : "auto");
                g_cfg.resetPositionOnEnd          = p.resetPositionOnEnd;
                g_cfg.autoScaleActors             = p.autoScaleActors;
                g_cfg.enableContactIK             = p.enableContactIK;
                g_cfg.useContactTracks            = p.useContactTracks;
                g_cfg.enableHeadIK                = p.enableHeadIK;
                g_cfg.enableLegIK                 = p.enableLegIK;
                g_cfg.enableBodyPhysics           = p.enableBodyPhysics;
                g_cfg.bodyPhysicsStrength         = std::clamp(p.bodyPhysicsStrength, 0.0f, 2.0f);
                g_cfg.enablePPA                   = p.enablePPA;
                g_cfg.ppaStrength                 = std::clamp(p.ppaStrength, 0.0f, 2.0f);
                g_cfg.enableBreathingAndSpasms    = p.enableBreathingAndSpasms;
                g_cfg.enableHairBaldFix           = p.enableHairBaldFix;
                g_cfg.npcSearchRadius             = std::clamp(p.npcSearchRadius, 4.0f, 40.0f);
                g_cfg.furnitureSearchRadius       = std::clamp(p.furnitureSearchRadius, 2.0f, 20.0f);
                g_cfg.autoUseFurniture            = p.autoUseFurniture;
                g_cfg.enablePenetrationAim        = p.enablePenetrationAim;
                g_cfg.maxPartnerScaleChange       = std::clamp(p.maxPartnerScaleChange, 0.0f, 0.25f);

                // Undressing
                g_cfg.autoUndress                 = p.autoUndress;
                g_cfg.undressAtStart              = p.undressAtStart;
                g_cfg.partialUndressing           = p.partialUndressing;
                g_cfg.vsuMode                     = std::clamp(p.vsuMode, 0, 2);
                g_cfg.enableUndressAnim           = p.enableUndressAnim;
                g_cfg.applyAnatomy                = p.applyAnatomy;
                g_cfg.redressOnEnd                = p.redressOnEnd;
                g_cfg.noDirt                      = p.noDirt;

                // Physiology (Block 1: OCum Ascended, OSweat, OBlush, OInflation)
                g_cfg.enableCumEffects            = p.enableCumEffects;
                g_cfg.enableCumDecals             = p.enableCumDecals;
                g_cfg.cumStrength                 = std::clamp(p.cumStrength, 0.0f, 2.0f);
                g_cfg.cumDurationSec              = std::clamp(p.cumDurationSec, 30.0f, 600.0f);
                g_cfg.enableSweat                 = p.enableSweat;
                g_cfg.sweatStrength               = std::clamp(p.sweatStrength, 0.0f, 2.0f);
                g_cfg.enableBlush                 = p.enableBlush;
                g_cfg.blushStrength               = std::clamp(p.blushStrength, 0.0f, 2.0f);
                g_cfg.enableInflation             = p.enableInflation;
                g_cfg.inflationStrength           = std::clamp(p.inflationStrength, 0.0f, 2.0f);
                g_cfg.inflationDurationSec        = std::clamp(p.inflationDurationSec, 20.0f, 600.0f);

                // Excitement
                g_cfg.maleExcitementMult          = std::clamp(p.maleExcitementMult, 0.1f, 5.0f);
                g_cfg.femaleExcitementMult        = std::clamp(p.femaleExcitementMult, 0.1f, 5.0f);
                g_cfg.excitementDecayRate         = std::clamp(p.excitementDecayRate, 0.0f, 5.0f);
                g_cfg.postOrgasmExcitement        = std::clamp(p.postOrgasmExcitement, 0.0f, 80.0f);
                g_cfg.climaxDurationSec           = std::clamp(p.climaxDurationSec, 1.0f, 20.0f);
                g_cfg.useAutoClimaxAnims          = p.useAutoClimaxAnims;
                g_cfg.enableAfterglow             = p.enableAfterglow;
                g_cfg.enableClimaxAhegao          = p.enableClimaxAhegao;
                g_cfg.enableEdging                = p.enableEdging;
                g_cfg.enableClimaxSlowMo          = p.enableClimaxSlowMo;
                g_cfg.endOnPlayerOrgasm           = p.endOnPlayerOrgasm;
                g_cfg.endOnAllOrgasm              = p.endOnAllOrgasm;

                // AutoMode
                g_cfg.enableAutoModeDefault       = p.enableAutoModeDefault;
                g_cfg.autoSpeedControl            = p.autoSpeedControl;
                g_cfg.autoModeAnimDurationSec     = std::clamp(p.autoModeAnimDurationSec, 5.0f, 90.0f);
                g_cfg.autoModeForeplayThreshold   = std::clamp(p.autoModeForeplayThreshold, 10.0f, 90.0f);
                g_cfg.autoModeForeplayDurationSec = std::clamp(p.autoModeForeplayDurationSec, 4.0f, 90.0f);
                g_cfg.autoModePullout             = p.autoModePullout;
                g_cfg.autoModePulloutThreshold    = std::clamp(p.autoModePulloutThreshold, 50.0f, 98.0f);

                // Audio
                g_cfg.enableAudio                 = p.enableAudio;
                g_cfg.audioVolume                 = std::clamp(p.audioVolume, 0.0f, 1.0f);
                g_cfg.moanVolume                  = std::clamp(p.moanVolume, 0.0f, 1.0f);
                g_cfg.sfxVolume                   = std::clamp(p.sfxVolume, 0.0f, 1.0f);
                g_cfg.moanIntervalScale           = std::clamp(p.moanIntervalScale, 0.3f, 3.0f);
                g_cfg.enableStrokeFoley           = p.enableStrokeFoley;

                // Facial
                g_cfg.enableFacial                = p.enableFacial;
                g_cfg.useNativeMood               = p.useNativeMood;
                g_cfg.facialIntensity             = std::clamp(p.facialIntensity, 0.2f, 1.5f);
                g_cfg.enableAutoEyeContact        = p.enableAutoEyeContact;

                // Camera
                g_cfg.freeCamAutoOnStart          = p.freeCamAutoOnStart;
                g_cfg.freeCamStartOrbit           = p.freeCamStartOrbit;
                g_cfg.freeCamSpeed                = std::clamp(p.freeCamSpeed, 0.5f, 15.0f);
                g_cfg.freeCamFov                  = std::clamp(p.freeCamFov, 25.0f, 100.0f);
                g_cfg.cinematicAutoOnStart        = p.cinematicAutoOnStart;
                g_cfg.cinematicCutIntervalSec     = std::clamp(p.cinematicCutIntervalSec, 3.0f, 30.0f);
                g_cfg.cinematicClimaxFocus        = p.cinematicClimaxFocus;
                g_cfg.cinematicHandheld           = std::clamp(p.cinematicHandheld, 0.0f, 1.5f);
                g_cfg.cinematicWallAvoid          = p.cinematicWallAvoid;

                // HUD
                g_cfg.showExcitementBars          = p.showExcitementBars;
                g_cfg.matchBarColorToGender       = p.matchBarColorToGender;
                g_cfg.showKeyHints                = p.showKeyHints;

                // Lighting & PhotoMode (Block 2)
                g_cfg.autoLightMode        = std::clamp(p.autoLightMode, 0, 2);
                g_cfg.autoLightPreset      = std::clamp(p.autoLightPreset, 0, 4);
                g_cfg.autoLightIntensity   = std::clamp(p.autoLightIntensity, 0.2f, 4.0f);
                g_cfg.autoLightRange       = std::clamp(p.autoLightRange, 1.5f, 12.0f);
                g_cfg.autoLightRimStrength = std::clamp(p.autoLightRimStrength, 0.0f, 2.0f);
                g_cfg.autoLightCrotchFill  = p.autoLightCrotchFill;
                g_cfg.dofEnabled           = p.dofEnabled;
                g_cfg.dofAutoFocus         = p.dofAutoFocus;
                g_cfg.dofStrength          = std::clamp(p.dofStrength, 0.0f, 1.0f);
                g_cfg.dofDirectorEnabled   = p.dofDirectorEnabled;
                g_cfg.photoModeRollStepDeg = std::clamp(p.photoModeRollStepDeg, 1.0f, 15.0f);

                // Living World (Block 5)
                g_cfg.enableBgNpcScenes       = p.enableBgNpcScenes;
                g_cfg.bgNpcMaxThreads         = std::clamp(p.bgNpcMaxThreads, 1, 3);
                g_cfg.bgNpcSpawnIntervalSec   = std::clamp(p.bgNpcSpawnIntervalSec, 10.0f, 300.0f);
                g_cfg.bgNpcSearchRadius       = std::clamp(p.bgNpcSearchRadius, 8.0f, 45.0f);
                g_cfg.enableSocialReactions   = p.enableSocialReactions;
                g_cfg.privateMode             = p.privateMode;
                g_cfg.enablePoliceCrime       = p.enablePoliceCrime;
                g_cfg.publicFineAmount        = std::clamp(p.publicFineAmount, 0, 5000);
                g_cfg.enableAftercare         = p.enableAftercare;
                g_cfg.aftercareMode           = std::clamp(p.aftercareMode, 0, 4);
                g_cfg.aftercareDurationSec    = std::clamp(p.aftercareDurationSec, 2.5f, 30.0f);
                g_cfg.enableRomanceSystem     = p.enableRomanceSystem;
                g_cfg.enableEconomyServices   = p.enableEconomyServices;
                g_cfg.enablePrivateArchive    = p.enablePrivateArchive;
                g_cfg.archiveAutoScreenshot   = p.archiveAutoScreenshot;
                g_cfg.enableAutoStrapon       = p.enableAutoStrapon;
                g_cfg.enableSceneProps        = p.enableSceneProps;
                g_cfg.enableVehicleRocking    = p.enableVehicleRocking;
                g_cfg.vehicleRockingStrength  = std::clamp(p.vehicleRockingStrength, 0.0f, 2.0f);

                // Keybinds (KEYBINDS_MENU) — copy then refresh the lock-free atomics used by onKey/kb_filter
                g_cfg.keyMenuStart    = p.keyMenuStart;
                g_cfg.keyEndScene     = p.keyEndScene;
                g_cfg.keyFreeCam      = p.keyFreeCam;
                g_cfg.keyCinematicCam = p.keyCinematicCam;
                g_cfg.keySpeedDown    = p.keySpeedDown;
                g_cfg.keySpeedUp      = p.keySpeedUp;
                g_cfg.keyAlignMenu    = p.keyAlignMenu;
                g_cfg.keySearchMenu   = p.keySearchMenu;
                g_cfg.keyAutoMode     = p.keyAutoMode;
                g_cfg.keyPullout      = p.keyPullout;
                g_cfg.keyToggleHud    = p.keyToggleHud;
                g_cfg.keyHideAllUi    = p.keyHideAllUi;
                g_cfg.keyPhotoMode    = p.keyPhotoMode;
                g_cfg.keyAutoLight    = p.keyAutoLight;

                applyAllConfigToEngines();

                if (cmd.type == ui::UiCommandType::SAVE_CONFIG) {
                    if (g_cfg.saveToIni()) {
                        setBanner(i18n::tr(i18n::Str::MsgConfigSaved), 3000ULL, true);
                    } else {
                        setBanner(i18n::tr(i18n::Str::MsgConfigSaveErr), 3000ULL, true);
                    }
                }
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::DUMP_SKELETON:
                dumpPlayerSkeleton();
                break;

            case ui::UiCommandType::SET_ACTOR_APPEARANCE: {
                if (cmd.intValue >= 0) {
                    if (g_thread.isActive() && cmd.intValue < g_thread.actorCount()) {
                        const bool isFem = g_thread.actors()[static_cast<size_t>(cmd.intValue)].isFemale;
                        g_thread.setActorAppearance(cmd.intValue, cmd.femApp, cmd.maleApp, true);
                        if (g_cfg.rememberAppearance) {
                            if (isFem) {
                                g_cfg.defaultFemale = cmd.femApp;
                                g_cfg.defaultFemale.clamp();
                            } else {
                                g_cfg.defaultMale = cmd.maleApp;
                                g_cfg.defaultMale.clamp();
                            }
                            g_thread.applyConfig(g_cfg);
                            g_cfg.saveToIni();
                        }
                    }
                } else if (cmd.intValue == -1) {
                    g_cfg.defaultFemale = cmd.femApp;
                    g_cfg.defaultFemale.clamp();
                    g_thread.applyConfig(g_cfg);
                    if (g_cfg.rememberAppearance) {
                        g_cfg.saveToIni();
                    }
                } else if (cmd.intValue == -2) {
                    g_cfg.defaultMale = cmd.maleApp;
                    g_cfg.defaultMale.clamp();
                    g_thread.applyConfig(g_cfg);
                    if (g_cfg.rememberAppearance) {
                        g_cfg.saveToIni();
                    }
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::APPLY_APPEARANCE_TO_GENDER: {
                if (g_thread.isActive()) {
                    const int updated = g_thread.applyAppearanceToGender(cmd.boolValue, cmd.femApp, cmd.maleApp, true);
                    if (g_cfg.rememberAppearance) {
                        if (cmd.boolValue) {
                            g_cfg.defaultFemale = cmd.femApp;
                            g_cfg.defaultFemale.clamp();
                        } else {
                            g_cfg.defaultMale = cmd.maleApp;
                            g_cfg.defaultMale.clamp();
                        }
                        g_thread.applyConfig(g_cfg);
                        g_cfg.saveToIni();
                    }
                    char msg[128];
                    std::snprintf(msg, sizeof(msg), i18n::tr(i18n::Str::MsgAppAppliedAllFmt), updated);
                    setBanner(msg, 2800ULL, false);
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::SET_REMEMBER_APPEARANCE: {
                g_cfg.rememberAppearance = cmd.boolValue;
                g_thread.applyConfig(g_cfg);
                g_cfg.saveToIni();
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::APPLY_APPEARANCE_PRESET: {
                const AppearancePreset* p = (cmd.intValue >= 0)
                                                ? g_appearancePresets.get(static_cast<size_t>(cmd.intValue))
                                                : nullptr;
                if (p) {
                    if (g_thread.isActive() && cmd.intValue2 >= 0 && cmd.intValue2 < g_thread.actorCount()) {
                        const bool isFem = g_thread.actors()[static_cast<size_t>(cmd.intValue2)].isFemale;
                        g_thread.setActorAppearance(cmd.intValue2, p->female, p->male, true);
                        if (g_cfg.rememberAppearance) {
                            if (isFem) g_cfg.defaultFemale = p->female;
                            else       g_cfg.defaultMale   = p->male;
                            g_cfg.defaultFemale.clamp();
                            g_cfg.defaultMale.clamp();
                            g_thread.applyConfig(g_cfg);
                            g_cfg.saveToIni();
                        }
                    } else {
                        if (cmd.intValue2 == -1) {
                            g_cfg.defaultFemale = p->female;
                        } else if (cmd.intValue2 == -2) {
                            g_cfg.defaultMale = p->male;
                        } else {
                            g_cfg.defaultFemale = p->female;
                            g_cfg.defaultMale   = p->male;
                        }
                        g_cfg.defaultFemale.clamp();
                        g_cfg.defaultMale.clamp();
                        g_thread.applyConfig(g_cfg);
                        if (g_cfg.rememberAppearance) {
                            g_cfg.saveToIni();
                        }
                    }
                    const char* pLbl = p->name.c_str();
                    if (p->builtin) {
                        switch (p->builtinId) {
                            case 0: pLbl = i18n::tr(i18n::Str::AppPresetDefault); break;
                            case 1: pLbl = i18n::tr(i18n::Str::AppPresetSmooth);  break;
                            case 2: pLbl = i18n::tr(i18n::Str::AppPresetNatural); break;
                            case 3: pLbl = i18n::tr(i18n::Str::AppPresetFull);    break;
                            default: break;
                        }
                    }
                    char msg[128];
                    std::snprintf(msg, sizeof(msg), i18n::tr(i18n::Str::MsgAppPresetAppliedFmt), pLbl);
                    setBanner(msg, 2600ULL, false);
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::SAVE_NEW_APPEARANCE_PRESET: {
                const int newIdx = g_appearancePresets.createUserPreset(cmd.femApp, cmd.maleApp);
                if (const AppearancePreset* created = g_appearancePresets.get(static_cast<size_t>(newIdx))) {
                    char msg[128];
                    std::snprintf(msg, sizeof(msg), i18n::tr(i18n::Str::MsgAppPresetSavedFmt), created->name.c_str());
                    setBanner(msg, 2800ULL, false);
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::OVERWRITE_APPEARANCE_PRESET: {
                if (cmd.intValue >= 0) {
                    const AppearancePreset* p = g_appearancePresets.get(static_cast<size_t>(cmd.intValue));
                    if (p && !p->builtin) {
                        const std::string pName = p->name;
                        if (g_appearancePresets.overwriteUserPreset(static_cast<size_t>(cmd.intValue), cmd.femApp, cmd.maleApp)) {
                            char msg[128];
                            std::snprintf(msg, sizeof(msg), i18n::tr(i18n::Str::MsgAppPresetOverwrittenFmt), pName.c_str());
                            setBanner(msg, 2800ULL, false);
                        }
                    }
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::DELETE_APPEARANCE_PRESET: {
                if (cmd.intValue >= 0) {
                    const AppearancePreset* p = g_appearancePresets.get(static_cast<size_t>(cmd.intValue));
                    if (p && !p->builtin) {
                        const std::string pName = p->name;
                        if (g_appearancePresets.deleteUserPreset(static_cast<size_t>(cmd.intValue))) {
                            char msg[128];
                            std::snprintf(msg, sizeof(msg), i18n::tr(i18n::Str::MsgAppPresetDeletedFmt), pName.c_str());
                            setBanner(msg, 2800ULL, false);
                        }
                    }
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::SAVE_ACTOR_CHARACTER: {
                SavedCharacter sc{};
                bool ok = false;
                if (cmd.intValue >= 0 && g_thread.isActive()) {
                    Ped ped{};
                    bool isPlayer = false;
                    bool isFemale = true;
                    std::string name;
                    FemaleAppearance femApp{};
                    MaleAppearance   maleApp{};
                    if (g_thread.getActorInfo(cmd.intValue, ped, isPlayer, isFemale, name, femApp, maleApp)) {
                        ok = capturePedCharacter1to1(ped, femApp, maleApp, name, sc);
                    }
                } else {
                    const Ped player = nat::playerPedId();
                    if (nat::doesEntityExist(player)) {
                        const std::string vpName = vicepeds::displayNameForPed(player);
                        const std::string pName = !vpName.empty()
                                                      ? vpName
                                                      : (vicepeds::isPedFemaleSmart(player) ? "Lucia" : "Jason");
                        ok = capturePedCharacter1to1(player, g_cfg.defaultFemale, g_cfg.defaultMale, pName, sc);
                    }
                }
                if (ok) {
                    const int newIdx = g_savedChars.add(std::move(sc));
                    const SavedCharacter* added = g_savedChars.get(static_cast<size_t>(newIdx));
                    char msg[160];
                    std::snprintf(msg, sizeof(msg), i18n::tr(i18n::Str::MsgCharSavedFmt),
                                  added ? added->name.c_str() : "");
                    setBanner(msg, 3000ULL, true);
                } else {
                    setBanner(i18n::tr(i18n::Str::MsgCharSaveErr), 3000ULL, true);
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::REPLACE_SCENE_ACTOR: {
                if (!g_thread.isActive()) break;
                const int slot = cmd.intValue;
                if (slot < 0 || slot >= g_thread.actorCount() || cmd.intValue2 < 0) break;
                SavedCharacter vpScratch{};
                const SavedCharacter* sc = resolveSelectableChar(cmd.intValue2, vpScratch);
                if (!sc) break;

                Ped newPed{};
                const Vector3 spawnPos = g_thread.anchorPos();
                const float   heading  = g_thread.anchorHeadingRad();
                if (!spawnSavedCharacter1to1(*sc, spawnPos, heading, newPed)) {
                    setBanner(i18n::tr(i18n::Str::MsgCharSpawnErr), 3200ULL, true);
                    publishUiViewState();
                    g_viewDirty = false;
                    break;
                }

                Ped     oldPed{};
                bool    oldWasPlayer = false;
                bool    oldSpawned   = false;
                Vector3 oldPos{};
                float   oldHead      = 0.0f;
                const bool replaced = g_thread.replaceActor(
                    slot, newPed, true, sc->name,
                    &sc->femaleApp, &sc->maleApp, &sc->exprs,
                    oldPed, oldWasPlayer, oldSpawned, oldPos, oldHead);
                if (!replaced) {
                    forgetSavedWardrobe(newPed);
                    if (nat::doesEntityExist(newPed)) {
                        nat::deletePed(&newPed);
                    }
                    setBanner(i18n::tr(i18n::Str::MsgCharSpawnErr), 3200ULL, true);
                } else {
                    refreshRecentAnatomy(newPed);
                    if (oldWasPlayer) {
                        hidePlayerAtSceneCenter(oldPed, oldPos, oldHead);
                        setBanner(i18n::tr(i18n::Str::MsgPlayerHiddenCenter), 3200ULL, true);
                    } else {
                        if (!oldSpawned && nat::doesEntityExist(oldPed)) {
                            trackHiddenSceneNpc(oldPed);
                        }
                        char msg[160];
                        std::snprintf(msg, sizeof(msg), i18n::tr(i18n::Str::MsgCharReplacedFmt), sc->name.c_str());
                        setBanner(msg, 3000ULL, true);
                    }
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::ADD_SAVED_ACTOR_TO_SCENE: {
                if (!g_thread.isActive() || g_thread.actorCount() >= OStimThread::kMaxActors || cmd.intValue < 0) break;
                SavedCharacter vpScratch{};
                const SavedCharacter* sc = resolveSelectableChar(cmd.intValue, vpScratch);
                if (!sc) break;

                std::vector<bool> sexes;
                sexes.reserve(g_thread.actors().size() + 1);
                for (const auto& a : g_thread.actors()) {
                    sexes.push_back(a.isFemale);
                }
                sexes.push_back(sc->isFemale);

                const SceneNode* nextNode = pickBestStartNodeBySexes(sexes, g_thread.furniture().type);
                if (!nextNode) {
                    setBanner(i18n::tr(i18n::Str::MsgNoCompatScene), 3200ULL, true);
                    break;
                }

                Ped newPed{};
                if (!spawnSavedCharacter1to1(*sc, g_thread.anchorPos(), g_thread.anchorHeadingRad(), newPed)) {
                    setBanner(i18n::tr(i18n::Str::MsgCharSpawnErr), 3200ULL, true);
                    publishUiViewState();
                    g_viewDirty = false;
                    break;
                }

                const bool added = g_thread.addActor(
                    newPed, true, sc->name,
                    &sc->femaleApp, &sc->maleApp, &sc->exprs, nextNode);
                if (!added) {
                    forgetSavedWardrobe(newPed);
                    if (nat::doesEntityExist(newPed)) {
                        nat::deletePed(&newPed);
                    }
                    setBanner(i18n::tr(i18n::Str::MsgCharSpawnErr), 3200ULL, true);
                } else {
                    refreshRecentAnatomy(newPed);
                    char msg[160];
                    std::snprintf(msg, sizeof(msg), i18n::tr(i18n::Str::MsgCharAddedFmt), sc->name.c_str());
                    setBanner(msg, 3000ULL, true);
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::REMOVE_SCENE_ACTOR: {
                if (!g_thread.isActive() || g_thread.actorCount() <= 1) break;
                const int slot = cmd.intValue;
                if (slot < 0 || slot >= g_thread.actorCount()) break;

                const std::string removedName = g_thread.actors()[static_cast<size_t>(slot)].name;
                std::vector<bool> sexes;
                sexes.reserve(g_thread.actors().size() - 1);
                for (int i = 0; i < g_thread.actorCount(); ++i) {
                    if (i == slot) continue;
                    sexes.push_back(g_thread.actors()[static_cast<size_t>(i)].isFemale);
                }

                const SceneNode* nextNode = pickBestStartNodeBySexes(sexes, g_thread.furniture().type);
                if (!nextNode) {
                    setBanner(i18n::tr(i18n::Str::MsgNoCompatScene), 3200ULL, true);
                    break;
                }

                Ped     oldPed{};
                bool    oldWasPlayer = false;
                bool    oldSpawned   = false;
                Vector3 oldPos{};
                float   oldHead      = 0.0f;
                if (g_thread.removeActor(slot, nextNode, oldPed, oldWasPlayer, oldSpawned, oldPos, oldHead)) {
                    if (oldWasPlayer) {
                        hidePlayerAtSceneCenter(oldPed, oldPos, oldHead);
                        setBanner(i18n::tr(i18n::Str::MsgPlayerHiddenCenter), 3200ULL, true);
                    } else {
                        if (!oldSpawned && nat::doesEntityExist(oldPed)) {
                            trackHiddenSceneNpc(oldPed);
                        }
                        char msg[160];
                        std::snprintf(msg, sizeof(msg), i18n::tr(i18n::Str::MsgCharRemovedFmt), removedName.c_str());
                        setBanner(msg, 3000ULL, true);
                    }
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::RESTORE_PLAYER_TO_SCENE: {
                if (!g_thread.isActive() || !g_playerHiddenForScene) break;
                if (g_thread.actorCount() >= OStimThread::kMaxActors) break;
                const Ped player = nat::playerPedId();
                if (!safety::isAdultLivingHumanPed(player)) break;

                std::vector<bool> sexes;
                sexes.reserve(g_thread.actors().size() + 1);
                for (const auto& a : g_thread.actors()) {
                    sexes.push_back(a.isFemale);
                }
                sexes.push_back(vicepeds::isPedFemaleSmart(player));

                const SceneNode* nextNode = pickBestStartNodeBySexes(sexes, g_thread.furniture().type);
                if (!nextNode) {
                    setBanner(i18n::tr(i18n::Str::MsgNoCompatScene), 3200ULL, true);
                    break;
                }

                nat::setEntityVisible(player, true);
                g_playerHiddenForScene = false;
                if (g_thread.addActor(player, false, "", nullptr, nullptr, nullptr, nextNode)) {
                    refreshRecentAnatomy(player);
                    setBanner(i18n::tr(i18n::Str::MsgPlayerReturned), 3000ULL, true);
                } else {
                    hidePlayerAtSceneCenter(player, g_hiddenPlayerSavedPos, g_hiddenPlayerSavedHeading);
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::RENAME_SAVED_CHARACTER: {
                if (cmd.intValue >= 0 && g_savedChars.rename(static_cast<size_t>(cmd.intValue), cmd.strArg)) {
                    const SavedCharacter* sc = g_savedChars.get(static_cast<size_t>(cmd.intValue));
                    char msg[160];
                    std::snprintf(msg, sizeof(msg), i18n::tr(i18n::Str::MsgCharRenamedFmt),
                                  sc ? sc->name.c_str() : cmd.strArg.c_str());
                    setBanner(msg, 2800ULL, false);
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::DELETE_SAVED_CHARACTER: {
                if (cmd.intValue >= 0) {
                    const SavedCharacter* sc = g_savedChars.get(static_cast<size_t>(cmd.intValue));
                    if (sc) {
                        const std::string delName = sc->name;
                        if (g_savedChars.remove(static_cast<size_t>(cmd.intValue))) {
                            char msg[160];
                            std::snprintf(msg, sizeof(msg), i18n::tr(i18n::Str::MsgCharDeletedFmt), delName.c_str());
                            setBanner(msg, 2800ULL, false);
                        }
                    }
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::TOGGLE_SAVED_CHAR_GENDER: {
                if (cmd.intValue >= 0) {
                    const size_t idx = static_cast<size_t>(cmd.intValue);
                    const SavedCharacter* sc = g_savedChars.get(idx);
                    if (sc) {
                        const std::string label = sc->name;
                        const uint64_t    mk    = sc->modelKey;
                        bool              newFem = true;
                        if (g_savedChars.toggleGender(idx, &newFem)) {
                            if (vicepeds::isCustomModel(mk)) {
                                vicepeds::setGenderOverride(mk, newFem);
                            }
                            if (g_thread.isActive() && mk) {
                                g_thread.setActorGenderByModelKey(mk, newFem);
                            }
                            char msg[160];
                            const char* gStr = i18n::tr(newFem ? i18n::Str::GenderFemale : i18n::Str::GenderMale);
                            std::snprintf(msg, sizeof(msg), "%s: %s", label.c_str(), gStr);
                            setBanner(msg, 2800ULL, false);
                        }
                    }
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::SET_ACTOR_BODY_MORPH: {
                Ped targetPed{};
                std::vector<SavedCharacterExpr>* exprVec = nullptr;
                if (cmd.intValue >= 0 && g_thread.isActive() && cmd.intValue < g_thread.actorCount()) {
                    targetPed = g_thread.actors()[static_cast<size_t>(cmd.intValue)].ped;
                    exprVec   = g_thread.mutableActorSavedExprs(cmd.intValue);
                } else if (cmd.intValue == -1) {
                    targetPed = nat::playerPedId();
                }
                if (targetPed.valid() && nat::doesEntityExist(targetPed)) {
                    if (cmd.subArg < 0) {
                        resetBodyMorphs(targetPed, exprVec);
                        if (cmd.intValue >= 0) skel::setActorBreastLift(cmd.intValue, 0.0f);
                        setBanner((i18n::getLang() == i18n::Lang::RU) ? "Форма тела сброшена" : "Body morphs reset",
                                  2200ULL, false);
                    } else {
                        setBodyMorphChannel(targetPed, cmd.subArg, cmd.floatArg, exprVec);
                        if (cmd.intValue >= 0 && cmd.subArg == kBreastLiftChannelIdx) {
                            skel::setActorBreastLift(cmd.intValue, cmd.floatArg);
                        }
                    }
                    if (cmd.intValue >= 0 && cmd.subArg != kBreastLiftChannelIdx) {
                        skel::requestSoftMorphRecapture(cmd.intValue);
                    }
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::SAVE_CAST_PRESET: {
                if (!g_thread.isActive() || g_thread.actorCount() <= 0) break;
                SceneCastPreset pr{};
                const int nActors = g_thread.actorCount();
                pr.actors.reserve(static_cast<size_t>(nActors));
                for (int i = 0; i < nActors; ++i) {
                    Ped ped{};
                    bool isPlayer = false;
                    bool isFemale = true;
                    std::string name;
                    FemaleAppearance femApp{};
                    MaleAppearance   maleApp{};
                    if (g_thread.getActorInfo(i, ped, isPlayer, isFemale, name, femApp, maleApp)) {
                        SavedCharacter sc{};
                        if (capturePedCharacter1to1(ped, femApp, maleApp, name, sc)) {
                            sc.isPlayer = isPlayer;
                            sc.isFemale = isFemale;
                            pr.actors.push_back(std::move(sc));
                        }
                    }
                }
                const bool ru = (i18n::getLang() == i18n::Lang::RU);
                if (!pr.actors.empty()) {
                    const int newIdx = g_castPresets.add(std::move(pr));
                    const SceneCastPreset* added = (newIdx >= 0) ? g_castPresets.get(static_cast<size_t>(newIdx)) : nullptr;
                    char msg[160];
                    std::snprintf(msg, sizeof(msg),
                                  ru ? "Пресет состава сохранён: %s" : "Cast preset saved: %s",
                                  added ? added->name.c_str() : "");
                    setBanner(msg, 3000ULL, true);
                } else {
                    setBanner(ru ? "Не удалось сохранить состав" : "Failed to save cast preset", 3000ULL, true);
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::APPLY_CAST_PRESET: {
                if (!g_thread.isActive() || cmd.intValue < 0) break;
                const SceneCastPreset* pr = g_castPresets.get(static_cast<size_t>(cmd.intValue));
                if (!pr || pr->actors.empty()) break;

                const bool ru = (i18n::getLang() == i18n::Lang::RU);
                std::vector<bool> sexes;
                sexes.reserve(pr->actors.size());
                for (const auto& sc : pr->actors) sexes.push_back(sc.isFemale);

                const SceneNode* nextNode = nullptr;
                if (static_cast<int>(pr->actors.size()) != g_thread.actorCount()) {
                    nextNode = pickBestStartNodeBySexes(sexes, g_thread.furniture().type);
                    if (!nextNode) {
                        setBanner(i18n::tr(i18n::Str::MsgNoCompatScene), 3200ULL, true);
                        break;
                    }
                }

                const Ped playerPed = nat::playerPedId();
                const Vector3 spawnPos = g_thread.anchorPos();
                const float   heading  = g_thread.anchorHeadingRad();

                std::vector<OStimThread::NewCastActorSpec> specs;
                specs.reserve(pr->actors.size());
                std::vector<Ped> newlySpawned;
                bool usedPlayer = false;
                bool spawnOk    = true;

                for (const SavedCharacter& sc : pr->actors) {
                    OStimThread::NewCastActorSpec sp{};
                    sp.customName = sc.name;
                    sp.femaleApp  = sc.femaleApp;
                    sp.maleApp    = sc.maleApp;
                    sp.exprs      = sc.exprs;

                    if (sc.isPlayer && !usedPlayer && safety::isAdultLivingHumanPed(playerPed)) {
                        sp.ped            = playerPed;
                        sp.spawnedByOStim = false;
                        usedPlayer        = true;
                    } else {
                        Ped newPed{};
                        if (!spawnSavedCharacter1to1(sc, spawnPos, heading, newPed)) {
                            spawnOk = false;
                            break;
                        }
                        sp.ped            = newPed;
                        sp.spawnedByOStim = true;
                        newlySpawned.push_back(newPed);
                    }
                    specs.push_back(std::move(sp));
                }

                if (!spawnOk) {
                    for (Ped p : newlySpawned) {
                        forgetSavedWardrobe(p);
                        if (nat::doesEntityExist(p)) nat::deletePed(&p);
                    }
                    setBanner(i18n::tr(i18n::Str::MsgCharSpawnErr), 3200ULL, true);
                    publishUiViewState();
                    g_viewDirty = false;
                    break;
                }

                if (usedPlayer && g_playerHiddenForScene) {
                    nat::setEntityVisible(playerPed, true);
                    g_playerHiddenForScene = false;
                }

                std::vector<OStimThread::ReplacedActorInfo> oldActors;
                if (!g_thread.replaceAllActors(specs, nextNode, oldActors)) {
                    for (Ped p : newlySpawned) {
                        forgetSavedWardrobe(p);
                        if (nat::doesEntityExist(p)) nat::deletePed(&p);
                    }
                    setBanner(i18n::tr(i18n::Str::MsgCharSpawnErr), 3200ULL, true);
                } else {
                    for (const auto& sp : specs) {
                        refreshRecentAnatomy(sp.ped);
                    }
                    for (const auto& old : oldActors) {
                        if (old.wasPlayer) {
                            hidePlayerAtSceneCenter(old.ped, old.savedPos, old.savedHeading);
                        } else if (!old.spawnedByOStim && nat::doesEntityExist(old.ped)) {
                            trackHiddenSceneNpc(old.ped);
                        }
                    }
                    char msg[160];
                    std::snprintf(msg, sizeof(msg),
                                  ru ? "Применён пресет состава: %s" : "Applied cast preset: %s",
                                  pr->name.c_str());
                    setBanner(msg, 3000ULL, true);
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::RENAME_CAST_PRESET: {
                if (cmd.intValue >= 0 && g_castPresets.rename(static_cast<size_t>(cmd.intValue), cmd.strArg)) {
                    const SceneCastPreset* pr = g_castPresets.get(static_cast<size_t>(cmd.intValue));
                    const bool ru = (i18n::getLang() == i18n::Lang::RU);
                    char msg[160];
                    std::snprintf(msg, sizeof(msg),
                                  ru ? "Пресет переименован: %s" : "Cast preset renamed: %s",
                                  pr ? pr->name.c_str() : cmd.strArg.c_str());
                    setBanner(msg, 2800ULL, false);
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            case ui::UiCommandType::DELETE_CAST_PRESET: {
                if (cmd.intValue >= 0) {
                    const SceneCastPreset* pr = g_castPresets.get(static_cast<size_t>(cmd.intValue));
                    if (pr) {
                        const std::string delName = pr->name;
                        if (g_castPresets.remove(static_cast<size_t>(cmd.intValue))) {
                            const bool ru = (i18n::getLang() == i18n::Lang::RU);
                            char msg[160];
                            std::snprintf(msg, sizeof(msg),
                                          ru ? "Пресет удалён: %s" : "Cast preset deleted: %s",
                                          delName.c_str());
                            setBanner(msg, 2800ULL, false);
                        }
                    }
                }
                publishUiViewState();
                g_viewDirty = false;
                break;
            }

            // ---- Block 5: Living World Commands ----
            case ui::UiCommandType::SPAWN_BG_SCENE: {
                if (!ensurePoseHookReady()) {
                    setBanner(i18n::tr(i18n::Str::MsgPoseHookErr), 3000ULL, true);
                    break;
                }
                std::vector<Ped> excluded;
                if (g_thread.isActive()) {
                    for (const auto& a : g_thread.actors()) excluded.push_back(a.ped);
                }
                std::string reason;
                const bool ok = g_multiThread.spawnNearbyBgScene(
                    nat::playerPedId(),
                    g_thread.isActive() ? g_thread.actorCount() : 0,
                    excluded, g_graph, g_alignDB,
                    [](uint8_t grp) { return makeThreadCallbacks(grp); },
                    &reason);
                const bool ru = (i18n::getLang() == i18n::Lang::RU);
                if (ok) {
                    setBanner(ru ? "Запущена фоновая NPC-сцена" : "Background NPC scene spawned", 2800ULL, true);
                } else {
                    setBanner(reason.empty() ? (ru ? "Не удалось запустить фоновую сцену" : "Could not spawn bg scene") : reason,
                              3000ULL, true);
                }
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::JOIN_BG_SCENE: {
                BgJoinPayload payload{};
                if (!g_multiThread.prepareJoinBgThread(cmd.intValue, payload)) {
                    setBanner((i18n::getLang() == i18n::Lang::RU) ? "Фоновая сцена уже завершена" : "Background scene no longer active",
                              2500ULL, false);
                    g_viewDirty = true;
                    break;
                }
                if (g_thread.isActive()) {
                    stopActiveScene(false);
                }
                const Ped playerPed = nat::playerPedId();
                std::vector<Ped> peds;
                if (safety::isAdultLivingHumanPed(playerPed)) {
                    peds.push_back(playerPed);
                }
                for (const Ped& p : payload.actors) {
                    if (static_cast<int>(peds.size()) < skel::kMaxActors && safety::isAdultLivingHumanPed(p)) {
                        peds.push_back(p);
                    }
                }
                if (payload.furniture.valid) {
                    g_selectedFurniture    = payload.furniture;
                    g_hasSelectedFurniture = true;
                }
                if (startSceneWithPeds(std::move(peds), nullptr, false)) {
                    setBanner((i18n::getLang() == i18n::Lang::RU) ? "Вы присоединились к сцене NPC!" : "Joined NPC scene!",
                              3000ULL, true);
                }
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::STOP_BG_SCENE:
                g_multiThread.stopThread(cmd.intValue, g_cfg.redressOnEnd);
                setBanner((i18n::getLang() == i18n::Lang::RU) ? "Фоновая сцена остановлена" : "Background scene stopped",
                          2200ULL, false);
                g_viewDirty = true;
                break;

            case ui::UiCommandType::STOP_ALL_BG_SCENES:
                g_multiThread.stopAll(g_cfg.redressOnEnd);
                setBanner((i18n::getLang() == i18n::Lang::RU) ? "Все фоновые сцены остановлены" : "All background scenes stopped",
                          2400ULL, false);
                g_viewDirty = true;
                break;

            case ui::UiCommandType::TOGGLE_PRIVATE_MODE:
                g_cfg.privateMode = !g_cfg.privateMode;
                if (g_cfg.privateMode) {
                    g_social.clearAll();
                }
                g_cfg.saveToIni();
                setBanner(g_cfg.privateMode
                              ? ((i18n::getLang() == i18n::Lang::RU) ? "Приватный режим ВКЛ (прохожие игнорируют)" : "Private Mode ON (Bystanders ignored)")
                              : ((i18n::getLang() == i18n::Lang::RU) ? "Приватный режим ВЫКЛ (реакции активны)" : "Private Mode OFF (Bystanders react)"),
                          2800ULL, true);
                g_viewDirty = true;
                break;

            case ui::UiCommandType::ROMANCE_FLIRT: {
                refreshNearestAdultNpc(g_cfg.npcSearchRadius);
                if (!g_hasNearestNpc || !nat::doesEntityExist(g_nearestNpc)) {
                    setBanner((i18n::getLang() == i18n::Lang::RU) ? "Нет взрослого NPC рядом" : "No adult NPC nearby", 2500ULL, false);
                    break;
                }
                const std::string key  = makeNpcKeyForPed(g_nearestNpc);
                const std::string name = makeNpcDisplayName(g_nearestNpcFemale);
                const auto res = g_romance.flirt(key, name, g_nearestNpcFemale);
                g_romance.saveIfDirty();
                setBanner(res.message, 3000ULL, true);
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::ROMANCE_GIFT: {
                refreshNearestAdultNpc(g_cfg.npcSearchRadius);
                if (!g_hasNearestNpc || !nat::doesEntityExist(g_nearestNpc)) {
                    setBanner((i18n::getLang() == i18n::Lang::RU) ? "Нет взрослого NPC рядом" : "No adult NPC nearby", 2500ULL, false);
                    break;
                }
                const std::string key  = makeNpcKeyForPed(g_nearestNpc);
                const std::string name = makeNpcDisplayName(g_nearestNpcFemale);
                const auto res = g_romance.giveGift(key, name, g_nearestNpcFemale);
                g_romance.saveIfDirty();
                setBanner(res.message, 3000ULL, true);
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::ROMANCE_INVITE: {
                if (g_thread.isActive()) break;
                refreshNearestAdultNpc(g_cfg.npcSearchRadius);
                const Ped playerPed = nat::playerPedId();
                if (!g_hasNearestNpc || !safety::isAdultLivingHumanPed(g_nearestNpc) || !safety::isAdultLivingHumanPed(playerPed)) {
                    setBanner((i18n::getLang() == i18n::Lang::RU) ? "Нет взрослого NPC рядом" : "No adult NPC nearby", 2500ULL, false);
                    break;
                }
                const std::string key  = makeNpcKeyForPed(g_nearestNpc);
                const std::string name = makeNpcDisplayName(g_nearestNpcFemale);
                const auto res = g_romance.evaluateRomanticInvite(key, name, g_nearestNpcFemale, !g_cfg.enableRomanceSystem);
                setBanner(res.message, 3000ULL, true);
                if (res.accepted) {
                    applyPreferredLocationFurniture(static_cast<ServiceLocationPref>(std::clamp(cmd.intValue, 0, 2)), playerPed);
                    startSceneWithPeds({playerPed, g_nearestNpc}, nullptr, false);
                }
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::SERVICE_HIRE_NPC: {
                if (g_thread.isActive()) break;
                if (!g_cfg.enableEconomyServices) {
                    setBanner((i18n::getLang() == i18n::Lang::RU) ? "Экономика услуг отключена в настройках" : "Escort economy disabled in Settings", 2600ULL, false);
                    break;
                }
                refreshNearestAdultNpc(g_cfg.npcSearchRadius);
                const Ped playerPed = nat::playerPedId();
                if (!g_hasNearestNpc || !safety::isAdultLivingHumanPed(g_nearestNpc) || !safety::isAdultLivingHumanPed(playerPed)) {
                    setBanner((i18n::getLang() == i18n::Lang::RU) ? "Нет взрослого NPC рядом" : "No adult NPC nearby", 2500ULL, false);
                    break;
                }
                const auto locPref     = static_cast<ServiceLocationPref>(std::clamp(cmd.intValue, 0, 2));
                const std::string key  = makeNpcKeyForPed(g_nearestNpc);
                const std::string name = makeNpcDisplayName(g_nearestNpcFemale);
                const auto res = g_romance.startHireContract(key, name, g_nearestNpcFemale, locPref);
                setBanner(res.message, 3200ULL, true);
                if (res.accepted) {
                    applyPreferredLocationFurniture(locPref, playerPed);
                    if (!startSceneWithPeds({playerPed, g_nearestNpc}, nullptr, false)) {
                        g_romance.cancelActiveContract();
                    }
                    g_romance.saveIfDirty();
                }
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::SERVICE_WORK_ESCORT: {
                if (g_thread.isActive()) break;
                if (!g_cfg.enableEconomyServices) {
                    setBanner((i18n::getLang() == i18n::Lang::RU) ? "Экономика услуг отключена в настройках" : "Escort economy disabled in Settings", 2600ULL, false);
                    break;
                }
                refreshNearestAdultNpc(g_cfg.npcSearchRadius);
                const Ped playerPed = nat::playerPedId();
                if (!g_hasNearestNpc || !safety::isAdultLivingHumanPed(g_nearestNpc) || !safety::isAdultLivingHumanPed(playerPed)) {
                    setBanner((i18n::getLang() == i18n::Lang::RU) ? "Нет взрослого NPC рядом" : "No adult NPC nearby", 2500ULL, false);
                    break;
                }
                const auto locPref     = static_cast<ServiceLocationPref>(std::clamp(cmd.intValue, 0, 2));
                const std::string key  = makeNpcKeyForPed(g_nearestNpc);
                const std::string name = makeNpcDisplayName(g_nearestNpcFemale);
                const auto res = g_romance.startWorkContract(key, name, g_nearestNpcFemale, locPref);
                setBanner(res.message, 3200ULL, true);
                if (res.accepted) {
                    applyPreferredLocationFurniture(locPref, playerPed);
                    if (!startSceneWithPeds({playerPed, g_nearestNpc}, nullptr, false)) {
                        g_romance.cancelActiveContract();
                    }
                    g_romance.saveIfDirty();
                }
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::TOGGLE_ACTOR_STRAPON: {
                if (!g_thread.isActive()) break;
                const auto& acts = g_thread.actors();
                if (cmd.intValue < 0 || cmd.intValue >= static_cast<int>(acts.size())) break;
                const bool on = g_equipProps.toggleManualStrapon(
                    acts[static_cast<size_t>(cmd.intValue)].ped, cmd.intValue,
                    [](Ped p, bool active) { g_skelMgr.setActorStraponActive(p, active); });
                const bool ru = (i18n::getLang() == i18n::Lang::RU);
                char msg[96];
                std::snprintf(msg, sizeof(msg),
                              ru ? "Страпон Актёр %d: %s" : "Strapon Actor %d: %s",
                              cmd.intValue + 1, on ? "ON" : "OFF");
                setBanner(msg, 2400ULL, false);
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::EQUIP_SCENE_PROP: {
                if (!g_thread.isActive()) break;
                const auto& acts = g_thread.actors();
                const int slot = std::clamp(cmd.intValue2, 0, std::max(0, static_cast<int>(acts.size()) - 1));
                if (acts.empty()) break;
                const auto kind = static_cast<ScenePropKind>(std::clamp(cmd.intValue, 0, 5));
                g_equipProps.equipProp(acts[static_cast<size_t>(slot)].ped, slot, kind, true,
                                       [](Ped p, bool active) { g_skelMgr.setActorStraponActive(p, active); });
                setBanner((i18n::getLang() == i18n::Lang::RU) ? "Аксессуар экипирован" : "Scene prop equipped", 2200ULL, false);
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::CLEAR_SCENE_PROPS:
                g_equipProps.clearAll([](Ped p, bool active) { g_skelMgr.setActorStraponActive(p, active); });
                setBanner((i18n::getLang() == i18n::Lang::RU) ? "Все аксессуары сняты" : "Cleared all scene props", 2200ULL, false);
                g_viewDirty = true;
                break;

            case ui::UiCommandType::TAKE_ARCHIVE_SCREENSHOT: {
                const std::string tag = (g_thread.isActive() && g_thread.currentNode())
                                            ? g_thread.currentNode()->id
                                            : std::string("memory");
                std::string shotPath;
                const std::string baseDir = !g_cfg.dataDir.empty() ? g_cfg.dataDir : g_dllDir;
                if (g_archive.captureMemoryScreenshot(baseDir, tag, shotPath)) {
                    g_lastEncounterShotPath = shotPath;
                    g_archive.saveIfDirty();
                    setBanner((i18n::getLang() == i18n::Lang::RU) ? "Скриншот сохранён в архив" : "Memory screenshot saved to archive",
                              2800ULL, true);
                } else {
                    setBanner((i18n::getLang() == i18n::Lang::RU) ? "Не удалось сохранить скриншот" : "Failed to capture screenshot",
                              2800ULL, false);
                }
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::SKIP_AFTERCARE:
                if (g_aftercare.isActive()) {
                    g_aftercare.skip();
                    stopActiveScene(g_cfg.redressOnEnd);
                }
                break;

            case ui::UiCommandType::TOGGLE_PHOTOMODE:
                togglePhotoModeFreeze();
                break;

            case ui::UiCommandType::PHOTO_STEP_FRAME:
                if (g_thread.isActive() && g_photoMode.isFrozen()) {
                    const float stepSec = std::clamp(cmd.floatArg, -0.5f, 0.5f);
                    g_skelMgr.stepAllActorsClipTime(stepSec);
                    g_thread.stepPausedTime(stepSec);
                    char msg[96];
                    const bool ru = (i18n::getLang() == i18n::Lang::RU);
                    std::snprintf(msg, sizeof(msg),
                                  ru ? "Шаг кадра: %+.2f с" : "Frame step: %+.2fs", stepSec);
                    setBanner(msg, 1200ULL, false);
                }
                break;

            case ui::UiCommandType::PHOTO_ADJUST_ROLL: {
                if (g_freeCam.isActive()) {
                    if (cmd.boolValue) {
                        if (cam_hook::isInstalled()) {
                            cam_hook::g_camHook.fcRollReset.store(true, std::memory_order_relaxed);
                        }
                        g_freeCam.resetRoll();
                    } else {
                        if (cam_hook::isInstalled()) {
                            const int centi = static_cast<int>(std::lround(cmd.floatArg * 100.0f));
                            cam_hook::g_camHook.fcRollDeltaCenti.fetch_add(centi, std::memory_order_relaxed);
                        }
                        g_freeCam.adjustRollDeg(cmd.floatArg);
                    }
                    char rb[64];
                    const bool ru = (i18n::getLang() == i18n::Lang::RU);
                    std::snprintf(rb, sizeof(rb),
                                  ru ? "Крен камеры: %+.0f°" : "Camera Roll: %+.0f°", g_freeCam.getRollDeg());
                    setBanner(rb, 1300ULL, false);
                } else {
                    const bool ru = (i18n::getLang() == i18n::Lang::RU);
                    setBanner(ru ? "Включите Стоп-кадр или FreeCam для крена камеры"
                                 : "Enable Freeze-Frame or FreeCam to adjust roll",
                              2200ULL, false);
                }
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::PHOTO_SET_DOF: {
                switch (cmd.subArg) {
                    case 0: g_photoMode.setDofEnabled(!g_photoMode.dofEnabled()); break;
                    case 1: g_photoMode.setDofAutoFocus(!g_photoMode.dofAutoFocus()); break;
                    case 2:
                        g_photoMode.setDofAutoFocus(false);
                        g_photoMode.setDofManualDist(g_photoMode.dofManualDist() + cmd.floatArg);
                        break;
                    case 3:
                        g_photoMode.setDofStrength(g_photoMode.dofStrength() + cmd.floatArg);
                        break;
                    case 4:
                        g_photoMode.setDofDirectorEnabled(!g_photoMode.dofDirectorEnabled());
                        break;
                    default: break;
                }
                g_photoMode.writeToConfig(g_cfg);
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::PHOTO_SET_FACIAL: {
                if (cmd.subArg == -99) {
                    g_photoMode.clearAllExprOverrides();
                } else {
                    g_photoMode.stepActorExpr(cmd.intArg, cmd.subArg);
                }
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::PHOTO_RESET_ALL: {
                if (cam_hook::isInstalled()) {
                    cam_hook::g_camHook.fcRollReset.store(true, std::memory_order_relaxed);
                }
                g_freeCam.resetRoll();
                g_photoMode.clearAllExprOverrides();
                const bool ru = (i18n::getLang() == i18n::Lang::RU);
                setBanner(ru ? "Крен и мимика сброшены" : "Roll & facial overrides reset", 1800ULL, false);
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::LIGHT_SET_AUTO: {
                const bool ru = (i18n::getLang() == i18n::Lang::RU);
                switch (cmd.subArg) {
                    case 0: {
                        const int n = static_cast<int>(light_math::AutoLightMode::COUNT);
                        const int cur = static_cast<int>(g_lighting.mode());
                        const int delta = (cmd.intArg != 0) ? cmd.intArg : +1;
                        const auto next = static_cast<light_math::AutoLightMode>((cur + delta + n) % n);
                        g_lighting.setMode(next);
                        const char* lbl = (next == light_math::AutoLightMode::Off)
                                              ? (ru ? "Автосвет: ВЫКЛ" : "AutoLight: OFF")
                                              : (next == light_math::AutoLightMode::Auto
                                                     ? (ru ? "Автосвет: АВТО (Ночь/Интерьер)" : "AutoLight: AUTO (Night/Interior)")
                                                     : (ru ? "Автосвет: ВСЕГДА ВКЛ" : "AutoLight: ALWAYS ON"));
                        setBanner(lbl, 2000ULL, false);
                        break;
                    }
                    case 1:
                        g_lighting.stepPreset(cmd.intArg != 0 ? cmd.intArg : +1);
                        break;
                    case 2:
                        g_lighting.setIntensity(g_lighting.intensity() + cmd.floatArg);
                        break;
                    case 3:
                        g_lighting.setRange(g_lighting.range() + cmd.floatArg);
                        break;
                    case 4:
                        g_lighting.setRimStrength(g_lighting.rimStrength() + cmd.floatArg);
                        break;
                    case 5:
                        g_lighting.setCrotchFill(!g_lighting.crotchFill());
                        break;
                    default: break;
                }
                g_lighting.writeToConfig(g_cfg);
                g_viewDirty = true;
                break;
            }

            case ui::UiCommandType::LIGHT_CUSTOM_OP: {
                const int slot = std::clamp(cmd.intArg, 0, SceneLighting::kMaxCustomLights - 1);
                const bool ru = (i18n::getLang() == i18n::Lang::RU);
                switch (cmd.subArg) {
                    case 0:
                        g_lighting.toggleCustomLight(slot);
                        break;
                    case 1: {
                        const Vector3 cp = g_freeCam.isActive() ? g_freeCam.getCamPos() : nat::getFinalRenderedCamCoord();
                        g_lighting.placeCustomLightAt(slot, cp);
                        char lb[96];
                        std::snprintf(lb, sizeof(lb),
                                      ru ? "Лампа #%d установлена у камеры" : "Light #%d placed at camera",
                                      slot + 1);
                        setBanner(lb, 1800ULL, false);
                        break;
                    }
                    case 2: {
                        g_lighting.snapCustomLightToFace(slot, buildCineShotContext(), -1);
                        char lb[96];
                        std::snprintf(lb, sizeof(lb),
                                      ru ? "Лампа #%d привязана к лицу" : "Light #%d snapped to face",
                                      slot + 1);
                        setBanner(lb, 1800ULL, false);
                        break;
                    }
                    case 3: {
                        g_lighting.snapCustomLightToCenter(slot, buildCineShotContext());
                        char lb[96];
                        std::snprintf(lb, sizeof(lb),
                                      ru ? "Лампа #%d установлена в центре сцены" : "Light #%d snapped to scene center",
                                      slot + 1);
                        setBanner(lb, 1800ULL, false);
                        break;
                    }
                    case 4: {
                        auto& cl = g_lighting.customLightMut(slot);
                        const int n = static_cast<int>(light_math::LightColorPreset::COUNT);
                        const int d = (cmd.intValue != 0) ? cmd.intValue : +1;
                        cl.preset = static_cast<light_math::LightColorPreset>((static_cast<int>(cl.preset) + d + n) % n);
                        break;
                    }
                    case 5: {
                        auto& cl = g_lighting.customLightMut(slot);
                        cl.intensity = std::clamp(cl.intensity + cmd.floatArg, 0.2f, 5.0f);
                        break;
                    }
                    case 6: {
                        auto& cl = g_lighting.customLightMut(slot);
                        cl.range = std::clamp(cl.range + cmd.floatArg, 1.5f, 14.0f);
                        break;
                    }
                    case 7:
                        g_lighting.resetCustomLights();
                        setBanner(ru ? "Студийные лампы сброшены" : "Custom studio lights reset", 1800ULL, false);
                        break;
                    default: break;
                }
                g_viewDirty = true;
                break;
            }

            default:
                break;
        }
    }
}

// ============================================================================
//  Build & Push Decoupled UiViewState Snapshot
// ============================================================================
static void publishUiViewState() {
    ui::UiViewState v{};
    v.dataDir          = g_cfg.dataDir;
    v.engineReady      = g_engineReady;
    v.poseHookActive   = g_poseHookInstalled;
    v.loadedSceneCount = static_cast<int>(g_graph.playableSceneCount());

    v.hasNearestNpc       = g_hasNearestNpc;
    v.nearestNpcDist      = g_nearestNpcDist;
    v.nearestNpcFemale    = g_nearestNpcFemale;
    v.nearestNpcName      = g_hasNearestNpc
                                ? i18n::tr(g_nearestNpcFemale ? i18n::Str::GenderFemale : i18n::Str::GenderMale)
                                : "";
    v.nearbyAdultNpcCount = g_nearbyAdultNpcCount;

    v.freeCamActive    = g_freeCam.isActive();
    v.cinematicCamMode = static_cast<int>(g_cineCam.mode());
    v.cinematicPovIdx  = g_cineCam.povActorIdx();
    v.cinematicShotTag = g_cineCam.currentShotLabel();
    v.edgingActive     = g_cfg.enableEdging;
    v.hudVisible       = g_hudVisible.load(std::memory_order_relaxed);

    // Block 2: PhotoMode & Studio Lighting live telemetry for UI overlay
    v.photoFrozen          = g_photoMode.isFrozen();
    v.cameraRollDeg        = g_freeCam.isActive() ? g_freeCam.getRollDeg() : 0.0f;
    v.dofEnabled           = g_photoMode.dofEnabled();
    v.dofAutoFocus         = g_photoMode.dofAutoFocus();
    v.dofFocusDist         = g_photoMode.lastFocusDist();
    v.dofManualDist        = g_photoMode.dofManualDist();
    v.dofStrength          = g_photoMode.dofStrength();
    v.dofDirectorEnabled   = g_photoMode.dofDirectorEnabled();
    for (int i = 0; i < 8; ++i) {
        v.actorFacialPreset[i] = static_cast<int>(g_photoMode.actorExpr(i));
    }
    v.autoLightMode        = static_cast<int>(g_lighting.mode());
    v.autoLightPreset      = static_cast<int>(g_lighting.preset());
    v.autoLightIntensity   = g_lighting.intensity();
    v.autoLightRange       = g_lighting.range();
    v.autoLightRimStrength = g_lighting.rimStrength();
    v.autoLightCrotchFill  = g_lighting.crotchFill();
    v.autoLightDarkness    = g_lighting.smoothedDarkness();
    v.autoLightInterior    = g_lighting.lastInterior();
    v.autoLightHour        = g_lighting.lastHour();
    v.activeLightCount     = g_lighting.activeLightCount();
    for (int i = 0; i < 3; ++i) {
        const auto& cl = g_lighting.customLight(i);
        v.customLights[i].enabled   = cl.enabled;
        v.customLights[i].preset    = static_cast<int>(cl.preset);
        v.customLights[i].intensity = cl.intensity;
        v.customLights[i].range     = cl.range;
    }

    v.settings         = g_cfg;
    v.keyHints         = ui::KeyHintLabels::fromConfig(g_cfg);
    v.allScenes        = g_sceneCatalog;
    v.availablePacks   = g_availablePacks;

    v.rememberAppearance = g_cfg.rememberAppearance;
    v.defaultFemale      = g_cfg.defaultFemale;
    v.defaultMale        = g_cfg.defaultMale;
    v.appearancePresets  = g_appearancePresets.presets();

    v.playerHiddenForScene = g_playerHiddenForScene;
    v.savedChars.reserve(g_savedChars.count());
    for (const SavedCharacter& sc : g_savedChars.entries()) {
        ui::UiViewState::SavedCharSummary sum{};
        sum.name        = sc.name;
        sum.isFemale    = sc.isFemale;
        sum.isVicePeds  = vicepeds::isCustomModel(sc.modelKey);
        sum.pieceCount  = static_cast<int>(sc.pieces.size());
        sum.pubicStyle  = sc.isFemale ? sc.femaleApp.pubicStyle : sc.maleApp.pubicStyle;
        sum.areolaStyle = sc.isFemale ? sc.femaleApp.areolaStyle : -1;
        v.savedChars.push_back(std::move(sum));
    }

    v.castPresets.reserve(g_castPresets.count());
    for (const SceneCastPreset& pr : g_castPresets.presets()) {
        ui::UiViewState::CastPresetSummary csum{};
        csum.name       = pr.name;
        csum.actorCount = static_cast<int>(pr.actors.size());
        for (size_t ai = 0; ai < pr.actors.size(); ++ai) {
            if (ai > 0) csum.actorsDesc += ", ";
            csum.actorsDesc += pr.actors[ai].name;
            csum.actorsDesc += " (";
            csum.actorsDesc += i18n::tr(pr.actors[ai].isFemale ? i18n::Str::GenderShortF : i18n::Str::GenderShortM);
            csum.actorsDesc += ")";
        }
        v.castPresets.push_back(std::move(csum));
    }

    v.statusBanner        = g_statusBanner;
    v.statusBannerUntilMs = g_statusBannerUntilMs;

    // Populate nearby furniture (skipping index 0 = Ground because FURNITURE_MENU adds Ground as Row 0)
    for (size_t i = 0; i < g_scannedFurniture.size(); ++i) {
        const FurnitureSpot& fs = g_scannedFurniture[i];
        if (!fs.valid || fs.type == "none") continue;
        ui::FurnitureSpotView fv{};
        fv.spotIndex      = static_cast<int>(i);
        fv.type           = fs.type;
        fv.label          = translateFurnitureTypeLoc(fs.type);
        fv.distanceMeters = fs.dist;
        v.nearbyFurniture.push_back(std::move(fv));
    }

    const ThreadSnapshot snap = g_thread.getSnapshot();
    v.sceneActive = snap.active;
    if (!snap.active) {
        readBodyMorphs(nat::playerPedId(), v.playerBodyMorphs);
    }
    if (snap.active) {
        v.sceneId         = snap.sceneId;
        v.sceneTitle      = snap.sceneName;
        v.furnitureLabel  = translateFurnitureTypeLoc(snap.furnitureType);
        v.actorCount      = static_cast<int>(snap.actors.size());
        v.speedIndex      = snap.speedIndex;
        v.speedCount      = snap.speedCount;
        v.rolePermIndex   = snap.rolePermIndex;
        v.rolePermTotal   = snap.rolePermTotal;
        v.speedMultiplier = snap.playbackSpeed;
        v.autoModeActive  = snap.autoMode;
        {
            float rx = 1.0f, ry = 0.0f, fx = 0.0f, fy = 1.0f;
            getActiveCamHorizontalBasis(rx, ry, fx, fy);
            v.sceneShiftX   = snap.sceneShiftWorld.x * rx + snap.sceneShiftWorld.y * ry;
            v.sceneShiftY   = snap.sceneShiftWorld.x * fx + snap.sceneShiftWorld.y * fy;
            v.sceneShiftZ   = snap.sceneShiftWorld.z;
            v.sceneShiftRot = snap.sceneShiftRotDeg;
        }

        bool anyUndressed = false;
        v.actors.reserve(snap.actors.size());
        v.alignSlots.reserve(snap.actors.size());
        for (size_t i = 0; i < snap.actors.size(); ++i) {
            const ActorSnapshot& as = snap.actors[i];
            if (as.undressed) anyUndressed = true;

            ui::ActorHudView hv{};
            hv.slotIndex   = static_cast<int>(i);
            hv.label       = as.name + " (" +
                             i18n::tr(as.isFemale ? i18n::Str::GenderShortF : i18n::Str::GenderShortM) + ")";
            hv.isPlayer    = as.isPlayer;
            hv.isFemale    = as.isFemale;
            hv.excitement  = as.excitement;
            hv.isClimaxing = as.isClimaxing;
            hv.isAfterglow = as.isAfterglow;
            hv.isUndressed = as.undressed;
            hv.femaleApp   = as.femaleApp;
            hv.maleApp     = as.maleApp;
            if (i < g_thread.actors().size()) {
                readBodyMorphs(g_thread.actors()[i].ped, hv.bodyMorphs);
                skel::setActorBreastLift(static_cast<int>(i), hv.bodyMorphs[kBreastLiftChannelIdx]);
            }
            v.actors.push_back(std::move(hv));

            ui::AlignSlotView av{};
            av.label    = std::string(i18n::tr(i18n::Str::ActorLabel)) + " " +
                          std::to_string(i) + " (" + as.name + ")";
            av.offsetX  = as.align.x;
            av.offsetY  = as.align.y;
            av.offsetZ  = as.align.z;
            av.rotation = as.align.rotDeg;
            av.scale    = as.align.scale;
            av.sosBend  = as.effectiveSosBend;
            v.alignSlots.push_back(std::move(av));
        }
        v.actorsUndressed = anyUndressed;

        v.navItems.reserve(snap.navigations.size());
        for (const NavSnapshot& ns : snap.navigations) {
            if (!ns.hasAnimation) continue;
            ui::NavItemView nv{};
            nv.destinationId = ns.destination;
            nv.label         = ns.label;
            nv.iconPath      = ns.icon;
            nv.isTransition  = false;
            v.navItems.push_back(std::move(nv));
        }
    }

    // ---- Block 5: Living World Snapshot ----
    const Ped curPlayer = nat::playerPedId();
    const Vector3 pPos = nat::doesEntityExist(curPlayer) ? nat::getEntityCoords(curPlayer) : Vector3{};
    const auto bgSums = g_multiThread.buildSummaries(pPos);
    v.bgThreads.reserve(bgSums.size());
    for (const auto& bs : bgSums) {
        ui::UiViewState::BgThreadView bv{};
        bv.index          = bs.index;
        bv.sceneName      = bs.sceneName;
        bv.furnitureLabel = bs.furnitureLabel;
        bv.actorCount     = bs.actorCount;
        bv.distMeters     = bs.distFromPlayer;
        v.bgThreads.push_back(std::move(bv));
    }

    const auto& soc = g_social.status();
    v.socialIsPublic    = soc.isPublicSpot;
    v.socialWatching    = soc.watchingCount;
    v.socialFilming     = soc.filmingCount;
    v.socialFleeing     = soc.fleeingCount;
    v.socialWantedStars = soc.wantedLevelApplied;

    const auto acSnap = g_aftercare.snapshot();
    v.aftercareActive       = acSnap.active;
    v.aftercareModeLabel    = AftercareEngine::modeLabel(acSnap.resolvedMode);
    v.aftercareRemainingSec = acSnap.active ? std::max(0.0f, acSnap.durationSec - acSnap.elapsedSec) : 0.0f;

    v.walletCash         = g_romance.walletCash();
    v.totalEarned        = g_romance.totalEarned();
    v.totalSpent         = g_romance.totalSpent();
    v.contractsCompleted = g_romance.contractsCompleted();
    if (g_hasNearestNpc && nat::doesEntityExist(g_nearestNpc)) {
        const std::string key = makeNpcKeyForPed(g_nearestNpc);
        if (const NpcRelationship* rel = g_romance.find(key)) {
            v.nearestNpcAffinity   = rel->affinity;
            v.nearestNpcTier       = NpcRelationship::tierName(rel->tier());
            v.nearestNpcEncounters = rel->encounters;
        } else {
            v.nearestNpcAffinity   = 0;
            v.nearestNpcTier       = NpcRelationship::tierName(RelationshipTier::Stranger);
            v.nearestNpcEncounters = 0;
        }
        v.nearestNpcHirePrice = g_romance.quoteHirePrice(key, ServiceLocationPref::CurrentSpot);
        v.nearestNpcEscortPay = g_romance.quoteEscortPayout(key, ServiceLocationPref::CurrentSpot);
    } else {
        v.nearestNpcTier = "-";
    }
    if (g_romance.hasActiveContract()) {
        const auto& c = g_romance.activeContract();
        char cbuf[96];
        std::snprintf(cbuf, sizeof(cbuf), "%s: %s ($%d)",
                      (c.type == ActiveContractType::HireNpc) ? "Hire" : "Escort",
                      c.npcName.c_str(), c.agreedCash);
        v.activeContractLabel = cbuf;
    }

    const ArchiveSummary arch = g_archive.buildSummary(6);
    v.archiveTotalScenes   = arch.totalScenes;
    v.archiveTotalClimaxes = arch.totalClimaxes;
    v.archiveTotalMinutes  = arch.totalDurationSec / 60;
    v.archiveShotsCaptured = arch.screenshotsCaptured;
    v.archiveFavScene      = arch.favoriteScene;
    v.archiveFavFurniture  = arch.favoriteFurniture;
    v.archiveFavPartner    = arch.favoritePartner;
    v.archiveRecentDiary.reserve(arch.recentDiary.size());
    for (const auto& de : arch.recentDiary) {
        ui::UiViewState::DiaryRowView dr{};
        dr.timestamp     = de.timestamp;
        dr.partners      = de.partners;
        dr.sceneName     = de.sceneName;
        dr.furnitureType = de.furnitureType;
        dr.durationSec   = de.durationSec;
        dr.climaxes      = de.climaxes;
        v.archiveRecentDiary.push_back(std::move(dr));
    }

    v.equippedPropsSummary = g_equipProps.buildEquippedSummary();
    uint32_t sMask = 0;
    for (int i = 0; i < 8; ++i) {
        if (g_equipProps.isStraponActiveForSlot(i)) sMask |= (1u << i);
    }
    v.actorStraponMask = sMask;
    v.sceneOnVehicle   = g_thread.isActive() && g_thread.furniture().isVehicle;

    g_ui.setViewState(std::move(v));
}

// ============================================================================
//  Keyboard Handler (ViceHook script thread callback)
// ============================================================================
// Nav keys that should auto-repeat (scroll) while held in a menu.
static inline bool isRepeatableNavKey(DWORD vk) {
    return vk == VK_UP || vk == VK_DOWN || vk == VK_LEFT || vk == VK_RIGHT ||
           vk == VK_PRIOR || vk == VK_NEXT;
}

static inline bool isRepeatableSearchTypingKey(DWORD vk) {
    return vk == VK_BACK || vk == VK_UP || vk == VK_DOWN || vk == VK_PRIOR || vk == VK_NEXT;
}

// Drives our own accelerated menu auto-repeat. Called every frame from uiScriptMain while a menu is open.
// Not a RAGE native call (GetAsyncKeyState + UI-state only), so it is safe on the render fiber.
static void pollNavAutoRepeat() {
    const DWORD rk = g_navRepeatKey.load(std::memory_order_relaxed);
    if (rk == 0) return;
    if (!g_ui.isMenuOpen()) { g_navRepeatKey.store(0, std::memory_order_relaxed); return; }
    // Never repeat Backspace once text input mode has ended (prevents accidental menu close).
    if (rk == VK_BACK && !g_ui.isTextInputActive()) {
        g_navRepeatKey.store(0, std::memory_order_relaxed);
        return;
    }
    // Key released (or we missed the key-up edge): stop repeating.
    if ((GetAsyncKeyState(static_cast<int>(rk)) & 0x8000) == 0) {
        g_navRepeatKey.store(0, std::memory_order_relaxed);
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (now < g_navRepeatNextMs.load(std::memory_order_relaxed)) return;

    g_ui.handleMenuKey(rk, false);

    // Accelerate: longer hold -> faster scrolling (initial delay already elapsed when we got here).
    const ULONGLONG held = now - g_navRepeatStartMs.load(std::memory_order_relaxed);
    const ULONGLONG iv   = (rk == VK_BACK)
                               ? ((held < 500ULL) ? 75ULL : 42ULL)
                               : ((held < 550ULL) ? 95ULL : (held < 1400ULL) ? 55ULL : 28ULL);
    g_navRepeatNextMs.store(now + iv, std::memory_order_relaxed);
}

#ifdef OSTIM_DIAG
// Ctrl+Shift+F7: step through the parts of the mod, live, while the 3D picture is black.
static void tickDiag(uint64_t nowMs) {
    static const struct { uint32_t off; const char* text; } kSteps[] = {
        {0,             "ТЕСТ 0: всё включено"},
        {diag::kAll,    "ТЕСТ 1: всё выключено"},
        {diag::kBones,  "ТЕСТ 2: выключены кости"},
        {diag::kFrame,  "ТЕСТ 3: выключены копии для волос и одежды"},
        {diag::kHair,   "ТЕСТ 4: выключен пол для волос"},
        {diag::kFace,   "ТЕСТ 5: выключено лицо"},
        {diag::kIk,     "ТЕСТ 6: выключены руки, ноги, прицел"},
        {diag::kCam,    "ТЕСТ 7: выключен режим камеры сцены"},
    };
    static int      step = 0;
    static bool     wasDown = false;
    static uint64_t lastLog = 0;
    const bool down = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) &&
                      (GetAsyncKeyState(VK_F7) & 0x8000);
    const bool pressed = down && !wasDown;
    wasDown = down;
    if (pressed) {
        step = (step + 1) % static_cast<int>(std::size(kSteps));
        const uint32_t m = kSteps[step].off;
        diag::g_off.store(m, std::memory_order_relaxed);
        const bool ik = (m & diag::kIk) == 0;
        skel::g_enablePenetrationAim.store(ik && g_cfg.enablePenetrationAim, std::memory_order_relaxed);
        skel::g_enableContactIK.store(ik && g_cfg.enableContactIK, std::memory_order_relaxed);
        if (g_scriptedSceneCamMode) nat::setScriptedSceneMode((m & diag::kCam) == 0);
        showNotification(kSteps[step].text);
    }
    if (pressed || (g_thread.isActive() && nowMs - lastLog >= 1000)) {
        lastLog = nowMs;
        const Vector3 c = nat::getFinalRenderedCamCoord();
        const Vector3 r = nat::getFinalRenderedCamRot();
        const Vector3 g = nat::getGameplayCamCoord();
        const Vector3 p = nat::getEntityCoords(nat::playerPedId());
        logf("DIAG%s step=%d off=%02X cam=(%.2f,%.2f,%.2f) rot=(%.3f,%.3f,%.3f) fov=%.2f gcam=(%.2f,%.2f,%.2f) player=(%.2f,%.2f,%.2f) scans=%u bad=%u/%u",
             pressed ? " KEY" : "", step, diag::g_off.load(), c.x, c.y, c.z, r.x, r.y, r.z, nat::getFinalRenderedCamFov(),
             g.x, g.y, g.z, p.x, p.y, p.z, diag::g_scans.load(), diag::g_bad[0].count.load(), diag::g_bad[1].count.load());
        for (int w = 0; w < 2; ++w) {
            diag::BadBone& b = diag::g_bad[w];
            if (b.state.load(std::memory_order_acquire) != 2) continue;
            logf("DIAG BADBONE %s actor=%d slot=%d/%d %s q=(%g,%g,%g,%g) t=(%g,%g,%g) s=(%g,%g,%g)", w ? "after" : "before",
                 b.actor, b.slot, b.n, b.space ? "object" : "local", b.v[0], b.v[1], b.v[2], b.v[3], b.v[4], b.v[5], b.v[6],
                 b.v[7], b.v[8], b.v[9]);
            b.state.store(0, std::memory_order_release);
        }
    }
}
#endif

static void onKey(DWORD key, WORD /*repeats*/, BYTE /*scanCode*/, BOOL /*isExtended*/,
                  BOOL isWithAlt, BOOL wasDownBefore, BOOL isUpNow) {
    if (g_stopping.load(std::memory_order_relaxed)) return;

    if (isUpNow && g_navRepeatKey.load(std::memory_order_relaxed) == key) {
        g_navRepeatKey.store(0, std::memory_order_relaxed);
    }

    const bool inScene  = g_sceneActive.load(std::memory_order_relaxed);
    const bool menuOpen = g_ui.isMenuOpen();

    // ---- 0. Active Text-Input Mode (SEARCH_MENU typing or ACTORS_MENU rename: blocks ALL hotkeys) ----
    if (menuOpen && g_ui.isTextInputActive()) {
        if (isUpNow) return;
        const bool rep = g_ui.isSearchTyping() ? isRepeatableSearchTypingKey(key) : (key == VK_BACK);
        if (wasDownBefore) return;  // Swallow OS repeat; rep keys use pollNavAutoRepeat()
        g_ui.handleMenuKey(key, false);
        if (rep && g_ui.isTextInputActive()) {
            const ULONGLONG now = GetTickCount64();
            g_navRepeatKey.store(key, std::memory_order_relaxed);
            g_navRepeatStartMs.store(now, std::memory_order_relaxed);
            g_navRepeatNextMs.store(now + (key == VK_BACK ? 280ULL : 250ULL), std::memory_order_relaxed);
        }
        syncKbFilterMode();
        return;
    }

    const DWORD kMenuStart  = g_keys.menuStart.load(std::memory_order_relaxed);
    const DWORD kEndScene   = g_keys.endScene.load(std::memory_order_relaxed);
    const DWORD kFreeCam    = g_keys.freeCam.load(std::memory_order_relaxed);
    const DWORD kSpeedDown  = g_keys.speedDown.load(std::memory_order_relaxed);
    const DWORD kSpeedUp    = g_keys.speedUp.load(std::memory_order_relaxed);
    const DWORD kAlignMenu  = g_keys.alignMenu.load(std::memory_order_relaxed);
    const DWORD kSearchMenu = g_keys.searchMenu.load(std::memory_order_relaxed);
    const DWORD kAutoMode   = g_keys.autoMode.load(std::memory_order_relaxed);
    const DWORD kPullout      = g_keys.pullout.load(std::memory_order_relaxed);
    const DWORD kToggleHud    = g_keys.toggleHud.load(std::memory_order_relaxed);
    const DWORD kCinematicCam = g_keys.cinematicCam.load(std::memory_order_relaxed);
    const DWORD kHideAllUi    = g_keys.hideAllUi.load(std::memory_order_relaxed);
    const DWORD kPhotoMode    = g_keys.photoMode.load(std::memory_order_relaxed);
    const DWORD kAutoLight    = g_keys.autoLight.load(std::memory_order_relaxed);

    // ---- 0b. Master Hide/Show ALL UI key (default 'H'; works even when a menu is open) ----
    if (!isUpNow && !wasDownBefore && kHideAllUi != 0 && key == kHideAllUi &&
        g_ui.rebindCaptureIndex() < 0) {
        g_ui.toggleAllUiHidden();
        syncKbFilterMode();
        return;
    }

    // ---- 1. Primary Menu / Start / Solo-Hold / RAlt+Dump key (default ';') ----
    if (kMenuStart != 0 && key == kMenuStart) {
        if (isUpNow) {
            const ULONGLONG downTick = g_menuKeyDownTick.exchange(0, std::memory_order_relaxed);
            const bool holdFired     = g_menuKeyHoldFired.exchange(false, std::memory_order_relaxed);
            if (downTick != 0 && !holdFired && !inScene && !g_ui.isMenuOpen()) {
                g_sigOpenStartMenu.store(true, std::memory_order_relaxed);
            }
            return;
        }
        if (wasDownBefore) return;

        // Right Alt + keyMenuStart -> Dump live player skeleton JSON
        const bool rAltDown = (GetAsyncKeyState(VK_RMENU) & 0x8000) != 0;
        if (isWithAlt || rAltDown) {
            g_ui.pushCommand({ui::UiCommandType::DUMP_SKELETON});
            return;
        }

        if (menuOpen || inScene) {
            const bool wasOpen = menuOpen;
            g_ui.toggleMainMenu();
            if (!wasOpen && g_ui.isMenuOpen()) {
                g_needLangRefresh.store(true, std::memory_order_release);
            }
            syncKbFilterMode();
        } else {
            // Start tap-vs-hold timer (1.0s hold -> immediate 1P Solo; release < 1.0s -> Start Menu)
            g_menuKeyHoldFired.store(false, std::memory_order_relaxed);
            g_menuKeyDownTick.store(GetTickCount64(), std::memory_order_relaxed);
        }
        return;
    }

    if (isUpNow) return;

    // ---- 1b. Blind scene-transition navigation while Hide-All-UI is active in a scene ----
    if (!menuOpen && inScene && g_ui.isAllUiHidden()) {
        if (g_ui.handleBlindSceneKey(key, false)) {
            return;
        }
    }

    // ---- 2. Active Menu Navigation (Arrows / Enter / Backspace / Esc / Gamepad) ----
    if (menuOpen) {
        // 2a. Keybind capture: while rebinding, the next fresh key press becomes the new bind.
        const int capIdx = g_ui.rebindCaptureIndex();
        if (capIdx >= 0) {
            if (!wasDownBefore) {
                if (key == VK_ESCAPE) {
                    g_ui.cancelRebindCapture();
                } else {
                    g_ui.applyRebindCapture(key);
                }
            }
            return;  // swallow all keys while capturing a bind
        }

        // 2b. OS auto-repeat of a nav key: swallow it; we generate our own accelerated repeat.
        const bool navRepeatable = isRepeatableNavKey(key);
        if (navRepeatable && wasDownBefore) return;

        if (g_ui.handleMenuKey(key, false)) {
            if (navRepeatable) {
                const ULONGLONG now = GetTickCount64();
                g_navRepeatKey.store(key, std::memory_order_relaxed);
                g_navRepeatStartMs.store(now, std::memory_order_relaxed);
                g_navRepeatNextMs.store(now + 250ULL, std::memory_order_relaxed);  // initial hold delay
            }
            syncKbFilterMode();
            return;
        }
    }

    // ---- 3. In-Scene Hotkeys (STRICTLY active only while a scene is running!) ----
    if (!inScene) return;

    if (kEndScene != 0 && key == kEndScene && !wasDownBefore) {
        g_ui.pushCommand({ui::UiCommandType::END_SCENE});
        return;
    }
    if (kFreeCam != 0 && key == kFreeCam && !wasDownBefore) {
        g_ui.pushCommand({ui::UiCommandType::TOGGLE_FREECAM});
        return;
    }
    if (kCinematicCam != 0 && key == kCinematicCam && !wasDownBefore) {
        const bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
        ui::UiCommand cmd{};
        cmd.type     = ui::UiCommandType::TOGGLE_CINEMATIC_CAM;
        cmd.intValue = shiftDown ? -1 : +1;
        g_ui.pushCommand(std::move(cmd));
        return;
    }
    if (kPhotoMode != 0 && key == kPhotoMode && !wasDownBefore) {
        g_ui.pushCommand({ui::UiCommandType::TOGGLE_PHOTOMODE});
        return;
    }
    if (kAutoLight != 0 && key == kAutoLight && !wasDownBefore) {
        const bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
        if (shiftDown) {
            g_sigTogglePhotoStudio.store(true, std::memory_order_relaxed);
        } else {
            ui::UiCommand cmd{};
            cmd.type   = ui::UiCommandType::LIGHT_SET_AUTO;
            cmd.subArg = 0;
            cmd.intArg = +1;
            g_ui.pushCommand(std::move(cmd));
        }
        return;
    }
    if (kSpeedDown != 0 && key == kSpeedDown) {
        if (g_photoFrozen.load(std::memory_order_relaxed)) {
            ui::UiCommand cmd{};
            cmd.type     = ui::UiCommandType::PHOTO_STEP_FRAME;
            cmd.floatArg = -0.05f;
            g_ui.pushCommand(std::move(cmd));
        } else {
            g_ui.pushCommand({ui::UiCommandType::SPEED_DELTA, -1});
        }
        return;
    }
    if (kSpeedUp != 0 && key == kSpeedUp) {
        if (g_photoFrozen.load(std::memory_order_relaxed)) {
            ui::UiCommand cmd{};
            cmd.type     = ui::UiCommandType::PHOTO_STEP_FRAME;
            cmd.floatArg = +0.05f;
            g_ui.pushCommand(std::move(cmd));
        } else {
            g_ui.pushCommand({ui::UiCommandType::SPEED_DELTA, +1});
        }
        return;
    }
    if (kAlignMenu != 0 && key == kAlignMenu && !wasDownBefore) {
        g_sigToggleAlignMenu.store(true, std::memory_order_relaxed);
        return;
    }
    if (kSearchMenu != 0 && key == kSearchMenu && !wasDownBefore) {
        g_sigToggleSearchMenu.store(true, std::memory_order_relaxed);
        return;
    }
    if (kAutoMode != 0 && key == kAutoMode && !wasDownBefore) {
        g_ui.pushCommand({ui::UiCommandType::TOGGLE_AUTOMODE});
        return;
    }
    if (kPullout != 0 && key == kPullout && !wasDownBefore) {
        g_ui.pushCommand({ui::UiCommandType::TRIGGER_PULLOUT});
        return;
    }
    if (kToggleHud != 0 && key == kToggleHud && !wasDownBefore) {
        g_hudVisible.store(!g_hudVisible.load(std::memory_order_relaxed), std::memory_order_relaxed);
        g_ui.toggleHud();
        syncKbFilterMode();
        return;
    }

    // ---- 4. FreeCam & Cinematic/POV Extra Controls (ONLY when Menu CLOSED) ----
    if (g_freeCamActive.load(std::memory_order_relaxed) && !menuOpen) {
        if ((key == VK_TAB || key == 'O') && !wasDownBefore) {
            g_sigToggleFreeCamOrbit.store(true, std::memory_order_relaxed);
            return;
        }
        if (key == VK_OEM_4) {  // '[' -> zoom in (narrow FOV)
            g_sigFreeCamFovStep.fetch_sub(1, std::memory_order_relaxed);
            return;
        }
        if (key == VK_OEM_6) {  // ']' -> zoom out (widen FOV)
            g_sigFreeCamFovStep.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (key == 'N') {       // 'N' -> Dutch angle roll left
            g_sigFreeCamRollStep.fetch_sub(1, std::memory_order_relaxed);
            return;
        }
        if (key == 'M') {       // 'M' -> Dutch angle roll right
            g_sigFreeCamRollStep.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (key == '0' && !wasDownBefore) {  // '0' -> reset roll to 0°
            g_sigFreeCamRollReset.store(true, std::memory_order_relaxed);
            return;
        }
    } else if (g_cineCamActive.load(std::memory_order_relaxed) && !menuOpen) {
        if ((key == VK_TAB || key == 'O') && !wasDownBefore) {
            g_sigCineNextShot.store(true, std::memory_order_relaxed);
            return;
        }
        if (key == VK_OEM_4) {  // '[' -> narrow FOV
            g_sigCineFovStep.fetch_sub(1, std::memory_order_relaxed);
            return;
        }
        if (key == VK_OEM_6) {  // ']' -> widen FOV
            g_sigCineFovStep.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
}

// Queries LOCALIZATION::GET_CURRENT_LANGUAGE() strictly on scriptMain (on startup and on menu open).
static void refreshDetectedLanguageFromGame() {
    uint32_t rawVal = 0u;
    const bool ok = nat::getCurrentLanguageSafe(rawVal);
    if (!g_hasLastGtaLang || rawVal != g_lastGtaLangVal) {
        g_hasLastGtaLang = true;
        g_lastGtaLangVal = rawVal;
        const i18n::Lang det = i18n::initDetectedLanguage(rawVal, ok);
        const i18n::Lang act = i18n::applyConfigLanguage(g_cfg.language);
        logf("Localization: gtaVal=0x%08X (ok=%d) detected=%s cfg='%s' active=%s",
             rawVal, ok ? 1 : 0, i18n::langCode(det), g_cfg.language, i18n::langCode(act));
        g_viewDirty = true;
    }
}

// ============================================================================
//  Fiber 1: Core Game Logic, Native Calls & Simulation (scriptMain)
// ============================================================================
#include "external_api_engine.inc"

static void scriptMain() {
    g_gameDir = dirOfModule(GetModuleHandleW(nullptr));
    g_dllDir  = normalizePluginDir(dirOfModule(g_module));

    // 1. Load / auto-create OStimGTA.ini & resolve asset root
    g_cfg.loadFromIni(g_dllDir, g_gameDir);

    // 1b. Detect GTA VI language strictly on scriptMain fiber (fallback: Windows UI -> EN)
    g_hasLastGtaLang = false;
    g_lastGtaLangVal = 0u;
    refreshDetectedLanguageFromGame();

    applyAllConfigToEngines();

    // 2. Initialize skeleton engine (validates 1.0.2.1 fingerprint & signatures; pose hook stays lazy!)
    const uintptr_t gameBase = reinterpret_cast<uintptr_t>(getGameBase());
    g_engineReady            = skel::init(gameBase, g_cfg.allowSignatureResolve);
    if (!g_engineReady && addr::g_resolution.decision == addr::Decision::SignatureResolved) {
        addr::g_resolution.decision = addr::Decision::Refused;  // validation failed: trust none of the addresses
    }
    if (g_engineReady) {
        const bool camHookOk = cam_hook::install(gameBase);
        logf("CamPerFrameHook: installed=%d (rva=0x%08X)", camHookOk ? 1 : 0, cam_hook::kCamUpdateRva);
    }

    auto pjoin = [](const std::string& a, const char* b) -> std::string {
        std::string r = a;
#ifdef OSTIM_PENGVIN
        const char sep = '/';
        for (char& c : r) if (c == '\\') c = '/';
#else
        const char sep = '\\';
#endif
        if (!r.empty() && r.back() != '/' && r.back() != '\\') r.push_back(sep);
        for (const char* p = b; *p; ++p) {
            r.push_back((*p == '\\' || *p == '/') ? sep : *p);
        }
        return r;
    };
    if (g_cfg.dumpSignatureBytes && !g_dllDir.empty()) {
        addr::dumpKnownBytes(gameBase, pjoin(g_dllDir, "OStimGTA_signature_bytes.txt"), &skel::skelLog);
    }

    // 3. Install persistent reload-safe IAT keyboard filter
    const int kbHooked = hooks::kb_filter::install(g_cfg.keyMenuStart);
    hooks::kb_filter::setCustomPredicate(&kbFilterCustomPred);
    hooks::kb_filter::setMode(hooks::kb_filter::FilterMode::None);
    setSceneActiveEnv(false);

    // 4. Configure .oanim LRU cache
    g_animCache.setBaseDirs(g_gameDir, g_dllDir);
    if (!g_cfg.dataDir.empty()) {
        g_animCache.addSearchDir(pjoin(g_cfg.dataDir, "animations"));
    }

    // 5. Load OStim scene graph, actions, translations & animation manifest
    const bool graphOk = g_graph.load(g_cfg.dataDir);
    buildSceneCatalog();

    // 5b. Load OStim facial expressions (needs the graph's action aliases)
    if (!g_cfg.dataDir.empty()) {
        g_exprLib.load(
            pjoin(g_cfg.dataDir, "data/facial expressions"),
            [](const std::string& t) { const ActionDef* ad = g_graph.findAction(t); return ad ? ad->id : t; },
            [](const std::string& msg) { logf("%s", msg.c_str()); });
    }

    // 5c. Baked hand contacts (optional)
    if (!g_cfg.dataDir.empty()) {
        const bool ok = contacts::load(pjoin(g_cfg.dataDir, "data/contact_tracks.bin"));
        logf("Contact tracks: %s", ok ? "loaded" : "not available, hands use per-frame detection only");
    }

    // 6. Load persistent per-(combo, scene, actor) alignment database & appearance presets
    g_alignPath = (!g_cfg.dataDir.empty() ? pjoin(g_cfg.dataDir, "alignment.json")
                                          : pjoin(g_dllDir, "OStimGTA_alignment.json"));
    g_alignDB.load(g_alignPath);

    const std::string presetsPath = (!g_cfg.dataDir.empty() ? pjoin(g_cfg.dataDir, "appearance_presets.ini")
                                                            : pjoin(g_dllDir, "appearance_presets.ini"));
    g_appearancePresets.loadPresets(presetsPath);

    const std::string savedCharsPath = (!g_cfg.dataDir.empty() ? pjoin(g_cfg.dataDir, "saved_characters.ini")
                                                               : pjoin(g_dllDir, "saved_characters.ini"));
    g_savedChars.load(savedCharsPath);

    const std::string castPresetsPath = (!g_cfg.dataDir.empty() ? pjoin(g_cfg.dataDir, "scene_cast_presets.ini")
                                                                : pjoin(g_dllDir, "scene_cast_presets.ini"));
    g_castPresets.load(castPresetsPath);

    // 6a. Load Block 5 persistent stores (Romance/Economy, Private Archive, OEquip prop defs)
    const std::string romancePath = (!g_cfg.dataDir.empty() ? pjoin(g_cfg.dataDir, "romance_data.ini")
                                                            : pjoin(g_dllDir, "romance_data.ini"));
    g_romance.load(romancePath);

    const std::string archivePath = (!g_cfg.dataDir.empty() ? pjoin(g_cfg.dataDir, "private_archive.ini")
                                                            : pjoin(g_dllDir, "private_archive.ini"));
    g_archive.load(archivePath);

    const std::string propsPath = (!g_cfg.dataDir.empty() ? pjoin(g_cfg.dataDir, "oequip_props.ini")
                                                          : pjoin(g_dllDir, "oequip_props.ini"));
    g_equipProps.loadPropConfig(propsPath);

    // 6b. Detect VicePeds custom imported characters (carrier-garment protection + Actors Menu)
    const std::string vpGendersPath = (!g_cfg.dataDir.empty() ? pjoin(g_cfg.dataDir, "vicepeds_genders.ini")
                                                              : pjoin(g_dllDir, "vicepeds_genders.ini"));
    vicepeds::loadGenderOverrides(vpGendersPath);
    if (vicepeds::reload(g_dllDir, g_gameDir)) {
        logf("VicePeds detected: loaded=%zu adultMenu=%zu jasonReplaced=%d luciaReplaced=%d",
             vicepeds::totalLoadedCount(),
             vicepeds::adultCharacters().size(),
             vicepeds::jasonReplaced() ? 1 : 0,
             vicepeds::luciaReplaced() ? 1 : 0);
    }

    // 7. Initialize zero-external-lib XAudio2 3D WAV engine & push full config to all engines
    const bool audioOk = g_audio.init(g_cfg.dataDir);
    applyAllConfigToEngines();

    const auto& ls = g_graph.loadStats();
    logf("OStimGTA v5.0.0 initialized: host=%s hookVer=0x%06X ver=%u base=0x%llX engineOk=%d kbFilter=%d llMouse=%d forceFallback=%d dllDir='%s' dataDir='%s' "
         "scenes=%zu(playable=%zu) actions=%zu anims=%zu(manifest=%zu disk=%zu missing=%zu) trans=%zu audio=%d(%zu wavs)",
         detectModLoaderHost(),
         getHookVersion(),
         getGameVersion(),
         static_cast<unsigned long long>(gameBase),
         g_engineReady ? 1 : 0,
         kbHooked,
         hooks::kb_filter::isLlMouseInstalled() ? 1 : 0,
         hooks::kb_filter::g_forceInputFallback.load(std::memory_order_relaxed) ? 1 : 0,
         g_dllDir.c_str(),
         g_cfg.dataDir.c_str(),
         g_graph.sceneCount(),
         g_graph.playableSceneCount(),
         g_graph.actionCount(),
         g_graph.animCount(),
         ls.manifestClips,
         ls.diskOnlyClips,
         ls.missingManifestClips,
         g_graph.translationCount(),
         audioOk ? 1 : 0,
         g_audio.totalClipsLoaded());
    logf("Graph startup timing: total=%.1fms (trans=%.1fms anim=%.1fms act=%.1fms scenes=%.1fms link=%.1fms)",
         ls.totalMs, ls.translationsMs, ls.animManifestMs, ls.actionsMs, ls.scenesMs, ls.linkMs);
    if (g_availablePacks && g_availablePacks->size() > 1) {
        std::string packSummary;
        packSummary.reserve(256);
        for (size_t i = 1; i < g_availablePacks->size(); ++i) {
            if (i > 1) packSummary += ", ";
            packSummary += (*g_availablePacks)[i].label;
            packSummary += "=";
            packSummary += std::to_string((*g_availablePacks)[i].sceneCount);
        }
        const std::string line = "[OStimGTA] Packs (" +
                                 std::to_string(g_availablePacks->size() - 1) + "): " + packSummary;
        logLine(line.c_str());
    }

    if (g_engineReady && graphOk) {
        char msg[192];
        std::snprintf(msg, sizeof(msg), i18n::tr(i18n::Str::MsgLoadedFmt),
                      g_graph.playableSceneCount(),
                      OStimConfig::vkToShortLabel(g_cfg.keyMenuStart).c_str());
        showNotification(msg);
    } else if (!g_engineReady) {
        showNotification(i18n::tr(i18n::Str::MsgEngineRequired));
    } else {
        showNotification(i18n::tr(i18n::Str::MsgAssetsNotFound));
    }

    publishUiViewState();
    extapi_engine::onLoaded();

    double    lastTickSec    = skel::math::qpcSeconds();
    ULONGLONG lastNpcScanMs  = 0;
    ULONGLONG lastUiPushMs   = 0;
    ULONGLONG lastDiagLogMs  = 0;

    while (!g_stopping.load(std::memory_order_relaxed)) {
        WAIT(0);
        hair_fix::g_frameStamp.fetch_add(1u, std::memory_order_relaxed);

        const double    nowSec = skel::math::qpcSeconds();
        const float     dtSec  = std::clamp(static_cast<float>(nowSec - lastTickSec), 0.0005f, 0.10f);
        lastTickSec = nowSec;
        const ULONGLONG nowMs  = GetTickCount64();

        // ---- 0. On-demand GTA VI language refresh when menu opens (zero background polling) ----
        if (g_needLangRefresh.exchange(false, std::memory_order_acq_rel)) {
            refreshDetectedLanguageFromGame();
        }

        // ---- 1. Check hold >= 1.0s on keyMenuStart (';') for instant 1P Solo ----
        const ULONGLONG downTick = g_menuKeyDownTick.load(std::memory_order_relaxed);
        if (downTick != 0 && !g_menuKeyHoldFired.load(std::memory_order_relaxed)) {
            if (!g_thread.isActive() && !g_ui.isMenuOpen() && (nowMs - downTick) >= 1000ULL) {
                g_menuKeyHoldFired.store(true, std::memory_order_relaxed);
                g_menuKeyDownTick.store(0, std::memory_order_relaxed);
                start1PSolo(nullptr);
            }
        }

        // ---- 2. Process lightweight hotkey signals ----
        if (g_sigOpenStartMenu.exchange(false, std::memory_order_relaxed)) {
            refreshDetectedLanguageFromGame();
            refreshNearestAdultNpc(g_cfg.npcSearchRadius);
            if (g_scannedFurniture.empty()) {
                rescanFurniture(false);
            }
            g_ui.openPanel(ui::UiPanel::START_MENU);
            syncKbFilterMode();
            g_viewDirty = true;
        }

        if (g_sigToggleAlignMenu.exchange(false, std::memory_order_relaxed)) {
            if (g_ui.currentPanel() == ui::UiPanel::ALIGN_MENU) {
                g_ui.closeMenu();
            } else {
                refreshDetectedLanguageFromGame();
                g_ui.openPanel(ui::UiPanel::ALIGN_MENU);
            }
            syncKbFilterMode();
            g_viewDirty = true;
        }

        if (g_sigToggleSearchMenu.exchange(false, std::memory_order_relaxed)) {
            if (g_ui.currentPanel() == ui::UiPanel::SEARCH_MENU) {
                g_ui.closeMenu();
            } else {
                refreshDetectedLanguageFromGame();
                g_ui.openPanel(ui::UiPanel::SEARCH_MENU);
            }
            syncKbFilterMode();
            g_viewDirty = true;
        }

        if (g_sigTogglePhotoStudio.exchange(false, std::memory_order_relaxed)) {
            if (g_thread.isActive()) {
                refreshDetectedLanguageFromGame();
                g_ui.togglePhotoStudio(0);
                syncKbFilterMode();
                g_viewDirty = true;
            }
        }

        if (g_sigToggleFreeCamOrbit.exchange(false, std::memory_order_relaxed)) {
            if (g_freeCam.isActive()) {
                g_freeCam.toggleOrbit();
                setBanner(g_freeCam.isOrbit() ? "FreeCam: Orbit" : "FreeCam: FreeFly", 2000ULL, false);
            }
        }

        const int fovSteps = g_sigFreeCamFovStep.exchange(0, std::memory_order_relaxed);
        if (fovSteps != 0 && g_freeCam.isActive()) {
            if (cam_hook::isInstalled()) {
                cam_hook::g_camHook.fcFovDeltaCenti.fetch_add(fovSteps * 500, std::memory_order_relaxed);
            }
            g_freeCam.adjustFov(static_cast<float>(fovSteps) * 5.0f);
            char fb[48];
            std::snprintf(fb, sizeof(fb), "FreeCam FOV: %.0f°", g_freeCam.getFov());
            setBanner(fb, 1400ULL, false);
        }

        if (g_sigFreeCamRollReset.exchange(false, std::memory_order_relaxed)) {
            if (g_freeCam.isActive()) {
                if (cam_hook::isInstalled()) {
                    cam_hook::g_camHook.fcRollReset.store(true, std::memory_order_relaxed);
                }
                g_freeCam.resetRoll();
                const bool ru = (i18n::getLang() == i18n::Lang::RU);
                setBanner(ru ? "Крен камеры: 0°" : "Camera Roll: 0°", 1200ULL, false);
                g_viewDirty = true;
            }
        }

        const int rollSteps = g_sigFreeCamRollStep.exchange(0, std::memory_order_relaxed);
        if (rollSteps != 0 && g_freeCam.isActive()) {
            const float stepDeg = std::clamp(g_cfg.photoModeRollStepDeg, 1.0f, 15.0f);
            const float deltaDeg = static_cast<float>(rollSteps) * stepDeg;
            if (cam_hook::isInstalled()) {
                const int centi = static_cast<int>(std::lround(deltaDeg * 100.0f));
                cam_hook::g_camHook.fcRollDeltaCenti.fetch_add(centi, std::memory_order_relaxed);
            }
            g_freeCam.adjustRollDeg(deltaDeg);
            char rb[64];
            const bool ru = (i18n::getLang() == i18n::Lang::RU);
            std::snprintf(rb, sizeof(rb),
                          ru ? "Крен камеры: %+.0f°" : "Camera Roll: %+.0f°", g_freeCam.getRollDeg());
            setBanner(rb, 1300ULL, false);
            g_viewDirty = true;
        }

        if (g_sigCineNextShot.exchange(false, std::memory_order_relaxed)) {
            if (g_cineCam.isActive() && g_thread.isActive()) {
                g_cineCam.nextShot(buildCineShotContext());
                char cb[96];
                std::snprintf(cb, sizeof(cb), i18n::tr(i18n::Str::MsgCineNextShot), g_cineCam.currentShotLabel());
                setBanner(cb, 1600ULL, false);
                g_viewDirty = true;
            }
        }

        const int cineFovSteps = g_sigCineFovStep.exchange(0, std::memory_order_relaxed);
        if (cineFovSteps != 0 && g_cineCam.isActive()) {
            g_cineCam.adjustFov(static_cast<float>(cineFovSteps) * 4.0f);
        }

        // ---- 3. Drain UI Commands FIRST (prevents overwriting fresh settings) ----
        processUiCommands();
        extapi_engine::processCommands();

        // ---- 4. Tick active OStim scene simulation + dynamic skeleton rebind + AFK cam guard ----
        if (g_thread.isActive()) {
            g_skelMgr.syncActorSkeletons();
            if (g_exprHookOk) {
                const auto& actors = g_thread.actors();
                for (int i = 0; i < static_cast<int>(actors.size()) && i < face_driver::kMaxActors; ++i) {
                    face_driver::updateActorSkelPtr(i, g_skelMgr.getActorSkelObj(actors[static_cast<size_t>(i)].ped));
                }
            }
            if (nat::isCinematicIdleCamRendering() || nat::isCinematicCamRendering()) {
                nat::triggerCinematicCamExit();
            }
            g_thread.tick(dtSec);
            if (!g_thread.isActive()) {
                // Scene stopped internally (e.g., an actor died/despawned)
                stopActiveScene(g_cfg.redressOnEnd);
            } else {
                // Block 5 #13: Post-Scene Aftercare countdown & gentle delayed redress
                if (g_aftercare.tick(dtSec, g_thread)) {
                    stopActiveScene(g_cfg.redressOnEnd);
                }
                if (g_thread.isActive() && g_playerHiddenForScene) {
                    const Ped player = nat::playerPedId();
                    if (nat::doesEntityExist(player)) {
                        nat::setEntityVisible(player, false);
                        nat::freezeEntityPosition(player, true);
                        nat::setEntityCollision(player, false, false, false);
                        nat::setEntityCoords(player, g_thread.anchorPos(), false, false, false, false, -1.0f);
                    }
                }
            }
        } else if (g_multiThread.activeCount() > 0) {
            g_skelMgr.syncActorSkeletons();
        }

        // ---- 4a. Block 5 Living World ticks (Vehicle Suspension, Multi-Thread ONights, Social/OCrime) ----
        {
            const Ped lwPlayer = nat::playerPedId();
            if (g_thread.isActive() && g_cfg.enableVehicleRocking && g_thread.furniture().isVehicle) {
                const auto& furn = g_thread.furniture();
                g_vehSusp.tick(furn.entity, dtSec, g_thread.phaseSec(), g_thread.playbackSpeed(),
                               g_thread.isAnyActorClimaxing(), g_cfg.vehicleRockingStrength, furn.vehicleZone);
            } else {
                g_vehSusp.reset();
            }

            std::vector<Ped> mainActors;
            if (g_thread.isActive()) {
                for (const auto& a : g_thread.actors()) mainActors.push_back(a.ped);
            }
            g_multiThread.tick(dtSec, lwPlayer,
                               g_thread.isActive() ? g_thread.actorCount() : 0,
                               mainActors, g_graph, g_alignDB,
                               [](uint8_t grp) { return makeThreadCallbacks(grp); });

            std::vector<Ped> allSceneActors = mainActors;
            const auto bgPeds = g_multiThread.collectAllBgActors();
            allSceneActors.insert(allSceneActors.end(), bgPeds.begin(), bgPeds.end());
            const bool isSexualNow = g_thread.isActive() && g_thread.currentNode() &&
                                     g_graph.isNodeSexual(*g_thread.currentNode());
            g_social.tick(
                dtSec, g_thread.isActive(), isSexualNow,
                g_thread.isActive() ? g_thread.anchorPos() : Vector3{},
                lwPlayer, allSceneActors, g_cfg,
                [](int fine, int /*stars*/) {
                    if (fine > 0) {
                        g_romance.applyFine(fine);
                        g_romance.saveIfDirty();
                    }
                },
                [](const std::string& msg) { setBanner(msg, 4200ULL, true); });
        }

        extapi_engine::publish(nowMs);

#ifdef OSTIM_DIAG
        tickDiag(nowMs);
#endif

        // ---- 4b. Lightweight CopyJob/FrameSync telemetry (every 5s while scene active) ----
        if (g_thread.isActive() && (nowMs - lastDiagLogMs) >= 5000ULL) {
            lastDiagLogMs = nowMs;
            logf("FrameSync: wf0=%u wf1=%u copyTot=%u out=%u in=%u map=%u(hits=%u) otherSk=%u authQ=%u/%u pF=%d jF=%u",
                 skel::g_frameSync[0].workFrameNext.load(std::memory_order_relaxed),
                 skel::g_frameSync[1].workFrameNext.load(std::memory_order_relaxed),
                 skel::g_copyJobTotal.load(std::memory_order_relaxed),
                 skel::g_copyJobSynced.load(std::memory_order_relaxed),
                 skel::g_copyJobSkippedIn.load(std::memory_order_relaxed),
                 skel::g_copyJobMapped.load(std::memory_order_relaxed),
                 skel::g_copyJobMappedHits.load(std::memory_order_relaxed),
                 skel::g_otherSkelSameFrame.load(std::memory_order_relaxed),
                 skel::g_frameAuthoredLast.load(std::memory_order_relaxed),
                 skel::g_frameMappedLast.load(std::memory_order_relaxed),
                 skel::g_poseFaults.load(std::memory_order_relaxed),
                 skel::g_jobFaults.load(std::memory_order_relaxed));
            const bool hasTmpl = (hair::g_diag.tmplCaptured.load(std::memory_order_acquire) == 2);
            logf("HairFloor: bodyDropped=%u calls=%u match=%u add=%u res=%d sp=%d cnt=%d faults=%u tmpl=(%.2f,%.2f,%.2f)",
                 hair::g_diag.bodyDropped.load(std::memory_order_relaxed),
                 hair::g_diag.calls.load(std::memory_order_relaxed),
                 hair::g_diag.matched.load(std::memory_order_relaxed),
                 hair::g_diag.added.load(std::memory_order_relaxed),
                 hair::g_diag.lastResult.load(std::memory_order_relaxed),
                 hair::g_diag.lastSpaceMode.load(std::memory_order_relaxed),
                 hair::g_diag.lastCount.load(std::memory_order_relaxed),
                 hair::g_diag.faults.load(std::memory_order_relaxed),
                 hasTmpl ? hair::g_diag.firstTmplPos[0] : 0.0f,
                 hasTmpl ? hair::g_diag.firstTmplPos[1] : 0.0f,
                 hasTmpl ? hair::g_diag.firstTmplPos[2] : 0.0f);
            cloth::logDiagnostics([](const char* line) { logf("%s", line); });
            smh::logDiagnostics([](const char* line) { logf("%s", line); });
            hair_fix::logDiagnostics([](const char* line) { logf("%s", line); });
            logf("LegAvoid: calls=%u pen=%u hits=%u maxPenMm=%d maxExcessMm=%d maxPushMm=%d | contactWin=%u maxGainPct=%d",
                 skel::bodyik::g_legAvoidCalls.load(), skel::bodyik::g_legAvoidPen.load(), skel::bodyik::g_legAvoidHits.load(),
                 skel::bodyik::g_legAvoidMaxPenMm.exchange(0), skel::bodyik::g_legAvoidMaxExcessMm.exchange(0),
                 skel::bodyik::g_legAvoidMaxPushMm.exchange(0), skel::bodyik::g_legContactWin.load(),
                 skel::bodyik::g_legContactMaxGainPct.exchange(0));
            logf("ForearmTwist: applied=%u maxDeg=%d | HelperRules: applied=%u clampedInputs=%u frameWrites=%u copyHits=%u",
                 skel::g_forearmTwistApplied.load(std::memory_order_relaxed),
                 skel::g_forearmTwistMaxDeg.exchange(0, std::memory_order_relaxed),
                 skel::g_helperRuleApplied.load(std::memory_order_relaxed),
                 skel::g_helperRuleClamped.load(std::memory_order_relaxed),
                 skel::g_helperFrameWrites.load(std::memory_order_relaxed),
                 skel::g_copyJobMappedHits.load(std::memory_order_relaxed));
            std::string faceHits, faceDofs;
            for (int i = 0; i < face_driver::kMaxActors; ++i) {
                const char* sep = (i > 0) ? "," : "";
                faceHits += sep + std::to_string(face_driver::g_slots[i].hits.load(std::memory_order_relaxed));
                faceDofs += sep + std::to_string(face_driver::g_slots[i].lastDofs.load(std::memory_order_relaxed));
            }
            logf("FaceEngine: hook=%d hits=(%s) dofs=(%s) faults=%u | CamHook: inst=%d calls=%u writes=%u faults=%u fbLook=%u llWheel=%u",
                 g_exprHookOk ? 1 : 0,
                 faceHits.c_str(),
                 faceDofs.c_str(),
                 face_driver::g_faults.load(std::memory_order_relaxed),
                 cam_hook::isInstalled() ? 1 : 0,
                 cam_hook::g_camHook.calls.load(std::memory_order_relaxed),
                 cam_hook::g_camHook.writes.load(std::memory_order_relaxed),
                 cam_hook::g_camHook.faults.load(std::memory_order_relaxed),
                 cam_hook::g_camHook.fbLookUses.load(std::memory_order_relaxed),
                 hooks::kb_filter::g_llWheelCount.load(std::memory_order_relaxed));
            int expReady = 2;
            if (skel::g_authDiag.ready.compare_exchange_strong(expReady, 3, std::memory_order_acq_rel)) {
                std::string unauthStr;
                for (int u = 0; u < skel::g_authDiag.unauthCount; ++u) {
                    char ub[32];
                    std::snprintf(ub, sizeof(ub), "b%d(s%u) ",
                                  skel::g_authDiag.unauthBoneIdx[u],
                                  static_cast<unsigned>(skel::g_authDiag.unauthSlot[u]));
                    unauthStr += ub;
                }
                std::string evStr;
                const int ec = std::min(skel::g_authDiag.evCount.load(std::memory_order_relaxed), 16);
                for (int e = 0; e < ec; ++e) {
                    char eb[24];
                    std::snprintf(eb, sizeof(eb), "%c:%u ", skel::g_authDiag.evKind[e], skel::g_authDiag.evLim[e]);
                    evStr += eb;
                }
                logf("FrameAuth[1]: root(T=%d,Q=%d) spRoot(T=%d,Q=%d) pelv(T=%d,Q=%d) sp0=%d sp1=%d sp6=%d head=%d unauth=[%s] ev=[%s]",
                     skel::g_authDiag.rootTAuth, skel::g_authDiag.rootQAuth,
                     skel::g_authDiag.spRootTAuth, skel::g_authDiag.spRootQAuth,
                     skel::g_authDiag.pelvTAuth, skel::g_authDiag.pelvQAuth,
                     skel::g_authDiag.sp0QAuth, skel::g_authDiag.sp1QAuth,
                     skel::g_authDiag.sp6QAuth, skel::g_authDiag.headQAuth,
                     unauthStr.c_str(), evStr.c_str());
            }
            int expM1584 = 2;
            if (skel::g_authDiag.m1584Captured.compare_exchange_strong(expM1584, 3, std::memory_order_acq_rel)) {
                logf("M1584[1]: v4=%u sc=%u fWf=%d tWf=%d p0=(%u->%u) p1=(%u->%u) p2=(%u->%u)",
                     static_cast<unsigned>(skel::g_authDiag.m1584.v4Groups),
                     static_cast<unsigned>(skel::g_authDiag.m1584.scGroups),
                     skel::g_authDiag.m1584FromWf,
                     skel::g_authDiag.m1584ToWf,
                     static_cast<unsigned>(skel::g_authDiag.m1584.pSrc[0]),
                     static_cast<unsigned>(skel::g_authDiag.m1584.pDst[0]),
                     static_cast<unsigned>(skel::g_authDiag.m1584.pSrc[1]),
                     static_cast<unsigned>(skel::g_authDiag.m1584.pDst[1]),
                     static_cast<unsigned>(skel::g_authDiag.m1584.pSrc[2]),
                     static_cast<unsigned>(skel::g_authDiag.m1584.pDst[2]));
            }
        }

        // ---- 4c. One-time automatic skeleton dump (only while the file is missing) ----
        tickAutoSkeletonDump(nowMs);
        tickPoseRecorder(nowMs);
        tickBoneProbe();
        {   // Ctrl+Shift+F10: A/B switch for the stale body hair colliders in scenes
            static bool was = false;
            const bool d = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) &&
                           (GetAsyncKeyState(VK_F10) & 0x8000);
            if (d && !was) {
                const bool on = !smh::g_enabled.load(std::memory_order_relaxed);
                smh::g_enabled.store(on, std::memory_order_relaxed);
                showNotification(on ? "Фикс волос-прядей: ВКЛ" : "Фикс волос-прядей: ВЫКЛ (как в игре)");
                logf("SmhFix: enabled=%d", on ? 1 : 0);
            }
            was = d;
        }

        // ---- 4d. Hold user-edited CrExpressions body morphs (keeps Lucia/Jason from reverting) ----
        {
            static ULONGLONG lastMorphHoldMs = 0;
            if (nowMs - lastMorphHoldMs >= 100ULL) {
                lastMorphHoldMs = nowMs;
                if (g_thread.isActive()) {
                    const auto& acts = g_thread.actors();
                    for (size_t i = 0; i < acts.size(); ++i) {
                        if (holdBodyMorphsForPed(acts[i].ped)) {
                            skel::requestSoftMorphRecapture(static_cast<int>(i), 300ULL);
                        }
                    }
                } else {
                    holdBodyMorphsForPed(nat::playerPedId());
                }
            }
        }

        // ---- 4e. Block 1 Physiology tick (OCum PTFX/decals, OSweat, OBlush, OInflation, water wash) ----
        // Runs both in-scene and post-scene so sweat/blush/stains/belly inflation decay smoothly.
        {
            std::vector<phys_rt::ActiveActorPhysInput> physInputs;
            if (g_thread.isActive()) {
                const auto& acts = g_thread.actors();
                const float dispSpd = g_thread.displaySpeed();
                physInputs.reserve(acts.size());
                for (size_t i = 0; i < acts.size(); ++i) {
                    phys_rt::ActiveActorPhysInput in{};
                    in.slotIdx      = static_cast<int>(i);
                    in.ped          = acts[i].ped;
                    in.isFemale     = acts[i].isFemale;
                    in.isClimaxing  = acts[i].isClimaxing;
                    in.isAfterglow  = acts[i].isAfterglow;
                    in.isIdlePose   = acts[i].isIdlePose;
                    in.excitement01 = std::clamp(acts[i].excitement * 0.01f, 0.0f, 1.0f);
                    in.stamina01    = std::clamp(acts[i].stamina, 0.0f, 1.0f);
                    in.displaySpeed = dispSpd;
                    physInputs.push_back(in);
                }
            }
            bool bellyChanged = false;
            int  changedSlot  = -1;
            const bool waterWashed = g_phys.tick(dtSec, physInputs, &bellyChanged, &changedSlot);
            if (bellyChanged && changedSlot >= 0) {
                skel::requestSoftMorphRecapture(changedSlot, 300ULL);
            }
            if (waterWashed) {
                setBanner(i18n::tr(i18n::Str::MsgWaterWashed), 2800ULL, false);
            }
        }

        // ---- 5. Tick FreeCam / Normal-Mode Scene Zoom Camera ----
        const Ped curPlayerPed = nat::playerPedId();
        if (g_thread.isActive() && curPlayerPed.valid() && nat::doesEntityExist(curPlayerPed)) {
            nat::forcePedUnarmed(curPlayerPed);
            nat::hidePedWeaponForCutscene(curPlayerPed, true);
        }
        const Vector3 camCenter = g_thread.isActive()
                                      ? g_thread.anchorPos()
                                      : nat::getEntityCoords(curPlayerPed);
        const ui::UiPanel curPanel = g_ui.currentPanel();
        const bool menuOpen        = (curPanel != ui::UiPanel::NONE && curPanel != ui::UiPanel::HUD_ONLY);
        const bool typingOrRebind  = g_ui.isTextInputActive() || (g_ui.rebindCaptureIndex() >= 0);
        const int  wheelDelta      = hooks::kb_filter::consumeWheelDelta();
        const bool camHookActive = cam_hook::isInstalled();

        // Feed gameplay-camera rotation deltas as a resilient look fallback for CamPerFrameHook
        // (active automatically if Raw Input IAT hooks are bypassed by another mod or when using gamepad).
        {
            const bool wantGpFallback = camHookActive &&
                (g_freeCam.isActive() ||
                 (g_cineCam.isActive() && g_cineCam.mode() == CineMode::FirstPersonPOV));
            static bool    s_haveGpFb = false;
            static int     s_gpFbKey  = -1;
            static Vector3 s_lastGpFb{};
            if (wantGpFallback) {
                const int curKey = g_freeCam.isActive()
                                       ? (1000 + static_cast<int>(g_freeCam.initSerial() & 0xFFFFu))
                                       : (2000 + g_cineCam.povActorIdx());
                g_freeCam.ensureRotationUnits();
                const Vector3 gpRot = nat::getGameplayCamRot(2);
                if (std::isfinite(gpRot.x + gpRot.z)) {
                    if (s_haveGpFb && s_gpFbKey == curKey) {
                        const float toDeg     = g_freeCam.rotIsDegrees() ? 1.0f : FreeCam::kRad2Deg;
                        const float dYawDeg   = cine_math::wrap180(gpRot.z * toDeg - s_lastGpFb.z * toDeg);
                        const float dPitchDeg = gpRot.x * toDeg - s_lastGpFb.x * toDeg;
                        const float dYawRad   = dYawDeg * cine_math::kDeg2Rad;
                        const float dPitchRad = dPitchDeg * cine_math::kDeg2Rad;
                        if (std::isfinite(dYawRad + dPitchRad) &&
                            std::fabs(dYawRad) < 1.8f && std::fabs(dPitchRad) < 1.8f) {
                            const int32_t yMicro = (std::fabs(dYawDeg) > 1e-4f)
                                                       ? static_cast<int32_t>(std::lround(dYawRad * 1000000.0f))
                                                       : 0;
                            const int32_t pMicro = (std::fabs(dPitchDeg) > 1e-4f)
                                                       ? static_cast<int32_t>(std::lround(dPitchRad * 1000000.0f))
                                                       : 0;
                            if (yMicro != 0) cam_hook::g_camHook.fbLookYawMicro.fetch_add(yMicro, std::memory_order_relaxed);
                            if (pMicro != 0) cam_hook::g_camHook.fbLookPitchMicro.fetch_add(pMicro, std::memory_order_relaxed);
                        }
                    }
                    s_lastGpFb = gpRot;
                    s_gpFbKey  = curKey;
                    s_haveGpFb = true;
                }
            } else {
                s_haveGpFb = false;
                s_gpFbKey  = -1;
            }
        }
        if (g_freeCam.isActive()) {
            if (g_cineCam.isActive()) {
                g_cineCam.stop();
                g_cineCamActive.store(false, std::memory_order_relaxed);
            }
            g_skelMgr.clearPovHideHead();
            hair_fix::setPovHideHairSkelObj(0);
            if (g_sceneZoomCam.isActive()) {
                g_sceneZoomCam.disable();
            }
            if (wheelDelta != 0) {
                if (camHookActive) {
                    cam_hook::g_camHook.fcWheelDelta.fetch_add(wheelDelta, std::memory_order_relaxed);
                } else {
                    g_freeCam.onWheelDelta(wheelDelta);
                }
            }
            if (camHookActive &&
                cam_hook::g_camHook.fcOutValid.load(std::memory_order_acquire) &&
                cam_hook::g_camHook.fcOutSerial.load(std::memory_order_acquire) == g_freeCam.initSerial()) {
                g_freeCam.syncFromPerFrameHook(
                    Vector3{cam_hook::g_camHook.fcOutPosX.load(std::memory_order_relaxed),
                            cam_hook::g_camHook.fcOutPosY.load(std::memory_order_relaxed),
                            cam_hook::g_camHook.fcOutPosZ.load(std::memory_order_relaxed)},
                    cam_hook::g_camHook.fcOutYaw.load(std::memory_order_relaxed),
                    cam_hook::g_camHook.fcOutPitch.load(std::memory_order_relaxed),
                    cam_hook::g_camHook.fcOutFov.load(std::memory_order_relaxed),
                    cam_hook::g_camHook.fcOutRoll.load(std::memory_order_relaxed));
            }
            const bool allowQE = !menuOpen || (curPanel != ui::UiPanel::SEARCH_MENU &&
                                               curPanel != ui::UiPanel::SETTINGS_MENU &&
                                               curPanel != ui::UiPanel::APPEARANCE_MENU &&
                                               curPanel != ui::UiPanel::ACTORS_MENU &&
                                               curPanel != ui::UiPanel::LIVING_WORLD_MENU &&
                                               curPanel != ui::UiPanel::PHOTO_STUDIO_MENU);
            g_freeCam.tick(dtSec, camCenter, /*allowLookInput=*/true,
                           /*allowMoveInput=*/!typingOrRebind,
                           /*allowArrowLook=*/!menuOpen, allowQE, camHookActive);
            if (camHookActive && g_freeCam.isActive()) {
                const Vector3 fp = g_freeCam.getCamPos();
                cam_hook::publishFreeCam(
                    g_freeCam.camHandle(), g_freeCam.initSerial(), g_freeCam.isOrbit(),
                    g_freeCam.getSpeed(), g_freeCam.getFov(),
                    cine_math::Vec3{camCenter.x, camCenter.y, camCenter.z},
                    /*allowLook=*/true, /*allowMove=*/!typingOrRebind, /*allowArrow=*/!menuOpen, allowQE,
                    cine_math::Vec3{fp.x, fp.y, fp.z},
                    g_freeCam.getCamYawRad(), g_freeCam.getCamPitchRad(),
                    g_freeCam.orbitAzimuth(), g_freeCam.orbitElevation(), g_freeCam.orbitRadius(),
                    g_freeCam.orbitPivotZ(),
                    g_freeCam.getRollRad());
            } else if (camHookActive) {
                cam_hook::publishOff();
            }
        } else if (g_cineCam.isActive()) {
            if (g_sceneZoomCam.isActive()) {
                g_sceneZoomCam.disable();
            }
            if (!g_thread.isActive()) {
                g_cineCam.stop();
                g_skelMgr.clearPovHideHead();
    hair_fix::setPovHideHairSkelObj(0);
                if (camHookActive) cam_hook::publishOff();
            } else {
                if (wheelDelta != 0) {
                    g_cineCam.onWheelDelta(wheelDelta);
                }
                const cine_math::ShotContext shotCtx = buildCineShotContext();
                g_cineCam.tick(dtSec, shotCtx, g_freeCam.rotIsDegrees(),
                               /*allowLookInput=*/true, nat::playerPedId(), camHookActive);
                const auto& actors = g_thread.actors();
                if (g_cineCam.isActive() && g_cineCam.mode() == CineMode::FirstPersonPOV &&
                    g_cineCam.povActorIdx() >= 0 && g_cineCam.povActorIdx() < static_cast<int>(actors.size())) {
                    const Ped povPed = actors[static_cast<size_t>(g_cineCam.povActorIdx())].ped;
                    g_skelMgr.setPovHideHeadPed(povPed);
                    hair_fix::setPovHideHairSkelObj(g_skelMgr.getActorSkelObj(povPed));
                } else {
                    g_skelMgr.clearPovHideHead();
    hair_fix::setPovHideHairSkelObj(0);
                }
                if (camHookActive && g_cineCam.isActive()) {
                    int8_t skelSlots[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
                    for (int i = 0; i < static_cast<int>(actors.size()) && i < 8; ++i) {
                        skelSlots[i] = g_skelMgr.getActorSlotIdx(actors[static_cast<size_t>(i)].ped);
                    }
                    cam_hook::publishCinematic(
                        g_cineCam.camHandle(), g_cineCam.mode(), g_cineCam.currentShot(),
                        g_cineCam.shotStartQpcSec(), g_cineCam.shotSerial(), g_cineCam.shotHardCut(),
                        g_cineCam.povActorIdx(), g_cineCam.povFovDeg(), g_cineCam.fovOffsetDeg(),
                        g_cineCam.distMult(), g_cineCam.handheldStrength(), g_cineCam.lastWallMaxDist(),
                        /*allowLookInput=*/true, shotCtx, skelSlots);
                } else if (camHookActive) {
                    cam_hook::publishOff();
                }
            }
        } else {
            g_skelMgr.clearPovHideHead();
    hair_fix::setPovHideHairSkelObj(0);
            if (camHookActive) {
                cam_hook::publishOff();
            }
            if (!g_sceneZoomCam.isActive()) {
                g_freeCam.learnRotationUnits();
            }
            if (g_thread.isActive()) {
                if (wheelDelta != 0) {
                    g_freeCam.ensureRotationUnits();
                    g_sceneZoomCam.onWheelDelta(wheelDelta, camCenter, g_freeCam.rotIsDegrees());
                }
                if (g_sceneZoomCam.isActive()) {
                    g_sceneZoomCam.tick(dtSec, camCenter, g_freeCam.rotIsDegrees(), /*allowLookInput=*/true);
                }
            } else if (g_sceneZoomCam.isActive()) {
                g_sceneZoomCam.disable();
            }
        }
        g_freeCamActive.store(g_freeCam.isActive(), std::memory_order_relaxed);
        g_cineCamActive.store(g_cineCam.isActive(), std::memory_order_relaxed);

        // ---- 5a. Block 2: AutoLight / Studio Lighting Rig + PhotoMode DoF & Motion-Blur Guard ----
        if (g_thread.isActive()) {
            const cine_math::ShotContext studioCtx = buildCineShotContext();
            g_freeCam.ensureRotationUnits();
            const Vector3 liveCamPos = g_freeCam.isActive()
                                           ? g_freeCam.getCamPos()
                                           : nat::getFinalRenderedCamCoord();
            const Vector3 liveCamRot = nat::getFinalRenderedCamRot(2);
            const float   rotScale   = g_freeCam.rotIsDegrees() ? FreeCam::kDeg2Rad : 1.0f;
            const float   cPitch     = g_freeCam.isActive() ? g_freeCam.getCamPitchRad() : (liveCamRot.x * rotScale);
            const float   cYaw       = g_freeCam.isActive() ? g_freeCam.getCamYawRad()   : (liveCamRot.z * rotScale);
            const Vector3 liveCamFwd{-std::sin(cYaw) * std::cos(cPitch),
                                     std::cos(cYaw) * std::cos(cPitch),
                                     std::sin(cPitch)};
            const float   liveCamFov = g_freeCam.isActive()
                                           ? g_freeCam.getFov()
                                           : nat::getFinalRenderedCamFov();
            const auto&   sceneActors = g_thread.actors();
            const Ped     focusPed    = !sceneActors.empty() ? sceneActors[0].ped : curPlayerPed;

            g_lighting.tick(dtSec, studioCtx, liveCamPos, liveCamFwd, true, focusPed, -1);

            const Cam activeCamHandle = g_freeCam.isActive()
                                            ? g_freeCam.camHandle()
                                            : (g_cineCam.isActive() ? g_cineCam.camHandle() : Cam{0});
            const bool isDirectorCam = g_cineCam.isActive() && g_cineCam.mode() == CineMode::Director;
            g_photoMode.applyToActiveCam(activeCamHandle, g_freeCam.isActive(), isDirectorCam,
                                         liveCamPos, liveCamFov, studioCtx);
        }

        // ---- 5b. Update 3D -> 2D head pointer over currently highlighted actor ----
        if (g_thread.isActive()) {
            updateHeadMarker();
        } else {
            g_ui.setHeadMarker({});
        }

        // ---- 6. Keep keyboard filter mode synchronized ----
        syncKbFilterMode();

        // ---- 7. Maintain MetaPed donor pins if anatomy assets were streamed ----
        tickDonorPins();
        tickUndressDiag();  // TEMPORARY DIAGNOSTICS

        // ---- 8. Refresh nearby NPC distance & count while START_MENU or LIVING_WORLD_MENU is open ----
        if (!g_thread.isActive() &&
            (g_ui.currentPanel() == ui::UiPanel::START_MENU ||
             g_ui.currentPanel() == ui::UiPanel::LIVING_WORLD_MENU) &&
            (nowMs - lastNpcScanMs) >= 500ULL) {
            refreshNearestAdultNpc(g_cfg.npcSearchRadius);
            lastNpcScanMs = nowMs;
            g_viewDirty   = true;
        }

        // ---- 9. Publish thread-safe UiViewState to uiScriptMain (20 Hz active / 4 Hz idle) ----
        const ULONGLONG uiInterval = (g_thread.isActive() || g_ui.isMenuOpen()) ? 50ULL : 250ULL;
        if (g_viewDirty || (nowMs - lastUiPushMs) >= uiInterval) {
            publishUiViewState();
            lastUiPushMs = nowMs;
            g_viewDirty  = false;
        }
    }

    // Graceful fiber-side cleanup if loop exits before DLL_PROCESS_DETACH
    stopActiveScene(g_cfg.redressOnEnd);
    g_multiThread.stopAll(g_cfg.redressOnEnd);
    g_equipProps.clearAll([](Ped p, bool active) { g_skelMgr.setActorStraponActive(p, active); });
    g_social.clearAll();
    g_vehSusp.reset();
    g_skelMgr.clearAll();
    g_romance.saveIfDirty();
    g_archive.saveIfDirty();
    if (g_scriptedSceneCamMode) {
        nat::setScriptedSceneMode(false);
        g_scriptedSceneCamMode = false;
    }
    g_phys.shutdown();
    g_audio.stopAll();
    g_audio.shutdown(false);
}

// ============================================================================
//  Fiber 2: 2D Overlay Rendering ONLY (uiScriptMain — ZERO game native calls!)
// ============================================================================
static void uiScriptMain() {
    bool active = true;
    while (!g_stopping.load(std::memory_order_relaxed)) {
        WAIT(active ? 0 : 25);
        if (g_stopping.load(std::memory_order_relaxed)) break;
        pollNavAutoRepeat();  // own accelerated menu scroll while a key is held
        active = g_ui.renderFrame() || g_sceneActive.load(std::memory_order_relaxed);
    }
}

}  // namespace

// ============================================================================
//  Entry Points (Windows DllMain / PengVIn Native Linux attach & detach)
// ============================================================================
// External integration API (sdk/ostim_external_api.h). Null when this build doesn't have the wanted version.
#if defined(_WIN32)
extern "C" __declspec(dllexport) const OStimExternalApi* OSTIM_API_CALL OStimGTA_GetExternalApi(uint32_t wantedVersion) {
#else
extern "C" __attribute__((visibility("default"))) const OStimExternalApi* OStimGTA_GetExternalApi(uint32_t wantedVersion) {
#endif
    return wantedVersion == OSTIM_EXTERNAL_API_VERSION ? ostim::extapi::table() : nullptr;
}

#ifdef OSTIM_PENGVIN
extern "C" void ostim_pengvin_attach(void* modHandle) {
    HMODULE hModule = static_cast<HMODULE>(modHandle);
    g_module = hModule;
    g_stopping.store(false, std::memory_order_relaxed);
    scriptRegister(hModule, scriptMain);
    scriptRegister(hModule, uiScriptMain);
    keyboardHandlerRegister(onKey);
}

extern "C" void ostim_pengvin_detach(void* modHandle, bool processTerminating) {
    HMODULE hModule = static_cast<HMODULE>(modHandle);
    g_stopping.store(true, std::memory_order_release);
    if (!processTerminating) ostim::extapi::hub().shutdown();
    SetEnvironmentVariableA("__OSTIMGTA_MENU_OPEN", "0");
    SetEnvironmentVariableA("__OSTIMGTA_SCENE_ACTIVE", "0");
    ostim::cloth::shutdown(ostim::skel::g_base, processTerminating);
    ostim::hair_fix::shutdown(ostim::skel::g_base, processTerminating);
    ostim::smh::shutdown(ostim::skel::g_base, processTerminating);
    ostim::skel::shutdown(processTerminating);
    ostim::face_driver::resetHardForUnload();
    ostim::hooks::kb_filter::uninstall(!processTerminating);
    ostim::shutdownUndresser(processTerminating);
    if (!processTerminating) {
        keyboardHandlerUnregister(onKey);
        scriptUnregister(hModule);
    }
}
#else
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        g_module = hModule;
        g_stopping.store(false, std::memory_order_relaxed);
        scriptRegister(hModule, scriptMain);
        scriptRegister(hModule, uiScriptMain);
        keyboardHandlerRegister(onKey);
    } else if (reason == DLL_PROCESS_DETACH) {
        const bool processTerminating = (lpReserved != nullptr);
        g_stopping.store(true, std::memory_order_release);
        if (!processTerminating) ostim::extapi::hub().shutdown();

        // Atomically detach persistent trampoline callbacks & wait for inFlight == 0
        SetEnvironmentVariableA("__OSTIMGTA_MENU_OPEN", "0");
        SetEnvironmentVariableA("__OSTIMGTA_SCENE_ACTIVE", "0");
        ostim::cam_hook::shutdown(ostim::skel::g_base, processTerminating);
        ostim::cloth::shutdown(ostim::skel::g_base, processTerminating);
        ostim::hair_fix::shutdown(ostim::skel::g_base, processTerminating);
        ostim::smh::shutdown(ostim::skel::g_base, processTerminating);
        ostim::skel::shutdown(processTerminating);
        ostim::face_driver::resetHardForUnload();
        ostim::hooks::kb_filter::uninstall(!processTerminating);

        // Do NOT call g_audio.shutdown() or touch XAudio2/COM under Loader Lock:
        // PersistentXAudioCtx & activePcm live in process heap across ViceHook reloads.
        // Also do NOT unpatch the intimate gate (0x03E49960) without suspending threads.
        ostim::shutdownUndresser(processTerminating);

        if (!processTerminating) {
            keyboardHandlerUnregister(onKey);
            scriptUnregister(hModule);
        }
    }
    return TRUE;
}
#endif
