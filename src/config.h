// src/config.h — OStimGTA.ini configuration loader, writer & 65%-keyboard keybinding defaults.
//
// Ergonomic 65% Keyboard Right-Hand Defaults (NO Numpad; zero conflicts with VODKA F5-F10,
// Kerosene F2-F4/F11-F12, ViceHook ~/Insert, RTXMFG =/+, BodyDetails \ ] [ Del PgUp PgDn Home):
//   ;  (VK_OEM_1)      : Tap = open menu / start 2P scene; Hold 1.0s = solo 1P scene
//   End (VK_END)       : End active scene immediately
//   '  (VK_OEM_7)      : Toggle FreeCam
//   ,  (VK_OEM_COMMA)  : Speed down
//   .  (VK_OEM_PERIOD) : Speed up
//   /  (VK_OEM_2)      : Open 6-DOF Alignment Editor
//   K                  : Open Scene Search Browser (in-scene)
//   L                  : Toggle Auto-Mode (in-scene)
//   P                  : Pullout / Climax action (in-scene)
//   -  (VK_OEM_MINUS)  : Toggle HUD visibility
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include "appearance_config.h"

namespace ostim {

struct OStimConfig {
    // ---- Keybindings (65% keyboard defaults) ----
    DWORD keyMenuStart  = VK_OEM_1;       // ';' (Russian 'Ж') — tap menu/start, hold 1.0s solo
    DWORD keyEndScene   = VK_END;         // End
    DWORD keyFreeCam    = VK_OEM_7;       // '\'' (Russian 'Э')
    DWORD keySpeedDown  = VK_OEM_COMMA;   // ','
    DWORD keySpeedUp    = VK_OEM_PERIOD;  // '.'
    DWORD keyAlignMenu  = VK_OEM_2;       // '/'
    DWORD keySearchMenu = 'K';            // K (in-scene only)
    DWORD keyAutoMode   = 'L';            // L (in-scene only)
    DWORD keyPullout       = 'P';            // P (in-scene only)
    DWORD keyToggleHud     = VK_OEM_MINUS;   // '-'
    DWORD keyCinematicCam  = 'C';            // C (in-scene: cycle Director -> POV Actor 0..N -> Off)
    DWORD keyHideAllUi     = 'H';            // H (toggle hiding ALL OStim UI: menus + HUD + hints)
    DWORD keyPhotoMode     = 'J';            // J (in-scene: instant Freeze-Frame PhotoMode toggle)
    DWORD keyAutoLight     = 'U';            // U (in-scene: cycle AutoLight Off/Auto/On; Shift+U: Photo & Lighting Studio)

    // ---- Gameplay ----
    char  language[16]          = "auto"; // "auto", "en", "fr", "de", "it", "es", "pt", "pl", "ru", "ko", "ja", "zh-cn", "zh-tw"
    bool  resetPositionOnEnd    = true;
    bool  autoScaleActors       = true;
    bool  enableContactIK       = true;
    bool  useContactTracks      = true;   // baked hand contacts (data\\contact_tracks.bin), incl. solo self-touch
    bool  enableHeadIK          = true;   // neck/head IK: lips meet their kiss/oral target
    bool  enableLegIK           = true;   // leg IK: planted feet stay planted
    bool  enableBodyPhysics     = true;   // real-time 3D spring-damper + gravity soft-tissue physics (breasts, glutes, belly, scrotum)
    float bodyPhysicsStrength   = 1.0f;   // 0.0 .. 2.0 multiplier for body physics amplitude & gravity sag
    bool  enablePPA             = true;   // Procedural Penis Animations (3D inertia, arousal erection, spline flex, climax throb, thrust impact)
    float ppaStrength           = 1.0f;   // 0.0 .. 2.0 multiplier for PPA physics & climax pulses
    bool  enableBreathingAndSpasms = true; // Procedural chest/belly breathing & orgasm body tremors/spasms
    bool  enableHairBaldFix     = false;  // postponed: disabled by default (POV hair-culling BBox hook remains active)
    float npcSearchRadius       = 12.0f;  // meters (4.0 .. 40.0)
    float furnitureSearchRadius = 6.0f;   // meters (2.0 .. 20.0)
    bool  autoUseFurniture      = false;
    bool  enablePenetrationAim  = true;   // vaginal/anal scenes: aim at the partner on top of the scene's bend
    float maxPartnerScaleChange = 0.08f;  // auto-scale: max partner resize relative to original size (0.0 .. 0.25)

    // ---- Undressing ----
    bool  autoUndress           = true;
    bool  undressAtStart        = false;
    bool  partialUndressing     = true;
    int   vsuMode               = 1;      // VSU: 0=Off (classic), 1=Staged (Outerwear->Underwear->Nude), 2=BottomOnly (Quickie)
    bool  enableUndressAnim     = true;   // VSU step transition cadence / intro cue
    bool  applyAnatomy          = true;
    bool  redressOnEnd          = true;
    bool  noDirt                = true;   // keep scene actors clean: wash env dirt + blood (start, each stage, every 1 s, end)

    // ---- Physiology (Block 1: OCum Ascended, OSweat, OBlush, OInflation) ----
    bool  enableCumEffects      = true;   // Directed PTFX jets synced with PPA climaxThrob
    bool  enableCumDecals       = true;   // Context-aware body stain layers + ground decals
    float cumStrength           = 1.0f;   // 0.0 .. 2.0
    float cumDurationSec        = 180.0f; // 30.0 .. 600.0 (drying timer; washed earlier in water)
    bool  enableSweat           = true;   // Continuous sweat & glossy skin wetness driven by arousal/stamina
    float sweatStrength         = 1.0f;   // 0.0 .. 2.0
    bool  enableBlush           = true;   // Dynamic facial blush overlay peaking at climax/afterglow
    float blushStrength         = 1.0f;   // 0.0 .. 2.0
    bool  enableInflation       = true;   // Smooth CrExpressions belly morph inflation on internal climaxes
    float inflationStrength     = 1.0f;   // 0.0 .. 2.0
    float inflationDurationSec  = 120.0f; // 20.0 .. 600.0 (smooth deflation back to ped baseline)

    // ---- Appearance ----
    bool             rememberAppearance = false;
    FemaleAppearance defaultFemale{};
    MaleAppearance   defaultMale{};

    // ---- Excitement ----
    float maleExcitementMult    = 1.0f;   // 0.1 .. 5.0
    float femaleExcitementMult  = 1.0f;   // 0.1 .. 5.0
    float excitementDecayRate   = 0.35f;  // /sec (0.0 .. 5.0)
    float postOrgasmExcitement  = 15.0f;  // 0.0 .. 80.0
    float climaxDurationSec     = 5.0f;   // 1.0 .. 20.0
    bool  useAutoClimaxAnims    = true;
    bool  enableAfterglow       = true;   // post-orgasm 7.5s dreamy afterglow mood & soft breathing recovery
    bool  enableClimaxAhegao    = true;   // ecstatic upward eye-roll & subtle tongue peek at orgasm peak
    bool  enableEdging          = false;  // hold excitement on the brink (96%) until manual climax (P)
    bool  enableClimaxSlowMo    = false;  // subtle animation time-dilation during climax peak
    bool  endOnPlayerOrgasm     = false;
    bool  endOnAllOrgasm        = false;

    // ---- AutoMode ----
    bool  enableAutoModeDefault       = false;
    bool  autoSpeedControl            = true;
    float autoModeAnimDurationSec     = 20.0f;  // 5.0 .. 90.0
    float autoModeForeplayThreshold   = 35.0f;  // 10.0 .. 90.0
    float autoModeForeplayDurationSec = 16.0f;  // 4.0 .. 90.0
    bool  autoModePullout             = true;
    float autoModePulloutThreshold    = 88.0f;  // 50.0 .. 98.0

    // ---- Audio ----
    bool  enableAudio       = true;
    float audioVolume       = 0.75f;  // 0.0 .. 1.0
    float moanVolume        = 1.0f;   // 0.0 .. 1.0
    float sfxVolume         = 1.0f;   // 0.0 .. 1.0
    float moanIntervalScale = 1.0f;   // 0.3 .. 3.0
    bool  enableStrokeFoley = true;

    // ---- Facial ----
    bool  enableFacial         = true;
    bool  useNativeMood        = true;
    float facialIntensity      = 1.0f;   // 0.2 .. 1.5
    bool  useJsonExpressions   = true;   // data\facial expressions\*.json; false = built-in presets only
    bool  enableAutoEyeContact = true;   // dynamic eye tracking toward closest partner's face

    // ---- Camera ----
    bool  freeCamAutoOnStart      = false;
    bool  freeCamStartOrbit       = false;
    float freeCamSpeed            = 3.0f;   // m/s (0.5 .. 15.0)
    float freeCamFov              = 55.0f;  // degrees (25.0 .. 100.0)
    bool  cinematicAutoOnStart    = false;  // auto-start Cinematic Director when scene begins
    float cinematicCutIntervalSec = 9.0f;   // seconds between automatic cinematic shot cuts (3.0 .. 30.0)
    bool  cinematicClimaxFocus    = true;   // instant hero close-up cut on orgasm
    float cinematicHandheld       = 0.70f;  // organic handheld sway strength (0.0 .. 1.5)
    bool  cinematicWallAvoid      = true;   // LOS wall/geometry pullback for cinematic camera

    // ---- Lighting (AutoLight & Studio Rig) ----
    int   autoLightMode         = 1;      // 0=Off, 1=Auto (night/interior), 2=AlwaysOn
    int   autoLightPreset       = 0;      // 0=Neutral, 1=WarmSunset, 2=ViceNeon, 3=Moonlight, 4=Candle
    float autoLightIntensity    = 1.35f;  // 0.2 .. 4.0
    float autoLightRange        = 4.5f;   // meters (1.5 .. 12.0)
    float autoLightRimStrength  = 0.75f;  // 0.0 .. 2.0 (back/hair edge separation)
    bool  autoLightCrotchFill   = true;   // soft scene/intimate hip midpoint fill

    // ---- PhotoMode & Depth of Field ----
    bool  dofEnabled            = false;  // Depth of Field in PhotoMode / FreeCam
    bool  dofAutoFocus          = true;   // auto-track active focus actor eyes
    float dofStrength           = 0.65f;  // aperture blur strength (0.0 .. 1.0)
    bool  dofDirectorEnabled    = false;  // also apply DoF in Cinematic Director mode
    float photoModeRollStepDeg  = 3.0f;   // Dutch angle roll step per key tap (1.0 .. 15.0 deg)

    // ---- HUD ----
    bool  showExcitementBars    = true;
    bool  matchBarColorToGender = false;
    bool  showKeyHints          = true;

    // ---- Living World (Block 5: Multi-Thread, Social/Crime, Aftercare, Romance/Economy, Archive, OEquip, Vehicle) ----
    bool  enableBgNpcScenes     = false;  // autonomous ONights background NPC scenes
    int   bgNpcMaxThreads       = 2;      // max parallel background NPC threads (1..3)
    float bgNpcSpawnIntervalSec = 45.0f;  // seconds between autonomous spawn checks (10..300)
    float bgNpcSearchRadius     = 22.0f;  // search radius for background NPC pairs (8..45m)
    bool  enableSocialReactions = true;   // bystanders react in public places (watch, film, embarrass, report)
    bool  privateMode           = false;  // ignore bystanders & disable public crime consequences
    bool  enablePoliceCrime     = true;   // public indecency wanted level & fine after witness reports
    int   publicFineAmount      = 200;    // cash fine applied on public indecency report ($0..$2000)
    bool  enableAftercare       = true;   // smooth post-scene cuddle/idle/rest/smoke transition on End
    float aftercareDurationSec  = 8.0f;   // duration of post-scene aftercare (2.5..30s)
    int   aftercareMode         = 0;      // 0=Auto, 1=CuddleIdle, 2=RestSleep, 3=SmokeRelax, 4=GentleRedress
    bool  enableRomanceSystem   = true;   // persistent per-NPC affinity, lovers & flirt/gift memory
    bool  enableEconomyServices = true;   // hire NPCs or work as escort for cash
    bool  enablePrivateArchive  = true;   // persistent stats journal, favorite poses & encounter diary
    bool  archiveAutoScreenshot = true;   // automatic memory screenshot capture on climax / scene milestones
    bool  enableAutoStrapon     = true;   // auto-equip strapon for female actors in F+F / pegging scenes
    bool  enableSceneProps      = true;   // tag-driven toys, cuffs, blindfold & relaxation props
    bool  enableVehicleRocking  = true;   // rhythmic vehicle suspension rocking synced to scene speed
    float vehicleRockingStrength = 1.0f;  // 0.0 .. 2.0 suspension rocking amplitude

    // ---- Compatibility (debug / unknown game builds; not touched by resetGameplayDefaults) ----
    bool  allowSignatureResolve = false;  // run on an unknown game build if all core addresses are found
    bool  dumpSignatureBytes    = false;  // known build only: write OStimGTA_signature_bytes.txt once
    int   hairClothFix          = 0;      // 0 = off, 1 = log only, 2 = feed the scene pose to hair/cloth colliders (see cloth_pose_hook.h)
    bool  poseRecord            = false;  // debug: record the player's helper bones outside scenes to OStimGTA_pose_rec.csv

    // Resets all gameplay/UI settings to defaults without wiping custom keybindings or paths.
    void resetGameplayDefaults() {
        const OStimConfig def{};
        std::snprintf(language, sizeof(language), "%s", def.language);
        resetPositionOnEnd          = def.resetPositionOnEnd;
        autoScaleActors             = def.autoScaleActors;
        enableContactIK             = def.enableContactIK;
        useContactTracks            = def.useContactTracks;
        enableHeadIK                = def.enableHeadIK;
        enableLegIK                 = def.enableLegIK;
        enableBodyPhysics           = def.enableBodyPhysics;
        bodyPhysicsStrength         = def.bodyPhysicsStrength;
        enablePPA                   = def.enablePPA;
        ppaStrength                 = def.ppaStrength;
        enableBreathingAndSpasms    = def.enableBreathingAndSpasms;
        npcSearchRadius             = def.npcSearchRadius;
        furnitureSearchRadius       = def.furnitureSearchRadius;
        autoUseFurniture            = def.autoUseFurniture;
        enablePenetrationAim        = def.enablePenetrationAim;
        maxPartnerScaleChange       = def.maxPartnerScaleChange;

        autoUndress                 = def.autoUndress;
        undressAtStart              = def.undressAtStart;
        partialUndressing           = def.partialUndressing;
        vsuMode                     = def.vsuMode;
        enableUndressAnim           = def.enableUndressAnim;
        applyAnatomy                = def.applyAnatomy;
        redressOnEnd                = def.redressOnEnd;
        noDirt                      = def.noDirt;

        enableCumEffects            = def.enableCumEffects;
        enableCumDecals             = def.enableCumDecals;
        cumStrength                 = def.cumStrength;
        cumDurationSec              = def.cumDurationSec;
        enableSweat                 = def.enableSweat;
        sweatStrength               = def.sweatStrength;
        enableBlush                 = def.enableBlush;
        blushStrength               = def.blushStrength;
        enableInflation             = def.enableInflation;
        inflationStrength           = def.inflationStrength;
        inflationDurationSec        = def.inflationDurationSec;

        rememberAppearance          = def.rememberAppearance;
        defaultFemale               = def.defaultFemale;
        defaultMale                 = def.defaultMale;

        maleExcitementMult          = def.maleExcitementMult;
        femaleExcitementMult        = def.femaleExcitementMult;
        excitementDecayRate         = def.excitementDecayRate;
        postOrgasmExcitement        = def.postOrgasmExcitement;
        climaxDurationSec           = def.climaxDurationSec;
        useAutoClimaxAnims          = def.useAutoClimaxAnims;
        enableAfterglow             = def.enableAfterglow;
        enableClimaxAhegao          = def.enableClimaxAhegao;
        enableEdging                = def.enableEdging;
        enableClimaxSlowMo          = def.enableClimaxSlowMo;
        endOnPlayerOrgasm           = def.endOnPlayerOrgasm;
        endOnAllOrgasm              = def.endOnAllOrgasm;

        enableAutoModeDefault       = def.enableAutoModeDefault;
        autoSpeedControl            = def.autoSpeedControl;
        autoModeAnimDurationSec     = def.autoModeAnimDurationSec;
        autoModeForeplayThreshold   = def.autoModeForeplayThreshold;
        autoModeForeplayDurationSec = def.autoModeForeplayDurationSec;
        autoModePullout             = def.autoModePullout;
        autoModePulloutThreshold    = def.autoModePulloutThreshold;

        enableAudio                 = def.enableAudio;
        audioVolume                 = def.audioVolume;
        moanVolume                  = def.moanVolume;
        sfxVolume                   = def.sfxVolume;
        moanIntervalScale           = def.moanIntervalScale;
        enableStrokeFoley           = def.enableStrokeFoley;

        enableFacial                = def.enableFacial;
        useNativeMood               = def.useNativeMood;
        facialIntensity             = def.facialIntensity;
        useJsonExpressions          = def.useJsonExpressions;
        enableAutoEyeContact        = def.enableAutoEyeContact;

        freeCamAutoOnStart          = def.freeCamAutoOnStart;
        freeCamStartOrbit           = def.freeCamStartOrbit;
        freeCamSpeed                = def.freeCamSpeed;
        freeCamFov                  = def.freeCamFov;
        cinematicAutoOnStart        = def.cinematicAutoOnStart;
        cinematicCutIntervalSec     = def.cinematicCutIntervalSec;
        cinematicClimaxFocus        = def.cinematicClimaxFocus;
        cinematicHandheld           = def.cinematicHandheld;
        cinematicWallAvoid          = def.cinematicWallAvoid;

        autoLightMode               = def.autoLightMode;
        autoLightPreset             = def.autoLightPreset;
        autoLightIntensity          = def.autoLightIntensity;
        autoLightRange              = def.autoLightRange;
        autoLightRimStrength        = def.autoLightRimStrength;
        autoLightCrotchFill         = def.autoLightCrotchFill;

        dofEnabled                  = def.dofEnabled;
        dofAutoFocus                = def.dofAutoFocus;
        dofStrength                 = def.dofStrength;
        dofDirectorEnabled          = def.dofDirectorEnabled;
        photoModeRollStepDeg        = def.photoModeRollStepDeg;

        showExcitementBars          = def.showExcitementBars;
        matchBarColorToGender       = def.matchBarColorToGender;
        showKeyHints                = def.showKeyHints;

        enableBgNpcScenes           = def.enableBgNpcScenes;
        bgNpcMaxThreads             = def.bgNpcMaxThreads;
        bgNpcSpawnIntervalSec       = def.bgNpcSpawnIntervalSec;
        bgNpcSearchRadius           = def.bgNpcSearchRadius;
        enableSocialReactions       = def.enableSocialReactions;
        privateMode                 = def.privateMode;
        enablePoliceCrime           = def.enablePoliceCrime;
        publicFineAmount            = def.publicFineAmount;
        enableAftercare             = def.enableAftercare;
        aftercareDurationSec        = def.aftercareDurationSec;
        aftercareMode               = def.aftercareMode;
        enableRomanceSystem         = def.enableRomanceSystem;
        enableEconomyServices       = def.enableEconomyServices;
        enablePrivateArchive        = def.enablePrivateArchive;
        archiveAutoScreenshot       = def.archiveAutoScreenshot;
        enableAutoStrapon           = def.enableAutoStrapon;
        enableSceneProps            = def.enableSceneProps;
        enableVehicleRocking        = def.enableVehicleRocking;
        vehicleRockingStrength      = def.vehicleRockingStrength;
    }

    // ---- Paths ----
    std::string dataDir;            // Resolved asset root (animations, data, icons, sounds, translations)
    std::string configuredDataDir;  // Raw value from INI (may be empty for auto-detect)
    std::string iniPath;            // Full path to OStimGTA.ini

    static constexpr const char* kDevFallbackDataDir =
        "z:\\PycharmProjects\\GTA-mods\\mod_OStim_GTA\\dist\\OStimGTA";

    // ---- Helpers ----
    static bool dirExists(const std::string& path) {
        if (path.empty()) return false;
        const DWORD attr = GetFileAttributesA(path.c_str());
        return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
    }

    static bool isValidDataDir(const std::string& path) {
        if (!dirExists(path)) return false;
        return dirExists(path + "\\animations") || dirExists(path + "\\data") || dirExists(path + "\\icons");
    }

    static std::string trim(const std::string& s) {
        size_t a = 0;
        while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
        size_t b = s.size();
        while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
        return s.substr(a, b - a);
    }

    static std::string toUpperAscii(std::string s) {
        for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return s;
    }

    static bool parseBool(const std::string& val, bool fallback) {
        const std::string u = toUpperAscii(trim(val));
        if (u == "1" || u == "TRUE" || u == "YES" || u == "ON") return true;
        if (u == "0" || u == "FALSE" || u == "NO" || u == "OFF") return false;
        return fallback;
    }

    static float parseFloat(const std::string& val, float fallback, float lo, float hi) {
        const std::string t = trim(val);
        if (t.empty()) return fallback;
        char* end = nullptr;
        const float v = std::strtof(t.c_str(), &end);
        if (end == t.c_str() || !std::isfinite(v)) return fallback;
        return std::clamp(v, lo, hi);
    }

    static int parseInt(const std::string& val, int fallback, int lo, int hi) {
        const std::string t = trim(val);
        if (t.empty()) return fallback;
        char* end = nullptr;
        const long v = std::strtol(t.c_str(), &end, 10);
        if (end == t.c_str()) return fallback;
        return std::clamp(static_cast<int>(v), lo, hi);
    }

    // Parses hex (0xBA), decimal (186), single ASCII char (';', 'K'), or symbolic name (VK_OEM_1, END, SEMICOLON).
    static DWORD parseVk(const std::string& val, DWORD fallback) {
        std::string t = trim(val);
        if (t.empty()) return fallback;

        // Strip inline comments after whitespace + '#' or "//"
        const size_t hashPos = t.find('#');
        if (hashPos != std::string::npos) t = trim(t.substr(0, hashPos));
        const size_t slashPos = t.find("//");
        if (slashPos != std::string::npos) t = trim(t.substr(0, slashPos));
        if (t.empty()) return fallback;

        // Single character literal (e.g. ";", "'", ",", ".", "/", "-", "K")
        if (t.size() == 1) {
            const unsigned char ch = static_cast<unsigned char>(t[0]);
            if (ch >= 'a' && ch <= 'z') return static_cast<DWORD>(ch - 'a' + 'A');
            if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) return static_cast<DWORD>(ch);
            switch (ch) {
                case ';': return VK_OEM_1;
                case '\'': return VK_OEM_7;
                case ',': return VK_OEM_COMMA;
                case '.': return VK_OEM_PERIOD;
                case '/': return VK_OEM_2;
                case '-': return VK_OEM_MINUS;
                case '[': return VK_OEM_4;
                case ']': return VK_OEM_6;
                case '\\': return VK_OEM_5;
                default: break;
            }
        }

        const std::string u = toUpperAscii(t);
        if (u == "0X" || u == "NONE" || u == "DISABLED") return 0;

        // Hex or decimal integer
        if (u.size() > 2 && u[0] == '0' && u[1] == 'X') {
            char* end = nullptr;
            const unsigned long n = std::strtoul(u.c_str(), &end, 16);
            if (end != u.c_str() && n <= 0xFFul) return static_cast<DWORD>(n);
        } else if (std::isdigit(static_cast<unsigned char>(u[0]))) {
            char* end = nullptr;
            const unsigned long n = std::strtoul(u.c_str(), &end, 10);
            if (end != u.c_str() && *end == '\0' && n <= 0xFFul) return static_cast<DWORD>(n);
        }

        // Strip optional "VK_" prefix
        const std::string k = (u.rfind("VK_", 0) == 0) ? u.substr(3) : u;
        if (k == "OEM_1" || k == "SEMICOLON")         return VK_OEM_1;
        if (k == "OEM_7" || k == "APOSTROPHE" || k == "QUOTE") return VK_OEM_7;
        if (k == "OEM_COMMA" || k == "COMMA")         return VK_OEM_COMMA;
        if (k == "OEM_PERIOD" || k == "PERIOD")       return VK_OEM_PERIOD;
        if (k == "OEM_2" || k == "SLASH")             return VK_OEM_2;
        if (k == "OEM_MINUS" || k == "MINUS")         return VK_OEM_MINUS;
        if (k == "OEM_PLUS" || k == "PLUS")           return VK_OEM_PLUS;
        if (k == "OEM_4" || k == "LBRACKET")          return VK_OEM_4;
        if (k == "OEM_6" || k == "RBRACKET")          return VK_OEM_6;
        if (k == "OEM_5" || k == "BACKSLASH")         return VK_OEM_5;
        if (k == "END")                               return VK_END;
        if (k == "HOME")                              return VK_HOME;
        if (k == "DELETE" || k == "DEL")              return VK_DELETE;
        if (k == "INSERT" || k == "INS")              return VK_INSERT;
        if (k == "PRIOR" || k == "PGUP" || k == "PAGEUP")   return VK_PRIOR;
        if (k == "NEXT" || k == "PGDN" || k == "PAGEDOWN")  return VK_NEXT;
        if (k == "BACK" || k == "BACKSPACE")          return VK_BACK;
        if (k == "TAB")                               return VK_TAB;
        if (k == "SPACE")                             return VK_SPACE;
        if (k == "RETURN" || k == "ENTER")            return VK_RETURN;
        if (k == "ESCAPE" || k == "ESC")              return VK_ESCAPE;
        if (k.size() >= 2 && k[0] == 'F' && std::isdigit(static_cast<unsigned char>(k[1]))) {
            const int fn = std::atoi(k.c_str() + 1);
            if (fn >= 1 && fn <= 24) return static_cast<DWORD>(VK_F1 + (fn - 1));
        }

        return fallback;
    }

    // Compact label for HUD key-hint strips (e.g. ";", "End", "'", ",", ".", "/", "-", "K")
    static std::string vkToShortLabel(DWORD vk) {
        if (vk == 0) return "-";
        if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
            return std::string(1, static_cast<char>(vk));
        }
        if (vk >= VK_F1 && vk <= VK_F24) {
            return "F" + std::to_string(vk - VK_F1 + 1);
        }
        switch (vk) {
            case VK_OEM_1:      return ";";
            case VK_OEM_7:      return "'";
            case VK_OEM_COMMA:  return ",";
            case VK_OEM_PERIOD: return ".";
            case VK_OEM_2:      return "/";
            case VK_OEM_MINUS:  return "-";
            case VK_OEM_PLUS:   return "=";
            case VK_OEM_4:      return "[";
            case VK_OEM_6:      return "]";
            case VK_OEM_5:      return "\\";
            case VK_END:        return "End";
            case VK_HOME:       return "Home";
            case VK_DELETE:     return "Del";
            case VK_INSERT:     return "Ins";
            case VK_PRIOR:      return "PgUp";
            case VK_NEXT:       return "PgDn";
            case VK_BACK:       return "Bksp";
            case VK_TAB:        return "Tab";
            case VK_SPACE:      return "Space";
            case VK_RETURN:     return "Enter";
            case VK_ESCAPE:     return "Esc";
            default: {
                char buf[16];
                std::snprintf(buf, sizeof(buf), "0x%02X", static_cast<unsigned>(vk));
                return std::string(buf);
            }
        }
    }

    // Symbolic INI token written when saving OStimGTA.ini
    static std::string vkToIniToken(DWORD vk) {
        if (vk == 0) return "NONE";
        if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
            return std::string(1, static_cast<char>(vk));
        }
        if (vk >= VK_F1 && vk <= VK_F24) {
            return "F" + std::to_string(vk - VK_F1 + 1);
        }
        switch (vk) {
            case VK_OEM_1:      return "VK_OEM_1";
            case VK_OEM_7:      return "VK_OEM_7";
            case VK_OEM_COMMA:  return "VK_OEM_COMMA";
            case VK_OEM_PERIOD: return "VK_OEM_PERIOD";
            case VK_OEM_2:      return "VK_OEM_2";
            case VK_OEM_MINUS:  return "VK_OEM_MINUS";
            case VK_OEM_PLUS:   return "VK_OEM_PLUS";
            case VK_OEM_4:      return "VK_OEM_4";
            case VK_OEM_6:      return "VK_OEM_6";
            case VK_OEM_5:      return "VK_OEM_5";
            case VK_END:        return "VK_END";
            case VK_HOME:       return "VK_HOME";
            case VK_DELETE:     return "VK_DELETE";
            case VK_PRIOR:      return "VK_PRIOR";
            case VK_NEXT:       return "VK_NEXT";
            case VK_BACK:       return "VK_BACK";
            case VK_TAB:        return "VK_TAB";
            case VK_SPACE:      return "VK_SPACE";
            default: {
                char buf[16];
                std::snprintf(buf, sizeof(buf), "0x%02X", static_cast<unsigned>(vk));
                return std::string(buf);
            }
        }
    }

    // Resolves effective dataDir with automatic dev-tree fallback
    void resolveDataDir(const std::string& dllDir, const std::string& gameDir = {}) {
        auto normSep = [](std::string p) {
#ifdef OSTIM_PENGVIN
            for (char& c : p) if (c == '\\') c = '/';
#endif
            return p;
        };
        auto stripSlash = [&](std::string p) {
            p = normSep(std::move(p));
            while (p.size() > 3 && (p.back() == '\\' || p.back() == '/')) p.pop_back();
            return p;
        };
#ifdef OSTIM_PENGVIN
        const char sep = '/';
#else
        const char sep = '\\';
#endif
        if (!configuredDataDir.empty()) {
            const std::string cand = stripSlash(configuredDataDir);
            if (isValidDataDir(cand)) {
                dataDir = cand;
                return;
            }
        }

        const std::string dllCand = dllDir.empty() ? std::string() : stripSlash(dllDir + sep + "OStimGTA");
        if (isValidDataDir(dllCand)) {
            dataDir = dllCand;
            return;
        }
#ifdef OSTIM_PENGVIN
        // PengVIn layouts: assets may live in OStimGTA/ (or case variants) inside mod_dir,
        // beside the .so on disk (dladdr), inside host->data_dir, directly in mod_dir,
        // or in the parent mods/ folder (mods/OStimGTA, matching Windows layout).
        auto tryNamedSubdirs = [&](const std::string& root) -> bool {
            const std::string base = stripSlash(root);
            if (base.empty()) return false;
            static constexpr const char* kNames[] = {"OStimGTA", "ostimgta", "OstimGTA", "OStim", "ostim"};
            for (const char* name : kNames) {
                const std::string cand = base + "/" + name;
                if (isValidDataDir(cand)) {
                    dataDir = cand;
                    return true;
                }
            }
            return false;
        };
        auto tryDirect = [&](const std::string& root) -> bool {
            const std::string base = stripSlash(root);
            if (!base.empty() && isValidDataDir(base)) {
                dataDir = base;
                return true;
            }
            return false;
        };
        auto parentOf = [&](const std::string& p) -> std::string {
            const std::string s = stripSlash(p);
            const size_t slash = s.find_last_of('/');
            return (slash != std::string::npos && slash > 0) ? s.substr(0, slash) : std::string();
        };

        const std::string soDir   = pv_get_so_dir() ? std::string(pv_get_so_dir()) : std::string();
        const std::string pvData  = pv_get_data_dir() ? std::string(pv_get_data_dir()) : std::string();

        if (tryNamedSubdirs(dllDir) || tryDirect(dllDir)) return;
        if (tryNamedSubdirs(soDir)  || tryDirect(soDir))  return;
        if (tryNamedSubdirs(pvData) || tryDirect(pvData)) return;
        if (tryNamedSubdirs(parentOf(dllDir))) return;
        if (tryNamedSubdirs(parentOf(soDir)))  return;
#endif

        if (!gameDir.empty()) {
            const std::string modsCand = stripSlash(gameDir + sep + "mods" + sep + "OStimGTA");
            if (isValidDataDir(modsCand)) {
                dataDir = modsCand;
                return;
            }
            const std::string gameCand = stripSlash(gameDir + sep + "OStimGTA");
            if (isValidDataDir(gameCand)) {
                dataDir = gameCand;
                return;
            }
        }

        if (isValidDataDir(kDevFallbackDataDir)) {
            dataDir = kDevFallbackDataDir;
            return;
        }

        dataDir = !dllCand.empty() ? dllCand : std::string(kDevFallbackDataDir);
    }

    // Loads OStimGTA.ini from <dllDir>\OStimGTA.ini, auto-creating it on first run.
    bool loadFromIni(const std::string& dllDir, const std::string& gameDir = {}) {
#ifdef OSTIM_PENGVIN
        iniPath = dllDir.empty() ? "OStimGTA.ini" : (dllDir + "/OStimGTA.ini");
#else
        iniPath = dllDir.empty() ? "OStimGTA.ini" : (dllDir + "\\OStimGTA.ini");
#endif

        std::ifstream f(iniPath);
        if (!f.is_open()) {
            resolveDataDir(dllDir, gameDir);
            saveToIni(iniPath);
            return true;
        }

        std::string section;
        std::string line;
        while (std::getline(f, line)) {
            // Strip UTF-8 BOM if present on first line
            if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
                static_cast<unsigned char>(line[1]) == 0xBB &&
                static_cast<unsigned char>(line[2]) == 0xBF) {
                line.erase(0, 3);
            }
            std::string s = trim(line);
            if (s.empty() || s[0] == ';' || s[0] == '#') continue;

            if (s.front() == '[' && s.back() == ']') {
                section = toUpperAscii(trim(s.substr(1, s.size() - 2)));
                continue;
            }

            const size_t eq = s.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = toUpperAscii(trim(s.substr(0, eq)));
            std::string val = trim(s.substr(eq + 1));

            // Strip trailing comments (unless value is a path containing ';' or single char ';')
            if (section != "PATHS") {
                const size_t sc = val.find(" ;");
                if (sc != std::string::npos) val = trim(val.substr(0, sc));
                const size_t hc = val.find(" #");
                if (hc != std::string::npos) val = trim(val.substr(0, hc));
            }

            if (section == "KEYS") {
                if      (key == "KEYMENUSTART")  keyMenuStart  = parseVk(val, keyMenuStart);
                else if (key == "KEYENDSCENE")   keyEndScene   = parseVk(val, keyEndScene);
                else if (key == "KEYFREECAM")    keyFreeCam    = parseVk(val, keyFreeCam);
                else if (key == "KEYSPEEDDOWN")  keySpeedDown  = parseVk(val, keySpeedDown);
                else if (key == "KEYSPEEDUP")    keySpeedUp    = parseVk(val, keySpeedUp);
                else if (key == "KEYALIGNMENU")  keyAlignMenu  = parseVk(val, keyAlignMenu);
                else if (key == "KEYSEARCHMENU") keySearchMenu = parseVk(val, keySearchMenu);
                else if (key == "KEYAUTOMODE")   keyAutoMode   = parseVk(val, keyAutoMode);
                else if (key == "KEYPULLOUT")      keyPullout      = parseVk(val, keyPullout);
                else if (key == "KEYTOGGLEHUD")    keyToggleHud    = parseVk(val, keyToggleHud);
                else if (key == "KEYCINEMATICCAM") keyCinematicCam = parseVk(val, keyCinematicCam);
                else if (key == "KEYHIDEALLUI")    keyHideAllUi    = parseVk(val, keyHideAllUi);
                else if (key == "KEYPHOTOMODE")    keyPhotoMode    = parseVk(val, keyPhotoMode);
                else if (key == "KEYAUTOLIGHT")    keyAutoLight    = parseVk(val, keyAutoLight);
            } else if (section == "GAMEPLAY") {
                if      (key == "LANGUAGE") {
                    std::string lv = trim(val);
                    for (char& ch : lv) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                    if (!lv.empty()) {
                        std::snprintf(language, sizeof(language), "%s", lv.c_str());
                    }
                }
                else if (key == "RESETPOSITIONONEND")       resetPositionOnEnd       = parseBool(val, resetPositionOnEnd);
                else if (key == "AUTOSCALEACTORS")          autoScaleActors          = parseBool(val, autoScaleActors);
                else if (key == "ENABLECONTACTIK")          enableContactIK          = parseBool(val, enableContactIK);
                else if (key == "USECONTACTTRACKS")         useContactTracks         = parseBool(val, useContactTracks);
                else if (key == "ENABLEHEADIK")             enableHeadIK             = parseBool(val, enableHeadIK);
                else if (key == "ENABLELEGIK")              enableLegIK              = parseBool(val, enableLegIK);
                else if (key == "ENABLEBODYPHYSICS")        enableBodyPhysics        = parseBool(val, enableBodyPhysics);
                else if (key == "BODYPHYSICSSTRENGTH")      bodyPhysicsStrength      = parseFloat(val, bodyPhysicsStrength, 0.0f, 2.0f);
                else if (key == "ENABLEPPA")                enablePPA                = parseBool(val, enablePPA);
                else if (key == "PPASTRENGTH")              ppaStrength              = parseFloat(val, ppaStrength, 0.0f, 2.0f);
                else if (key == "ENABLEBREATHINGANDSPASMS") enableBreathingAndSpasms = parseBool(val, enableBreathingAndSpasms);
                else if (key == "ENABLEHAIRBALDFIX")        enableHairBaldFix        = parseBool(val, enableHairBaldFix);
                else if (key == "NPCSEARCHRADIUS")          npcSearchRadius          = parseFloat(val, npcSearchRadius, 4.0f, 40.0f);
                else if (key == "FURNITURESEARCHRADIUS")    furnitureSearchRadius    = parseFloat(val, furnitureSearchRadius, 2.0f, 20.0f);
                else if (key == "AUTOUSEFURNITURE")         autoUseFurniture         = parseBool(val, autoUseFurniture);
                else if (key == "ENABLEPENETRATIONAIM")     enablePenetrationAim     = parseBool(val, enablePenetrationAim);
                else if (key == "MAXPARTNERSCALECHANGE")    maxPartnerScaleChange    = parseFloat(val, maxPartnerScaleChange, 0.0f, 0.25f);
                // Backward-compatible legacy keys from older OStimGTA.ini
                else if (key == "AUTOUNDRESS")           autoUndress           = parseBool(val, autoUndress);
                else if (key == "APPLYANATOMY")          applyAnatomy          = parseBool(val, applyAnatomy);
                else if (key == "REDRESSONEND")          redressOnEnd          = parseBool(val, redressOnEnd);
                else if (key == "ENABLEAUTOMODEDEFAULT") enableAutoModeDefault = parseBool(val, enableAutoModeDefault);
            } else if (section == "UNDRESSING") {
                if      (key == "AUTOUNDRESS")       autoUndress       = parseBool(val, autoUndress);
                else if (key == "UNDRESSATSTART")    undressAtStart    = parseBool(val, undressAtStart);
                else if (key == "PARTIALUNDRESSING") partialUndressing = parseBool(val, partialUndressing);
                else if (key == "VSUMODE")           vsuMode           = parseInt(val, vsuMode, 0, 2);
                else if (key == "ENABLEUNDRESSANIM") enableUndressAnim = parseBool(val, enableUndressAnim);
                else if (key == "APPLYANATOMY")      applyAnatomy      = parseBool(val, applyAnatomy);
                else if (key == "REDRESSONEND")      redressOnEnd      = parseBool(val, redressOnEnd);
                else if (key == "NODIRT")            noDirt            = parseBool(val, noDirt);
            } else if (section == "PHYSIOLOGY") {
                if      (key == "ENABLECUMEFFECTS")     enableCumEffects     = parseBool(val, enableCumEffects);
                else if (key == "ENABLECUMDECALS")      enableCumDecals      = parseBool(val, enableCumDecals);
                else if (key == "CUMSTRENGTH")          cumStrength          = parseFloat(val, cumStrength, 0.0f, 2.0f);
                else if (key == "CUMDURATIONSEC")       cumDurationSec       = parseFloat(val, cumDurationSec, 30.0f, 600.0f);
                else if (key == "ENABLESWEAT")          enableSweat          = parseBool(val, enableSweat);
                else if (key == "SWEATSTRENGTH")        sweatStrength        = parseFloat(val, sweatStrength, 0.0f, 2.0f);
                else if (key == "ENABLEBLUSH")          enableBlush          = parseBool(val, enableBlush);
                else if (key == "BLUSHSTRENGTH")        blushStrength        = parseFloat(val, blushStrength, 0.0f, 2.0f);
                else if (key == "ENABLEINFLATION")      enableInflation      = parseBool(val, enableInflation);
                else if (key == "INFLATIONSTRENGTH")    inflationStrength    = parseFloat(val, inflationStrength, 0.0f, 2.0f);
                else if (key == "INFLATIONDURATIONSEC") inflationDurationSec = parseFloat(val, inflationDurationSec, 20.0f, 600.0f);
            } else if (section == "APPEARANCE") {
                if      (key == "REMEMBERAPPEARANCE") rememberAppearance         = parseBool(val, rememberAppearance);
                else if (key == "FEMALENIPPLES")      defaultFemale.nipples      = parseBool(val, defaultFemale.nipples);
                else if (key == "FEMALEAREOLASTYLE")  defaultFemale.areolaStyle  = parseInt(val, defaultFemale.areolaStyle, -1, 5);
                else if (key == "FEMALEGENITALS")     defaultFemale.genitals     = parseBool(val, defaultFemale.genitals);
                else if (key == "FEMALEGENITALPACK")  defaultFemale.genitalPack  = parseInt(val, defaultFemale.genitalPack, -1, 2);
                else if (key == "FEMALEPUBICSTYLE")   defaultFemale.pubicStyle   = parseInt(val, defaultFemale.pubicStyle, -1, 3);
                else if (key == "MALEGENITALS")       defaultMale.genitals       = parseBool(val, defaultMale.genitals);
                else if (key == "MALEPUBICSTYLE")     defaultMale.pubicStyle     = parseInt(val, defaultMale.pubicStyle, -1, 2);
            } else if (section == "EXCITEMENT") {
                if      (key == "MALEEXCITEMENTMULT")   maleExcitementMult   = parseFloat(val, maleExcitementMult, 0.1f, 5.0f);
                else if (key == "FEMALEEXCITEMENTMULT") femaleExcitementMult = parseFloat(val, femaleExcitementMult, 0.1f, 5.0f);
                else if (key == "EXCITEMENTDECAYRATE")  excitementDecayRate  = parseFloat(val, excitementDecayRate, 0.0f, 5.0f);
                else if (key == "POSTORGASMEXCITEMENT") postOrgasmExcitement = parseFloat(val, postOrgasmExcitement, 0.0f, 80.0f);
                else if (key == "CLIMAXDURATIONSEC")    climaxDurationSec    = parseFloat(val, climaxDurationSec, 1.0f, 20.0f);
                else if (key == "USEAUTOCLIMAXANIMS")   useAutoClimaxAnims   = parseBool(val, useAutoClimaxAnims);
                else if (key == "ENABLEAFTERGLOW")      enableAfterglow      = parseBool(val, enableAfterglow);
                else if (key == "ENABLECLIMAXAHEGAO")   enableClimaxAhegao   = parseBool(val, enableClimaxAhegao);
                else if (key == "ENABLEEDGING")         enableEdging         = parseBool(val, enableEdging);
                else if (key == "ENABLECLIMAXSLOWMO")   enableClimaxSlowMo   = parseBool(val, enableClimaxSlowMo);
                else if (key == "ENDONPLAYERORGASM")    endOnPlayerOrgasm    = parseBool(val, endOnPlayerOrgasm);
                else if (key == "ENDONALLORGASM")       endOnAllOrgasm       = parseBool(val, endOnAllOrgasm);
            } else if (section == "AUTOMODE") {
                if      (key == "ENABLEAUTOMODEDEFAULT")       enableAutoModeDefault       = parseBool(val, enableAutoModeDefault);
                else if (key == "AUTOSPEEDCONTROL")            autoSpeedControl            = parseBool(val, autoSpeedControl);
                else if (key == "AUTOMODEANIMDURATIONSEC")     autoModeAnimDurationSec     = parseFloat(val, autoModeAnimDurationSec, 5.0f, 90.0f);
                else if (key == "AUTOMODEFOREPLAYTHRESHOLD")   autoModeForeplayThreshold   = parseFloat(val, autoModeForeplayThreshold, 10.0f, 90.0f);
                else if (key == "AUTOMODEFOREPLAYDURATIONSEC") autoModeForeplayDurationSec = parseFloat(val, autoModeForeplayDurationSec, 4.0f, 90.0f);
                else if (key == "AUTOMODEPULLOUT")             autoModePullout             = parseBool(val, autoModePullout);
                else if (key == "AUTOMODEPULLOUTTHRESHOLD")    autoModePulloutThreshold    = parseFloat(val, autoModePulloutThreshold, 50.0f, 98.0f);
            } else if (section == "AUDIO") {
                if      (key == "ENABLEAUDIO")       enableAudio       = parseBool(val, enableAudio);
                else if (key == "AUDIOVOLUME")       audioVolume       = parseFloat(val, audioVolume, 0.0f, 1.0f);
                else if (key == "MOANVOLUME")        moanVolume        = parseFloat(val, moanVolume, 0.0f, 1.0f);
                else if (key == "SFXVOLUME")         sfxVolume         = parseFloat(val, sfxVolume, 0.0f, 1.0f);
                else if (key == "MOANINTERVALSCALE") moanIntervalScale = parseFloat(val, moanIntervalScale, 0.3f, 3.0f);
                else if (key == "ENABLESTROKEFOLEY") enableStrokeFoley = parseBool(val, enableStrokeFoley);
            } else if (section == "FACIAL") {
                if      (key == "ENABLEFACIAL")         enableFacial         = parseBool(val, enableFacial);
                else if (key == "USENATIVEMOOD")        useNativeMood        = parseBool(val, useNativeMood);
                else if (key == "FACIALINTENSITY")      facialIntensity      = parseFloat(val, facialIntensity, 0.2f, 1.5f);
                else if (key == "USEJSONEXPRESSIONS")   useJsonExpressions   = parseBool(val, useJsonExpressions);
                else if (key == "ENABLEAUTOEYECONTACT") enableAutoEyeContact = parseBool(val, enableAutoEyeContact);
            } else if (section == "CAMERA") {
                if      (key == "FREECAMAUTOONSTART")      freeCamAutoOnStart      = parseBool(val, freeCamAutoOnStart);
                else if (key == "FREECAMSTARTORBIT")       freeCamStartOrbit       = parseBool(val, freeCamStartOrbit);
                else if (key == "FREECAMSPEED")            freeCamSpeed            = parseFloat(val, freeCamSpeed, 0.5f, 15.0f);
                else if (key == "FREECAMFOV")              freeCamFov              = parseFloat(val, freeCamFov, 25.0f, 100.0f);
                else if (key == "CINEMATICAUTOONSTART")    cinematicAutoOnStart    = parseBool(val, cinematicAutoOnStart);
                else if (key == "CINEMATICCUTINTERVALSEC") cinematicCutIntervalSec = parseFloat(val, cinematicCutIntervalSec, 3.0f, 30.0f);
                else if (key == "CINEMATICCLIMAXFOCUS")    cinematicClimaxFocus    = parseBool(val, cinematicClimaxFocus);
                else if (key == "CINEMATICHANDHELD")       cinematicHandheld       = parseFloat(val, cinematicHandheld, 0.0f, 1.5f);
                else if (key == "CINEMATICWALLAVOID")      cinematicWallAvoid      = parseBool(val, cinematicWallAvoid);
            } else if (section == "LIGHTING") {
                if      (key == "AUTOLIGHTMODE")        autoLightMode        = parseInt(val, autoLightMode, 0, 2);
                else if (key == "AUTOLIGHTPRESET")      autoLightPreset      = parseInt(val, autoLightPreset, 0, 4);
                else if (key == "AUTOLIGHTINTENSITY")   autoLightIntensity   = parseFloat(val, autoLightIntensity, 0.2f, 4.0f);
                else if (key == "AUTOLIGHTRANGE")       autoLightRange       = parseFloat(val, autoLightRange, 1.5f, 12.0f);
                else if (key == "AUTOLIGHTRIMSTRENGTH") autoLightRimStrength = parseFloat(val, autoLightRimStrength, 0.0f, 2.0f);
                else if (key == "AUTOLIGHTCROTCHFILL")  autoLightCrotchFill  = parseBool(val, autoLightCrotchFill);
            } else if (section == "PHOTOMODE") {
                if      (key == "DOFENABLED")           dofEnabled           = parseBool(val, dofEnabled);
                else if (key == "DOFAUTOFOCUS")         dofAutoFocus         = parseBool(val, dofAutoFocus);
                else if (key == "DOFSTRENGTH")          dofStrength          = parseFloat(val, dofStrength, 0.0f, 1.0f);
                else if (key == "DOFDIRECTORENABLED")   dofDirectorEnabled   = parseBool(val, dofDirectorEnabled);
                else if (key == "PHOTOMODEROLLSTEPDEG") photoModeRollStepDeg = parseFloat(val, photoModeRollStepDeg, 1.0f, 15.0f);
            } else if (section == "HUD") {
                if      (key == "SHOWEXCITEMENTBARS")    showExcitementBars    = parseBool(val, showExcitementBars);
                else if (key == "MATCHBARCOLORTOGENDER") matchBarColorToGender = parseBool(val, matchBarColorToGender);
                else if (key == "SHOWKEYHINTS")          showKeyHints          = parseBool(val, showKeyHints);
            } else if (section == "LIVINGWORLD") {
                if      (key == "ENABLEBGNPCSCENES")      enableBgNpcScenes      = parseBool(val, enableBgNpcScenes);
                else if (key == "BGNPCMAXTHREADS")        bgNpcMaxThreads        = parseInt(val, bgNpcMaxThreads, 1, 3);
                else if (key == "BGNPCSPAWNINTERVALSEC")  bgNpcSpawnIntervalSec  = parseFloat(val, bgNpcSpawnIntervalSec, 10.0f, 300.0f);
                else if (key == "BGNPCSEARCHRADIUS")      bgNpcSearchRadius      = parseFloat(val, bgNpcSearchRadius, 8.0f, 45.0f);
                else if (key == "ENABLESOCIALREACTIONS")  enableSocialReactions  = parseBool(val, enableSocialReactions);
                else if (key == "PRIVATEMODE")            privateMode            = parseBool(val, privateMode);
                else if (key == "ENABLEPOLICECRIME")      enablePoliceCrime      = parseBool(val, enablePoliceCrime);
                else if (key == "PUBLICFINEAMOUNT")       publicFineAmount       = parseInt(val, publicFineAmount, 0, 2000);
                else if (key == "ENABLEAFTERCARE")        enableAftercare        = parseBool(val, enableAftercare);
                else if (key == "AFTERCAREDURATIONSEC")   aftercareDurationSec   = parseFloat(val, aftercareDurationSec, 2.5f, 30.0f);
                else if (key == "AFTERCAREMODE")          aftercareMode          = parseInt(val, aftercareMode, 0, 4);
                else if (key == "ENABLEROMANCESYSTEM")    enableRomanceSystem    = parseBool(val, enableRomanceSystem);
                else if (key == "ENABLEECONOMYSERVICES")  enableEconomyServices  = parseBool(val, enableEconomyServices);
                else if (key == "ENABLEPRIVATEARCHIVE")   enablePrivateArchive   = parseBool(val, enablePrivateArchive);
                else if (key == "ARCHIVEAUTOSCREENSHOT")  archiveAutoScreenshot  = parseBool(val, archiveAutoScreenshot);
                else if (key == "ENABLEAUTOSTRAPON")      enableAutoStrapon      = parseBool(val, enableAutoStrapon);
                else if (key == "ENABLESCENEPROPS")       enableSceneProps       = parseBool(val, enableSceneProps);
                else if (key == "ENABLEVEHICLEROCKING")   enableVehicleRocking   = parseBool(val, enableVehicleRocking);
                else if (key == "VEHICLEROCKINGSTRENGTH") vehicleRockingStrength = parseFloat(val, vehicleRockingStrength, 0.0f, 2.0f);
            } else if (section == "COMPATIBILITY") {
                if      (key == "ALLOWSIGNATURERESOLVE") allowSignatureResolve = parseBool(val, allowSignatureResolve);
                else if (key == "DUMPSIGNATUREBYTES")    dumpSignatureBytes    = parseBool(val, dumpSignatureBytes);
                else if (key == "HAIRCLOTHFIX")          hairClothFix          = parseInt(val, hairClothFix, 0, 2);
                else if (key == "POSERECORD")            poseRecord            = parseBool(val, poseRecord);
            } else if (section == "PATHS") {
                if (key == "DATADIR") configuredDataDir = val;
            }
        }

        defaultFemale.clamp();
        defaultMale.clamp();
        resolveDataDir(dllDir, gameDir);
        return true;
    }

    // Saves current configuration to OStimGTA.ini (UTF-8, clean comments)
    bool saveToIni(const std::string& pathOverride = {}) const {
        const std::string outPath = pathOverride.empty() ? iniPath : pathOverride;
        if (outPath.empty()) return false;

        std::ofstream f(outPath, std::ios::trunc);
        if (!f.is_open()) return false;

        auto bstr = [](bool v) { return v ? "true" : "false"; };
        char fbuf[32];

        f << "; OStimGTA.ini — Configuration for OStimGTA.asi (Grand Theft Auto VI 1.0.2.1 / ViceHook)\n";
        f << "; Ergonomic 65% keyboard defaults (NO Numpad; zero conflicts with VODKA / Kerosene / BodyDetails / ViceHook)\n";
        f << "; Key values accept VK_* names (VK_OEM_1, VK_END, ...), single letters (K, L, P), or hex codes (0xBA).\n\n";

        f << "[Keys]\n";
        f << "keyMenuStart="  << vkToIniToken(keyMenuStart)  << " ; ';' (RU 'Ж') - tap: menu/2P start, hold 1.0s: solo\n";
        f << "keyEndScene="   << vkToIniToken(keyEndScene)   << " ; End - end active scene\n";
        f << "keyFreeCam="    << vkToIniToken(keyFreeCam)    << " ; ''' (RU 'Э') - toggle FreeCam\n";
        f << "keySpeedDown="  << vkToIniToken(keySpeedDown)  << " ; ',' - decrease animation speed\n";
        f << "keySpeedUp="    << vkToIniToken(keySpeedUp)    << " ; '.' - increase animation speed\n";
        f << "keyAlignMenu="  << vkToIniToken(keyAlignMenu)  << " ; '/' - open 6-DOF Alignment Editor\n";
        f << "keySearchMenu=" << vkToIniToken(keySearchMenu) << " ; K - scene search browser (in-scene)\n";
        f << "keyAutoMode="   << vkToIniToken(keyAutoMode)   << " ; L - toggle Auto-Mode (in-scene)\n";
        f << "keyPullout="      << vkToIniToken(keyPullout)      << " ; P - pullout / climax action (in-scene)\n";
        f << "keyToggleHud="    << vkToIniToken(keyToggleHud)    << " ; '-' - toggle HUD overlay\n";
        f << "keyCinematicCam=" << vkToIniToken(keyCinematicCam) << " ; C - cycle Cinematic Camera Director / First-Person POV (in-scene)\n";
        f << "keyHideAllUi="    << vkToIniToken(keyHideAllUi)    << " ; H - hide/show ALL OStim UI (menus + HUD + hints)\n";
        f << "keyPhotoMode="    << vkToIniToken(keyPhotoMode)    << " ; J - instant Freeze-Frame PhotoMode toggle (in-scene)\n";
        f << "keyAutoLight="    << vkToIniToken(keyAutoLight)    << " ; U - cycle AutoLight Off/Auto/On (Shift+U: Photo & Lighting Studio)\n\n";

        f << "[Gameplay]\n";
        f << "language="              << (language[0] ? language : "auto") << "\n";
        f << "resetPositionOnEnd="    << bstr(resetPositionOnEnd) << "\n";
        f << "enablePenetrationAim="  << bstr(enablePenetrationAim) << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(maxPartnerScaleChange, 0.0f, 0.25f));
        f << "maxPartnerScaleChange=" << fbuf << "\n";
        f << "autoScaleActors="       << bstr(autoScaleActors)    << "\n";
        f << "enableContactIK="       << bstr(enableContactIK)    << "\n";
        f << "useContactTracks="      << bstr(useContactTracks)   << "\n";
        f << "enableHeadIK="          << bstr(enableHeadIK)       << "\n";
        f << "enableLegIK="           << bstr(enableLegIK)        << "\n";
        f << "enableBodyPhysics="     << bstr(enableBodyPhysics)  << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(bodyPhysicsStrength, 0.0f, 2.0f));
        f << "bodyPhysicsStrength="   << fbuf << "\n";
        f << "enablePPA="             << bstr(enablePPA)          << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(ppaStrength, 0.0f, 2.0f));
        f << "ppaStrength="           << fbuf << "\n";
        f << "enableBreathingAndSpasms=" << bstr(enableBreathingAndSpasms) << "\n";
        f << "enableHairBaldFix="     << bstr(enableHairBaldFix)  << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.1f", std::clamp(npcSearchRadius, 4.0f, 40.0f));
        f << "npcSearchRadius="       << fbuf << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.1f", std::clamp(furnitureSearchRadius, 2.0f, 20.0f));
        f << "furnitureSearchRadius=" << fbuf << "\n";
        f << "autoUseFurniture="      << bstr(autoUseFurniture)   << "\n\n";

        f << "[Undressing]\n";
        f << "autoUndress="       << bstr(autoUndress)       << "\n";
        f << "undressAtStart="    << bstr(undressAtStart)    << "\n";
        f << "partialUndressing=" << bstr(partialUndressing) << "\n";
        f << "vsuMode="           << std::clamp(vsuMode, 0, 2) << " ; 0=Off (classic), 1=Staged (Outerwear->Underwear->Nude), 2=BottomOnly (Quickie)\n";
        f << "enableUndressAnim=" << bstr(enableUndressAnim) << "\n";
        f << "applyAnatomy="      << bstr(applyAnatomy)      << "\n";
        f << "redressOnEnd="      << bstr(redressOnEnd)      << "\n";
        f << "noDirt="            << bstr(noDirt)            << " ; keep scene actors clean (wash ground dirt + blood; tattoos/makeup/wetness untouched)\n\n";

        f << "[Physiology]\n";
        f << "enableCumEffects=" << bstr(enableCumEffects) << "\n";
        f << "enableCumDecals="  << bstr(enableCumDecals)  << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(cumStrength, 0.0f, 2.0f));
        f << "cumStrength="      << fbuf << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.1f", std::clamp(cumDurationSec, 30.0f, 600.0f));
        f << "cumDurationSec="   << fbuf << "\n";
        f << "enableSweat="      << bstr(enableSweat)      << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(sweatStrength, 0.0f, 2.0f));
        f << "sweatStrength="    << fbuf << "\n";
        f << "enableBlush="      << bstr(enableBlush)      << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(blushStrength, 0.0f, 2.0f));
        f << "blushStrength="    << fbuf << "\n";
        f << "enableInflation="  << bstr(enableInflation)  << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(inflationStrength, 0.0f, 2.0f));
        f << "inflationStrength=" << fbuf << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.1f", std::clamp(inflationDurationSec, 20.0f, 600.0f));
        f << "inflationDurationSec=" << fbuf << "\n\n";

        {
            FemaleAppearance fem = defaultFemale;
            MaleAppearance   mal = defaultMale;
            fem.clamp();
            mal.clamp();
            f << "[Appearance]\n";
            f << "rememberAppearance=" << bstr(rememberAppearance) << "\n";
            f << "femaleNipples="      << bstr(fem.nipples)        << "\n";
            f << "femaleAreolaStyle="  << fem.areolaStyle          << "\n";
            f << "femaleGenitals="     << bstr(fem.genitals)       << "\n";
            f << "femaleGenitalPack="  << fem.genitalPack          << "\n";
            f << "femalePubicStyle="   << fem.pubicStyle           << "\n";
            f << "maleGenitals="       << bstr(mal.genitals)       << "\n";
            f << "malePubicStyle="     << mal.pubicStyle           << "\n\n";
        }

        f << "[Excitement]\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(maleExcitementMult, 0.1f, 5.0f));
        f << "maleExcitementMult="   << fbuf << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(femaleExcitementMult, 0.1f, 5.0f));
        f << "femaleExcitementMult=" << fbuf << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(excitementDecayRate, 0.0f, 5.0f));
        f << "excitementDecayRate="  << fbuf << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.1f", std::clamp(postOrgasmExcitement, 0.0f, 80.0f));
        f << "postOrgasmExcitement=" << fbuf << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.1f", std::clamp(climaxDurationSec, 1.0f, 20.0f));
        f << "climaxDurationSec="    << fbuf << "\n";
        f << "useAutoClimaxAnims="   << bstr(useAutoClimaxAnims) << "\n";
        f << "enableAfterglow="      << bstr(enableAfterglow)    << "\n";
        f << "enableClimaxAhegao="   << bstr(enableClimaxAhegao) << "\n";
        f << "enableEdging="         << bstr(enableEdging)       << "\n";
        f << "enableClimaxSlowMo="   << bstr(enableClimaxSlowMo) << "\n";
        f << "endOnPlayerOrgasm="    << bstr(endOnPlayerOrgasm)  << "\n";
        f << "endOnAllOrgasm="       << bstr(endOnAllOrgasm)     << "\n\n";

        f << "[AutoMode]\n";
        f << "enableAutoModeDefault=" << bstr(enableAutoModeDefault) << "\n";
        f << "autoSpeedControl="      << bstr(autoSpeedControl)      << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.1f", std::clamp(autoModeAnimDurationSec, 5.0f, 90.0f));
        f << "autoModeAnimDurationSec="     << fbuf << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.1f", std::clamp(autoModeForeplayThreshold, 10.0f, 90.0f));
        f << "autoModeForeplayThreshold="   << fbuf << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.1f", std::clamp(autoModeForeplayDurationSec, 4.0f, 90.0f));
        f << "autoModeForeplayDurationSec=" << fbuf << "\n";
        f << "autoModePullout=" << bstr(autoModePullout) << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.1f", std::clamp(autoModePulloutThreshold, 50.0f, 98.0f));
        f << "autoModePulloutThreshold="    << fbuf << "\n\n";

        f << "[Audio]\n";
        f << "enableAudio=" << bstr(enableAudio) << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(audioVolume, 0.0f, 1.0f));
        f << "audioVolume=" << fbuf << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(moanVolume, 0.0f, 1.0f));
        f << "moanVolume=" << fbuf << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(sfxVolume, 0.0f, 1.0f));
        f << "sfxVolume=" << fbuf << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(moanIntervalScale, 0.3f, 3.0f));
        f << "moanIntervalScale=" << fbuf << "\n";
        f << "enableStrokeFoley=" << bstr(enableStrokeFoley) << "\n\n";

        f << "[Facial]\n";
        f << "enableFacial="         << bstr(enableFacial)         << "\n";
        f << "useNativeMood="        << bstr(useNativeMood)        << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(facialIntensity, 0.2f, 1.5f));
        f << "facialIntensity="      << fbuf << "\n";
        f << "useJsonExpressions="   << bstr(useJsonExpressions)   << "\n";
        f << "enableAutoEyeContact=" << bstr(enableAutoEyeContact) << "\n\n";

        f << "[Camera]\n";
        f << "freeCamAutoOnStart="      << bstr(freeCamAutoOnStart) << "\n";
        f << "freeCamStartOrbit="       << bstr(freeCamStartOrbit)  << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(freeCamSpeed, 0.5f, 15.0f));
        f << "freeCamSpeed="            << fbuf << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.1f", std::clamp(freeCamFov, 25.0f, 100.0f));
        f << "freeCamFov="              << fbuf << "\n";
        f << "cinematicAutoOnStart="    << bstr(cinematicAutoOnStart) << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.1f", std::clamp(cinematicCutIntervalSec, 3.0f, 30.0f));
        f << "cinematicCutIntervalSec=" << fbuf << "\n";
        f << "cinematicClimaxFocus="    << bstr(cinematicClimaxFocus) << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(cinematicHandheld, 0.0f, 1.5f));
        f << "cinematicHandheld="       << fbuf << "\n";
        f << "cinematicWallAvoid="      << bstr(cinematicWallAvoid) << "\n\n";

        f << "[Lighting]\n";
        f << "autoLightMode="        << std::clamp(autoLightMode, 0, 2) << " ; 0=Off, 1=Auto (night/interior), 2=AlwaysOn\n";
        f << "autoLightPreset="      << std::clamp(autoLightPreset, 0, 4) << " ; 0=Neutral, 1=WarmSunset, 2=ViceNeon, 3=Moonlight, 4=Candle\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(autoLightIntensity, 0.2f, 4.0f));
        f << "autoLightIntensity="   << fbuf << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.1f", std::clamp(autoLightRange, 1.5f, 12.0f));
        f << "autoLightRange="       << fbuf << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(autoLightRimStrength, 0.0f, 2.0f));
        f << "autoLightRimStrength=" << fbuf << "\n";
        f << "autoLightCrotchFill="  << bstr(autoLightCrotchFill) << "\n\n";

        f << "[PhotoMode]\n";
        f << "dofEnabled="           << bstr(dofEnabled) << "\n";
        f << "dofAutoFocus="         << bstr(dofAutoFocus) << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(dofStrength, 0.0f, 1.0f));
        f << "dofStrength="          << fbuf << "\n";
        f << "dofDirectorEnabled="   << bstr(dofDirectorEnabled) << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.1f", std::clamp(photoModeRollStepDeg, 1.0f, 15.0f));
        f << "photoModeRollStepDeg=" << fbuf << "\n\n";

        f << "[HUD]\n";
        f << "showExcitementBars="    << bstr(showExcitementBars)    << "\n";
        f << "matchBarColorToGender=" << bstr(matchBarColorToGender) << "\n";
        f << "showKeyHints="          << bstr(showKeyHints)          << "\n\n";

        f << "[LivingWorld]\n";
        f << "enableBgNpcScenes="      << bstr(enableBgNpcScenes)      << "\n";
        f << "bgNpcMaxThreads="        << std::clamp(bgNpcMaxThreads, 1, 3) << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.1f", std::clamp(bgNpcSpawnIntervalSec, 10.0f, 300.0f));
        f << "bgNpcSpawnIntervalSec="  << fbuf << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.1f", std::clamp(bgNpcSearchRadius, 8.0f, 45.0f));
        f << "bgNpcSearchRadius="      << fbuf << "\n";
        f << "enableSocialReactions="  << bstr(enableSocialReactions)  << "\n";
        f << "privateMode="            << bstr(privateMode)            << "\n";
        f << "enablePoliceCrime="      << bstr(enablePoliceCrime)      << "\n";
        f << "publicFineAmount="       << std::clamp(publicFineAmount, 0, 2000) << "\n";
        f << "enableAftercare="        << bstr(enableAftercare)        << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.1f", std::clamp(aftercareDurationSec, 2.5f, 30.0f));
        f << "aftercareDurationSec="   << fbuf << "\n";
        f << "aftercareMode="          << std::clamp(aftercareMode, 0, 4) << "\n";
        f << "enableRomanceSystem="    << bstr(enableRomanceSystem)    << "\n";
        f << "enableEconomyServices="  << bstr(enableEconomyServices)  << "\n";
        f << "enablePrivateArchive="   << bstr(enablePrivateArchive)   << "\n";
        f << "archiveAutoScreenshot="  << bstr(archiveAutoScreenshot)  << "\n";
        f << "enableAutoStrapon="      << bstr(enableAutoStrapon)      << "\n";
        f << "enableSceneProps="       << bstr(enableSceneProps)       << "\n";
        f << "enableVehicleRocking="   << bstr(enableVehicleRocking)   << "\n";
        std::snprintf(fbuf, sizeof(fbuf), "%.2f", std::clamp(vehicleRockingStrength, 0.0f, 2.0f));
        f << "vehicleRockingStrength=" << fbuf << "\n\n";

        f << "[Compatibility]\n";
        f << "allowSignatureResolve=" << bstr(allowSignatureResolve) << " ; RISKY: run on an unknown game build if all core addresses are found\n";
        f << "dumpSignatureBytes="    << bstr(dumpSignatureBytes)    << " ; debug: write OStimGTA_signature_bytes.txt once (known build only)\n";
        f << "hairClothFix="          << hairClothFix                << " ; EXPERIMENTAL: hair sinking through the head: 0 = off, 1 = log only (changes nothing), 2 = fix\n";
        f << "poseRecord="            << bstr(poseRecord)            << " ; debug: record helper bones outside scenes to OStimGTA_pose_rec.csv\n\n";

        f << "[Paths]\n";
        f << "; Leave empty to auto-detect (<dllDir>\\OStimGTA, then dev fallback)\n";
        f << "dataDir=" << configuredDataDir << "\n";

        return f.good();
    }
};

}  // namespace ostim
