// src/i18n.h — Header-only 12-language UTF-8 localization for OStimGTA.
//
// Zero .tls, zero heap allocations on lookup, lock-free atomic active language.
// Covers all 13 GTA VI language IDs (ES and ES-MX share ES) + Windows UI fallback.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace ostim::i18n {

// ============================================================================
//  Supported Languages (12)
// ============================================================================
enum class Lang : uint8_t {
    EN = 0,     // English            (GTA ID 0)
    FR,         // Français           (GTA ID 1)
    DE,         // Deutsch            (GTA ID 2)
    IT,         // Italiano           (GTA ID 3)
    ES,         // Español            (GTA ID 4 & 11 ES-MX)
    PT,         // Português (BR)     (GTA ID 5)
    PL,         // Polski             (GTA ID 6)
    RU,         // Русский            (GTA ID 7)
    KO,         // 한국어             (GTA ID 8)
    JA,         // 日本語             (GTA ID 10)
    ZH_CN,      // 简体中文           (GTA ID 12)
    ZH_TW,      // 繁體中文           (GTA ID 9)
    COUNT
};

constexpr size_t kLangCount = static_cast<size_t>(Lang::COUNT);

// Settings option count: 0 = Auto, 1..12 = explicit languages
constexpr int kLangOptionCount = static_cast<int>(kLangCount) + 1;

// Native display names for Settings selector
inline constexpr const char* kLangNativeNames[kLangCount] = {
    "English",
    "Français",
    "Deutsch",
    "Italiano",
    "Español",
    "Português",
    "Polski",
    "Русский",
    "한국어",
    "日本語",
    "简体中文",
    "繁體中文",
};

// INI config codes
inline constexpr const char* kLangCodes[kLangCount] = {
    "en",
    "fr",
    "de",
    "it",
    "es",
    "pt",
    "pl",
    "ru",
    "ko",
    "ja",
    "zh-cn",
    "zh-tw",
};

// Lock-free atomic language state (zero .tls)
inline std::atomic<uint8_t> g_activeLang{static_cast<uint8_t>(Lang::EN)};
inline std::atomic<uint8_t> g_detectedLang{static_cast<uint8_t>(Lang::EN)};

inline Lang getLang() {
    const uint8_t v = g_activeLang.load(std::memory_order_relaxed);
    return (v < kLangCount) ? static_cast<Lang>(v) : Lang::EN;
}

inline Lang getDetectedLang() {
    const uint8_t v = g_detectedLang.load(std::memory_order_relaxed);
    return (v < kLangCount) ? static_cast<Lang>(v) : Lang::EN;
}

inline void setLang(Lang l) {
    const uint8_t v = (static_cast<size_t>(l) < kLangCount) ? static_cast<uint8_t>(l) : 0u;
    g_activeLang.store(v, std::memory_order_relaxed);
}

inline const char* langNativeName(Lang l) {
    const size_t idx = static_cast<size_t>(l);
    return (idx < kLangCount) ? kLangNativeNames[idx] : kLangNativeNames[0];
}

inline const char* langCode(Lang l) {
    const size_t idx = static_cast<size_t>(l);
    return (idx < kLangCount) ? kLangCodes[idx] : kLangCodes[0];
}

// Fallback language detection from Windows UI language
inline Lang detectWindowsLang() {
    const LANGID lid = GetUserDefaultUILanguage();
    const WORD primary = PRIMARYLANGID(lid);
    const WORD sub     = SUBLANGID(lid);
    switch (primary) {
        case LANG_FRENCH:     return Lang::FR;
        case LANG_GERMAN:     return Lang::DE;
        case LANG_ITALIAN:    return Lang::IT;
        case LANG_SPANISH:    return Lang::ES;
        case LANG_PORTUGUESE: return Lang::PT;
        case LANG_POLISH:     return Lang::PL;
        case LANG_RUSSIAN:    return Lang::RU;
        case LANG_KOREAN:     return Lang::KO;
        case LANG_JAPANESE:   return Lang::JA;
        case LANG_CHINESE:
            if (sub == SUBLANG_CHINESE_TRADITIONAL ||
                sub == SUBLANG_CHINESE_HONGKONG ||
                sub == SUBLANG_CHINESE_MACAU) {
                return Lang::ZH_TW;
            }
            return Lang::ZH_CN;
        default:
            return Lang::EN;
    }
}

// Maps GTA VI LOCALIZATION::GET_CURRENT_LANGUAGE() return value to Lang, with Windows fallback.
// Supports both GTA VI JOAAT ISO-tag hashes (verified: joaat("en") == 0x08659ED8) and legacy 0..12 IDs.
inline Lang mapGtaLanguageValue(uint32_t val, bool valid) {
    if (!valid) return detectWindowsLang();
    switch (val) {
        // ---- Verified GTA VI JOAAT hashes of ISO 639-1 / BCP-47 language codes ----
        case 0x08659ED8u:  // joaat("en")
        case 0x742DDC13u:  // joaat("en-us")
        case 0xDDF224D2u:  // joaat("en-gb")
        case 0xCABA3527u:  // joaat("english")
        case 0u:           // legacy GTA ID 0
            return Lang::EN;

        case 0xAA176149u:  // joaat("fr")
        case 0xBFEAB481u:  // joaat("fr-fr")
        case 0xE112CDA9u:  // joaat("french")
        case 1u:           // legacy GTA ID 1
            return Lang::FR;

        case 0x64CB58DAu:  // joaat("de")
        case 0x2FCD635Au:  // joaat("de-de")
        case 0x81EAE46Eu:  // joaat("german")
        case 2u:           // legacy GTA ID 2
            return Lang::DE;

        case 0x16E0B732u:  // joaat("it")
        case 0x7C717A3Du:  // joaat("it-it")
        case 0x85F57482u:  // joaat("italian")
        case 3u:           // legacy GTA ID 3
            return Lang::IT;

        case 0xC15B10C4u:  // joaat("es")
        case 0x4500CA9Au:  // joaat("es-es")
        case 0xA39448F0u:  // joaat("es-mx")
        case 0xDD3ECFEFu:  // joaat("es-419")
        case 0x5B7CF369u:  // joaat("spanish")
        case 4u:           // legacy GTA ID 4 (ES)
        case 11u:          // legacy GTA ID 11 (ES-MX)
            return Lang::ES;

        case 0xBCC4F740u:  // joaat("pt")
        case 0x6FCDF60Bu:  // joaat("pt-br")
        case 0xDDFBAFABu:  // joaat("portuguese")
        case 5u:           // legacy GTA ID 5
            return Lang::PT;

        case 0x0FFE1DB5u:  // joaat("pl")
        case 0x659E0E4Eu:  // joaat("pl-pl")
        case 0x696D7DC1u:  // joaat("polish")
        case 6u:           // legacy GTA ID 6
            return Lang::PL;

        case 0xCF079985u:  // joaat("ru")
        case 0xCC6E55BCu:  // joaat("ru-ru")
        case 0x89E75E52u:  // joaat("russian")
        case 7u:           // legacy GTA ID 7
            return Lang::RU;

        case 0x05EB1317u:  // joaat("ko")
        case 0x25504CE8u:  // joaat("ko-kr")
        case 0x1958CCE3u:  // joaat("korean")
        case 8u:           // legacy GTA ID 8
            return Lang::KO;

        case 0xC74B7D3Du:  // joaat("zh-tw")
        case 0x1A5A82DAu:  // joaat("zh-hant")
        case 0xC6F42CE2u:  // joaat("zh-hk")
        case 0xC9F23D68u:  // joaat("cht")
        case 0x4B3E35E1u:  // joaat("zht")
        case 0x341D1DC5u:  // joaat("chinesetrad")
        case 9u:           // legacy GTA ID 9
            return Lang::ZH_TW;

        case 0x8CC421EBu:  // joaat("ja")
        case 0x463114E2u:  // joaat("jp")
        case 0x6B11CE27u:  // joaat("ja-jp")
        case 0xD35BB5BAu:  // joaat("japanese")
        case 10u:          // legacy GTA ID 10
            return Lang::JA;

        case 0x137FA7ACu:  // joaat("zh-cn")
        case 0xB45136C5u:  // joaat("zh-hans")
        case 0xFD3F6CF4u:  // joaat("zh")
        case 0x43543036u:  // joaat("chs")
        case 0x8766AE39u:  // joaat("zhs")
        case 0xA55EF860u:  // joaat("chinesesimp")
        case 0xC7958E4Au:  // joaat("chinese")
        case 12u:          // legacy GTA ID 12
            return Lang::ZH_CN;

        default:
            return detectWindowsLang();
    }
}

// Call on scriptMain during init and on menu open with the result of nat::getCurrentLanguageSafe().
inline Lang initDetectedLanguage(uint32_t gtaLangVal, bool valid) {
    const Lang det = mapGtaLanguageValue(gtaLangVal, valid);
    g_detectedLang.store(static_cast<uint8_t>(det), std::memory_order_relaxed);
    return det;
}

// Returns 0 for "auto"/unknown, or 1..12 for explicit language codes.
inline int configCodeToOptionIndex(const char* code) {
    if (!code || !*code) return 0;
    if (_stricmp(code, "auto") == 0) return 0;
    if (_stricmp(code, "zh_cn") == 0 || _stricmp(code, "zh-hans") == 0) return static_cast<int>(Lang::ZH_CN) + 1;
    if (_stricmp(code, "zh_tw") == 0 || _stricmp(code, "zh-hant") == 0) return static_cast<int>(Lang::ZH_TW) + 1;
    for (size_t i = 0; i < kLangCount; ++i) {
        if (_stricmp(code, kLangCodes[i]) == 0) {
            return static_cast<int>(i) + 1;
        }
    }
    return 0;
}

inline const char* optionIndexToConfigCode(int optIdx) {
    if (optIdx <= 0 || optIdx > static_cast<int>(kLangCount)) return "auto";
    return kLangCodes[static_cast<size_t>(optIdx - 1)];
}

// Applies INI config language ("auto" restores g_detectedLang, else explicit code).
inline Lang applyConfigLanguage(const char* code) {
    const int opt = configCodeToOptionIndex(code);
    const Lang resolved = (opt == 0) ? getDetectedLang() : static_cast<Lang>(opt - 1);
    setLang(resolved);
    return resolved;
}

// ============================================================================
//  String IDs
// ============================================================================
enum class Str : uint16_t {
    // Scene Categories (keep concise!)
    CatAll = 0,
    CatIdle,
    CatForeplay,
    CatOral,
    CatSex,
    CatFurniture,
    CatSolo,

    // Settings Tabs (6 tabs — keep very concise!)
    TabGeneral,
    TabUndressing,
    TabOrgasm,
    TabAutoMode,
    TabAudioFacial,
    TabCameraHud,

    // Common Values, Units & Entities
    On,
    Off,
    UnitSec,
    UnitMeters,
    UnitMetersPerSec,
    UnitPerSec,
    LangAuto,
    GenderFemale,
    GenderMale,
    GenderShortF,
    GenderShortM,
    ActorLabel,
    Partner,
    OnGround,
    FurnBed,
    FurnBench,
    FurnChair,
    FurnTable,
    FurnWall,

    // HUD & Hotkey Strip
    BadgeAuto,
    BadgeCam,
    ClimaxPeak,
    HudMenu,
    HudSpeed,
    HudAlign,
    HudSearch,
    HudAuto,
    HudPullout,
    HudStop,
    HudWheelZoom,

    // START_MENU
    StartSubFmt,
    EngineReady,
    EngineWaiting,
    NoNpcNearby,
    Need2NpcFmt,
    CatalogCountFmt,
    FurnNearbyFmt,
    Start2P,
    Start3P,
    Start1P,
    StartCatalog,
    StartFurniture,
    StartSettings,
    StartKeybinds,
    StartDumpSkeleton,
    StartFooter,

    // SCENE_MENU
    SceneSubSpeed,
    SceneSpeedAdjust,
    SceneUndressToggle,
    StateUndressed,
    StateDressed,
    SceneSwapRoles,
    SceneFreeCam,
    SceneAlign,
    SceneSearch,
    SceneFurniture,
    SceneAutoMode,
    SceneEnd,
    SceneFooterFmt,

    // ALIGN_MENU
    AlignTitle,
    AlignSubtitle,
    AlignActor,
    AlignAllScene,
    AlignStep,
    AlignOffsetX,
    AlignOffsetY,
    AlignOffsetZ,
    AlignRotation,
    AlignScale,
    AlignSosBend,
    AlignSosFlaccid,
    AlignReset,
    AlignResetScene,
    AlignSave,
    AlignFooter,

    // SEARCH_MENU
    SearchTitle,
    SearchSubActiveFmt,
    SearchSubIdleFmt,
    SearchLabel,
    SearchPlaceholder,
    SearchMatchesTypingFmt,
    SearchMatchesClearFmt,
    SearchTotalFmt,
    SearchPackFmt,
    SearchPackFallbackFmt,
    SearchPackHint,
    SearchEmptyQueryFmt,
    SearchEmptyFilter,
    SearchFooterTyping,
    SearchFooterQueryFmt,
    SearchFooterDefaultFmt,
    SearchStageAll,
    SearchStageFirst,
    SearchStageMiddle,
    SearchStageLast,
    SearchEmptyStage,

    // FURNITURE_MENU
    FurnTitle,
    FurnSubFmt,
    FurnGroundPos,
    FurnRescan,
    FurnFooter,

    // SETTINGS_MENU Chrome & Actions
    SettingsTitle,
    SettingsSubFmt,
    SettingsSaveIni,
    SettingsResetDefaults,
    SettingsFooter,

    // Settings Tab 1: General
    SetLanguage,
    SetResetPosOnEnd,
    SetAutoScaleActors,
    SetContactIK,
    SetHeadIK,
    SetLegIK,
    SetBodyPhysics,
    SetBodyPhysStrength,
    SetHairBaldFix,
    SetNpcSearchRadius,
    SetFurnSearchRadius,
    SetAutoUseFurniture,
    SetPenetrationAim,
    SetMaxPartnerScale,

    // Settings Tab 2: Undressing
    SetAutoUndress,
    SetUndressAtStart,
    SetPartialUndress,
    SetApplyAnatomy,
    SetRedressOnEnd,
    SetNoDirt,

    // Settings Tab 3: Orgasm
    SetMaleExcMult,
    SetFemaleExcMult,
    SetExcDecayRate,
    SetPostOrgasmExc,
    SetClimaxDuration,
    SetAutoClimaxAnims,
    SetEndOnPlayerOrgasm,
    SetEndOnAllOrgasm,

    // Settings Tab 4: AutoMode
    SetAutoModeDefault,
    SetAutoSpeedControl,
    SetAutoAnimDur,
    SetAutoForeplayThresh,
    SetAutoForeplayDur,
    SetAutoPullout,
    SetAutoPulloutThresh,

    // Settings Tab 5: Audio & Facial
    SetEnableAudio,
    SetAudioVolume,
    SetMoanVolume,
    SetSfxVolume,
    SetMoanInterval,
    SetStrokeFoley,
    SetEnableFacial,
    SetUseNativeMood,
    SetFacialIntensity,

    // Settings Tab 6: Camera & HUD
    SetFreeCamAutoStart,
    SetFreeCamOrbit,
    SetFreeCamSpeed,
    SetFreeCamFov,
    SetShowExcBars,
    SetMatchBarColor,
    SetShowKeyHints,

    // KEYBINDS_MENU
    KeybindsTitle,
    KeybindsSubtitle,
    KbMenuStart,
    KbEndScene,
    KbFreeCam,
    KbSpeedDown,
    KbSpeedUp,
    KbAlignMenu,
    KbSearchMenu,
    KbAutoMode,
    KbPullout,
    KbToggleHud,
    KbPressKey,
    KbResetDefaults,
    KbFooterCapture,
    KbFooterDefault,

    // Notifications & Toasts
    MsgFurnFoundFmt,
    MsgEngineNotReadyDump,
    MsgPlayerNotFoundDump,
    MsgSkeletonSavedFmt,
    MsgSkeletonSaveErr,
    MsgEngineRequired,
    MsgNoScenesLoaded,
    MsgPoseHookErr,
    MsgAdultOnlyBlocked,
    MsgNoCompatScene,
    MsgPlayerNotReady,
    MsgUnsupportedActorsFmt,
    MsgNeedMoreNpcsFmt,
    MsgSceneRequiresActorsFmt,
    MsgFreeCamOff,
    MsgFreeCamOrbitHint,
    MsgFreeCamFreeFlyHint,
    MsgSurfaceGround,
    MsgFurnitureSelected,
    MsgAlignReset,
    MsgScenePosReset,
    MsgAlignSaved,
    MsgAlignSaveErr,
    MsgConfigSaved,
    MsgConfigSaveErr,
    MsgLoadedFmt,
    MsgAssetsNotFound,
    MsgThreadNoActors,
    MsgThreadSceneStarted,
    MsgThreadSceneEnded,
    MsgThreadAutoOn,
    MsgThreadAutoOff,
    MsgThreadClimaxFmt,
    MsgThreadSwapped,
    MsgThreadDressed,
    MsgThreadUndressed,

    // Common Scene Navigation Labels (for translateNavLabel)
    NavReturn,
    NavBack,
    NavNext,
    NavNextClimax,
    NavSwitchBedSide,
    NavExit,
    NavContinue,
    NavFinish,
    NavStop,
    NavUndress,
    NavClimax,
    NavPullout,
    NavIdle,
    NavRegular,
    NavStandUp,
    NavSitDown,
    NavLieDown,
    NavTurnAround,
    NavSwitchPos,
    NavApproach,
    NavUndressingMenu,
    NavBathingMenu,

    // APPEARANCE_MENU (Appearance / Anatomy)
    StartAppearance,
    SceneAppearance,
    AppTitle,
    AppSubInScene,
    AppSubDefault,
    AppTargetFemale,
    AppTargetMale,
    AppRowActor,
    AppRowNipples,
    AppRowAreolas,
    AppRowGenitals,
    AppRowGenitalPack,
    AppRowPubicHair,
    AppRowRemember,
    AppRowPreset,
    AppRowSaveNewPreset,
    AppRowOverwritePreset,
    AppRowDeletePreset,
    AppRowApplyAllF,
    AppRowApplyAllM,
    AppAreolaAutoSkin,
    AppAreolaNativeLucia,
    AppAreola0,
    AppAreola1,
    AppAreola2,
    AppAreola3,
    AppAreola4,
    AppAreola5,
    AppPackAuto,
    AppPack1,
    AppPack2,
    AppPack3,
    AppPackNativeLucia,
    AppPubicAuto,
    AppPubicShaved,
    AppPubicLight,
    AppPubic3D1,
    AppPubic3D2,
    AppPresetDefault,
    AppPresetSmooth,
    AppPresetNatural,
    AppPresetFull,
    AppDescActor,
    AppDescNipples,
    AppDescAreolas,
    AppDescGenitals,
    AppDescGenitalPack,
    AppDescPubicHair,
    AppDescRemember,
    AppDescSaveNew,
    AppDescOverwrite,
    AppDescDelete,
    AppDescApplyAllF,
    AppDescApplyAllM,
    AppNoteDressed,
    AppNoteBuiltinLocked,
    AppNoteLuciaNative,
    MsgAppPresetAppliedFmt,
    MsgAppPresetSavedFmt,
    MsgAppPresetOverwrittenFmt,
    MsgAppPresetDeletedFmt,
    MsgAppAppliedAllFmt,
    AppFooter,

    // ACTORS_MENU (Scene Characters & Saved 1:1 Characters)
    StartSavedChars,
    SceneActors,
    ActorsTitleInScene,
    ActorsTitleSaved,
    ActorsSubInSceneFmt,
    ActorsSubIdleFmt,
    ActorsRowSceneChar,
    ActorsRowSave1to1,
    ActorsRowSavePlayer1to1,
    ActorsRowRemoveFromScene,
    ActorsRowReturnPlayer,
    ActorsRowSavedChar,
    ActorsNoSaved,
    ActorsRowReplaceSelected,
    ActorsRowAddToScene,
    ActorsRowRenameSaved,
    ActorsRowDeleteSaved,
    ActorsRenamePrompt,
    ActorsDescSceneChar,
    ActorsDescSave1to1,
    ActorsDescSavePlayer1to1,
    ActorsDescRemoveFromScene,
    ActorsDescReturnPlayer,
    ActorsDescSavedChar,
    ActorsDescReplaceSelected,
    ActorsDescAddToScene,
    ActorsDescRenameSaved,
    ActorsDescDeleteSaved,
    ActorsNoteMinOne,
    ActorsNoteMaxActors,
    ActorsFooterInScene,
    ActorsFooterIdle,
    ActorsFooterRename,
    MsgCharSavedFmt,
    MsgCharSaveErr,
    MsgCharReplacedFmt,
    MsgCharAddedFmt,
    MsgCharRemovedFmt,
    MsgPlayerHiddenCenter,
    MsgPlayerReturned,
    MsgCharRenamedFmt,
    MsgCharDeletedFmt,
    MsgCharSpawnErr,

    // ---- v2.2.0: PPA, Facial/Orgasm Overhaul, Edging/Afterglow/SlowMo, Cinematic Camera & POV ----
    BadgeCine,
    BadgePov,
    BadgeEdge,
    BadgeAfterglow,
    HudCine,
    SceneCinematicCam,
    KbCinematicCam,
    SetPPA,
    SetPPAStrength,
    SetBreathingSpasms,
    SetAfterglow,
    SetClimaxAhegao,
    SetEdging,
    SetClimaxSlowMo,
    SetAutoEyeContact,
    SetCineAutoStart,
    SetCineCutInterval,
    SetCineClimaxFocus,
    SetCineHandheld,
    SetCineWallAvoid,
    MsgCineDirectorOn,
    MsgCinePovFmt,
    MsgCineOff,
    MsgCineNextShot,
    SetVsuMode,
    SetUndressAnim,
    VsuOff,
    VsuStaged,
    VsuBottomOnly,
    SetCumEffects,
    SetCumDecals,
    SetCumStrength,
    SetCumDuration,
    SetSweat,
    SetSweatStrength,
    SetBlush,
    SetBlushStrength,
    SetInflation,
    SetInflationStrength,
    SetInflationDuration,
    SceneCleanActors,
    MsgActorsCleaned,
    MsgWaterWashed,

    COUNT
};

constexpr size_t kStrCount = static_cast<size_t>(Str::COUNT);

// ============================================================================
//  Translation Table: [Str][Lang]
//  Column order: EN, FR, DE, IT, ES, PT, PL, RU, KO, JA, ZH_CN, ZH_TW
// ============================================================================
inline constexpr const char* kTable[kStrCount][kLangCount] = {
    // ---- Scene Categories ----
    /* CatAll */
    {"All", "Tous", "Alle", "Tutti", "Todos", "Todos", "Wszyst.", "Все", "전체", "すべて", "全部", "全部"},
    /* CatIdle */
    {"Idle", "Attente", "Ruhe", "Attesa", "Espera", "Espera", "Spocz.", "Ожидание", "대기", "待機", "待机", "待機"},
    /* CatForeplay */
    {"Foreplay", "Prél.", "Vorsp.", "Prelim.", "Previo", "Prelim.", "Wstęp", "Прелюдия", "전희", "前戯", "前戏", "前戲"},
    /* CatOral */
    {"Oral", "Oral", "Oral", "Orale", "Oral", "Oral", "Oral", "Орал", "오럴", "オーラル", "口交", "口交"},
    /* CatSex */
    {"Sex", "Sexe", "Sex", "Sesso", "Sexo", "Sexo", "Seks", "Секс", "섹스", "セックス", "性爱", "性愛"},
    /* CatFurniture */
    {"Furn.", "Meub.", "Möbel", "Mobili", "Mueble", "Móvel", "Meble", "Мебель", "가구", "家具", "家具", "家具"},
    /* CatSolo */
    {"Solo", "Solo", "Solo", "Solo", "Solo", "Solo", "Solo", "Соло", "솔로", "ソロ", "单人", "單人"},

    // ---- Settings Tabs ----
    /* TabGeneral */
    {"General", "Général", "Allg.", "Generali", "General", "Geral", "Ogólne", "Общие", "일반", "一般", "常规", "一般"},
    /* TabUndressing */
    {"Clothes", "Habits", "Kleid.", "Abiti", "Ropa", "Roupas", "Ubiór", "Одежда", "의상", "服装", "服装", "服裝"},
    /* TabOrgasm */
    {"Orgasm", "Orgasme", "Orgasm.", "Orgasmo", "Orgasmo", "Orgasmo", "Orgazm", "Оргазм", "절정", "絶頂", "高潮", "高潮"},
    /* TabAutoMode */
    {"Auto", "Auto", "Auto", "Auto", "Auto", "Auto", "Auto", "Авто", "자동", "オート", "自动", "自動"},
    /* TabAudioFacial */
    {"Audio/Face", "Son/Vis.", "Ton/Ges.", "Audio/Vis.", "Audio/Cara", "Som/Rosto", "Dźw./Tw.", "Звук/Лицо", "소리/표정", "音/表情", "声音/表情", "聲音/表情"},
    /* TabCameraHud */
    {"Cam/HUD", "Cam/HUD", "Kam/HUD", "Cam/HUD", "Cám/HUD", "Câm/HUD", "Kam/HUD", "Кам./HUD", "카메라/HUD", "カメラ/HUD", "镜头/HUD", "鏡頭/HUD"},

    // ---- Common Values, Units & Entities ----
    /* On */
    {"ON", "OUI", "EIN", "ON", "SÍ", "ON", "WŁ", "ВКЛ", "켜짐", "オン", "开", "開"},
    /* Off */
    {"OFF", "NON", "AUS", "OFF", "NO", "OFF", "WYŁ", "ВЫКЛ", "꺼짐", "オフ", "关", "關"},
    /* UnitSec */
    {"s", "s", "s", "s", "s", "s", "s", "с", "초", "秒", "秒", "秒"},
    /* UnitMeters */
    {"m", "m", "m", "m", "m", "m", "m", "м", "m", "m", "米", "米"},
    /* UnitMetersPerSec */
    {"m/s", "m/s", "m/s", "m/s", "m/s", "m/s", "m/s", "м/с", "m/s", "m/s", "米/秒", "米/秒"},
    /* UnitPerSec */
    {"/s", "/s", "/s", "/s", "/s", "/s", "/s", "/с", "/초", "/秒", "/秒", "/秒"},
    /* LangAuto */
    {"Auto", "Auto", "Auto", "Auto", "Auto", "Auto", "Auto", "Авто", "자동", "自動", "自动", "自動"},
    /* GenderFemale */
    {"Female", "Femme", "Frau", "Donna", "Mujer", "Mulher", "Kobieta", "Женщина", "여성", "女性", "女性", "女性"},
    /* GenderMale */
    {"Male", "Homme", "Mann", "Uomo", "Hombre", "Homem", "Mężczyzna", "Мужчина", "남성", "男性", "男性", "男性"},
    /* GenderShortF */
    {"F", "F", "W", "F", "M", "F", "K", "Ж", "여", "女", "女", "女"},
    /* GenderShortM */
    {"M", "H", "M", "M", "H", "M", "M", "М", "남", "男", "男", "男"},
    /* ActorLabel */
    {"Actor", "Acteur", "Akteur", "Attore", "Actor", "Ator", "Aktor", "Актёр", "배우", "アクター", "角色", "角色"},
    /* Partner */
    {"Partner", "Partenaire", "Partner", "Partner", "Pareja", "Parceiro", "Partner", "Партнёр", "파트너", "パートナー", "伴侣", "伴侶"},
    /* OnGround */
    {"On ground", "Au sol", "Am Boden", "A terra", "En el suelo", "No chão", "Na ziemi", "На земле", "바닥", "地面", "地面", "地面"},
    /* FurnBed */
    {"Bed", "Lit", "Bett", "Letto", "Cama", "Cama", "Łóżko", "Кровать", "침대", "ベッド", "床", "床"},
    /* FurnBench */
    {"Bench", "Banc", "Bank", "Panca", "Banco", "Banco", "Ławka", "Скамья", "벤치", "ベンチ", "长椅", "長椅"},
    /* FurnChair */
    {"Chair", "Chaise", "Stuhl", "Sedia", "Silla", "Cadeira", "Krzesło", "Стул", "의자", "椅子", "椅子", "椅子"},
    /* FurnTable */
    {"Table", "Table", "Tisch", "Tavolo", "Mesa", "Mesa", "Stół", "Стол", "테이블", "テーブル", "桌子", "桌子"},
    /* FurnWall */
    {"Wall", "Mur", "Wand", "Muro", "Pared", "Parede", "Ściana", "Стена", "벽", "壁", "墙面", "牆面"},

    // ---- HUD & Hotkey Strip ----
    /* BadgeAuto */
    {"AUTO", "AUTO", "AUTO", "AUTO", "AUTO", "AUTO", "AUTO", "АВТО", "자동", "自動", "自动", "自動"},
    /* BadgeCam */
    {"CAM", "CAM", "KAM", "CAM", "CÁM", "CÂM", "KAM", "КАМЕРА", "카메라", "カメラ", "镜头", "鏡頭"},
    /* ClimaxPeak */
    {"PEAK!", "PIC !", "PIK!", "PICCO!", "¡PICO!", "PICO!", "SZCZYT!", "ПИК!", "절정!", "絶頂!", "高潮!", "高潮!"},
    /* HudMenu */
    {"Menu", "Menu", "Menü", "Menu", "Menú", "Menu", "Menu", "Меню", "메뉴", "メニュー", "菜单", "選單"},
    /* HudSpeed */
    {"Speed", "Vitesse", "Tempo", "Veloc.", "Veloc.", "Veloc.", "Prędk.", "Скорость", "속도", "速度", "速度", "速度"},
    /* HudAlign */
    {"Move/Pos", "Pos.", "Pos.", "Sposta", "Mover", "Mover", "Pozycja", "Позиция", "이동/위치", "移動/位置", "移动/位置", "移動/位置"},
    /* HudSearch */
    {"Search", "Cherch.", "Suche", "Cerca", "Buscar", "Buscar", "Szukaj", "Поиск", "검색", "検索", "搜索", "搜尋"},
    /* HudAuto */
    {"Auto", "Auto", "Auto", "Auto", "Auto", "Auto", "Auto", "Авто", "자동", "自動", "自动", "自動"},
    /* HudPullout */
    {"Pullout", "Retrait", "Pullout", "Pullout", "Pullout", "Pullout", "Pullout", "Выход", "풀아웃", "プルアウト", "抽出", "抽出"},
    /* HudStop */
    {"Stop", "Stop", "Stopp", "Stop", "Parar", "Parar", "Stop", "Стоп", "종료", "終了", "停止", "停止"},
    /* HudWheelZoom */
    {"[Wheel] Zoom", "[Molette] Zoom", "[Rad] Zoom", "[Rotella] Zoom", "[Rueda] Zoom", "[Roda] Zoom", "[Kółko] Zoom", "[Колёсико] Зум", "[휠] 줌", "[ホイール] ズーム", "[滚轮] 缩放", "[滾輪] 縮放"},

    // ---- START_MENU ----
    /* StartSubFmt */
    {"Scenes: %d (%d packs)  |  Engine: %s",
     "Scènes : %d (%d packs)  |  Moteur : %s",
     "Szenen: %d (%d Packs)  |  Engine: %s",
     "Scene: %d (%d pack)  |  Motore: %s",
     "Escenas: %d (%d packs)  |  Motor: %s",
     "Cenas: %d (%d pacotes)  |  Motor: %s",
     "Sceny: %d (%d pacz.)  |  Silnik: %s",
     "Сцен: %d (%d пак.)  |  Движок: %s",
     "장면: %d (%d 팩)  |  엔진: %s",
     "シーン: %d (%d パック)  |  エンジン: %s",
     "场景: %d (%d 个包)  |  引擎: %s",
     "場景: %d (%d 個包)  |  引擎: %s"},
    /* EngineReady */
    {"Ready", "Prêt", "Bereit", "Pronto", "Listo", "Pronto", "Gotowy", "Готов", "준비됨", "準備完了", "就绪", "就緒"},
    /* EngineWaiting */
    {"Waiting", "Attente", "Wartet", "Attesa", "Espera", "Aguard.", "Czeka", "Ожидание", "대기 중", "待機中", "等待中", "等待中"},
    /* NoNpcNearby */
    {"No NPC nearby", "Aucun PNJ proche", "Kein NPC nah", "Nessun NPC", "Sin NPC cerca", "Sem NPC perto", "Brak NPC", "Нет NPC рядом", "주변 NPC 없음", "近くにNPCなし", "附近无NPC", "附近無NPC"},
    /* Need2NpcFmt */
    {"Need 2 NPCs (%d)", "2 PNJ requis (%d)", "2 NPCs nötig (%d)", "Servono 2 NPC (%d)", "Faltan 2 NPC (%d)", "Precisa 2 NPC (%d)", "Wymaga 2 NPC (%d)", "Нужно 2 NPC (%d)", "NPC 2명 필요 (%d)", "NPC 2人必要 (%d)", "需要2名NPC (%d)", "需要2名NPC (%d)"},
    /* CatalogCountFmt */
    {"%d scenes ▸", "%d scènes ▸", "%d Szenen ▸", "%d scene ▸", "%d escenas ▸", "%d cenas ▸", "%d scen ▸", "%d сцен ▸", "%d 장면 ▸", "%d シーン ▸", "%d 场景 ▸", "%d 場景 ▸"},
    /* FurnNearbyFmt */
    {"%zu nearby", "%zu proche(s)", "%zu nah", "%zu vicini", "%zu cerca", "%zu perto", "%zu obok", "%zu рядом", "%zu 주변", "%zu 付近", "%zu 附近", "%zu 附近"},
    /* Start2P */
    {"Start 2P Scene (Nearest NPC)",
     "Lancer scène 2P (PNJ proche)",
     "2P-Szene starten (nächster NPC)",
     "Avvia scena 2P (NPC vicino)",
     "Iniciar escena 2P (NPC cercano)",
     "Iniciar cena 2P (NPC próximo)",
     "Rozpocznij scenę 2P (bliski NPC)",
     "Начать 2P сцену (ближайший NPC)",
     "2P 장면 시작 (가장 가까운 NPC)",
     "2Pシーン開始 (最寄りNPC)",
     "开始2P场景 (最近NPC)",
     "開始2P場景 (最近NPC)"},
    /* Start3P */
    {"Start 3P Scene (Player + 2 NPCs)",
     "Lancer scène 3P (Joueur + 2 PNJ)",
     "3P-Szene starten (Spieler + 2 NPCs)",
     "Avvia scena 3P (Gioc. + 2 NPC)",
     "Iniciar escena 3P (Jugador + 2 NPC)",
     "Iniciar cena 3P (Jogador + 2 NPC)",
     "Rozpocznij scenę 3P (Gracz + 2 NPC)",
     "Начать сцену 3P (Игрок + 2 NPC)",
     "3P 장면 시작 (플레이어 + 2 NPC)",
     "3Pシーン開始 (プレイヤー+2NPC)",
     "开始3P场景 (玩家 + 2名NPC)",
     "開始3P場景 (玩家 + 2名NPC)"},
    /* Start1P */
    {"Start 1P Solo Scene (Player)",
     "Lancer scène 1P Solo (Joueur)",
     "1P-Solo-Szene starten (Spieler)",
     "Avvia scena 1P Solo (Giocatore)",
     "Iniciar escena 1P Solo (Jugador)",
     "Iniciar cena 1P Solo (Jogador)",
     "Rozpocznij scenę 1P Solo (Gracz)",
     "Начать 1P соло-сцену (игрок)",
     "1P 솔로 장면 시작 (플레이어)",
     "1Pソロシーン開始 (プレイヤー)",
     "开始1P单人场景 (玩家)",
     "開始1P單人場景 (玩家)"},
    /* StartCatalog */
    {"Scene Catalog 1P-5P (Search)...",
     "Catalogue 1P-5P (Recherche)...",
     "Szenenkatalog 1P-5P (Suche)...",
     "Catalogo scene 1P-5P (Cerca)...",
     "Catálogo 1P-5P (Buscar)...",
     "Catálogo 1P-5P (Buscar)...",
     "Katalog scen 1P-5P (Szukaj)...",
     "Каталог сцен 1P-5P (Поиск)...",
     "장면 카탈로그 1P-5P (검색)...",
     "シーンカタログ 1P-5P (検索)...",
     "场景目录 1P-5P (搜索)...",
     "場景目錄 1P-5P (搜尋)..."},
    /* StartFurniture */
    {"Select Nearby Furniture...",
     "Choisir un meuble proche...",
     "Möbel in der Nähe wählen...",
     "Seleziona mobili vicini...",
     "Elegir mueble cercano...",
     "Escolher móvel próximo...",
     "Wybierz mebel w pobliżu...",
     "Выбрать мебель рядом...",
     "주변 가구 선택...",
     "近くの家具を選択...",
     "选择附近家具...",
     "選擇附近家具..."},
    /* StartSettings */
    {"OStimGTA Settings...",
     "Paramètres OStimGTA...",
     "OStimGTA-Einstellungen...",
     "Impostazioni OStimGTA...",
     "Ajustes de OStimGTA...",
     "Configurações OStimGTA...",
     "Ustawienia OStimGTA...",
     "Настройки OStimGTA...",
     "OStimGTA 설정...",
     "OStimGTA 設定...",
     "OStimGTA 设置...",
     "OStimGTA 設定..."},
    /* StartKeybinds */
    {"Keybinds...",
     "Raccourcis clavier...",
     "Tastenbelegung...",
     "Tasti rapidi...",
     "Atajos de teclado...",
     "Teclas de atalho...",
     "Skróty klawiszowe...",
     "Клавиши (бинды)...",
     "단축키 설정...",
     "キー設定...",
     "快捷键设置...",
     "快捷鍵設定..."},
    /* StartDumpSkeleton */
    {"Dump Player Skeleton (JSON)",
     "Exporter squelette joueur (JSON)",
     "Spielerskelett exportieren (JSON)",
     "Esporta scheletro (JSON)",
     "Volcar esqueleto jugador (JSON)",
     "Exportar esqueleto (JSON)",
     "Zrzut szkieletu gracza (JSON)",
     "Дамп скелета игрока (JSON)",
     "플레이어 스켈레톤 덤프 (JSON)",
     "スケルトン出力 (JSON)",
     "导出玩家骨骼 (JSON)",
     "匯出玩家骨骼 (JSON)"},
    /* StartFooter */
    {"↑/↓ Select   Enter Start   Esc Close   Hold %s = Solo",
     "↑/↓ Choisir   Entrée Lancer   Échap Fermer   Maint. %s = Solo",
     "↑/↓ Wahl   Enter Start   Esc Zu   Halten %s = Solo",
     "↑/↓ Scegli   Invio Avvia   Esc Chiudi   Tieni %s = Solo",
     "↑/↓ Elegir   Enter Iniciar   Esc Cerrar   Mant. %s = Solo",
     "↑/↓ Escolher   Enter Iniciar   Esc Fechar   Seg. %s = Solo",
     "↑/↓ Wybór   Enter Start   Esc Zamknij   Przytrzym. %s = Solo",
     "↑/↓ Выбор   Enter Старт   Esc Закрыть   Удерж. %s = Соло",
     "↑/↓ 선택   Enter 시작   Esc 닫기   %s 길게 = 솔로",
     "↑/↓ 選択   Enter 開始   Esc 閉じる   %s長押し=ソロ",
     "↑/↓ 选择   Enter 开始   Esc 关闭   长按 %s = 单人",
     "↑/↓ 選擇   Enter 開始   Esc 關閉   長按 %s = 單人"},

    // ---- SCENE_MENU ----
    /* SceneSubSpeed */
    {"Speed", "Vitesse", "Tempo", "Velocità", "Velocidad", "Velocidade", "Prędkość", "Скорость", "속도", "速度", "速度", "速度"},
    /* SceneSpeedAdjust */
    {"Speed +/-", "Vitesse +/-", "Tempo +/-", "Velocità +/-", "Velocidad +/-", "Velocidade +/-", "Prędkość +/-", "Скорость +/-", "속도 +/-", "速度 +/-", "速度 +/-", "速度 +/-"},
    /* SceneUndressToggle */
    {"Undress / Dress", "Déshabiller / Habiller", "Aus- / Anziehen", "Spoglia / Vesti", "Desvestir / Vestir", "Despir / Vestir", "Rozbierz / Ubierz", "Раздеть / Одеть", "탈의 / 착의", "脱衣 / 着衣", "脱衣 / 穿衣", "脫衣 / 穿衣"},
    /* StateUndressed */
    {"UNDRESSED", "NU(S)", "NACKT", "NUDI", "DESNUDOS", "DESPIDOS", "ROZEBR.", "РАЗДЕТЫ", "탈의됨", "脱衣中", "已脱衣", "已脫衣"},
    /* StateDressed */
    {"DRESSED", "HABILLÉ", "ANGEZ.", "VESTITI", "VESTIDOS", "VESTIDOS", "UBRANI", "ОДЕТЫ", "착의됨", "着衣中", "已穿衣", "已穿衣"},
    /* SceneSwapRoles */
    {"Swap Roles", "Échanger rôles", "Rollen tauschen", "Scambia ruoli", "Cambiar roles", "Trocar papéis", "Zamień role", "Поменять роли", "역할 바꾸기", "役割交代", "互换角色", "互換角色"},
    /* SceneFreeCam */
    {"FreeCam", "Caméra libre", "Freie Kamera", "FreeCam", "Cámara libre", "Câmera livre", "Wolna kamera", "Свободная камера", "자유 카메라", "フリーカメラ", "自由镜头", "自由鏡頭"},
    /* SceneAlign */
    {"Move & Position", "Déplacer / Position", "Bewegen / Position", "Sposta / Posizione", "Mover / Posición", "Mover / Posição", "Przesuń / Pozycja", "Переместить / Позиция", "이동 및 위치", "移動 / 位置調整", "移动与位置", "移動與位置"},
    /* SceneSearch */
    {"Browse All Scenes", "Parcourir les scènes", "Alle Szenen suchen", "Sfoglia scene", "Explorar escenas", "Explorar cenas", "Przeglądaj sceny", "Поиск всех сцен", "모든 장면 검색", "全シーン検索", "浏览所有场景", "瀏覽所有場景"},
    /* SceneFurniture */
    {"Select Furniture", "Choisir meuble", "Möbel wählen", "Scegli mobili", "Elegir mueble", "Escolher móvel", "Wybierz mebel", "Выбор мебели", "가구 선택", "家具選択", "选择家具", "選擇家具"},
    /* SceneAutoMode */
    {"Auto-Mode", "Mode Auto", "Auto-Modus", "Modalità Auto", "Modo Auto", "Modo Auto", "Tryb Auto", "Авто-режим", "자동 모드", "オートモード", "自动模式", "自動模式"},
    /* SceneEnd */
    {"End Scene", "Terminer scène", "Szene beenden", "Termina scena", "Terminar escena", "Encerrar cena", "Zakończ scenę", "Завершить сцену", "장면 종료", "シーン終了", "结束场景", "結束場景"},
    /* SceneFooterFmt */
    {"↑/↓ Navigate   Enter Select   Esc Hide   %d/%d",
     "↑/↓ Naviguer   Entrée Choisir   Échap Masquer   %d/%d",
     "↑/↓ Navigieren   Enter Wahl   Esc Ausbl.   %d/%d",
     "↑/↓ Naviga   Invio Scegli   Esc Nascondi   %d/%d",
     "↑/↓ Navegar   Enter Elegir   Esc Ocultar   %d/%d",
     "↑/↓ Navegar   Enter Escolher   Esc Ocultar   %d/%d",
     "↑/↓ Nawigacja   Enter Wybór   Esc Ukryj   %d/%d",
     "↑/↓ Навигация   Enter Выбор   Esc Скрыть   %d/%d",
     "↑/↓ 이동   Enter 선택   Esc 숨기기   %d/%d",
     "↑/↓ 移動   Enter 選択   Esc 非表示   %d/%d",
     "↑/↓ 导航   Enter 选择   Esc 隐藏   %d/%d",
     "↑/↓ 導覽   Enter 選擇   Esc 隱藏   %d/%d"},

    // ---- ALIGN_MENU ----
    /* AlignTitle */
    {"Move & Position", "Déplacer et Position", "Bewegen & Position", "Sposta e Posizione", "Mover y Posición", "Mover e Posição", "Przesuń i Pozycja", "Перемещение и позиция", "이동 및 위치 조정", "移動・位置調整", "移动与位置调整", "移動與位置調整"},
    /* AlignSubtitle */
    {"Move all characters or fine-tune one",
     "Déplacer tous les persos ou ajuster un",
     "Alle bewegen oder einzelnen anpassen",
     "Sposta tutti o regola un personaggio",
     "Mover todos o ajustar un personaje",
     "Mover todos ou ajustar um personagem",
     "Przesuń wszystkich lub jedną postać",
     "Сдвиг всех персонажей или подгонка одного",
     "전체 이동 또는 개별 캐릭터 조정",
     "全員移動または個別キャラ調整",
     "整体移动角色或微调单个角色",
     "整體移動角色或微調單一角色"},
    /* AlignActor */
    {"Target", "Cible", "Ziel", "Target", "Objetivo", "Alvo", "Cel", "Кого двигать", "대상", "対象", "目标", "目標"},
    /* AlignAllScene */
    {"All Actors (Scene)", "Tous (Scène)", "Alle (Szene)", "Tutti (Scena)", "Todos (Escena)", "Todos (Cena)", "Wszyscy (Scena)", "Все актёры (Сцена)", "전체 배우 (장면)", "全員 (シーン)", "全部角色 (场景)", "全部角色 (場景)"},
    /* AlignStep */
    {"Step Size", "Pas", "Schrittweite", "Passo", "Paso", "Passo", "Krok", "Шаг смещения", "조정 단위", "調整幅", "步进", "步進"},
    /* AlignOffsetX */
    {"Left / Right (X)", "Gauche / Droite (X)", "Links / Rechts (X)", "Sinistra / Destra (X)", "Izq. / Der. (X)", "Esq. / Dir. (X)", "Lewo / Prawo (X)", "Влево / Вправо (X)", "좌 / 우 (X)", "左 / 右 (X)", "左 / 右 (X)", "左 / 右 (X)"},
    /* AlignOffsetY */
    {"Forward / Back (Y)", "Avant / Arrière (Y)", "Vor / Zurück (Y)", "Avanti / Indietro (Y)", "Adelante / Atrás (Y)", "Frente / Trás (Y)", "Przód / Tył (Y)", "Вперёд / Назад (Y)", "앞 / 뒤 (Y)", "前 / 後 (Y)", "前 / 后 (Y)", "前 / 後 (Y)"},
    /* AlignOffsetZ */
    {"Up / Down (Z)", "Haut / Bas (Z)", "Hoch / Runter (Z)", "Su / Giù (Z)", "Arriba / Abajo (Z)", "Cima / Baixo (Z)", "Góra / Dół (Z)", "Вверх / Вниз (Z)", "위 / 아래 (Z)", "上 / 下 (Z)", "上 / 下 (Z)", "上 / 下 (Z)"},
    /* AlignRotation */
    {"Rotation (°)", "Rotation (°)", "Drehung (°)", "Rotazione (°)", "Rotación (°)", "Rotação (°)", "Obrót (°)", "Поворот (°)", "회전 (°)", "回転 (°)", "旋转 (°)", "旋轉 (°)"},
    /* AlignScale */
    {"Scale", "Échelle", "Skalierung", "Scala", "Escala", "Escala", "Skala", "Масштаб", "크기", "スケール", "缩放", "縮放"},
    /* AlignSosBend */
    {"SoS Bend", "Angle SoS", "SoS-Winkel", "Angolo SoS", "Ángulo SoS", "Ângulo SoS", "Kąt SoS", "Угол члена (SoS)", "SoS 각도", "SoS 角度", "SoS 角度", "SoS 角度"},
    /* AlignSosFlaccid */
    {"Flaccid (-10)", "Flasque (-10)", "Schlaff (-10)", "Flaccido (-10)", "Flácido (-10)", "Flácido (-10)", "Wiotki (-10)", "Вялый (-10)", "이완 (-10)", "弛緩 (-10)", "松弛 (-10)", "鬆弛 (-10)"},
    /* AlignReset */
    {"Reset Pose", "Réinitialiser pose", "Pose zurücksetzen", "Ripristina posa", "Restablecer pose", "Redefinir pose", "Resetuj pozę", "Сбросить позу", "포즈 초기화", "ポーズ初期化", "重置姿势", "重置姿勢"},
    /* AlignResetScene */
    {"Reset Scene Position", "Réinit. position scène", "Szenenposition zurücks.", "Ripristina pos. scena", "Restablecer posición", "Redefinir pos. cena", "Resetuj pozycję sceny", "Сбросить позицию сцены", "장면 위치 초기화", "シーン位置をリセット", "重置场景位置", "重設場景位置"},
    /* AlignSave */
    {"Save to alignment.json", "Enreg. alignment.json", "In alignment.json sp.", "Salva alignment.json", "Guardar alignment.json", "Salvar alignment.json", "Zapisz alignment.json", "Сохранить в alignment.json", "alignment.json 저장", "alignment.json に保存", "保存到 alignment.json", "儲存到 alignment.json"},
    /* AlignFooter */
    {"↑/↓ Row  ←/→ Move  Shift+←/→ 5×  Esc Back",
     "↑/↓ Ligne  ←/→ Bouger  Shift+←/→ 5×  Échap Retour",
     "↑/↓ Zeile  ←/→ Bewegen  Shift+←/→ 5×  Esc Zurück",
     "↑/↓ Riga  ←/→ Sposta  Shift+←/→ 5×  Esc Indietro",
     "↑/↓ Fila  ←/→ Mover  Shift+←/→ 5×  Esc Atrás",
     "↑/↓ Linha  ←/→ Mover  Shift+←/→ 5×  Esc Voltar",
     "↑/↓ Wiersz  ←/→ Przesuń  Shift+←/→ 5×  Esc Wstecz",
     "↑/↓ Строка  ←/→ Сдвиг  Shift+←/→ 5×  Esc Назад",
     "↑/↓ 항목  ←/→ 이동  Shift+←/→ 5×  Esc 뒤로",
     "↑/↓ 項目  ←/→ 移動  Shift+←/→ 5×  Esc 戻る",
     "↑/↓ 行  ←/→ 移动  Shift+←/→ 5×  Esc 返回",
     "↑/↓ 列  ←/→ 移動  Shift+←/→ 5×  Esc 返回"},

    // ---- SEARCH_MENU ----
    /* SearchTitle */
    {"OStim Scene Browser", "Navigateur de scènes OStim", "OStim-Szenenbrowser", "Browser scene OStim", "Buscador de escenas OStim", "Navegador de cenas OStim", "Przeglądarka scen OStim", "Поиск сцен OStim", "OStim 장면 브라우저", "OStim シーン検索", "OStim 场景浏览", "OStim 場景瀏覽"},
    /* SearchSubActiveFmt */
    {"Category: %s  •  Found: %d  •  Filter: %dP",
     "Catégorie : %s  •  Trouvé : %d  •  Filtre : %dP",
     "Kategorie: %s  •  Gefunden: %d  •  Filter: %dP",
     "Categoria: %s  •  Trovate: %d  •  Filtro: %dP",
     "Categoría: %s  •  Halladas: %d  •  Filtro: %dP",
     "Categoria: %s  •  Achadas: %d  •  Filtro: %dP",
     "Kategoria: %s  •  Znalez.: %d  •  Filtr: %dP",
     "Категория: %s  •  Найдено: %d  •  Фильтр: %dP",
     "분류: %s  •  검색됨: %d  •  필터: %dP",
     "分類: %s  •  件数: %d  •  フィルタ: %dP",
     "分类: %s  •  找到: %d  •  筛选: %dP",
     "分類: %s  •  找到: %d  •  篩選: %dP"},
    /* SearchSubIdleFmt */
    {"Category: %s  •  Found: %d  •  All (1P-5P)",
     "Catégorie : %s  •  Trouvé : %d  •  Tous (1P-5P)",
     "Kategorie: %s  •  Gefunden: %d  •  Alle (1P-5P)",
     "Categoria: %s  •  Trovate: %d  •  Tutte (1P-5P)",
     "Categoría: %s  •  Halladas: %d  •  Todas (1P-5P)",
     "Categoria: %s  •  Achadas: %d  •  Todas (1P-5P)",
     "Kategoria: %s  •  Znalez.: %d  •  Wszyst. (1P-5P)",
     "Категория: %s  •  Найдено: %d  •  Все (1P-5P)",
     "분류: %s  •  검색됨: %d  •  전체 (1P-5P)",
     "分類: %s  •  件数: %d  •  すべて (1P-5P)",
     "分类: %s  •  找到: %d  •  全部 (1P-5P)",
     "分類: %s  •  找到: %d  •  全部 (1P-5P)"},
    /* SearchLabel */
    {"Search", "Recherche", "Suche", "Cerca", "Buscar", "Buscar", "Szukaj", "Поиск", "검색", "検索", "搜索", "搜尋"},
    /* SearchPlaceholder */
    {"Search: [ / or F to type name ]",
     "Recherche : [ / ou F pour taper ]",
     "Suche: [ / oder F zum Tippen ]",
     "Cerca: [ / o F per digitare ]",
     "Buscar: [ / o F para escribir ]",
     "Buscar: [ / ou F para digitar ]",
     "Szukaj: [ / lub F aby wpisać ]",
     "Поиск: [ / или F — ввести название ]",
     "검색: [ / 또는 F 입력 ]",
     "検索: [ / または F で入力 ]",
     "搜索: [ 按 / 或 F 输入名称 ]",
     "搜尋: [ 按 / 或 F 輸入名稱 ]"},
    /* SearchMatchesTypingFmt */
    {"%d matches  •  TYPING", "%d rés.  •  SAISIE", "%d Treffer  •  TIPPEN", "%d ris.  •  DIGITA", "%d coinc.  •  ESCR.", "%d res.  •  DIGIT.", "%d wyn.  •  WPIS.", "%d совп.  •  ВВОД", "%d 일치  •  입력 중", "%d件  •  入力中", "%d 匹配  •  输入中", "%d 符合  •  輸入中"},
    /* SearchMatchesClearFmt */
    {"%d matches  [Del clear]", "%d rés.  [Suppr eff.]", "%d Treffer  [Entf leer]", "%d ris.  [Canc pul.]", "%d coinc.  [Supr limp.]", "%d res.  [Del limp.]", "%d wyn.  [Del czyść]", "%d совп.  [Del сброс]", "%d 일치  [Del 지우기]", "%d件  [Del クリア]", "%d 匹配  [Del 清除]", "%d 符合  [Del 清除]"},
    /* SearchTotalFmt */
    {"Total: %d", "Total : %d", "Gesamt: %d", "Totale: %d", "Total: %d", "Total: %d", "Razem: %d", "Всего: %d", "전체: %d", "合計: %d", "总计: %d", "總計: %d"},
    /* SearchPackFmt — pack, scenes found with the current query/filters, (pack total) */
    {"◄ Pack: %s — %d (%d) ►", "◄ Pack : %s — %d (%d) ►", "◄ Pack: %s — %d (%d) ►", "◄ Pack: %s — %d (%d) ►", "◄ Pack: %s — %d (%d) ►", "◄ Pacote: %s — %d (%d) ►", "◄ Paczka: %s — %d (%d) ►", "◄ Пак: %s — %d (%d) ►", "◄ 팩: %s — %d (%d) ►", "◄ パック: %s — %d (%d) ►", "◄ 动作包: %s — %d (%d) ►", "◄ 動作包: %s — %d (%d) ►"},
    /* SearchPackFallbackFmt */
    {"Pack: %s — %d (%d)", "Pack : %s — %d (%d)", "Pack: %s — %d (%d)", "Pack: %s — %d (%d)", "Pack: %s — %d (%d)", "Pacote: %s — %d (%d)", "Paczka: %s — %d (%d)", "Пак: %s — %d (%d)", "팩: %s — %d (%d)", "パック: %s — %d (%d)", "动作包: %s — %d (%d)", "動作包: %s — %d (%d)"},
    /* SearchPackHint */
    {"Q/E — pack  |  PgUp/PgDn — page",
     "Q/E — pack  |  PgUp/PgDn — page",
     "Q/E — Pack  |  Bild↑/↓ — Seite",
     "Q/E — cambia pack  |  PgSu/Giù — pag.",
     "Q/E — cambiar pack  |  Re/AvPág — pág.",
     "Q/E — trocar pacote  |  PgUp/Dn — pág.",
     "Q/E — zmień paczkę  |  PgUp/Dn — str.",
     "Q/E — пак  |  PgUp/PgDn — стр.",
     "Q/E — 팩 전환  |  PgUp/PgDn — 페이지",
     "Q/E — パック切替  |  PgUp/Dn — ページ",
     "Q/E — 切换包  |  PgUp/PgDn — 翻页",
     "Q/E — 切換包  |  PgUp/PgDn — 翻頁"},
    /* SearchEmptyQueryFmt */
    {"No scenes matching \"%s\"",
     "Aucune scène pour « %s »",
     "Keine Szenen für „%s“",
     "Nessuna scena per «%s»",
     "Sin escenas para «%s»",
     "Nenhuma cena para \"%s\"",
     "Brak scen dla „%s”",
     "Нет сцен по запросу «%s»",
     "\"%s\"에 맞는 장면 없음",
     "「%s」に一致するシーンなし",
     "未找到匹配“%s”的场景",
     "找不到符合「%s」的場景"},
    /* SearchEmptyFilter */
    {"No scenes for selected pack & category",
     "Aucune scène pour ce pack et catégorie",
     "Keine Szenen für Pack & Kategorie",
     "Nessuna scena per pack e categoria",
     "Sin escenas para el pack y categoría",
     "Sem cenas para este pacote e categoria",
     "Brak scen dla tej paczki i kategorii",
     "Нет сцен для выбранного пака и категории",
     "선택한 팩과 분류에 장면 없음",
     "選択したパック・分類にシーンなし",
     "所选动作包和分类下无场景",
     "所選動作包和分類下無場景"},
    /* SearchFooterTyping */
    {"Typing  Bksp Del  Del Clear  ↑/↓ List  Enter/Esc Done",
     "Saisie  Retour Eff.  Suppr Vider  ↑/↓ Liste  Entrée/Échap OK",
     "Tippen  Bksp Löschen  Entf Leer  ↑/↓ Liste  Enter/Esc Fertig",
     "Digita  Bksp Canc.  Canc Pul.  ↑/↓ Lista  Invio/Esc Fine",
     "Escrib.  Bksp Borr.  Supr Limp.  ↑/↓ Lista  Enter/Esc Listo",
     "Digit.  Bksp Apag.  Del Limp.  ↑/↓ Lista  Enter/Esc OK",
     "Wpisyw.  Bksp Usuń  Del Czyść  ↑/↓ Lista  Enter/Esc Gotowe",
     "Ввод текста  Bksp Удал.  Del Очист.  ↑/↓ Список  Enter/Esc Готово",
     "입력 중  Bksp 삭제  Del 지우기  ↑/↓ 목록  Enter/Esc 완료",
     "入力中  Bksp 削除  Del クリア  ↑/↓ 一覧  Enter/Esc 完了",
     "输入中  Bksp 删除  Del 清空  ↑/↓ 列表  Enter/Esc 完成",
     "輸入中  Bksp 刪除  Del 清空  ↑/↓ 清單  Enter/Esc 完成"},
    /* SearchFooterQueryFmt (Del clears: shown in the search bar) */
    {"F Search  ←/→ Cat.  Q/E Pack  R Stage  X Expand  Enter Start  %d/%d",
     "F Cherch.  ←/→ Cat.  Q/E Pack  R Étape  X Déplier  Entrée OK  %d/%d",
     "F Suche  ←/→ Kat.  Q/E Pack  R Phase  X Aufklapp.  Enter Start  %d/%d",
     "F Cerca  ←/→ Cat.  Q/E Pack  R Fase  X Espandi  Invio Avvia  %d/%d",
     "F Buscar  ←/→ Cat.  Q/E Pack  R Fase  X Expandir  Enter Ini.  %d/%d",
     "F Buscar  ←/→ Cat.  Q/E Pack  R Fase  X Expandir  Enter Ini.  %d/%d",
     "F Szukaj  ←/→ Kat.  Q/E Pacz.  R Etap  X Rozwiń  Enter Start  %d/%d",
     "F Поиск  ←/→ Кат.  Q/E Пак  R Этап  X Раскрыть  Enter Старт  %d/%d",
     "F 검색  ←/→ 분류  Q/E 팩  R 단계  X 펼치기  Enter 시작  %d/%d",
     "F 検索  ←/→ 分類  Q/E パック  R 段階  X 展開  Enter 開始  %d/%d",
     "F 搜索  ←/→ 分类  Q/E 包  R 阶段  X 展开  Enter 开始  %d/%d",
     "F 搜尋  ←/→ 分類  Q/E 包  R 階段  X 展開  Enter 開始  %d/%d"},
    /* SearchFooterDefaultFmt (PgUp/PgDn: shown in the pack bar) */
    {"F Search  ←/→ Cat.  Q/E Pack  R Stage  X Expand  Enter Start  %d/%d",
     "F Cherch.  ←/→ Cat.  Q/E Pack  R Étape  X Déplier  Entrée OK  %d/%d",
     "F Suche  ←/→ Kat.  Q/E Pack  R Phase  X Aufklapp.  Enter Start  %d/%d",
     "F Cerca  ←/→ Cat.  Q/E Pack  R Fase  X Espandi  Invio Avvia  %d/%d",
     "F Buscar  ←/→ Cat.  Q/E Pack  R Fase  X Expandir  Enter Ini.  %d/%d",
     "F Buscar  ←/→ Cat.  Q/E Pack  R Fase  X Expandir  Enter Ini.  %d/%d",
     "F Szukaj  ←/→ Kat.  Q/E Pacz.  R Etap  X Rozwiń  Enter Start  %d/%d",
     "F Поиск  ←/→ Кат.  Q/E Пак  R Этап  X Раскрыть  Enter Старт  %d/%d",
     "F 검색  ←/→ 분류  Q/E 팩  R 단계  X 펼치기  Enter 시작  %d/%d",
     "F 検索  ←/→ 分類  Q/E パック  R 段階  X 展開  Enter 開始  %d/%d",
     "F 搜索  ←/→ 分类  Q/E 包  R 阶段  X 展开  Enter 开始  %d/%d",
     "F 搜尋  ←/→ 分類  Q/E 包  R 階段  X 展開  Enter 開始  %d/%d"},
    /* SearchStageAll — stage tabs: position in a pack's ordered "Next" sequence */
    {"All stages", "Toutes", "Alle Phasen", "Tutte le fasi", "Todas", "Todas", "Wszystkie", "Все этапы", "모든 단계", "全段階", "全部阶段", "全部階段"},
    /* SearchStageFirst */
    {"First", "Débuts", "Anfang", "Inizi", "Inicios", "Inícios", "Początki", "Первые", "처음", "最初", "开头", "開頭"},
    /* SearchStageMiddle */
    {"Middle", "Milieu", "Mitte", "Intermedie", "Intermedias", "Intermediárias", "Środkowe", "Промежуточные", "중간", "途中", "中间", "中間"},
    /* SearchStageLast */
    {"Endings", "Fins", "Enden", "Finali", "Finales", "Finais", "Zakończenia", "Окончания", "마무리", "終わり", "结尾", "結尾"},
    /* SearchEmptyStage */
    {"No scenes at this stage: no Next-chains here",
     "Aucune scène à cette étape : pas de chaîne « Suivant »",
     "Keine Szenen dieser Phase: keine Weiter-Ketten",
     "Nessuna scena in questa fase: niente catene «Avanti»",
     "Sin escenas de esta fase: no hay cadenas «Siguiente»",
     "Sem cenas nesta fase: não há cadeias \"Próximo\"",
     "Brak scen tego etapu: brak łańcuchów „Dalej”",
     "Нет сцен этого этапа: нет цепочек «Далее»",
     "이 단계의 장면 없음: '다음' 연결 없음",
     "この段階のシーンなし:「次へ」の連続なし",
     "此阶段无场景:没有“下一步”链",
     "此階段無場景:沒有「下一步」鏈"},

    // ---- FURNITURE_MENU ----
    /* FurnTitle */
    {"Select Furniture", "Choisir un meuble", "Möbel wählen", "Seleziona mobili", "Elegir mueble", "Escolher móvel", "Wybierz mebel", "Выбор мебели", "가구 선택", "家具を選択", "选择家具", "選擇家具"},
    /* FurnSubFmt */
    {"Nearby objects detected: %d",
     "Objets détectés à proximité : %d",
     "Objekte in der Nähe: %d",
     "Oggetti rilevati vicini: %d",
     "Objetos cercanos detectados: %d",
     "Objetos próximos detectados: %d",
     "Wykryte obiekty w pobliżu: %d",
     "Обнаружено объектов поблизости: %d",
     "감지된 주변 가구: %d",
     "検出された近くの家具: %d",
     "附近检测到的家具: %d",
     "附近偵測到的家具: %d"},
    /* FurnGroundPos */
    {"On ground (current position)",
     "Au sol (position actuelle)",
     "Am Boden (aktuelle Position)",
     "A terra (posizione attuale)",
     "En el suelo (posición actual)",
     "No chão (posição atual)",
     "Na ziemi (obecna pozycja)",
     "На земле (текущая позиция)",
     "바닥 (현재 위치)",
     "地面 (現在位置)",
     "地面 (当前位置)",
     "地面 (目前位置)"},
    /* FurnRescan */
    {"↻ Scan nearby furniture",
     "↻ Scanner les meubles proches",
     "↻ Möbel in der Nähe scannen",
     "↻ Scansiona mobili vicini",
     "↻ Escanear muebles cercanos",
     "↻ Escanear móveis próximos",
     "↻ Skanuj meble w pobliżu",
     "↻ Сканировать мебель рядом",
     "↻ 주변 가구 다시 검색",
     "↻ 近くの家具を再スキャン",
     "↻ 重新扫描附近家具",
     "↻ 重新掃描附近家具"},
    /* FurnFooter */
    {"↑/↓ Select   Enter Apply   Esc Back",
     "↑/↓ Choisir   Entrée Appliquer   Échap Retour",
     "↑/↓ Wahl   Enter Anwenden   Esc Zurück",
     "↑/↓ Scegli   Invio Applica   Esc Indietro",
     "↑/↓ Elegir   Enter Aplicar   Esc Atrás",
     "↑/↓ Escolher   Enter Aplicar   Esc Voltar",
     "↑/↓ Wybór   Enter Zastosuj   Esc Wstecz",
     "↑/↓ Выбор   Enter Применить   Esc Назад",
     "↑/↓ 선택   Enter 적용   Esc 뒤로",
     "↑/↓ 選択   Enter 適用   Esc 戻る",
     "↑/↓ 选择   Enter 应用   Esc 返回",
     "↑/↓ 選擇   Enter 套用   Esc 返回"},

    // ---- SETTINGS_MENU Chrome & Actions ----
    /* SettingsTitle */
    {"OStimGTA Settings", "Paramètres OStimGTA", "OStimGTA-Einstellungen", "Impostazioni OStimGTA", "Ajustes de OStimGTA", "Configurações OStimGTA", "Ustawienia OStimGTA", "Настройки OStimGTA", "OStimGTA 설정", "OStimGTA 設定", "OStimGTA 设置", "OStimGTA 設定"},
    /* SettingsSubFmt */
    {"Tab: %s (%d)  •  Instant  •  OStimGTA.ini",
     "Onglet : %s (%d)  •  Direct  •  OStimGTA.ini",
     "Reiter: %s (%d)  •  Sofort  •  OStimGTA.ini",
     "Scheda: %s (%d)  •  Subito  •  OStimGTA.ini",
     "Pestaña: %s (%d)  •  Inmed.  •  OStimGTA.ini",
     "Aba: %s (%d)  •  Imediato  •  OStimGTA.ini",
     "Zakł.: %s (%d)  •  Od razu  •  OStimGTA.ini",
     "Раздел: %s (%d)  •  Сразу  •  OStimGTA.ini",
     "탭: %s (%d)  •  즉시 적용  •  OStimGTA.ini",
     "タブ: %s (%d)  •  即時反映  •  OStimGTA.ini",
     "分页: %s (%d)  •  即时生效  •  OStimGTA.ini",
     "分頁: %s (%d)  •  即時生效  •  OStimGTA.ini"},
    /* SettingsSaveIni */
    {"Save to OStimGTA.ini", "Enreg. dans OStimGTA.ini", "In OStimGTA.ini speichern", "Salva in OStimGTA.ini", "Guardar en OStimGTA.ini", "Salvar em OStimGTA.ini", "Zapisz do OStimGTA.ini", "Сохранить в OStimGTA.ini", "OStimGTA.ini에 저장", "OStimGTA.ini に保存", "保存到 OStimGTA.ini", "儲存到 OStimGTA.ini"},
    /* SettingsResetDefaults */
    {"Reset to Defaults", "Réinitialiser par défaut", "Auf Standard zurücksetzen", "Ripristina predefiniti", "Restablecer valores", "Restaurar padrões", "Przywróć domyślne", "Сбросить настройки по умолчанию", "기본값으로 초기화", "デフォルトに戻す", "恢复默认设置", "重設為預設值"},
    /* SettingsFooter */
    {"Q/E Tab | ↑/↓ Item | ←/→ Change | Esc Back",
     "Q/E Onglet | ↑/↓ Option | ←/→ Changer | Échap Retour",
     "Q/E Reiter | ↑/↓ Punkt | ←/→ Ändern | Esc Zurück",
     "Q/E Scheda | ↑/↓ Voce | ←/→ Cambia | Esc Indietro",
     "Q/E Pestaña | ↑/↓ Opción | ←/→ Cambiar | Esc Atrás",
     "Q/E Aba | ↑/↓ Item | ←/→ Alterar | Esc Voltar",
     "Q/E Zakł. | ↑/↓ Opcja | ←/→ Zmień | Esc Wstecz",
     "Q/E Вкладка | ↑/↓ Пункт | ←/→ Изменить | Esc Назад",
     "Q/E 탭 | ↑/↓ 항목 | ←/→ 변경 | Esc 뒤로",
     "Q/E タブ | ↑/↓ 項目 | ←/→ 変更 | Esc 戻る",
     "Q/E 分页 | ↑/↓ 选项 | ←/→ 更改 | Esc 返回",
     "Q/E 分頁 | ↑/↓ 選項 | ←/→ 變更 | Esc 返回"},

    // ---- Settings Tab 1: General ----
    /* SetLanguage */
    {"Language", "Langue", "Sprache", "Lingua", "Idioma", "Idioma", "Język", "Язык", "언어", "言語", "语言", "語言"},
    /* SetResetPosOnEnd */
    {"Reset position on end", "Rétablir position à la fin", "Position am Ende zurücks.", "Ripristina pos. alla fine", "Restablecer pos. al final", "Restaurar pos. no final", "Przywróć pozycję na końcu", "Возврат позиции в конце", "종료 시 위치 복원", "終了時に位置を戻す", "结束时还原位置", "結束時還原位置"},
    /* SetAutoScaleActors */
    {"Auto-scale actors", "Échelle auto des acteurs", "Akteure auto-skalieren", "Scala auto attori", "Auto-escalar actores", "Auto-escala de atores", "Auto-skalowanie aktorów", "Авто-масштаб актёров", "배우 자동 크기 조절", "アクター自動スケール", "自动缩放角色", "自動縮放角色"},
    /* SetContactIK */
    {"Hand-to-body contact (IK)", "IK de contact (Contact IK)", "Kontakt-IK (Contact IK)", "IK di contatto (Contact IK)", "IK de contacto (Contact IK)", "IK de contato (Contact IK)", "Kontaktowe IK (Contact IK)", "Контакт рук с телом", "접촉 IK (Contact IK)", "コンタクトIK", "接触逆运动学 (Contact IK)", "接觸逆運動學 (Contact IK)"},
    /* SetHeadIK */
    {"Head & neck tracking", "IK tête et cou", "Kopf- & Nacken-IK", "IK testa e collo", "IK de cabeza y cuello", "IK de cabeça e pescoço", "IK głowy i szyi", "Поворот головы и шеи", "머리·목 IK", "頭・首IK", "头颈IK", "頭頸IK"},
    /* SetLegIK */
    {"Planted feet on floor", "IK des pieds au sol", "Fuß-Boden-IK", "IK piedi a terra", "IK de pies apoyados", "IK de pés apoiados", "IK stóp na podłożu", "Упор ног на пол", "발 고정 IK", "接地足IK", "脚部着地IK", "腳部著地IK"},
    /* SetBodyPhysics */
    {"Body physics", "Physique du corps", "Körperphysik", "Fisica del corpo", "Física corporal", "Física corporal", "Fizyka ciała", "Физика тел", "바디 물리", "ボディ物理", "身体物理", "身體物理"},
    /* SetBodyPhysStrength */
    {"Body physics strength", "Intensité physique corps", "Körperphysik-Stärke", "Intensità fisica corpo", "Intensidad física corp.", "Intensidade física corp.", "Siła fizyki ciała", "Сила физики тел", "바디 물리 강도", "ボディ物理の強さ", "身体物理强度", "身體物理強度"},
    /* SetHairBaldFix */
    {"Hair baldness fix", "Correctif cheveux (calvitie)", "Haar-Glatzen-Fix", "Fix calvizie capelli", "Corrección calvicie", "Correção de calvície", "Poprawka łysienia włosów", "Фикс лысины волос", "헤어 탈모 수정", "ヘア禿げ修正", "头发秃顶修复", "頭髮禿頂修復"},
    /* SetNpcSearchRadius */
    {"NPC search radius", "Rayon recherche PNJ", "NPC-Suchradius", "Raggio ricerca NPC", "Radio búsqueda NPC", "Raio de busca NPC", "Promień szukania NPC", "Радиус поиска NPC", "NPC 검색 반경", "NPC検索半径", "NPC搜索半径", "NPC搜尋半徑"},
    /* SetFurnSearchRadius */
    {"Furniture search radius", "Rayon recherche meubles", "Möbel-Suchradius", "Raggio ricerca mobili", "Radio búsqueda muebles", "Raio de busca móveis", "Promień szukania mebli", "Радиус поиска мебели", "가구 검색 반경", "家具検索半径", "家具搜索半径", "家具搜尋半徑"},
    /* SetAutoUseFurniture */
    {"Auto-select furniture", "Choix auto de meuble", "Möbel auto-wählen", "Scelta auto mobili", "Auto-elegir mueble", "Auto-escolher móvel", "Auto-wybór mebli", "Авто-выбор мебели", "가구 자동 선택", "家具を自動選択", "自动选择家具", "自動選擇家具"},
    /* SetPenetrationAim */
    {"Penetration aiming", "Visée de pénétration", "Penetrations-Ausrichtung", "Mira penetrazione", "Guía de penetración", "Mira de penetração", "Celowanie penetracji", "Наведение при проникновении", "삽입 조준", "挿入の照準", "插入对准", "插入對準"},
    /* SetMaxPartnerScale */
    {"Max partner resize", "Redim. max du partenaire", "Max. Partner-Skalierung", "Ridimens. max partner", "Escala máx. de pareja", "Escala máx. do parceiro", "Maks. skalowanie partnera", "Макс. изменение роста партнёра", "파트너 최대 크기 변경", "相手の最大サイズ変更", "伴侣最大缩放", "伴侶最大縮放"},

    // ---- Settings Tab 2: Undressing ----
    /* SetAutoUndress */
    {"Auto-undress", "Déshabillage auto", "Auto-Ausziehen", "Spogliazione auto", "Desvestido automático", "Despir automaticamente", "Auto-rozbieranie", "Авто-раздевание", "자동 탈의", "自動脱衣", "自动脱衣", "自動脫衣"},
    /* SetUndressAtStart */
    {"Undress at scene start", "Déshabiller au début", "Zu Beginn ausziehen", "Spoglia all'inizio", "Desvestir al inicio", "Despir no início", "Rozbierz na początku", "Раздевать в начале сцены", "장면 시작 시 탈의", "シーン開始時に脱衣", "场景开始时脱衣", "場景開始時脫衣"},
    /* SetPartialUndress */
    {"Partial undressing", "Déshabillage partiel", "Teilweises Ausziehen", "Spogliazione parziale", "Desvestido parcial", "Despir parcialmente", "Częściowe rozbieranie", "Частичное раздевание", "부분 탈의", "部分脱衣", "部分脱衣", "部分脫衣"},
    /* SetApplyAnatomy */
    {"Anatomy (BodyDetails)", "Anatomie (BodyDetails)", "Anatomie (BodyDetails)", "Anatomia (BodyDetails)", "Anatomía (BodyDetails)", "Anatomia (BodyDetails)", "Anatomia (BodyDetails)", "Анатомия (BodyDetails)", "신체 디테일 (BodyDetails)", "ボディ詳細 (BodyDetails)", "身体细节 (BodyDetails)", "身體細節 (BodyDetails)"},
    /* SetRedressOnEnd */
    {"Redress on end", "Rhabiller à la fin", "Am Ende anziehen", "Rivesti alla fine", "Vestir al terminar", "Vestir ao encerrar", "Ubierz na końcu", "Одевать при завершении", "종료 시 착의", "終了時に着衣", "结束时穿回衣物", "結束時穿回衣物"},
    /* SetNoDirt */
    {"Don't get dirty", "Ne pas se salir", "Nicht schmutzig werden", "Non sporcarsi", "No ensuciarse", "Não se sujar", "Nie brudzić się", "Не пачкаться (смывать грязь)", "더러워지지 않기", "汚れない", "不沾污垢", "不沾汙垢"},

    // ---- Settings Tab 3: Orgasm ----
    /* SetMaleExcMult */
    {"Excitement rate (M)", "Vitesse excitation (H)", "Erregungsrate (M)", "Velocità eccit. (M)", "Vel. excitación (H)", "Taxa excitação (M)", "Tempo podniec. (M)", "Скорость возб. (М)", "흥분 속도 (남)", "興奮速度 (男)", "兴奋速度 (男)", "興奮速度 (男)"},
    /* SetFemaleExcMult */
    {"Excitement rate (F)", "Vitesse excitation (F)", "Erregungsrate (W)", "Velocità eccit. (F)", "Vel. excitación (M)", "Taxa excitação (F)", "Tempo podniec. (K)", "Скорость возб. (Ж)", "흥분 속도 (여)", "興奮速度 (女)", "兴奋速度 (女)", "興奮速度 (女)"},
    /* SetExcDecayRate */
    {"Excitement decay", "Baisse d'excitation", "Erregungsabfall", "Calo eccitazione", "Caída de excitación", "Queda de excitação", "Spadek podniecenia", "Спад возбуждения", "흥분 감소율", "興奮減衰率", "兴奋衰减率", "興奮衰減率"},
    /* SetPostOrgasmExc */
    {"Post-orgasm excitement", "Excitation post-orgasme", "Erregung nach Orgasmus", "Eccit. post-orgasmo", "Excit. post-orgasmo", "Excitação pós-orgasmo", "Podniec. po orgazmie", "Возб. после оргазма", "절정 후 흥분도", "絶頂後の興奮度", "高潮后剩余兴奋", "高潮後剩餘興奮"},
    /* SetClimaxDuration */
    {"Climax duration", "Durée de l'orgasme", "Orgasmus-Dauer", "Durata orgasmo", "Duración del clímax", "Duração do clímax", "Czas trwania orgazmu", "Длительность кульминации", "절정 지속 시간", "絶頂持続時間", "高潮持续时间", "高潮持續時間"},
    /* SetAutoClimaxAnims */
    {"Auto climax animations", "Anim. d'orgasme auto", "Auto-Orgasmus-Anims", "Anim. orgasmo auto", "Anim. clímax auto", "Anim. clímax auto", "Auto-animacja orgazmu", "Авто-анимация оргазма", "자동 절정 애니메이션", "自動絶頂アニメ", "自动高潮动画", "自動高潮動畫"},
    /* SetEndOnPlayerOrgasm */
    {"End on player orgasm", "Fin à l'orgasme joueur", "Ende bei Spieler-Org.", "Fine a orgasmo gioc.", "Fin al orgasmo jugador", "Fim no orgasmo jogador", "Koniec po org. gracza", "Конец при оргазме игрока", "플레이어 절정 시 종료", "プレイヤー絶頂で終了", "玩家高潮时结束", "玩家高潮時結束"},
    /* SetEndOnAllOrgasm */
    {"End on all orgasms", "Fin quand tous jouissent", "Ende wenn alle fertig", "Fine a tutti orgasmi", "Fin al orgasmo de todos", "Fim no orgasmo de todos", "Koniec po org. wszystkich", "Конец при оргазме всех", "모두 절정 시 종료", "全員絶頂で終了", "全部高潮时结束", "全部高潮時結束"},

    // ---- Settings Tab 4: AutoMode ----
    /* SetAutoModeDefault */
    {"Auto-Mode by default", "Mode Auto par défaut", "Auto-Modus als Standard", "Modo Auto predefinito", "Modo Auto por defecto", "Modo Auto padrão", "Tryb Auto domyślnie", "Авто-режим по умолчанию", "기본 자동 모드", "デフォルトでオート", "默认开启自动模式", "預設開啟自動模式"},
    /* SetAutoSpeedControl */
    {"Auto speed control", "Contrôle vitesse auto", "Auto-Tempokontrolle", "Controllo veloc. auto", "Control velocidad auto", "Controle veloc. auto", "Auto-kontrola prędkości", "Авто-контроль скорости", "자동 속도 조절", "自動速度制御", "自动速度控制", "自動速度控制"},
    /* SetAutoAnimDur */
    {"Scene duration (Auto)", "Durée scène (Auto)", "Szenendauer (Auto)", "Durata scena (Auto)", "Duración escena (Auto)", "Duração cena (Auto)", "Czas sceny (Auto)", "Длительность сцены (Авто)", "장면 지속 시간 (자동)", "シーン時間 (オート)", "场景时长 (自动)", "場景時長 (自動)"},
    /* SetAutoForeplayThresh */
    {"Foreplay threshold", "Seuil préliminaires", "Vorspiel-Schwelle", "Soglia preliminari", "Umbral preliminares", "Limite preliminares", "Próg gry wstępnej", "Порог прелюдии", "전희 임계값", "前戯しきい値", "前戏阈值", "前戲閾值"},
    /* SetAutoForeplayDur */
    {"Foreplay duration", "Durée préliminaires", "Vorspiel-Dauer", "Durata preliminari", "Duración preliminares", "Duração preliminares", "Czas gry wstępnej", "Длительность прелюдии", "전희 지속 시간", "前戯時間", "前戏时长", "前戲時長"},
    /* SetAutoPullout */
    {"Auto-pullout before climax", "Retrait auto (Pullout)", "Auto-Pullout", "Pullout automatico", "Pullout automático", "Pullout automático", "Auto-Pullout", "Авто-финиш снаружи", "자동 풀아웃 (Pullout)", "自動プルアウト", "自动抽出 (Pullout)", "自動抽出 (Pullout)"},
    /* SetAutoPulloutThresh */
    {"Auto-pullout threshold", "Seuil Pullout", "Pullout-Schwelle", "Soglia Pullout", "Umbral Pullout", "Limite Pullout", "Próg Pullout", "Порог авто-финиша", "풀아웃 임계값", "プルアウト閾値", "抽出阈值", "抽出閾值"},

    // ---- Settings Tab 5: Audio & Facial ----
    /* SetEnableAudio */
    {"OStim audio", "Audio OStim", "OStim-Audio", "Audio OStim", "Audio OStim", "Áudio OStim", "Dźwięk OStim", "Звуки OStim", "OStim 오디오", "OStim 音声", "OStim 音效", "OStim 音效"},
    /* SetAudioVolume */
    {"Master volume", "Volume général", "Gesamtlautstärke", "Volume principale", "Volumen general", "Volume geral", "Głośność główna", "Общая громкость", "마스터 볼륨", "マスター音量", "主音量", "主音量"},
    /* SetMoanVolume */
    {"Moan volume", "Volume gémissements", "Stöhn-Lautstärke", "Volume gemiti", "Volumen gemidos", "Volume gemidos", "Głośność jęków", "Громкость стонов", "신음 볼륨", "喘ぎ声音量", "呻吟音量", "呻吟音量"},
    /* SetSfxVolume */
    {"SFX volume", "Volume effets (SFX)", "Effekt-Lautstärke (SFX)", "Volume effetti (SFX)", "Volumen efectos (SFX)", "Volume efeitos (SFX)", "Głośność efektów (SFX)", "Громкость эффектов (SFX)", "효과음 볼륨 (SFX)", "効果音音量 (SFX)", "特效音量 (SFX)", "特效音量 (SFX)"},
    /* SetMoanInterval */
    {"Moan interval", "Intervalle gémissements", "Stöhn-Intervall", "Intervallo gemiti", "Intervalo gemidos", "Intervalo gemidos", "Interwał jęków", "Интервал стонов", "신음 간격", "喘ぎ声間隔", "呻吟间隔", "呻吟間隔"},
    /* SetStrokeFoley */
    {"Rhythm & skin slap SFX", "Sons de rythme (Foley)", "Rhythmus-Foley", "Suoni ritmo (Foley)", "Sonidos ritmo (Foley)", "Sons de ritmo (Foley)", "Dźwięki rytmu (Foley)", "Звуки ритма и шлепков", "리듬 효과음 (Foley)", "リズム効果音 (Foley)", "节奏拟音 (Foley)", "節奏擬音 (Foley)"},
    /* SetEnableFacial */
    {"Facial expressions", "Expressions faciales", "Gesichtsausdrücke", "Espressioni facciali", "Expresiones faciales", "Expressões faciais", "Mimika twarzy", "Мимика лица", "얼굴 표정", "表情アニメ", "面部表情", "面部表情"},
    /* SetUseNativeMood */
    {"Base GTA facial mood", "Humeur PNJ (Native)", "NPC-Stimmung (Native)", "Umore NPC (Native)", "Ánimo NPC (Native)", "Humor NPC (Native)", "Nastrój NPC (Native)", "Базовые эмоции лица NPC", "NPC 기분 (Native)", "NPCムード (Native)", "NPC情绪 (Native)", "NPC情緒 (Native)"},
    /* SetFacialIntensity */
    {"Facial intensity", "Intensité faciale", "Mimik-Intensität", "Intensità facciale", "Intensidad facial", "Intensidade facial", "Intensywność mimiki", "Интенсивность мимики", "표정 강도", "表情の強度", "表情强度", "表情強度"},

    // ---- Settings Tab 6: Camera & HUD ----
    /* SetFreeCamAutoStart */
    {"Auto FreeCam on start", "FreeCam auto au début", "Auto-FreeCam beim Start", "FreeCam auto all'avvio", "FreeCam auto al iniciar", "FreeCam auto ao iniciar", "Auto FreeCam na starcie", "Авто FreeCam при старте", "시작 시 자동 FreeCam", "開始時にFreeCam自動", "开始时自动自由镜头", "開始時自動自由鏡頭"},
    /* SetFreeCamOrbit */
    {"FreeCam: orbit around scene", "FreeCam en mode Orbite", "FreeCam im Orbit-Modus", "FreeCam modalità Orbita", "FreeCam modo Órbita", "FreeCam modo Órbita", "FreeCam w trybie Orbit", "FreeCam: вращение вокруг сцены", "FreeCam 궤도 모드", "FreeCam オービット", "自由镜头环绕模式", "自由鏡頭環繞模式"},
    /* SetFreeCamSpeed */
    {"FreeCam speed", "Vitesse FreeCam", "FreeCam-Tempo", "Velocità FreeCam", "Velocidad FreeCam", "Velocidade FreeCam", "Prędkość FreeCam", "Скорость FreeCam", "FreeCam 속도", "FreeCam 速度", "自由镜头速度", "自由鏡頭速度"},
    /* SetFreeCamFov */
    {"Camera FOV", "FOV caméra", "Kamera-FOV", "FOV telecamera", "FOV cámara", "FOV da câmera", "FOV kamery", "FOV камеры", "카메라 FOV", "カメラFOV", "镜头视野 (FOV)", "鏡頭視野 (FOV)"},
    /* SetShowExcBars */
    {"Excitement bars", "Barres d'excitation", "Erregungsbalken", "Barre eccitazione", "Barras de excitación", "Barras de excitação", "Paski podniecenia", "Полосы возбуждения", "흥분도 게이지", "興奮度バー", "兴奋度条", "興奮度條"},
    /* SetMatchBarColor */
    {"Gender bar colors", "Couleur par genre", "Balkenfarbe nach Geschl.", "Colori barre per sesso", "Color barras por sexo", "Cor barras por gênero", "Kolor pasków wg płci", "Цвет полос по полу", "성별별 게이지 색상", "性別ごとのバー色", "按性别着色进度条", "按性別著色進度條"},
    /* SetShowKeyHints */
    {"Key hints (65%)", "Aide touches (65%)", "Tastenhinweise (65%)", "Suggerimenti tasti (65%)", "Ayuda de teclas (65%)", "Dicas de teclas (65%)", "Podpowiedzi klawiszy", "Подсказки клавиш (65%)", "단축키 힌트 (65%)", "キーヒント (65%)", "按键提示 (65%)", "按鍵提示 (65%)"},

    // ---- KEYBINDS_MENU ----
    /* KeybindsTitle */
    {"Keybinds", "Raccourcis clavier", "Tastenbelegung", "Tasti rapidi", "Atajos de teclado", "Teclas de atalho", "Skróty klawiszowe", "Клавиши (бинды)", "단축키 설정", "キー設定", "快捷键设置", "快捷鍵設定"},
    /* KeybindsSubtitle */
    {"Enter to rebind • Instant • OStimGTA.ini",
     "Entrée changer • Direct • OStimGTA.ini",
     "Enter ändern • Sofort • OStimGTA.ini",
     "Invio cambia • Subito • OStimGTA.ini",
     "Enter cambiar • Inmed. • OStimGTA.ini",
     "Enter alterar • Imed. • OStimGTA.ini",
     "Enter zmień • Od razu • OStimGTA.ini",
     "Enter — изменить • сразу • OStimGTA.ini",
     "Enter 변경 • 즉시 적용 • OStimGTA.ini",
     "Enter 変更 • 即時反映 • OStimGTA.ini",
     "Enter 更改 • 即时生效 • OStimGTA.ini",
     "Enter 變更 • 即時生效 • OStimGTA.ini"},
    /* KbMenuStart */
    {"Menu / Start", "Menu / Lancer", "Menü / Start", "Menu / Avvia", "Menú / Iniciar", "Menu / Iniciar", "Menu / Start", "Меню / Старт", "메뉴 / 시작", "メニュー / 開始", "菜单 / 开始", "選單 / 開始"},
    /* KbEndScene */
    {"End Scene", "Terminer scène", "Szene beenden", "Termina scena", "Terminar escena", "Encerrar cena", "Zakończ scenę", "Завершить сцену", "장면 종료", "シーン終了", "结束场景", "結束場景"},
    /* KbFreeCam */
    {"FreeCam", "FreeCam", "FreeCam", "FreeCam", "FreeCam", "FreeCam", "FreeCam", "FreeCam", "FreeCam", "FreeCam", "自由镜头", "自由鏡頭"},
    /* KbSpeedDown */
    {"Speed −", "Vitesse −", "Tempo −", "Velocità −", "Velocidad −", "Velocidade −", "Prędkość −", "Скорость −", "속도 −", "速度 −", "速度 −", "速度 −"},
    /* KbSpeedUp */
    {"Speed +", "Vitesse +", "Tempo +", "Velocità +", "Velocidad +", "Velocidade +", "Prędkość +", "Скорость +", "속도 +", "速度 +", "速度 +", "速度 +"},
    /* KbAlignMenu */
    {"Move & Position", "Déplacer / Position", "Bewegen / Position", "Sposta / Posizione", "Mover / Posición", "Mover / Posição", "Przesuń / Pozycja", "Перемещение / Позиция", "이동 및 위치", "移動・位置調整", "移动与位置", "移動與位置"},
    /* KbSearchMenu */
    {"Scene Search", "Recherche scènes", "Szenensuche", "Ricerca scene", "Buscar escenas", "Buscar cenas", "Szukaj scen", "Поиск сцен", "장면 검색", "シーン検索", "场景搜索", "場景搜尋"},
    /* KbAutoMode */
    {"Auto-Mode", "Mode Auto", "Auto-Modus", "Modalità Auto", "Modo Auto", "Modo Auto", "Tryb Auto", "Авто-режим", "자동 모드", "オートモード", "自动模式", "自動模式"},
    /* KbPullout */
    {"Pullout / Climax", "Retrait / Orgasme", "Pullout / Orgasmus", "Pullout / Orgasmo", "Pullout / Clímax", "Pullout / Clímax", "Pullout / Orgazm", "Pullout / кульминация", "풀아웃 / 절정", "プルアウト / 絶頂", "抽出 / 高潮", "抽出 / 高潮"},
    /* KbToggleHud */
    {"Toggle HUD", "Afficher/masquer HUD", "HUD ein/aus", "Mostra/nascondi HUD", "Mostrar/ocultar HUD", "Mostrar/ocultar HUD", "Pokaż/ukryj HUD", "Показать/скрыть HUD", "HUD 표시/숨기기", "HUD 表示切替", "显示/隐藏 HUD", "顯示/隱藏 HUD"},
    /* KbPressKey */
    {"‹press a key›", "‹appuyez touche›", "‹Taste drücken›", "‹premi un tasto›", "‹pulsa una tecla›", "‹aperte tecla›", "‹naciśnij klawisz›", "‹нажмите клавишу›", "‹키를 누르세요›", "‹キーを押す›", "‹请按键›", "‹請按鍵›"},
    /* KbResetDefaults */
    {"Reset to Defaults", "Réinitialiser défaut", "Standard herstellen", "Ripristina predefiniti", "Restablecer defecto", "Restaurar padrões", "Przywróć domyślne", "Сбросить по умолчанию", "기본값으로 초기화", "デフォルトに戻す", "恢复默认", "重設為預設"},
    /* KbFooterCapture */
    {"Press new key…   Esc Cancel",
     "Nouvelle touche…   Échap Annuler",
     "Neue Taste…   Esc Abbrechen",
     "Premi nuovo tasto…   Esc Annulla",
     "Pulsa nueva tecla…   Esc Cancelar",
     "Pressione nova tecla…   Esc Cancelar",
     "Naciśnij nowy klawisz…   Esc Anuluj",
     "Нажмите новую клавишу…   Esc Отмена",
     "새 키를 누르세요…   Esc 취소",
     "新しいキーを押す…   Esc キャンセル",
     "请按新按键…   Esc 取消",
     "請按新按鍵…   Esc 取消"},
    /* KbFooterDefault */
    {"↑/↓ Select   Enter Rebind   Esc Back",
     "↑/↓ Choisir   Entrée Changer   Échap Retour",
     "↑/↓ Wahl   Enter Ändern   Esc Zurück",
     "↑/↓ Scegli   Invio Cambia   Esc Indietro",
     "↑/↓ Elegir   Enter Cambiar   Esc Atrás",
     "↑/↓ Escolher   Enter Alterar   Esc Voltar",
     "↑/↓ Wybór   Enter Zmień   Esc Wstecz",
     "↑/↓ Выбор   Enter Изменить   Esc Назад",
     "↑/↓ 선택   Enter 변경   Esc 뒤로",
     "↑/↓ 選択   Enter 変更   Esc 戻る",
     "↑/↓ 选择   Enter 更改   Esc 返回",
     "↑/↓ 選擇   Enter 變更   Esc 返回"},

    // ---- Notifications & Toasts ----
    /* MsgFurnFoundFmt */
    {"Nearby furniture found: %zu",
     "Meubles trouvés à proximité : %zu",
     "Möbel in der Nähe gefunden: %zu",
     "Mobili trovati vicini: %zu",
     "Muebles cercanos encontrados: %zu",
     "Móveis próximos encontrados: %zu",
     "Znaleziono meble w pobliżu: %zu",
     "Найдено мебели рядом: %zu",
     "주변 가구 발견: %zu",
     "近くの家具を発見: %zu",
     "附近发现家具: %zu",
     "附近發現家具: %zu"},
    /* MsgEngineNotReadyDump */
    {"Engine 1.0.2.1 not ready for skeleton dump",
     "Moteur 1.0.2.1 non prêt pour le dump",
     "Engine 1.0.2.1 nicht bereit für Skelett-Dump",
     "Motore 1.0.2.1 non pronto per il dump",
     "Motor 1.0.2.1 no listo para volcado",
     "Motor 1.0.2.1 não pronto para dump",
     "Silnik 1.0.2.1 niegotowy do zrzutu",
     "Движок 1.0.2.1 не готов для дампа скелета",
     "엔진 1.0.2.1 스켈레톤 덤프 준비 안 됨",
     "エンジン1.0.2.1はスケルトン出力未準備",
     "引擎 1.0.2.1 尚未就绪，无法导出骨骼",
     "引擎 1.0.2.1 尚未就緒，無法匯出骨骼"},
    /* MsgPlayerNotFoundDump */
    {"Player not found for skeleton dump",
     "Joueur introuvable pour le dump",
     "Spieler für Skelett-Dump nicht gefunden",
     "Giocatore non trovato per il dump",
     "Jugador no encontrado para volcado",
     "Jogador não encontrado para dump",
     "Nie znaleziono gracza do zrzutu",
     "Игрок не найден для дампа скелета",
     "스켈레톤 덤프할 플레이어 없음",
     "スケルトン出力用のプレイヤー未検出",
     "未找到玩家，无法导出骨骼",
     "找不到玩家，無法匯出骨骼"},
    /* MsgSkeletonSavedFmt */
    {"Skeleton saved: %d bones -> OStimGTA_skeleton_dump.json",
     "Squelette sauvé : %d os -> OStimGTA_skeleton_dump.json",
     "Skelett gespeichert: %d Knochen -> OStimGTA_skeleton_dump.json",
     "Scheletro salvato: %d ossa -> OStimGTA_skeleton_dump.json",
     "Esqueleto guardado: %d huesos -> OStimGTA_skeleton_dump.json",
     "Esqueleto salvo: %d ossos -> OStimGTA_skeleton_dump.json",
     "Szkielet zapisany: %d kości -> OStimGTA_skeleton_dump.json",
     "Скелет сохранён: %d костей -> OStimGTA_skeleton_dump.json",
     "스켈레톤 저장됨: %d 본 -> OStimGTA_skeleton_dump.json",
     "スケルトン保存完了: %d ボーン -> OStimGTA_skeleton_dump.json",
     "骨骼已保存: %d 根骨骼 -> OStimGTA_skeleton_dump.json",
     "骨骼已儲存: %d 根骨骼 -> OStimGTA_skeleton_dump.json"},
    /* MsgSkeletonSaveErr */
    {"Failed to save OStimGTA_skeleton_dump.json",
     "Échec sauvegarde OStimGTA_skeleton_dump.json",
     "Fehler beim Speichern von OStimGTA_skeleton_dump.json",
     "Errore salvataggio OStimGTA_skeleton_dump.json",
     "Error al guardar OStimGTA_skeleton_dump.json",
     "Erro ao salvar OStimGTA_skeleton_dump.json",
     "Błąd zapisu OStimGTA_skeleton_dump.json",
     "Ошибка сохранения OStimGTA_skeleton_dump.json",
     "OStimGTA_skeleton_dump.json 저장 실패",
     "OStimGTA_skeleton_dump.json の保存に失敗",
     "保存 OStimGTA_skeleton_dump.json 失败",
     "儲存 OStimGTA_skeleton_dump.json 失敗"},
    /* MsgEngineRequired */
    {"OStimGTA: GTA VI 1.0.2.1 required (engine disabled)",
     "OStimGTA : GTA VI 1.0.2.1 requis (moteur désactivé)",
     "OStimGTA: GTA VI 1.0.2.1 benötigt (Engine deaktiviert)",
     "OStimGTA: Richiesto GTA VI 1.0.2.1 (motore disattivato)",
     "OStimGTA: Se requiere GTA VI 1.0.2.1 (motor desactivado)",
     "OStimGTA: Requer GTA VI 1.0.2.1 (motor desativado)",
     "OStimGTA: Wymagane GTA VI 1.0.2.1 (silnik wyłączony)",
     "OStimGTA: Требуется GTA VI 1.0.2.1 (движок отключён)",
     "OStimGTA: GTA VI 1.0.2.1 필요 (엔진 비활성화)",
     "OStimGTA: GTA VI 1.0.2.1 が必要です (エンジン無効)",
     "OStimGTA: 需要 GTA VI 1.0.2.1 (引擎已禁用)",
     "OStimGTA: 需要 GTA VI 1.0.2.1 (引擎已停用)"},
    /* MsgNoScenesLoaded */
    {"OStimGTA: No scenes loaded (check OStimGTA\\data\\scenes)",
     "OStimGTA : Aucune scène chargée (vérifiez OStimGTA\\data\\scenes)",
     "OStimGTA: Keine Szenen geladen (OStimGTA\\data\\scenes prüfen)",
     "OStimGTA: Nessuna scena caricata (controlla OStimGTA\\data\\scenes)",
     "OStimGTA: Sin escenas cargadas (revisa OStimGTA\\data\\scenes)",
     "OStimGTA: Nenhuma cena carregada (verifique OStimGTA\\data\\scenes)",
     "OStimGTA: Brak załadowanych scen (sprawdź OStimGTA\\data\\scenes)",
     "OStimGTA: Нет загруженных сцен (проверьте OStimGTA\\data\\scenes)",
     "OStimGTA: 로드된 장면 없음 (OStimGTA\\data\\scenes 확인)",
     "OStimGTA: シーン未読込 (OStimGTA\\data\\scenes を確認)",
     "OStimGTA: 未加载场景 (请检查 OStimGTA\\data\\scenes)",
     "OStimGTA: 未載入場景 (請檢查 OStimGTA\\data\\scenes)"},
    /* MsgPoseHookErr */
    {"OStimGTA: Failed to install skeleton hook (0x04DA5740)",
     "OStimGTA : Échec du hook squelette (0x04DA5740)",
     "OStimGTA: Skelett-Hook fehlgeschlagen (0x04DA5740)",
     "OStimGTA: Errore hook scheletro (0x04DA5740)",
     "OStimGTA: Error al instalar hook de esqueleto (0x04DA5740)",
     "OStimGTA: Falha ao instalar hook de esqueleto (0x04DA5740)",
     "OStimGTA: Błąd instalacji hooka szkieletu (0x04DA5740)",
     "OStimGTA: Ошибка установки хука скелета (0x04DA5740)",
     "OStimGTA: 스켈레톤 훅 설치 실패 (0x04DA5740)",
     "OStimGTA: スケルトンフックのインストール失敗 (0x04DA5740)",
     "OStimGTA: 骨骼钩子安装失败 (0x04DA5740)",
     "OStimGTA: 骨骼掛鉤安裝失敗 (0x04DA5740)"},
    /* MsgAdultOnlyBlocked */
    {"OStimGTA: Blocked invalid ped (adults only)",
     "OStimGTA : PNJ invalide bloqué (adultes uniquement)",
     "OStimGTA: Ungültiger Ped blockiert (nur Erwachsene)",
     "OStimGTA: Ped non valido bloccato (solo adulti)",
     "OStimGTA: Ped inválido bloqueado (solo adultos)",
     "OStimGTA: Ped inválido bloqueado (apenas adultos)",
     "OStimGTA: Zablokowano nieprawidłowego NPC (tylko dorośli)",
     "OStimGTA: Заблокирован неподходящий пед (только взрослые NPC)",
     "OStimGTA: 부적합한 NPC 차단됨 (성인만 허용)",
     "OStimGTA: 無効なNPCをブロック (成人のみ)",
     "OStimGTA: 已拦截无效角色 (仅限成年NPC)",
     "OStimGTA: 已攔截無效角色 (僅限成年NPC)"},
    /* MsgNoCompatScene */
    {"OStimGTA: No compatible scene found for selected actors",
     "OStimGTA : Aucune scène compatible pour ces acteurs",
     "OStimGTA: Keine kompatible Szene für diese Akteure",
     "OStimGTA: Nessuna scena compatibile per questi attori",
     "OStimGTA: No hay escena compatible para estos actores",
     "OStimGTA: Nenhuma cena compatível para estes atores",
     "OStimGTA: Brak zgodnej sceny dla wybranych aktorów",
     "OStimGTA: Не найдена совместимая сцена для выбранных актёров",
     "OStimGTA: 선택한 배우에 호환되는 장면 없음",
     "OStimGTA: 選択したアクターに互換シーンなし",
     "OStimGTA: 未找到适用于所选角色的兼容场景",
     "OStimGTA: 找不到適用於所選角色的相容場景"},
    /* MsgPlayerNotReady */
    {"OStimGTA: Player not ready",
     "OStimGTA : Joueur non prêt",
     "OStimGTA: Spieler nicht bereit",
     "OStimGTA: Giocatore non pronto",
     "OStimGTA: Jugador no listo",
     "OStimGTA: Jogador não pronto",
     "OStimGTA: Gracz niegotowy",
     "OStimGTA: Игрок не готов",
     "OStimGTA: 플레이어 준비 안 됨",
     "OStimGTA: プレイヤー準備未完了",
     "OStimGTA: 玩家尚未就绪",
     "OStimGTA: 玩家尚未就緒"},
    /* MsgUnsupportedActorsFmt */
    {"Unsupported actor count: %dP (max %dP)",
     "Nombre d'acteurs non supporté : %dP (max %dP)",
     "Nicht unterstützte Akteuranzahl: %dP (max. %dP)",
     "Numero attori non supportato: %dP (max %dP)",
     "Número de actores no soportado: %dP (máx. %dP)",
     "Número de atores não suportado: %dP (máx. %dP)",
     "Nieobsługiwana liczba aktorów: %dP (maks. %dP)",
     "Неподдерживаемое число актёров: %dP (макс. %dP)",
     "지원하지 않는 배우 수: %dP (최대 %dP)",
     "非対応のアクター数: %dP (最大 %dP)",
     "不支持的角色数量: %dP (最多 %dP)",
     "不支援的角色數量: %dP (最多 %dP)"},
    /* MsgNeedMoreNpcsFmt */
    {"Need %d more NPC(s) nearby (within %.0fm) for %dP scene",
     "%d PNJ de plus requis (dans %.0fm) pour scène %dP",
     "%d weitere(r) NPC(s) im Umkreis von %.0fm für %dP nötig",
     "Servono altri %d NPC (entro %.0fm) per scena %dP",
     "Faltan %d NPC más (en %.0fm) para escena %dP",
     "Precisa de mais %d NPC(s) (em %.0fm) para cena %dP",
     "Potrzeba jeszcze %d NPC (w promieniu %.0fm) do sceny %dP",
     "Нужно ещё %d NPC рядом (в радиусе %.0fм) для сцены %dP",
     "%dP 장면에 주변(%.0fm 이내) NPC %d명 더 필요",
     "%dPシーンには周囲%.0fm以内にあと%d人のNPCが必要",
     "%dP场景还需附近(%.0f米内)%d名NPC",
     "%dP場景還需附近(%.0f米內)%d名NPC"},
    /* MsgSceneRequiresActorsFmt */
    {"Scene '%s' requires %dP (current: %dP)",
     "La scène '%s' requiert %dP (actuel : %dP)",
     "Szene '%s' benötigt %dP (aktuell: %dP)",
     "La scena '%s' richiede %dP (attuale: %dP)",
     "La escena '%s' requiere %dP (actual: %dP)",
     "A cena '%s' requer %dP (atual: %dP)",
     "Scena '%s' wymaga %dP (obecnie: %dP)",
     "Сцена '%s' требует %dP (сейчас %dP)",
     "'%s' 장면은 %dP 필요 (현재: %dP)",
     "シーン '%s' は %dP 必要 (現在: %dP)",
     "场景 '%s' 需要 %dP (当前: %dP)",
     "場景 '%s' 需要 %dP (目前: %dP)"},
    /* MsgFreeCamOff */
    {"FreeCam: OFF", "FreeCam : DÉSACTIVÉE", "FreeCam: AUS", "FreeCam: OFF", "FreeCam: DESACTIVADA", "FreeCam: DESLIGADA", "FreeCam: WYŁ.", "FreeCam: ВЫКЛ", "FreeCam: 꺼짐", "FreeCam: オフ", "自由镜头: 关", "自由鏡頭: 關"},
    /* MsgFreeCamOrbitHint */
    {"FreeCam: Orbit  (Tab/O — FreeFly, Wheel — Zoom, Z/X — FOV)",
     "FreeCam : Orbite  (Tab/O — Libre, Molette — Zoom, Z/X — FOV)",
     "FreeCam: Orbit  (Tab/O — FreeFly, Rad — Zoom, Z/X — FOV)",
     "FreeCam: Orbita  (Tab/O — Libera, Rotella — Zoom, Z/X — FOV)",
     "FreeCam: Órbita  (Tab/O — Libre, Rueda — Zoom, Z/X — FOV)",
     "FreeCam: Órbita  (Tab/O — Livre, Roda — Zoom, Z/X — FOV)",
     "FreeCam: Orbit  (Tab/O — FreeFly, Kółko — Zoom, Z/X — FOV)",
     "FreeCam: Orbit  (Tab/O — FreeFly, Колёсико — Зум, Z/X — FOV)",
     "FreeCam: 궤도  (Tab/O — 자유, 휠 — 줌, Z/X — FOV)",
     "FreeCam: オービット  (Tab/O — 自由, ホイール — ズーム, Z/X — FOV)",
     "自由镜头: 环绕  (Tab/O — 自由, 滚轮 — 缩放, Z/X — FOV)",
     "自由鏡頭: 環繞  (Tab/O — 自由, 滾輪 — 縮放, Z/X — FOV)"},
    /* MsgFreeCamFreeFlyHint */
    {"FreeCam: FreeFly  (Tab/O — Orbit, Wheel — Zoom, Z/X — FOV)",
     "FreeCam : Libre  (Tab/O — Orbite, Molette — Zoom, Z/X — FOV)",
     "FreeCam: FreeFly  (Tab/O — Orbit, Rad — Zoom, Z/X — FOV)",
     "FreeCam: Libera  (Tab/O — Orbita, Rotella — Zoom, Z/X — FOV)",
     "FreeCam: Libre  (Tab/O — Órbita, Rueda — Zoom, Z/X — FOV)",
     "FreeCam: Livre  (Tab/O — Órbita, Roda — Zoom, Z/X — FOV)",
     "FreeCam: FreeFly  (Tab/O — Orbit, Kółko — Zoom, Z/X — FOV)",
     "FreeCam: FreeFly  (Tab/O — Orbit, Колёсико — Зум, Z/X — FOV)",
     "FreeCam: 자유  (Tab/O — 궤도, 휠 — 줌, Z/X — FOV)",
     "FreeCam: 自由  (Tab/O — オービット, ホイール — ズーム, Z/X — FOV)",
     "自由镜头: 自由  (Tab/O — 环绕, 滚轮 — 缩放, Z/X — FOV)",
     "自由鏡頭: 自由  (Tab/O — 環繞, 滾輪 — 縮放, Z/X — FOV)"},
    /* MsgSurfaceGround */
    {"Surface: On ground", "Surface : Au sol", "Fläche: Am Boden", "Superficie: A terra", "Superficie: En el suelo", "Superfície: No chão", "Powierzchnia: Na ziemi", "Поверхность: На земле", "표면: 바닥", "場所: 地面", "表面: 地面", "表面: 地面"},
    /* MsgFurnitureSelected */
    {"Selected furniture: ", "Meuble sélectionné : ", "Gewähltes Möbel: ", "Mobile selezionato: ", "Mueble seleccionado: ", "Móvel selecionado: ", "Wybrany mebel: ", "Выбрана мебель: ", "선택한 가구: ", "選択した家具: ", "已选家具: ", "已選家具: "},
    /* MsgAlignReset */
    {"Alignment reset", "Alignement réinitialisé", "Ausrichtung zurückgesetzt", "Allineamento ripristinato", "Alineación restablecida", "Alinhamento redefinido", "Wyrównanie zresetowane", "Выравнивание сброшено", "위치 정렬 초기화됨", "位置調整をリセット", "对齐已重置", "對齊已重設"},
    /* MsgScenePosReset */
    {"Scene position reset", "Position de la scène réinit.", "Szenenposition zurückgesetzt", "Posizione scena ripristinata", "Posición de escena restablecida", "Posição da cena redefinida", "Pozycja sceny zresetowana", "Позиция сцены сброшена", "장면 위치 초기화됨", "シーン位置をリセットしました", "场景位置已重置", "場景位置已重設"},
    /* MsgAlignSaved */
    {"Alignment saved to alignment.json", "Alignement sauvé dans alignment.json", "Ausrichtung in alignment.json gespeichert", "Allineamento salvato in alignment.json", "Alineación guardada en alignment.json", "Alinhamento salvo em alignment.json", "Wyrównanie zapisane w alignment.json", "Выравнивание сохранено в alignment.json", "alignment.json에 정렬 저장됨", "alignment.json に保存しました", "对齐已保存到 alignment.json", "對齊已儲存至 alignment.json"},
    /* MsgAlignSaveErr */
    {"Failed to save alignment.json", "Échec sauvegarde alignment.json", "Fehler beim Speichern von alignment.json", "Errore salvataggio alignment.json", "Error al guardar alignment.json", "Erro ao salvar alignment.json", "Błąd zapisu alignment.json", "Ошибка сохранения alignment.json", "alignment.json 저장 실패", "alignment.json の保存に失敗", "保存 alignment.json 失败", "儲存 alignment.json 失敗"},
    /* MsgConfigSaved */
    {"Settings saved to OStimGTA.ini", "Paramètres sauvés dans OStimGTA.ini", "Einstellungen in OStimGTA.ini gespeichert", "Impostazioni salvate in OStimGTA.ini", "Ajustes guardados en OStimGTA.ini", "Configurações salvas em OStimGTA.ini", "Ustawienia zapisane w OStimGTA.ini", "Настройки сохранены в OStimGTA.ini", "OStimGTA.ini에 설정 저장됨", "OStimGTA.ini に設定を保存しました", "设置已保存到 OStimGTA.ini", "設定已儲存至 OStimGTA.ini"},
    /* MsgConfigSaveErr */
    {"Failed to save OStimGTA.ini", "Échec sauvegarde OStimGTA.ini", "Fehler beim Speichern von OStimGTA.ini", "Errore salvataggio OStimGTA.ini", "Error al guardar OStimGTA.ini", "Erro ao salvar OStimGTA.ini", "Błąd zapisu OStimGTA.ini", "Ошибка сохранения OStimGTA.ini", "OStimGTA.ini 저장 실패", "OStimGTA.ini の保存に失敗", "保存 OStimGTA.ini 失败", "儲存 OStimGTA.ini 失敗"},
    /* MsgLoadedFmt */
    {"OStimGTA loaded: %zu scenes (%s — menu, hold — solo)",
     "OStimGTA chargé : %zu scènes (%s — menu, maint. — solo)",
     "OStimGTA geladen: %zu Szenen (%s — Menü, halten — Solo)",
     "OStimGTA caricato: %zu scene (%s — menu, tieni — solo)",
     "OStimGTA cargado: %zu escenas (%s — menú, mant. — solo)",
     "OStimGTA carregado: %zu cenas (%s — menu, segurar — solo)",
     "OStimGTA załadowano: %zu scen (%s — menu, przytrzym. — solo)",
     "OStimGTA загружен: %zu сцен (%s — меню, удерж. — соло)",
     "OStimGTA 로드됨: %zu 장면 (%s — 메뉴, 길게 — 솔로)",
     "OStimGTA 読込完了: %zu シーン (%s — メニュー, 長押し — ソロ)",
     "OStimGTA 已加载: %zu 个场景 (%s — 菜单, 长按 — 单人)",
     "OStimGTA 已載入: %zu 個場景 (%s — 選單, 長按 — 單人)"},
    /* MsgAssetsNotFound */
    {"OStimGTA: Assets OStimGTA\\ not found (check OStimGTA.ini)",
     "OStimGTA : Fichiers OStimGTA\\ introuvables (vérifiez OStimGTA.ini)",
     "OStimGTA: Assets OStimGTA\\ nicht gefunden (OStimGTA.ini prüfen)",
     "OStimGTA: Asset OStimGTA\\ non trovati (controlla OStimGTA.ini)",
     "OStimGTA: No se hallaron archivos OStimGTA\\ (revisa OStimGTA.ini)",
     "OStimGTA: Arquivos OStimGTA\\ não encontrados (verifique OStimGTA.ini)",
     "OStimGTA: Nie znaleziono zasobów OStimGTA\\ (sprawdź OStimGTA.ini)",
     "OStimGTA: Не найдены ассеты OStimGTA\\ (проверьте OStimGTA.ini)",
     "OStimGTA: OStimGTA\\ 에셋을 찾을 수 없음 (OStimGTA.ini 확인)",
     "OStimGTA: OStimGTA\\ アセット未検出 (OStimGTA.ini を確認)",
     "OStimGTA: 未找到 OStimGTA\\ 资源目录 (请检查 OStimGTA.ini)",
     "OStimGTA: 找不到 OStimGTA\\ 資源目錄 (請檢查 OStimGTA.ini)"},
    /* MsgThreadNoActors */
    {"OStim: No actors selected.", "OStim : Aucun acteur sélectionné.", "OStim: Keine Akteure gewählt.", "OStim: Nessun attore selezionato.", "OStim: Sin actores seleccionados.", "OStim: Nenhum ator selecionado.", "OStim: Nie wybrano aktorów.", "OStim: Актёры не выбраны.", "OStim: 선택된 배우 없음.", "OStim: アクター未選択。", "OStim: 未选择角色。", "OStim: 未選擇角色。"},
    /* MsgThreadSceneStarted */
    {"OStim started: ", "OStim lancé : ", "OStim gestartet: ", "OStim avviato: ", "OStim iniciado: ", "OStim iniciado: ", "OStim uruchomiono: ", "Сцена OStim: ", "OStim 시작: ", "OStim 開始: ", "OStim 已开始: ", "OStim 已開始: "},
    /* MsgThreadSceneEnded */
    {"OStim scene ended.", "Scène OStim terminée.", "OStim-Szene beendet.", "Scena OStim terminata.", "Escena OStim terminada.", "Cena OStim encerrada.", "Scena OStim zakończona.", "Сцена OStim завершена.", "OStim 장면 종료됨.", "OStim シーン終了。", "OStim 场景已结束。", "OStim 場景已結束。"},
    /* MsgThreadAutoOn */
    {"OStim AutoMode: ON", "Mode Auto OStim : ACTIVÉ", "OStim Auto-Modus: EIN", "OStim Auto: ON", "OStim Modo Auto: SÍ", "OStim Modo Auto: ON", "OStim Tryb Auto: WŁ.", "Авто-режим OStim: ВКЛ", "OStim 자동 모드: 켜짐", "OStim オート: オン", "OStim 自动模式: 开", "OStim 自動模式: 開"},
    /* MsgThreadAutoOff */
    {"OStim AutoMode: OFF", "Mode Auto OStim : DÉSACTIVÉ", "OStim Auto-Modus: AUS", "OStim Auto: OFF", "OStim Modo Auto: NO", "OStim Modo Auto: OFF", "OStim Tryb Auto: WYŁ.", "Авто-режим OStim: ВЫКЛ", "OStim 자동 모드: 꺼짐", "OStim オート: オフ", "OStim 自动模式: 关", "OStim 自動模式: 關"},
    /* MsgThreadClimaxFmt */
    {"%s reached climax!", "%s atteint l'orgasme !", "%s erreicht Höhepunkt!", "%s ha raggiunto il culmine!", "¡%s alcanzó el clímax!", "%s atingiu o clímax!", "%s osiąga orgazm!", "%s: оргазм!", "%s 절정 도달!", "%s 絶頂!", "%s 达到高潮!", "%s 達到高潮!"},
    /* MsgThreadSwapped */
    {"OStim: Swapped actor roles.", "OStim : Rôles échangés.", "OStim: Rollen getauscht.", "OStim: Ruoli scambiati.", "OStim: Roles intercambiados.", "OStim: Papéis trocados.", "OStim: Zamieniono role.", "OStim: Роли актёров поменяны.", "OStim: 배우 역할 교체됨.", "OStim: アクター役割を交代。", "OStim: 已互换角色。", "OStim: 已互換角色。"},
    /* MsgThreadDressed */
    {"OStim: Actors dressed.", "OStim : Acteurs habillés.", "OStim: Akteure angezogen.", "OStim: Attori vestiti.", "OStim: Actores vestidos.", "OStim: Atores vestidos.", "OStim: Aktorzy ubrani.", "OStim: Актёры одеты.", "OStim: 배우 착의 완료.", "OStim: アクター着衣。", "OStim: 角色已穿衣。", "OStim: 角色已穿衣。"},
    /* MsgThreadUndressed */
    {"OStim: Actors undressed.", "OStim : Acteurs déshabillés.", "OStim: Akteure ausgezogen.", "OStim: Attori spogliati.", "OStim: Actores desvestidos.", "OStim: Atores despidos.", "OStim: Aktorzy rozebrani.", "OStim: Актёры раздеты.", "OStim: 배우 탈의 완료.", "OStim: アクター脱衣。", "OStim: 角色已脱衣。", "OStim: 角色已脫衣。"},

    // ---- Common Scene Navigation Labels ----
    /* NavReturn */
    {"Return", "Retour", "Zurück", "Indietro", "Volver", "Voltar", "Powrót", "Назад", "돌아가기", "戻る", "返回", "返回"},
    /* NavBack */
    {"Back", "Retour", "Zurück", "Indietro", "Atrás", "Voltar", "Wstecz", "Назад", "뒤로", "戻る", "返回", "返回"},
    /* NavNext */
    {"Next", "Suivant", "Weiter", "Avanti", "Siguiente", "Próximo", "Dalej", "Далее", "다음", "次へ", "下一步", "下一步"},
    /* NavNextClimax */
    {"Next (Climax)", "Suivant (Orgasme)", "Weiter (Orgasmus)", "Avanti (Orgasmo)", "Siguiente (Clímax)", "Próximo (Clímax)", "Dalej (Orgazm)", "Далее (Кульминация)", "다음 (절정)", "次へ (絶頂)", "下一步 (高潮)", "下一步 (高潮)"},
    /* NavSwitchBedSide */
    {"Switch Bed Side", "Changer côté du lit", "Bettseite wechseln", "Cambia lato letto", "Cambiar lado cama", "Trocar lado da cama", "Zmień stronę łóżka", "Сменить сторону кровати", "침대 방향 전환", "ベッドの向き変更", "切换床边方向", "切換床邊方向"},
    /* NavExit */
    {"Exit", "Quitter", "Beenden", "Esci", "Salir", "Sair", "Wyjście", "Выход", "나가기", "終了", "退出", "退出"},
    /* NavContinue */
    {"Continue", "Continuer", "Weiter", "Continua", "Continuar", "Continuar", "Kontynuuj", "Продолжить", "계속", "続ける", "继续", "繼續"},
    /* NavFinish */
    {"Finish", "Terminer", "Beenden", "Finisci", "Terminar", "Finalizar", "Zakończ", "Завершить", "마무리", "完了", "结束", "結束"},
    /* NavStop */
    {"Stop", "Arrêter", "Stopp", "Ferma", "Detener", "Parar", "Stop", "Стоп", "중지", "停止", "停止", "停止"},
    /* NavUndress */
    {"Undress", "Déshabiller", "Ausziehen", "Spoglia", "Desvestir", "Despir", "Rozbierz", "Раздеть", "탈의", "脱衣", "脱衣", "脫衣"},
    /* NavClimax */
    {"Climax", "Orgasme", "Orgasmus", "Orgasmo", "Clímax", "Clímax", "Orgazm", "Кульминация", "절정", "絶頂", "高潮", "高潮"},
    /* NavPullout */
    {"Pullout", "Retrait", "Pullout", "Pullout", "Retirar", "Retirar", "Pullout", "Выход (Pullout)", "풀아웃", "プルアウト", "抽出", "抽出"},
    /* NavIdle */
    {"Idle", "Attente", "Ruhepose", "Attesa", "Espera", "Espera", "Spoczynek", "Ожидание", "대기", "待機", "待机", "待機"},
    /* NavRegular */
    {"Regular", "Normal", "Normal", "Normale", "Normal", "Normal", "Zwykły", "Обычный", "일반", "通常", "常规", "常規"},
    /* NavStandUp */
    {"Stand up", "Se lever", "Aufstehen", "Alzarsi", "Levantarse", "Levantar", "Wstań", "Встать", "일어서기", "立つ", "站起", "站起"},
    /* NavSitDown */
    {"Sit down", "S'asseoir", "Hinsetzen", "Sedersi", "Sentarse", "Sentar", "Usiądź", "Сесть", "앉기", "座る", "坐下", "坐下"},
    /* NavLieDown */
    {"Lie down", "S'allonger", "Hinlegen", "Sdraiarsi", "Acostarse", "Deitar", "Połóż się", "Лечь", "눕기", "横になる", "躺下", "躺下"},
    /* NavTurnAround */
    {"Turn around", "Se retourner", "Umdrehen", "Girarsi", "Darse la vuelta", "Virar-se", "Obróć się", "Повернуться", "돌아서기", "振り向く", "转身", "轉身"},
    /* NavSwitchPos */
    {"Switch positions", "Changer positions", "Position wechseln", "Cambia posizioni", "Cambiar posiciones", "Trocar posições", "Zmień pozycje", "Сменить позиции", "자세 바꾸기", "体位変更", "切换姿势", "切換姿勢"},
    /* NavApproach */
    {"Approach", "Approcher", "Annähern", "Avvicinarsi", "Acercarse", "Aproximar", "Podejdź", "Подойти", "다가가기", "近づく", "靠近", "靠近"},
    /* NavUndressingMenu */
    {"Undressing menu", "Menu déshabillage", "Auszieh-Menü", "Menu spogliazione", "Menú desvestir", "Menu de roupas", "Menu rozbierania", "Меню раздевания", "탈의 메뉴", "脱衣メニュー", "脱衣菜单", "脫衣選單"},
    /* NavBathingMenu */
    {"Bathing menu", "Menu bain", "Bade-Menü", "Menu bagno", "Menú baño", "Menu banho", "Menu kąpieli", "Меню купания", "목욕 메뉴", "入浴メニュー", "沐浴菜单", "沐浴選單"},

    // ---- APPEARANCE_MENU (Appearance / Anatomy) ----
    /* StartAppearance */
    {"Appearance / Anatomy...",
     "Apparence / Anatomie...",
     "Aussehen / Anatomie...",
     "Aspetto / Anatomia...",
     "Apariencia / Anatomía...",
     "Aparência / Anatomia...",
     "Wygląd / Anatomia...",
     "Внешний вид / Анатомия...",
     "외형 / 해부학...",
     "外見 / 身体設定...",
     "外观 / 身体细节...",
     "外觀 / 身體細節..."},
    /* SceneAppearance */
    {"Appearance / Anatomy",
     "Apparence / Anatomie",
     "Aussehen / Anatomie",
     "Aspetto / Anatomia",
     "Apariencia / Anatomía",
     "Aparência / Anatomia",
     "Wygląd / Anatomia",
     "Внешний вид / Анатомия",
     "외형 / 해부학",
     "外見 / 身体設定",
     "外观 / 身体细节",
     "外觀 / 身體細節"},
    /* AppTitle */
    {"Appearance / Anatomy",
     "Apparence / Anatomie",
     "Aussehen / Anatomie",
     "Aspetto / Anatomia",
     "Apariencia / Anatomía",
     "Aparência / Anatomia",
     "Wygląd / Anatomia",
     "Внешний вид / Анатомия",
     "외형 / 해부학",
     "外見 / 身体設定",
     "外观 / 身体细节",
     "外觀 / 身體細節"},
    /* AppSubInScene */
    {"In-Scene (Live Preview)",
     "En scène (aperçu direct)",
     "In Szene (Live-Vorschau)",
     "In scena (dal vivo)",
     "En escena (en vivo)",
     "Em cena (ao vivo)",
     "W scenie (na żywo)",
     "В сцене (живое обновление)",
     "장면 내 (실시간 적용)",
     "シーン内 (リアルタイム)",
     "场景中 (实时预览)",
     "場景中 (即時預覽)"},
    /* AppSubDefault */
    {"Default Settings",
     "Paramètres par défaut",
     "Standard-Einstellungen",
     "Impostazioni predefinite",
     "Ajustes predeterminados",
     "Configurações padrão",
     "Ustawienia domyślne",
     "По умолчанию",
     "기본 설정",
     "デフォルト設定",
     "默认设置",
     "預設設定"},
    /* AppTargetFemale */
    {"Female Characters (F)",
     "Personnages féminins (F)",
     "Weibliche Charaktere (W)",
     "Personaggi femminili (F)",
     "Personajes femeninos (M)",
     "Personagens femininas (F)",
     "Postacie kobiece (K)",
     "Женские персонажи (Ж)",
     "여성 캐릭터 (여)",
     "女性キャラクター (女)",
     "女性角色 (女)",
     "女性角色 (女)"},
    /* AppTargetMale */
    {"Male Characters (M)",
     "Personnages masculins (H)",
     "Männliche Charaktere (M)",
     "Personaggi maschili (M)",
     "Personajes masculinos (H)",
     "Personagens masculinos (M)",
     "Postacie męskie (M)",
     "Мужские персонажи (М)",
     "남성 캐릭터 (남)",
     "男性キャラクター (男)",
     "男性角色 (男)",
     "男性角色 (男)"},
    /* AppRowActor */
    {"Character", "Personnage", "Charakter", "Personaggio", "Personaje", "Personagem", "Postać", "Персонаж", "캐릭터", "キャラクター", "角色", "角色"},
    /* AppRowNipples */
    {"Nipples", "Mamelons", "Brustwarzen", "Capezzoli", "Pezones", "Mamilos", "Sutki", "Соски", "유두", "乳首", "乳头", "乳頭"},
    /* AppRowAreolas */
    {"Areolas", "Aréoles", "Warzenhöfe", "Areole", "Areolas", "Aréolas", "Otoczki", "Ареолы", "유륜", "乳輪", "乳晕", "乳暈"},
    /* AppRowGenitals */
    {"Genitals", "Organes génitaux", "Genitalien", "Genitali", "Genitales", "Genitais", "Genitalia", "Гениталии", "성기", "性器", "生殖器", "生殖器"},
    /* AppRowGenitalPack */
    {"Variant (NPC)", "Variante (PNJ)", "Variante (NPC)", "Variante (NPC)", "Variante (NPC)", "Variante (NPC)", "Wariant (NPC)", "Вариант (NPC)", "변형 (NPC)", "バリエーション (NPC)", "样式变体 (NPC)", "樣式變體 (NPC)"},
    /* AppRowPubicHair */
    {"Pubic Hair", "Poils pubiens", "Schambehaarung", "Peli pubici", "Vello púbico", "Pelos pubianos", "Owłosienie łonowe", "Лобковые волосы", "음모", "陰毛", "阴毛", "陰毛"},
    /* AppRowRemember */
    {"Remember Settings", "Mémoriser les réglages", "Einstellungen merken", "Ricorda impostazioni", "Recordar ajustes", "Lembrar configurações", "Zapamiętaj ustawienia", "Запоминать настройки", "설정 기억", "設定を記憶", "记住设置", "記住設定"},
    /* AppRowPreset */
    {"Preset", "Préréglage", "Vorlage", "Preset", "Preajuste", "Predefinição", "Preset", "Пресет", "프리셋", "プリセット", "预设", "預設"},
    /* AppRowSaveNewPreset */
    {"Save New Preset", "Enregistrer nouveau préréglage", "Als neue Vorlage speichern", "Salva nuovo preset", "Guardar nuevo preajuste", "Salvar nova predefinição", "Zapisz nowy preset", "Сохранить новый пресет", "새 프리셋 저장", "新規プリセット保存", "保存为新预设", "儲存為新預設"},
    /* AppRowOverwritePreset */
    {"Overwrite Preset", "Écraser le préréglage", "Vorlage überschreiben", "Sovrascrivi preset", "Sobrescribir preajuste", "Sobrescrever predefinição", "Nadpisz preset", "Перезаписать пресет", "프리셋 덮어쓰기", "プリセット上書き", "覆盖当前预设", "覆蓋目前預設"},
    /* AppRowDeletePreset */
    {"Delete Preset", "Supprimer le préréglage", "Vorlage löschen", "Elimina preset", "Eliminar preajuste", "Excluir predefinição", "Usuń preset", "Удалить пресет", "프리셋 삭제", "プリセット削除", "删除预设", "刪除預設"},
    /* AppRowApplyAllF */
    {"Apply to All (F)", "Appliquer à toutes (F)", "Auf alle (W) anwenden", "Applica a tutte (F)", "Aplicar a todas (M)", "Aplicar a todas (F)", "Zastosuj dla wszystkich (K)", "Применить ко всем (Ж)", "모든 여성에 적용 (여)", "全女性に適用 (女)", "应用到所有女性 (女)", "套用到所有女性 (女)"},
    /* AppRowApplyAllM */
    {"Apply to All (M)", "Appliquer à tous (H)", "Auf alle (M) anwenden", "Applica a tutti (M)", "Aplicar a todos (H)", "Aplicar a todos (M)", "Zastosuj dla wszystkich (M)", "Применить ко всем (М)", "모든 남성에 적용 (남)", "全男性に適用 (男)", "应用到所有男性 (男)", "套用到所有男性 (男)"},
    /* AppAreolaAutoSkin */
    {"Auto (by skin)", "Auto (selon peau)", "Auto (nach Haut)", "Auto (per pelle)", "Auto (según piel)", "Auto (por pele)", "Auto (do skóry)", "Авто (по коже)", "자동 (피부색)", "自動 (肌色連動)", "自动 (随肤色)", "自動 (隨膚色)"},
    /* AppAreolaNativeLucia */
    {"Native (Lucia)", "Origine (Lucia)", "Original (Lucia)", "Originale (Lucia)", "Original (Lucia)", "Original (Lucia)", "Oryginalne (Lucia)", "Родные (Lucia)", "기본 (Lucia)", "固有 (Lucia)", "原生 (Lucia)", "原生 (Lucia)"},
    /* AppAreola0 */
    {"1. Light Pink", "1. Rose clair", "1. Hellrosa", "1. Rosa chiaro", "1. Rosa claro", "1. Rosa claro", "1. Jasnoróżowe", "1. Светло-розовые", "1. 연한 분홍", "1. 明るいピンク", "1. 浅粉色", "1. 淺粉色"},
    /* AppAreola1 */
    {"2. Light Natural", "2. Naturel clair", "2. Hell natürlich", "2. Chiaro naturale", "2. Claro natural", "2. Claro natural", "2. Jasnonaturalne", "2. Светло-натуральные", "2. 연한 자연색", "2. 明るいナチュラル", "2. 浅自然色", "2. 淺自然色"},
    /* AppAreola2 */
    {"3. Classic", "3. Classique", "3. Klassisch", "3. Classico", "3. Clásico", "3. Clássico", "3. Klasyczne", "3. Классические", "3. 클래식", "3. クラシック", "3. 经典色", "3. 經典色"},
    /* AppAreola3 */
    {"4. Warm Tan", "4. Hâlé chaud", "4. Warm gebräunt", "4. Ambrato caldo", "4. Bronceado cálido", "4. Bronzeado quente", "4. Ciepły brąz", "4. Тёплые смуглые", "4. 따뜻한 갈색", "4. 温かみのある褐色", "4. 暖小麦色", "4. 暖小麥色"},
    /* AppAreola4 */
    {"5. Soft Olive", "5. Olive doux", "5. Sanftes Oliv", "5. Olivo morbido", "5. Oliva suave", "5. Oliva suave", "5. Miękka oliwka", "5. Мягкие оливковые", "5. 부드러운 올리브", "5. ソフトオリーブ", "5. 柔和橄榄色", "5. 柔和橄欖色"},
    /* AppAreola5 */
    {"6. Dark", "6. Foncé", "6. Dunkel", "6. Scuro", "6. Oscuro", "6. Escuro", "6. Ciemne", "6. Тёмные", "6. 어두운 색", "6. ダーク", "6. 深色", "6. 深色"},
    /* AppPackAuto */
    {"Auto (per character)", "Auto (par perso)", "Auto (je Charakter)", "Auto (per personaggio)", "Auto (por personaje)", "Auto (por personagem)", "Auto (wg postaci)", "Авто (по персонажу)", "자동 (캐릭터별)", "自動 (キャラ別)", "自动 (按角色)", "自動 (依角色)"},
    /* AppPack1 */
    {"Variant 1", "Variante 1", "Variante 1", "Variante 1", "Variante 1", "Variante 1", "Wariant 1", "Вариант 1", "변형 1", "バリエーション 1", "样式 1", "樣式 1"},
    /* AppPack2 */
    {"Variant 2", "Variante 2", "Variante 2", "Variante 2", "Variante 2", "Variante 2", "Wariant 2", "Вариант 2", "변형 2", "バリエーション 2", "样式 2", "樣式 2"},
    /* AppPack3 */
    {"Variant 3", "Variante 3", "Variante 3", "Variante 3", "Variante 3", "Variante 3", "Wariant 3", "Вариант 3", "변형 3", "バリエーション 3", "样式 3", "樣式 3"},
    /* AppPackNativeLucia */
    {"Native (Lucia)", "Origine (Lucia)", "Original (Lucia)", "Originale (Lucia)", "Original (Lucia)", "Original (Lucia)", "Oryginalne (Lucia)", "Родные (Lucia)", "기본 (Lucia)", "固有 (Lucia)", "原生 (Lucia)", "原生 (Lucia)"},
    /* AppPubicAuto */
    {"Auto", "Auto", "Auto", "Auto", "Auto", "Auto", "Auto", "Авто", "자동", "自動", "自动", "自動"},
    /* AppPubicShaved */
    {"Shaved (Smooth)", "Rasé (lisse)", "Rasiert (glatt)", "Rasato (liscio)", "Afeitado (suave)", "Depilado (liso)", "Gładko ogolone", "Брито (гладко)", "제모 (매끈함)", "パイパン (無毛)", "全剃 (光滑)", "全剃 (光滑)"},
    /* AppPubicLight */
    {"Light (Trimmed)", "Léger (taillé)", "Leicht (getrimmt)", "Leggero (curato)", "Ligero (recortado)", "Leve (aparado)", "Lekkie (przycięte)", "Лёгкие (подстриж.)", "가벼움 (정리됨)", "薄め (整え)", "稀疏 (修剪)", "稀疏 (修剪)"},
    /* AppPubic3D1 */
    {"Full 3D — #1", "Fourni 3D — #1", "Voll 3D — #1", "Folto 3D — #1", "Denso 3D — #1", "Cheio 3D — #1", "Gęste 3D — #1", "Густые 3D — #1", "풍성한 3D — #1", "濃密 3D — #1", "浓密 3D — #1", "濃密 3D — #1"},
    /* AppPubic3D2 */
    {"Full 3D — #2", "Fourni 3D — #2", "Voll 3D — #2", "Folto 3D — #2", "Denso 3D — #2", "Cheio 3D — #2", "Gęste 3D — #2", "Густые 3D — #2", "풍성한 3D — #2", "濃密 3D — #2", "浓密 3D — #2", "濃密 3D — #2"},
    /* AppPresetDefault */
    {"Default (Auto)", "Par défaut (Auto)", "Standard (Auto)", "Predefinito (Auto)", "Predeterminado (Auto)", "Padrão (Auto)", "Domyślny (Auto)", "По умолчанию (Авто)", "기본값 (자동)", "デフォルト (自動)", "默认 (自动)", "預設 (自動)"},
    /* AppPresetSmooth */
    {"Smooth (Shaved)", "Lisse (Rasé)", "Glatt (Rasiert)", "Liscio (Rasato)", "Suave (Afeitado)", "Liso (Depilado)", "Gładki (Ogolony)", "Гладкий (Брито)", "매끈함 (제모)", "スムーズ (無毛)", "光滑 (全剃)", "光滑 (全剃)"},
    /* AppPresetNatural */
    {"Natural (Trimmed)", "Naturel (Taillé)", "Natürlich (Getrimmt)", "Naturale (Curato)", "Natural (Recortado)", "Natural (Aparado)", "Naturalny (Przycięty)", "Натуральный (Подстриж.)", "내추럴 (정리됨)", "ナチュラル (整え)", "自然 (修剪)", "自然 (修剪)"},
    /* AppPresetFull */
    {"Full (3D)", "Fourni (3D)", "Voll (3D)", "Folto (3D)", "Denso (3D)", "Cheio (3D)", "Pełny (3D)", "Пышный (3D)", "풍성함 (3D)", "濃密 (3D)", "浓密 (3D)", "濃密 (3D)"},
    /* AppDescActor */
    {"Switch character or gender to customize (Q/E or ◄/►).",
     "Changer de personnage ou de genre à régler (Q/E ou ◄/►).",
     "Charakter oder Geschlecht zum Anpassen wechseln (Q/E oder ◄/►).",
     "Cambia personaggio o genere da personalizzare (Q/E o ◄/►).",
     "Cambia personaje o género a personalizar (Q/E o ◄/►).",
     "Alternar personagem ou gênero para editar (Q/E ou ◄/►).",
     "Zmień postać lub płeć do edycji (Q/E lub ◄/►).",
     "Выбор персонажа или пола для настройки (Q/E или ◄/►).",
     "커스터마이즈할 캐릭터 또는 성별 전환 (Q/E 또는 ◄/►).",
     "カスタマイズするキャラまたは性別を切替 (Q/E または ◄/►)。",
     "切换要自定义的角色或性别 (Q/E 或 ◄/►)。",
     "切換要自訂的角色或性別 (Q/E 或 ◄/►)。"},
    /* AppDescNipples */
    {"Show or hide female nipples anatomy.",
     "Afficher ou masquer les mamelons féminins.",
     "Weibliche Brustwarzen anzeigen oder ausblenden.",
     "Mostra o nascondi i capezzoli femminili.",
     "Mostrar u ocultar los pezones femeninos.",
     "Mostrar ou ocultar mamilos femininos.",
     "Pokaż lub ukryj kobiece sutki.",
     "Показать или скрыть женские соски.",
     "여성 유두 표시 여부를 전환합니다.",
     "女性の乳首の表示を切り替えます。",
     "显示或隐藏女性乳头细节。",
     "顯示或隱藏女性乳頭細節。"},
    /* AppDescAreolas */
    {"Select areola tone (Auto matches character skin tone).",
     "Choisir la teinte d'aréole (Auto suit la couleur de peau).",
     "Warzenhof-Ton wählen (Auto passt sich der Hautfarbe an).",
     "Scegli tono areole (Auto si adatta alla pelle).",
     "Elegir tono de areolas (Auto coincide con la piel).",
     "Escolher tom da aréola (Auto segue o tom de pele).",
     "Wybierz odcień otoczek (Auto dobiera do koloru skóry).",
     "Выбор оттенка ареол (Авто подбирает по тону кожи).",
     "유륜 톤을 선택합니다 (자동은 피부색에 맞춤).",
     "乳輪の色味を選択 (自動は肌色に合わせます)。",
     "选择乳晕色调 (自动将匹配角色肤色)。",
     "選擇乳暈色調 (自動將匹配角色膚色)。"},
    /* AppDescGenitals */
    {"Show or hide anatomical genitals.",
     "Afficher ou masquer l'anatomie génitale.",
     "Anatomische Genitalien anzeigen oder ausblenden.",
     "Mostra o nascondi i genitali anatomici.",
     "Mostrar u ocultar los genitales anatómicos.",
     "Mostrar ou ocultar genitais anatômicos.",
     "Pokaż lub ukryj anatomię genitaliów.",
     "Показать или скрыть анатомию гениталий.",
     "성기 해부학 표시 여부를 전환합니다.",
     "性器モデルの表示を切り替えます。",
     "显示或隐藏生殖器细节。",
     "顯示或隱藏生殖器細節。"},
    /* AppDescGenitalPack */
    {"Choose female NPC genital mesh variant (3 styles).",
     "Choisir la variante de maillage génital PNJ (3 styles).",
     "Weibliche NPC-Genitalvariante wählen (3 Stile).",
     "Scegli variante mesh genitali NPC (3 stili).",
     "Elegir variante de genitales para NPC femeninas (3 estilos).",
     "Escolher variante genital de NPC feminina (3 estilos).",
     "Wybierz wariant genitaliów dla kobiecych NPC (3 style).",
     "Выбор варианта меша гениталий для женских NPC (3 вида).",
     "여성 NPC 성기 메쉬 변형을 선택합니다 (3종).",
     "女性NPCの性器バリエーションを選択 (3種類)。",
     "选择女性NPC生殖器模型样式 (3种)。",
     "選擇女性NPC生殖器模型樣式 (3種)。"},
    /* AppDescPubicHair */
    {"Select pubic hair style (Auto, shaved, trimmed, or 3D).",
     "Choisir le style de poils pubiens (Auto, rasé, taillé, 3D).",
     "Schamhaar-Stil wählen (Auto, rasiert, getrimmt, 3D).",
     "Scegli stile peli pubici (Auto, rasato, curato, 3D).",
     "Elegir estilo de vello púbico (Auto, afeitado, recortado, 3D).",
     "Escolher estilo de pelos pubianos (Auto, depilado, aparado, 3D).",
     "Wybierz styl owłosienia łonowego (Auto, gładko, przycięte, 3D).",
     "Стиль лобковых волос (Авто, брито, подстриж. или 3D).",
     "음모 스타일을 선택합니다 (자동, 제모, 정리됨, 3D).",
     "陰毛スタイルを選択 (自動・無毛・整え・3D)。",
     "选择阴毛样式 (自动、全剃、修剪或3D)。",
     "選擇陰毛樣式 (自動、全剃、修剪或3D)。"},
    /* AppDescRemember */
    {"Save changes to OStimGTA.ini as defaults for new scenes.",
     "Sauver dans OStimGTA.ini par défaut pour les futures scènes.",
     "Änderungen in OStimGTA.ini für künftige Szenen speichern.",
     "Salva in OStimGTA.ini come predefinito per nuove scene.",
     "Guardar en OStimGTA.ini como valor por defecto.",
     "Salvar em OStimGTA.ini como padrão para novas cenas.",
     "Zapisuj zmiany w OStimGTA.ini dla przyszłych scen.",
     "Сохранять изменения в OStimGTA.ini для будущих сцен.",
     "변경 사항을 OStimGTA.ini에 저장해 다음 장면에 적용합니다.",
     "変更をOStimGTA.iniに保存し次回以降も適用します。",
     "将更改保存到 OStimGTA.ini 并用于后续场景。",
     "將變更儲存到 OStimGTA.ini 並用於後續場景。"},
    /* AppDescSaveNew */
    {"Save current F & M appearance as a new custom preset.",
     "Enregistrer l'apparence F/H actuelle comme nouveau préréglage.",
     "Aktuelles W/M-Aussehen als neue Vorlage speichern.",
     "Salva l'aspetto F/M attuale come nuovo preset.",
     "Guardar apariencia M/H actual como nuevo preajuste.",
     "Salvar aparência F/M atual como nova predefinição.",
     "Zapisz obecny wygląd K/M jako nowy własny preset.",
     "Сохранить текущие настройки Ж и М как новый пресет.",
     "현재 여/남 외형 설정을 새 사용자 프리셋으로 저장합니다.",
     "現在の男女設定を新規プリセットとして保存します。",
     "将当前男女外观保存为新的自定义预设。",
     "將目前男女外觀儲存為新的自訂預設。"},
    /* AppDescOverwrite */
    {"Overwrite the selected custom preset with current values.",
     "Écraser le préréglage personnalisé sélectionné.",
     "Ausgewählte eigene Vorlage mit aktuellen Werten überschreiben.",
     "Sovrascrivi il preset personalizzato selezionato.",
     "Sobrescribir el preajuste personalizado seleccionado.",
     "Sobrescrever a predefinição personalizada selecionada.",
     "Nadpisz wybrany własny preset bieżącymi ustawieniami.",
     "Перезаписать выбранный пользовательский пресет текущими настройками.",
     "선택한 사용자 프리셋을 현재 설정으로 덮어씁니다.",
     "選択中のカスタムプリセットを現在の設定で上書きします。",
     "用当前设置覆盖所选的自定义预设。",
     "用目前設定覆蓋所選的自訂預設。"},
    /* AppDescDelete */
    {"Permanently delete the selected custom preset.",
     "Supprimer définitivement le préréglage personnalisé.",
     "Ausgewählte eigene Vorlage dauerhaft löschen.",
     "Elimina definitivamente il preset personalizzato.",
     "Eliminar permanentemente el preajuste seleccionado.",
     "Excluir permanentemente a predefinição selecionada.",
     "Trwale usuń wybrany własny preset.",
     "Удалить выбранный пользовательский пресет безвозвратно.",
     "선택한 사용자 프리셋을 영구 삭제합니다.",
     "選択中のカスタムプリセットを削除します。",
     "永久删除所选的自定义预设。",
     "永久刪除所選的自訂預設。"},
    /* AppDescApplyAllF */
    {"Apply these settings to all female actors in the scene.",
     "Appliquer ces réglages à toutes les actrices de la scène.",
     "Diese Einstellungen auf alle weiblichen Akteure anwenden.",
     "Applica queste impostazioni a tutte le attrici nella scena.",
     "Aplicar estos ajustes a todas las actrices de la escena.",
     "Aplicar estas configurações a todas as atrizes na cena.",
     "Zastosuj te ustawienia do wszystkich kobiet w scenie.",
     "Применить эти настройки ко всем женским актёрам в сцене.",
     "이 설정을 장면 내 모든 여성 배우에게 적용합니다.",
     "この設定をシーン内の全女性アクターに適用します。",
     "将这些设置应用到场景中的所有女性角色。",
     "將這些設定套用到場景中的所有女性角色。"},
    /* AppDescApplyAllM */
    {"Apply these settings to all male actors in the scene.",
     "Appliquer ces réglages à tous les acteurs de la scène.",
     "Diese Einstellungen auf alle männlichen Akteure anwenden.",
     "Applica queste impostazioni a tutti gli attori nella scena.",
     "Aplicar estos ajustes a todos los actores de la escena.",
     "Aplicar estas configurações a todos os atores na cena.",
     "Zastosuj te ustawienia do wszystkich mężczyzn w scenie.",
     "Применить эти настройки ко всем мужским актёрам в сцене.",
     "이 설정을 장면 내 모든 남성 배우에게 적용합니다.",
     "この設定をシーン内の全男性アクターに適用します。",
     "将这些设置应用到场景中的所有男性角色。",
     "將這些設定套用到場景中的所有男性角色。"},
    /* AppNoteDressed */
    {"Actor is dressed — changes will apply upon undressing.",
     "Acteur habillé — les changements s'appliqueront nu(e).",
     "Akteur angezogen — Änderungen gelten nach dem Ausziehen.",
     "Attore vestito — le modifiche si applicano allo spogliarsi.",
     "Actor vestido — se aplicará al desvestirse.",
     "Ator vestido — as mudanças serão aplicadas ao despir.",
     "Aktor jest ubrany — zmiany zadziałają po rozebraniu.",
     "Актёр одет — изменения применятся при раздевании.",
     "배우가 옷을 입고 있습니다 — 탈의 시 변경 사항이 적용됩니다.",
     "着衣中です — 脱衣時に変更が反映されます。",
     "角色当前穿着衣物 — 脱衣后将生效。",
     "角色目前穿著衣物 — 脫衣後將生效。"},
    /* AppNoteBuiltinLocked */
    {"Built-in preset cannot be overwritten or deleted.",
     "Un préréglage intégré ne peut être modifié ou supprimé.",
     "Integrierte Vorlage kann nicht geändert/gelöscht werden.",
     "I preset integrati non possono essere modificati/eliminati.",
     "Los preajustes integrados no se pueden modificar ni borrar.",
     "Predefinições integradas não podem ser alteradas/excluídas.",
     "Wbudowanego presetu nie można zmienić ani usunąć.",
     "Встроенный пресет нельзя изменить или удалить.",
     "기본 제공 프리셋은 덮어쓰거나 삭제할 수 없습니다.",
     "組み込みプリセットは変更・削除できません。",
     "内置预设不可覆盖或删除。",
     "內建預設不可覆蓋或刪除。"},
    /* AppNoteLuciaNative */
    {"Lucia uses her native mesh — NPC variants do not apply.",
     "Lucia utilise son maillage d'origine (pas de variante PNJ).",
     "Lucia nutzt ihr Original-Mesh — NPC-Varianten gelten nicht.",
     "Lucia usa la mesh originale — varianti NPC non applicabili.",
     "Lucia usa su malla original — las variantes NPC no aplican.",
     "Lucia usa malha original — variantes NPC não se aplicam.",
     "Lucia używa oryginalnego modelu — warianty NPC nie działają.",
     "У Лусии родной меш — варианты для NPC не применяются.",
     "Lucia는 고유 메쉬를 사용하므로 NPC 변형이 적용되지 않습니다.",
     "Luciaは固有モデルのためNPCバリエーションは適用外です。",
     "Lucia 使用原生模型 — NPC样式变体不适用。",
     "Lucia 使用原生模型 — NPC樣式變體不適用。"},
    /* MsgAppPresetAppliedFmt */
    {"Preset applied: %s",
     "Préréglage appliqué : %s",
     "Vorlage angewendet: %s",
     "Preset applicato: %s",
     "Preajuste aplicado: %s",
     "Predefinição aplicada: %s",
     "Zastosowano preset: %s",
     "Пресет применён: %s",
     "프리셋 적용됨: %s",
     "プリセット適用: %s",
     "已应用预设: %s",
     "已套用預設: %s"},
    /* MsgAppPresetSavedFmt */
    {"New preset saved: %s",
     "Nouveau préréglage sauvé : %s",
     "Neue Vorlage gespeichert: %s",
     "Nuovo preset salvato: %s",
     "Nuevo preajuste guardado: %s",
     "Nova predefinição salva: %s",
     "Zapisano nowy preset: %s",
     "Новый пресет сохранён: %s",
     "새 프리셋 저장됨: %s",
     "新規プリセット保存: %s",
     "已保存新预设: %s",
     "已儲存新預設: %s"},
    /* MsgAppPresetOverwrittenFmt */
    {"Preset overwritten: %s",
     "Préréglage écrasé : %s",
     "Vorlage überschrieben: %s",
     "Preset sovrascritto: %s",
     "Preajuste sobrescrito: %s",
     "Predefinição sobrescrita: %s",
     "Nadpisano preset: %s",
     "Пресет перезаписан: %s",
     "프리셋 덮어쓰기 완료: %s",
     "プリセット上書き: %s",
     "已覆盖预设: %s",
     "已覆蓋預設: %s"},
    /* MsgAppPresetDeletedFmt */
    {"Preset deleted: %s",
     "Préréglage supprimé : %s",
     "Vorlage gelöscht: %s",
     "Preset eliminato: %s",
     "Preajuste eliminado: %s",
     "Predefinição excluída: %s",
     "Usunięto preset: %s",
     "Пресет удалён: %s",
     "프리셋 삭제됨: %s",
     "プリセット削除: %s",
     "已删除预设: %s",
     "已刪除預設: %s"},
    /* MsgAppAppliedAllFmt */
    {"Appearance applied to %d actors",
     "Apparence appliquée à %d acteurs",
     "Aussehen auf %d Akteure angewendet",
     "Aspetto applicato a %d attori",
     "Apariencia aplicada a %d actores",
     "Aparência aplicada a %d atores",
     "Wygląd zastosowano dla %d aktorów",
     "Внешний вид применён ко всем актёрам (%d)",
     "배우 %d명에게 외형이 적용되었습니다",
     "%d人のアクターに外見を適用しました",
     "已将外观应用到 %d 名角色",
     "已將外觀套用到 %d 名角色"},
    /* AppFooter */
    {"Q/E Character   ◄/► Change   Enter Apply   Esc Back",
     "Q/E Perso   ◄/► Changer   Entrée Appliquer   Échap Retour",
     "Q/E Charakter   ◄/► Ändern   Enter Anwenden   Esc Zurück",
     "Q/E Personaggio   ◄/► Cambia   Invio Applica   Esc Indietro",
     "Q/E Personaje   ◄/► Cambiar   Enter Aplicar   Esc Volver",
     "Q/E Personagem   ◄/► Alterar   Enter Aplicar   Esc Volver",
     "Q/E Postać   ◄/► Zmień   Enter Zastosuj   Esc Wróć",
     "Q/E Персонаж   ◄/► Изменить   Enter Применить   Esc Назад",
     "Q/E 캐릭터   ◄/► 변경   Enter 적용   Esc 뒤로",
     "Q/E キャラ   ◄/► 変更   Enter 適用   Esc 戻る",
     "Q/E 切换角色   ◄/► 更改   Enter 应用   Esc 返回",
     "Q/E 切換角色   ◄/► 變更   Enter 套用   Esc 返回"},

    /* StartSavedChars */
    {"Saved Characters",
     "Personnages sauvés",
     "Gespeicherte Charaktere",
     "Personaggi salvati",
     "Personajes guardados",
     "Personagens salvos",
     "Zapisane postacie",
     "Сохранённые персонажи",
     "저장된 캐릭터",
     "保存済みキャラクター",
     "已保存角色",
     "已儲存角色"},
    /* SceneActors */
    {"Scene Characters",
     "Personnages de la scène",
     "Szenen-Charaktere",
     "Personaggi della scena",
     "Personajes de la escena",
     "Personagens da cena",
     "Postacie w scenie",
     "Персонажи сцены",
     "장면 캐릭터",
     "シーンのキャラクター",
     "场景角色",
     "場景角色"},
    /* ActorsTitleInScene */
    {"Scene Characters",
     "Personnages de la scène",
     "Szenen-Charaktere",
     "Personaggi della scena",
     "Personajes de la escena",
     "Personagens da cena",
     "Postacie w scenie",
     "Персонажи сцены",
     "장면 캐릭터",
     "シーンのキャラクター",
     "场景角色",
     "場景角色"},
    /* ActorsTitleSaved */
    {"Saved Characters",
     "Personnages sauvés",
     "Gespeicherte Charaktere",
     "Personaggi salvati",
     "Personajes guardados",
     "Personagens salvos",
     "Zapisane postacie",
     "Сохранённые персонажи",
     "저장된 캐릭터",
     "保存済みキャラクター",
     "已保存角色",
     "已儲存角色"},
    /* ActorsSubInSceneFmt */
    {"%d in scene • %d saved (1:1)",
     "%d en scène • %d sauvé(s) (1:1)",
     "%d in Szene • %d gespeichert (1:1)",
     "%d in scena • %d salvati (1:1)",
     "%d en escena • %d guardado(s) (1:1)",
     "%d na cena • %d salvo(s) (1:1)",
     "%d w scenie • %d zapisanych (1:1)",
     "%d в сцене • %d сохранённых (1:1)",
     "장면 %d명 • 저장됨 %d명 (1:1)",
     "シーン内 %d人 • 保存済み %d人 (1:1)",
     "场景中 %d 人 • 已保存 %d 人 (1:1)",
     "場景中 %d 人 • 已儲存 %d 人 (1:1)"},
    /* ActorsSubIdleFmt */
    {"%d saved 1:1 characters",
     "%d personnage(s) sauvé(s) (1:1)",
     "%d gespeicherte 1:1-Charaktere",
     "%d personaggi salvati (1:1)",
     "%d personaje(s) guardado(s) (1:1)",
     "%d personagem(ns) salvo(s) (1:1)",
     "Zapisane postacie (1:1): %d",
     "Сохранённых персонажей (1:1): %d",
     "저장된 1:1 캐릭터: %d명",
     "保存済み 1:1 キャラクター: %d人",
     "已保存 1:1 角色: %d 人",
     "已儲存 1:1 角色: %d 人"},
    /* ActorsRowSceneChar */
    {"Scene Character",
     "Personnage en scène",
     "Szenen-Charakter",
     "Personaggio in scena",
     "Personaje en escena",
     "Personagem na cena",
     "Postać w scenie",
     "Персонаж в сцене",
     "장면 캐릭터",
     "シーン内キャラ",
     "场景角色",
     "場景角色"},
    /* ActorsRowSave1to1 */
    {"Save Character (1:1)",
     "Sauver l'apparence (1:1)",
     "Charakter speichern (1:1)",
     "Salva aspetto (1:1)",
     "Guardar personaje (1:1)",
     "Salvar personagem (1:1)",
     "Zapisz wygląd (1:1)",
     "Сохранить внешность (1:1)",
     "캐릭터 저장 (1:1)",
     "外見を保存 (1:1)",
     "保存角色外观 (1:1)",
     "儲存角色外觀 (1:1)"},
    /* ActorsRowSavePlayer1to1 */
    {"Save Player (1:1)",
     "Sauver le joueur (1:1)",
     "Spieler speichern (1:1)",
     "Salva giocatore (1:1)",
     "Guardar jugador (1:1)",
     "Salvar jogador (1:1)",
     "Zapisz gracza (1:1)",
     "Сохранить игрока (1:1)",
     "플레이어 저장 (1:1)",
     "プレイヤーを保存 (1:1)",
     "保存玩家外观 (1:1)",
     "儲存玩家外觀 (1:1)"},
    /* ActorsRowRemoveFromScene */
    {"Remove from Scene",
     "Retirer de la scène",
     "Aus Szene entfernen",
     "Rimuovi dalla scena",
     "Quitar de la escena",
     "Remover da cena",
     "Usuń ze sceny",
     "Удалить из сцены",
     "장면에서 제거",
     "シーンから削除",
     "移出场景",
     "移出場景"},
    /* ActorsRowReturnPlayer */
    {"Return Player to Scene",
     "Ramener le joueur en scène",
     "Spieler in Szene zurückholen",
     "Riporta giocatore in scena",
     "Devolver jugador a la escena",
     "Retornar jogador à cena",
     "Przywróć gracza do sceny",
     "Вернуть игрока в сцену",
     "플레이어를 장면으로 복귀",
     "プレイヤーをシーンに戻す",
     "将玩家返回场景",
     "將玩家返回場景"},
    /* ActorsRowSavedChar */
    {"Saved Character",
     "Sauvegardé",
     "Gespeichert",
     "Salvato",
     "Guardado",
     "Salvo",
     "Zapisany",
     "Сохранённый",
     "저장된 캐릭터",
     "保存済み",
     "已保存角色",
     "已儲存角色"},
    /* ActorsNoSaved */
    {"No saved characters",
     "Aucun personnage sauvé",
     "Keine gespeicherten Charaktere",
     "Nessun personaggio salvato",
     "Sin personajes guardados",
     "Nenhum personagem salvo",
     "Brak zapisanych postaci",
     "Нет сохранённых",
     "저장된 캐릭터 없음",
     "保存済みキャラなし",
     "暂无已保存角色",
     "暫無已儲存角色"},
    /* ActorsRowReplaceSelected */
    {"Replace Selected Actor",
     "Remplacer l'acteur sélectionné",
     "Gewählten Akteur ersetzen",
     "Sostituisci attore selezionato",
     "Reemplazar actor seleccionado",
     "Substituir ator selecionado",
     "Zastąp wybraną postać",
     "Заменить выбранного в сцене",
     "선택한 배우 교체",
     "選択中のキャラを置換",
     "替换当前选中角色",
     "替換目前選中角色"},
    /* ActorsRowAddToScene */
    {"Add to Scene (+1)",
     "Ajouter à la scène (+1)",
     "Zur Szene hinzufügen (+1)",
     "Aggiungi alla scena (+1)",
     "Añadir a la escena (+1)",
     "Adicionar à cena (+1)",
     "Dodaj do sceny (+1)",
     "Добавить в сцену (+1)",
     "장면에 추가 (+1)",
     "シーンに追加 (+1)",
     "添加到场景 (+1)",
     "加入到場景 (+1)"},
    /* ActorsRowRenameSaved */
    {"Rename Saved",
     "Renommer",
     "Umbenennen",
     "Rinomina",
     "Renombrar",
     "Renomear",
     "Zmień nazwę",
     "Переименовать",
     "이름 변경",
     "名前を変更",
     "重命名",
     "重新命名"},
    /* ActorsRowDeleteSaved */
    {"Delete Saved",
     "Supprimer la sauvegarde",
     "Gespeicherten löschen",
     "Elimina salvato",
     "Eliminar guardado",
     "Excluir salvo",
     "Usuń zapisaną postać",
     "Удалить из сохранённых",
     "저장된 캐릭터 삭제",
     "保存済みを削除",
     "删除已保存角色",
     "刪除已儲存角色"},
    /* ActorsRenamePrompt */
    {"Enter name... Enter — save, Esc — cancel",
     "Entrez un nom... Entrée — sauver, Échap — annuler",
     "Name eingeben... Enter — speichern, Esc — abbrechen",
     "Inserisci nome... Invio — salva, Esc — annulla",
     "Escribe el nombre... Enter — guardar, Esc — cancelar",
     "Digite o nome... Enter — salvar, Esc — cancelar",
     "Wpisz nazwę... Enter — zapisz, Esc — anuluj",
     "Введите имя... Enter — сохранить, Esc — отмена",
     "이름 입력... Enter — 저장, Esc — 취소",
     "名前を入力... Enter — 保存, Esc — キャンセル",
     "输入名称... Enter — 保存, Esc — 取消",
     "輸入名稱... Enter — 儲存, Esc — 取消"},
    /* ActorsDescSceneChar */
    {"Select an actor in the scene (Q/E or ◄/►). Highlighted above head.",
     "Choisissez un acteur de la scène (Q/E ou ◄/►). Marqué au-dessus de la tête.",
     "Wähle einen Akteur in der Szene (Q/E oder ◄/►). Über dem Kopf markiert.",
     "Seleziona un attore nella scena (Q/E o ◄/►). Indicato sopra la testa.",
     "Elige un actor de la escena (Q/E o ◄/►). Marcado sobre su cabeza.",
     "Selecione um ator na cena (Q/E ou ◄/►). Marcado acima da cabeça.",
     "Wybierz postać w scenie (Q/E lub ◄/►). Wskaźnik nad głową.",
     "Выбор актёра в сцене (Q/E или ◄/►). Выбранный подсвечен над головой.",
     "장면 내 배우를 선택합니다 (Q/E 또는 ◄/►). 머리 위에 표시됩니다.",
     "シーン内のアクターを選択します (Q/E または ◄/►)。頭上にマーカー表示。",
     "选择场景中的角色 (Q/E 或 ◄/►)，头顶会显示标记。",
     "選擇場景中的角色 (Q/E 或 ◄/►)，頭頂會顯示標記。"},
    /* ActorsDescSave1to1 */
    {"Capture selected actor's 1:1 look, outfit, morphs, and anatomy.",
     "Capture l'apparence 1:1, la tenue, les morphs et l'anatomie de l'acteur.",
     "Speichert 1:1-Look, Outfit, Morphs und Anatomie des gewählten Akteurs.",
     "Salva aspetto 1:1, abiti, morph e anatomia dell'attore selezionato.",
     "Guarda el aspecto 1:1, atuendo, morphs y anatomía del actor.",
     "Salva aparência 1:1, roupas, morphs e anatomia do ator selecionado.",
     "Zapisuje 1:1 wygląd, strój, morfy i anatomię wybranej postaci.",
     "Сохраняет 1:1 внешность, одежду, морфы и анатомию выбранного актёра.",
     "선택한 배우의 1:1 외형, 의상, 모프 및 해부학 설정을 저장합니다.",
     "選択キャラの1:1外見・衣装・モーフ・解剖学設定を保存します。",
     "保存选中角色的 1:1 外观、服装、形变和解剖设置。",
     "儲存選中角色的 1:1 外觀、服裝、形變與解剖設定。"},
    /* ActorsDescSavePlayer1to1 */
    {"Capture the player's 1:1 look, outfit, morphs, and anatomy.",
     "Capture l'apparence 1:1, la tenue, les morphs et l'anatomie du joueur.",
     "Speichert 1:1-Look, Outfit, Morphs und Anatomie des Spielers.",
     "Salva aspetto 1:1, abiti, morph e anatomia del giocatore.",
     "Guarda el aspecto 1:1, atuendo, morphs y anatomía del jugador.",
     "Salva aparência 1:1, roupas, morphs e anatomia do jogador.",
     "Zapisuje 1:1 wygląd, strój, morfy i anatomię gracza.",
     "Сохраняет 1:1 внешность, одежду, морфы и анатомию игрока.",
     "플레이어의 1:1 외형, 의상, 모프 및 해부학 설정을 저장합니다.",
     "プレイヤーの1:1外見・衣装・モーフ・解剖学設定を保存します。",
     "保存玩家的 1:1 外观、服装、形变和解剖设置。",
     "儲存玩家的 1:1 外觀、服裝、形變與解剖設定。"},
    /* ActorsDescRemoveFromScene */
    {"Remove selected actor from the scene and switch to a compatible N-1 scene.",
     "Retire l'acteur sélectionné et passe à une scène N-1 compatible.",
     "Entfernt den gewählten Akteur und wechselt zu einer N-1-Szene.",
     "Rimuove l'attore selezionato e passa a una scena N-1 compatibile.",
     "Quita al actor seleccionado y cambia a una escena N-1 compatible.",
     "Remove o ator selecionado e muda para uma cena N-1 compatível.",
     "Usuwa wybraną postać i przełącza na zgodną scenę N-1.",
     "Удаляет выбранного актёра и переключает на совместимую сцену (N-1).",
     "선택한 배우를 장면에서 제거하고 호환되는 N-1 장면으로 전환합니다.",
     "選択アクターをシーンから外し、互換性のある N-1 シーンへ切り替えます。",
     "将选中角色移出场景并切换到兼容的 N-1 场景。",
     "將選中角色移出場景並切換至相容的 N-1 場景。"},
    /* ActorsDescReturnPlayer */
    {"Bring the hidden player back into the active scene (+1 actor).",
     "Ramène le joueur caché dans la scène active (+1 acteur).",
     "Holt den versteckten Spieler zurück in die aktive Szene (+1 Akteur).",
     "Riporta il giocatore nascosto nella scena attiva (+1 attore).",
     "Devuelve al jugador oculto a la escena activa (+1 actor).",
     "Traz o jogador oculto de volta à cena ativa (+1 ator).",
     "Przywraca ukrytego gracza do aktywnej sceny (+1 postać).",
     "Возвращает скрытого игрока обратно в активную сцену (+1 актёр).",
     "숨겨진 플레이어를 현재 장면으로 다시 불러옵니다 (+1 배우).",
     "非表示のプレイヤーを現在のシーンに戻します (+1 アクター)。",
     "将隐藏的玩家重新加入当前场景 (+1 角色)。",
     "將隱藏的玩家重新加入目前場景 (+1 角色)。"},
    /* ActorsDescSavedChar */
    {"Browse saved 1:1 characters (◄/►).",
     "Parcourir les personnages 1:1 sauvés (◄/►).",
     "Gespeicherte 1:1-Charaktere durchblättern (◄/►).",
     "Sfoglia i personaggi 1:1 salvati (◄/►).",
     "Explorar personajes 1:1 guardados (◄/►).",
     "Navegar pelos personagens 1:1 salvos (◄/►).",
     "Przeglądaj zapisane postacie 1:1 (◄/►).",
     "Выбор сохранённого персонажа 1:1 (◄/►).",
     "저장된 1:1 캐릭터를 탐색합니다 (◄/►).",
     "保存済みの 1:1 キャラクターを選択します (◄/►)。",
     "浏览已保存的 1:1 角色 (◄/►)。",
     "瀏覽已儲存的 1:1 角色 (◄/►)。"},
    /* ActorsDescReplaceSelected */
    {"Spawn saved character 1:1 and replace the selected scene actor.",
     "Fait apparaître le perso 1:1 et remplace l'acteur sélectionné.",
     "Spawnt den 1:1-Charakter und ersetzt den gewählten Akteur.",
     "Genera il personaggio 1:1 e sostituisce l'attore selezionato.",
     "Genera el personaje 1:1 y reemplaza al actor seleccionado.",
     "Gera o personagem 1:1 e substitui o ator selecionado.",
     "Spawnuje zapisaną postać 1:1 i zastępuje wybranego aktora.",
     "Спавнит сохранённого 1:1 и заменяет выбранного актёра в сцене.",
     "저장된 1:1 캐릭터를 소환하여 선택한 배우를 교체합니다.",
     "保存済み 1:1 キャラをスポーンし選択アクターと置換します。",
     "生成已保存的 1:1 角色并替换当前选中的场景角色。",
     "生成已儲存的 1:1 角色並替換目前選中的場景角色。"},
    /* ActorsDescAddToScene */
    {"Spawn saved character 1:1 and add them to the active scene (+1).",
     "Fait apparaître le perso 1:1 et l'ajoute à la scène (+1).",
     "Spawnt den 1:1-Charakter und fügt ihn zur Szene hinzu (+1).",
     "Genera il personaggio 1:1 e lo aggiunge alla scena (+1).",
     "Genera el personaje 1:1 y lo añade a la escena (+1).",
     "Gera o personagem 1:1 e o adiciona à cena (+1).",
     "Spawnuje zapisaną postać 1:1 i dodaje ją do sceny (+1).",
     "Спавнит сохранённого 1:1 и добавляет его в сцену (+1 актёр).",
     "저장된 1:1 캐릭터를 소환하여 장면에 추가합니다 (+1).",
     "保存済み 1:1 キャラをスポーンしシーンに追加します (+1)。",
     "生成已保存的 1:1 角色并将其添加到当前场景 (+1)。",
     "生成已儲存的 1:1 角色並將其加入到目前場景 (+1)。"},
    /* ActorsDescRenameSaved */
    {"Edit the saved character's display name inline.",
     "Modifie le nom du personnage sauvé directement ici.",
     "Bearbeitet den Namen des gespeicherten Charakters direkt hier.",
     "Modifica il nome del personaggio salvato direttamente qui.",
     "Edita el nombre del personaje guardado directamente.",
     "Edita o nome do personagem salvo diretamente aqui.",
     "Edytuje nazwę zapisanej postaci bezpośrednio w menu.",
     "Переименовать сохранённого персонажа прямо в меню.",
     "저장된 캐릭터의 표시 이름을 바로 수정합니다.",
     "保存済みキャラクターの表示名をその場で変更します。",
     "直接编辑已保存角色的显示名称。",
     "直接編輯已儲存角色的顯示名稱。"},
    /* ActorsDescDeleteSaved */
    {"Permanently remove the selected saved character from disk.",
     "Supprime définitivement le personnage sauvé du disque.",
     "Löscht den gespeicherten Charakter dauerhaft von der Festplatte.",
     "Elimina definitivamente il personaggio salvato dal disco.",
     "Elimina permanentemente el personaje guardado del disco.",
     "Exclui permanentemente o personagem salvo do disco.",
     "Trwale usuwa wybraną zapisaną postać z dysku.",
     "Удаляет выбранного сохранённого персонажа из файла.",
     "선택한 저장된 캐릭터를 영구적으로 삭제합니다.",
     "選択した保存済みキャラクターを完全に削除します。",
     "永久删除选中的已保存角色。",
     "永久刪除選中的已儲存角色。"},
    /* ActorsNoteMinOne */
    {"At least 1 actor must remain in the scene.",
     "Au moins 1 acteur doit rester dans la scène.",
     "Mindestens 1 Akteur muss in der Szene bleiben.",
     "Almeno 1 attore deve rimanere nella scena.",
     "Debe quedar al menos 1 actor en la escena.",
     "Pelo menos 1 ator deve permanecer na cena.",
     "W scenie musi pozostać co najmniej 1 postać.",
     "В сцене должен оставаться хотя бы 1 актёр.",
     "장면에는 최소 1명의 배우가 남아 있어야 합니다.",
     "シーンには最低1人のアクターが必要です。",
     "场景中必须至少保留 1 名角色。",
     "場景中必須至少保留 1 名角色。"},
    /* ActorsNoteMaxActors */
    {"Maximum of 8 actors in a scene reached.",
     "Limite maximale de 8 acteurs atteinte.",
     "Maximum von 8 Akteuren in einer Szene erreicht.",
     "Raggiunto il limite massimo di 8 attori nella scena.",
     "Se alcanzó el máximo de 8 actores en la escena.",
     "Limite máximo de 8 atores na cena atingido.",
     "Osiągnięto limit 8 postaci w scenie.",
     "Достигнут лимит: максимум 8 актёров в сцене.",
     "장면당 최대 8명의 배우 제한에 도달했습니다.",
     "シーンの最大人数(8人)に達しています。",
     "已达到场景最大角色数 (8 人)。",
     "已達到場景最大角色數 (8 人)。"},
    /* ActorsFooterInScene */
    {"Q/E Actor   ◄/► Select   Enter Action   Esc Back",
     "Q/E Acteur   ◄/► Choisir   Entrée Action   Échap Retour",
     "Q/E Akteur   ◄/► Wählen   Enter Aktion   Esc Zurück",
     "Q/E Attore   ◄/► Scegli   Invio Azione   Esc Indietro",
     "Q/E Actor   ◄/► Elegir   Enter Acción   Esc Volver",
     "Q/E Ator   ◄/► Escolher   Enter Ação   Esc Voltar",
     "Q/E Postać   ◄/► Wybierz   Enter Akcja   Esc Wróć",
     "Q/E Актёр   ◄/► Выбор   Enter Действие   Esc Назад",
     "Q/E 배우   ◄/► 선택   Enter 실행   Esc 뒤로",
     "Q/E アクター   ◄/► 選択   Enter 実行   Esc 戻る",
     "Q/E 切换角色   ◄/► 选择   Enter 执行   Esc 返回",
     "Q/E 切換角色   ◄/► 選擇   Enter 執行   Esc 返回"},
    /* ActorsFooterIdle */
    {"◄/► Select   Enter Action   Esc Back",
     "◄/► Choisir   Entrée Action   Échap Retour",
     "◄/► Wählen   Enter Aktion   Esc Zurück",
     "◄/► Scegli   Invio Azione   Esc Indietro",
     "◄/► Elegir   Enter Acción   Esc Volver",
     "◄/► Escolher   Enter Ação   Esc Voltar",
     "◄/► Wybierz   Enter Akcja   Esc Wróć",
     "◄/► Выбор   Enter Действие   Esc Назад",
     "◄/► 선택   Enter 실행   Esc 뒤로",
     "◄/► 選択   Enter 実行   Esc 戻る",
     "◄/► 选择   Enter 执行   Esc 返回",
     "◄/► 選擇   Enter 執行   Esc 返回"},
    /* ActorsFooterRename */
    {"Type name   Enter Save   Backspace Delete   Esc Cancel",
     "Tapez le nom   Entrée Sauver   Retour Effacer   Échap Annuler",
     "Name tippen   Enter Speichern   Rück Löschen   Esc Abbrechen",
     "Scrivi nome   Invio Salva   Backspace Cancella   Esc Annulla",
     "Escribe nombre   Enter Guardar   Retroceso Borrar   Esc Cancelar",
     "Digite o nome   Enter Salvar   Backspace Apagar   Esc Cancelar",
     "Wpisz nazwę   Enter Zapisz   Backspace Usuń   Esc Anuluj",
     "Ввод имени   Enter Сохранить   Backspace Стереть   Esc Отмена",
     "이름 입력   Enter 저장   Backspace 지우기   Esc 취소",
     "名前入力   Enter 保存   Backspace 削除   Esc キャンセル",
     "输入名称   Enter 保存   Backspace 删除   Esc 取消",
     "輸入名稱   Enter 儲存   Backspace 刪除   Esc 取消"},
    /* MsgCharSavedFmt */
    {"Saved 1:1 character: %s",
     "Personnage sauvé (1:1) : %s",
     "1:1-Charakter gespeichert: %s",
     "Personaggio salvato (1:1): %s",
     "Personaje guardado (1:1): %s",
     "Personagem salvo (1:1): %s",
     "Zapisano postać (1:1): %s",
     "Сохранён (1:1): %s",
     "1:1 캐릭터 저장됨: %s",
     "1:1キャラを保存しました: %s",
     "已保存 1:1 角色: %s",
     "已儲存 1:1 角色: %s"},
    /* MsgCharSaveErr */
    {"Failed to capture character appearance.",
     "Échec de la capture de l'apparence.",
     "Charakter konnte nicht gespeichert werden.",
     "Impossibile salvare l'aspetto del personaggio.",
     "No se pudo guardar el personaje.",
     "Falha ao capturar a aparência do personagem.",
     "Nie udało się zapisać wyglądu postaci.",
     "Не удалось сохранить внешность персонажа.",
     "캐릭터 외형 캡처에 실패했습니다.",
     "キャラクターの外見保存に失敗しました。",
     "捕获角色外观失败。",
     "擷取角色外觀失敗。"},
    /* MsgCharReplacedFmt */
    {"Replaced scene actor with: %s",
     "Acteur remplacé par : %s",
     "Akteur ersetzt durch: %s",
     "Attore sostituito con: %s",
     "Actor reemplazado por: %s",
     "Ator substituído por: %s",
     "Zastąpiono aktora: %s",
     "Актёр заменён на: %s",
     "배우가 교체되었습니다: %s",
     "アクターを置換しました: %s",
     "已替换角色为: %s",
     "已替換角色為: %s"},
    /* MsgCharAddedFmt */
    {"Added to scene: %s",
     "Ajouté à la scène : %s",
     "Zur Szene hinzugefügt: %s",
     "Aggiunto alla scena: %s",
     "Añadido a la escena: %s",
     "Adicionado à cena: %s",
     "Dodano do sceny: %s",
     "Добавлен в сцену: %s",
     "장면에 추가됨: %s",
     "シーンに追加しました: %s",
     "已添加到场景: %s",
     "已加入到場景: %s"},
    /* MsgCharRemovedFmt */
    {"Removed from scene: %s",
     "Retiré de la scène : %s",
     "Aus Szene entfernt: %s",
     "Rimosso dalla scena: %s",
     "Quitado de la escena: %s",
     "Removido da cena: %s",
     "Usunięto ze sceny: %s",
     "Удалён из сцены: %s",
     "장면에서 제거됨: %s",
     "シーンから削除しました: %s",
     "已移出场景: %s",
     "已移出場景: %s"},
    /* MsgPlayerHiddenCenter */
    {"Player hidden at scene center (camera kept).",
     "Joueur caché au centre de la scène (caméra conservée).",
     "Spieler in Szenenmitte versteckt (Kamera bleibt).",
     "Giocatore nascosto al centro scena (telecamera attiva).",
     "Jugador oculto en el centro (cámara conservada).",
     "Jogador oculto no centro da cena (câmera mantida).",
     "Gracz ukryty w centrum sceny (kamera zachowana).",
     "Игрок скрыт в центре сцены (камера сохранена).",
     "플레이어가 장면 중앙에 숨겨졌습니다 (카메라 유지).",
     "プレイヤーをシーン中央で非表示にしました（カメラ維持）。",
     "玩家已隐藏在场景中心（保留相机）。",
     "玩家已隱藏在場景中心（保留鏡頭）。"},
    /* MsgPlayerReturned */
    {"Player returned to scene.",
     "Joueur revenu dans la scène.",
     "Spieler ist in die Szene zurückgekehrt.",
     "Giocatore tornato nella scena.",
     "Jugador devuelto a la escena.",
     "Jogador retornou à cena.",
     "Gracz wrócił do sceny.",
     "Игрок возвращён в сцену.",
     "플레이어가 장면으로 복귀했습니다.",
     "プレイヤーがシーンに戻りました。",
     "玩家已返回场景。",
     "玩家已返回場景。"},
    /* MsgCharRenamedFmt */
    {"Renamed to: %s",
     "Renommé en : %s",
     "Umbenannt in: %s",
     "Rinominato in: %s",
     "Renombrado a: %s",
     "Renomeado para: %s",
     "Zmieniono nazwę na: %s",
     "Переименовано: %s",
     "이름 변경됨: %s",
     "名前を変更しました: %s",
     "已重命名为: %s",
     "已重新命名為: %s"},
    /* MsgCharDeletedFmt */
    {"Deleted saved character: %s",
     "Personnage supprimé : %s",
     "Gespeicherter Charakter gelöscht: %s",
     "Personaggio eliminato: %s",
     "Personaje eliminado: %s",
     "Personagem excluído: %s",
     "Usunięto postać: %s",
     "Удалён из сохранённых: %s",
     "저장된 캐릭터 삭제됨: %s",
     "保存済みキャラを削除しました: %s",
     "已删除保存的角色: %s",
     "已刪除儲存的角色: %s"},
    /* MsgCharSpawnErr */
    {"Failed to spawn saved character.",
     "Échec de l'apparition du personnage sauvé.",
     "Gespeicherter Charakter konnte nicht gespawnt werden.",
     "Impossibile generare il personaggio salvato.",
     "Error al generar el personaje guardado.",
     "Falha ao gerar o personagem salvo.",
     "Błąd spawnu zapisanej postaci.",
     "Ошибка спавна сохранённого персонажа.",
     "저장된 캐릭터 소환에 실패했습니다.",
     "保存済みキャラクターのスポーンに失敗しました。",
     "生成已保存角色失败。",
     "生成已儲存角色失敗。"},
    /* BadgeCine */
    {"CINE", "CINÉ", "KINO", "CINE", "CINE", "CINE", "KINO", "КИНО", "시네", "シネマ", "电影", "電影"},
    /* BadgePov */
    {"POV", "POV", "POV", "POV", "POV", "POV", "POV", "POV", "POV", "POV", "第一人称", "第一人稱"},
    /* BadgeEdge */
    {"96% HOLD", "96% STOP", "96% HALT", "96% STOP", "96% STOP", "96% STOP", "96% STOP", "96% СТОП", "96% 대기", "96%停止", "96%暂停", "96%暫停"},
    /* BadgeAfterglow */
    {"AFTERGLOW", "APRÈS-EXTASE", "NACHGLÜHEN", "DOPO-ESTASI", "RESPLANDOR", "PÓS-CLÍMAX", "BŁOGOŚĆ", "ОТДЫХ", "여운", "余韻", "余韵", "餘韻"},
    /* HudCine */
    {"Cine/POV", "Ciné/POV", "Kino/POV", "Cine/POV", "Cine/POV", "Cine/POV", "Kino/POV", "Кино/POV", "시네/POV", "シネマ/POV", "电影/POV", "電影/POV"},
    /* SceneCinematicCam */
    {"Cinematic / POV Camera",
     "Caméra Cinématique / POV",
     "Kino- / POV-Kamera",
     "Camera Cinematica / POV",
     "Cámara Cinemática / POV",
     "Câmera Cinemática / POV",
     "Kamera Kinowa / POV",
     "Кинематографическая / POV камера",
     "시네마틱 / 1인칭 POV 카메라",
     "シネマティック / 一人称POVカメラ",
     "电影导演 / 第一人称POV镜头",
     "電影導演 / 第一人稱POV鏡頭"},
    /* KbCinematicCam */
    {"Cinematic / POV Camera",
     "Caméra Cinématique / POV",
     "Kino- / POV-Kamera",
     "Camera Cinematica / POV",
     "Cámara Cinemática / POV",
     "Câmera Cinemática / POV",
     "Kamera Kinowa / POV",
     "Кино / POV камера",
     "시네마틱 / POV 카메라",
     "シネマティック / POVカメラ",
     "电影 / POV镜头",
     "電影 / POV鏡頭"},
    /* SetPPA */
    {"Penis Physics (Inertia/Erection)",
     "Physique du Pénis (Inertie/Érection)",
     "Penis-Physik (Trägheit/Erektion)",
     "Fisica del Pene (Inerzia/Erezione)",
     "Física del Pene (Inercia/Erección)",
     "Física do Pênis (Inércia/Ereção)",
     "Fizyka Penisa (Bezwładność/Erekcja)",
     "Физика пениса (инерция/эрекция)",
     "남성 물리 (관성/발기)",
     "男性物理 (慣性・勃起)",
     "男性物理 (惯性/勃起)",
     "男性物理 (慣性/勃起)"},
    /* SetPPAStrength */
    {"Penis Physics Strength",
     "Intensité Physique du Pénis",
     "Penis-Physikstärke",
     "Intensità Fisica Pene",
     "Intensidad Física Pene",
     "Intensidade Física Pênis",
     "Siła Fizyki Penisa",
     "Сила физики пениса",
     "남성 물리 강도",
     "男性物理強度",
     "男性物理强度",
     "男性物理強度"},
    /* SetBreathingSpasms */
    {"Breathing & Orgasm Body Spasms",
     "Respiration & Spasmes d'Orgasme",
     "Atmung & Orgasmus-Zuckungen",
     "Respiro & Spasmi dell'Orgasmo",
     "Respiración y Espasmos de Orgasmo",
     "Respiração e Espasmos de Orgasmo",
     "Oddech i Skurcze Orgazmu",
     "Дыхание и спазмы при оргазме",
     "호흡 및 오르가즘 전신 경련",
     "呼吸＆オーガズム全身痙攣",
     "胸腹呼吸与高潮身体痉挛",
     "胸腹呼吸與高潮身體痙攣"},
    /* SetAfterglow */
    {"Post-Orgasm Relaxation (7.5s)",
     "Détente Après-Orgasme (7.5s)",
     "Entspannung nach Orgasmus (7.5s)",
     "Rilassamento Post-Orgasmo (7.5s)",
     "Relajación Post-Orgasmo (7.5s)",
     "Relaxamento Pós-Orgasmo (7.5s)",
     "Relaks po Orgazmie (7.5s)",
     "Расслабление после оргазма",
     "오르가즘 후 이완 표정 (7.5초)",
     "オーガズム後の余韻リラックス",
     "高潮后放松余韵 (7.5秒)",
     "高潮後放鬆餘韻 (7.5秒)"},
    /* SetClimaxAhegao */
    {"Climax Eye-Roll Peak",
     "Révulsion des Yeux au Climax",
     "Augenrollen beim Höhepunkt",
     "Occhi Rovesciati al Climax",
     "Ojos en Blanco en Clímax",
     "Revirar de Olhos no Clímax",
     "Przewracanie Oczami w Szczycie",
     "Закатывание глаз на пике оргазма",
     "클라이맥스 눈 뒤집힘",
     "絶頂時の白目ピーク",
     "高潮翻白眼峰值",
     "高潮翻白眼峰值"},
    /* SetEdging */
    {"No Auto-Orgasm (Hold at 96%)",
     "Sans Orgasme Auto (Bloquer à 96%)",
     "Kein Auto-Orgasmus (Bei 96% halten)",
     "Niente Orgasmo Auto (Ferma al 96%)",
     "Sin Orgasmo Auto (Frenar al 96%)",
     "Sem Orgasmo Auto (Parar em 96%)",
     "Bez Auto-Orgazmu (Stop na 96%)",
     "Без авто-оргазма (стоп на 96%)",
     "자동 오르가즘 끄기 (96% 정지)",
     "自動絶頂なし (96%で停止)",
     "关闭自动高潮 (停在96%)",
     "關閉自動高潮 (停在96%)"},
    /* SetClimaxSlowMo */
    {"Climax Slow-Motion Effect",
     "Ralenti au Climax",
     "Zeitlupe beim Höhepunkt",
     "Rallentatore al Climax",
     "Cámara Lenta en Clímax",
     "Câmera Lenta no Clímax",
     "Zwolnione Tempo w Orgazmie",
     "Замедление времени на пике оргазма",
     "클라이맥스 슬로우 모션",
     "絶頂スローモーション演出",
     "高潮慢动作演出",
     "高潮慢動作演出"},
    /* SetAutoEyeContact */
    {"Auto Partner Eye Contact",
     "Contact Visuel Automatique",
     "Automatischer Augenkontakt",
     "Contatto Visivo Automatico",
     "Contacto Visual Automático",
     "Contato Visual Automático",
     "Automatyczny Kontakt Wzrokowy",
     "Автоматический зрительный контакт",
     "자동 파트너 시선 맞춤",
     "自動アイコンタクト",
     "自动伴侣眼神交流",
     "自動伴侶眼神交流"},
    /* SetCineAutoStart */
    {"Cinematic Cam Auto on Start",
     "Caméra Ciné Auto au Démarrage",
     "Kino-Kamera beim Start",
     "Camera Cine Auto all'Avvio",
     "Cámara Cine Auto al Iniciar",
     "Câmera Cine Auto ao Iniciar",
     "Auto Kamera Kinowa na Start",
     "Автозапуск кинокамеры в сцене",
     "씬 시작 시 시네마틱 카메라 자동",
     "シーン開始時にシネマティックカメラ自動",
     "场景开始自动启用电影镜头",
     "場景開始自動啟用電影鏡頭"},
    /* SetCineCutInterval */
    {"Cinematic Cut Interval (s)",
     "Intervalle de Coupe Ciné (s)",
     "Kino-Schnittintervall (s)",
     "Intervallo Tagli Cine (s)",
     "Intervalo de Corte Cine (s)",
     "Intervalo de Corte Cine (s)",
     "Interwał Cięć Kinowych (s)",
     "Интервал смены ракурсов (с)",
     "시네마틱 컷 전환 간격 (초)",
     "シネマティックカット間隔 (秒)",
     "电影镜头切换间隔 (秒)",
     "電影鏡頭切換間隔 (秒)"},
    /* SetCineClimaxFocus */
    {"Cinematic Orgasm Close-Up Cut",
     "Gros Plan Auto à l'Orgasme",
     "Automatische Orgasmus-Nahaufnahme",
     "Primo Piano Auto all'Orgasmo",
     "Primer Plano Auto en Orgasmo",
     "Close-Up Auto no Orgasmo",
     "Zbliżenie na Twarz przy Orgazmie",
     "Крупный план лица при оргазме",
     "오르가즘 시 얼굴 클로즈업 컷",
     "オーガズム時の顔クローズアップ",
     "高潮自动面部特写切换",
     "高潮自動面部特寫切換"},
    /* SetCineHandheld */
    {"Cinematic Handheld Sway",
     "Mouvement Caméra à l'Épaule",
     "Handkamera-Bewegung",
     "Oscillazione Camera a Mano",
     "Balanceo Cámara en Mano",
     "Movimento Câmera na Mão",
     "Ruch Kamery z Ręki",
     "Покачивание ручной камеры",
     "핸드헬드 카메라 흔들림",
     "手持ちカメラの揺れ",
     "手持电影镜头微晃",
     "手持電影鏡頭微晃"},
    /* SetCineWallAvoid */
    {"Cinematic Wall Collision Avoid",
     "Évitement des Murs (Caméra Ciné)",
     "Kino-Kamera Wandkollision meiden",
     "Evita Collisioni Muri (Cam Cine)",
     "Evitar Colisión con Paredes",
     "Evitar Colisão com Paredes",
     "Unikanie Ścian (Kamera Kinowa)",
     "Обход стен кинокамерой",
     "시네마틱 카메라 벽 충돌 회피",
     "シネマティックカメラ壁衝突回避",
     "电影镜头防穿墙回拉",
     "電影鏡頭防穿牆回拉"},
    /* MsgCineDirectorOn */
    {"Cinematic Camera: Director Mode ON (Tab: Next Cut, Scroll: Zoom)",
     "Caméra Ciné : Mode Réalisateur ACTIVÉ (Tab : Plan suivant)",
     "Kino-Kamera: Regie-Modus AN (Tab: Nächster Schnitt)",
     "Camera Cine: Modalità Regista ON (Tab: Prossima inquadratura)",
     "Cámara Cine: Modo Director ACTIVO (Tab: Siguiente plano)",
     "Câmera Cine: Modo Diretor ATIVO (Tab: Próximo ângulo)",
     "Kamera Kinowa: Tryb Reżysera WŁ. (Tab: Następne ujęcie)",
     "Кинокамера: Режим режиссёра ВКЛ (Tab: след. ракурс, Колесо: зум)",
     "시네마틱 카메라: 디렉터 모드 켜짐 (Tab: 다음 컷)",
     "シネマティックカメラ: 監督モード ON (Tab: 次のカット)",
     "电影镜头：导演模式已开启 (Tab: 切换机位, 滚轮: 缩放)",
     "電影鏡頭：導演模式已開啟 (Tab: 切換機位, 滾輪: 縮放)"},
    /* MsgCinePovFmt */
    {"First-Person POV: %s (Mouse: Glance, Tab: Switch Actor)",
     "Vue POV : %s (Souris : Regarder, Tab : Changer d'acteur)",
     "Ego-Perspektive: %s (Maus: Umschauen, Tab: Wechsel)",
     "Prima Persona POV: %s (Mouse: Sguardo, Tab: Cambia attore)",
     "Primera Persona POV: %s (Ratón: Mirar, Tab: Cambiar actor)",
     "Primeira Pessoa POV: %s (Mouse: Olhar, Tab: Trocar ator)",
     "Widok POV: %s (Mysz: Rozglądanie, Tab: Zmień postać)",
     "Вид от 1-го лица (POV): %s (Мышь: взгляд, Tab: сменить актёра)",
     "1인칭 POV: %s (마우스: 시선, Tab: 배우 전환)",
     "一人称POV: %s (マウス: 見回し, Tab: キャラ切替)",
     "第一人称POV：%s (鼠标: 环视, Tab: 切换角色)",
     "第一人稱POV：%s (滑鼠: 環視, Tab: 切換角色)"},
    /* MsgCineOff */
    {"Cinematic / POV Camera OFF.",
     "Caméra Cinématique / POV DÉSACTIVÉE.",
     "Kino- / POV-Kamera AUS.",
     "Camera Cinematica / POV OFF.",
     "Cámara Cinemática / POV DESACTIVADA.",
     "Câmera Cinemática / POV DESATIVADA.",
     "Kamera Kinowa / POV WYŁ.",
     "Кино / POV камера ВЫКЛ.",
     "시네마틱 / POV 카메라 꺼짐.",
     "シネマティック / POVカメラ OFF。",
     "电影 / POV镜头已关闭。",
     "電影 / POV鏡頭已關閉。"},
    /* MsgCineNextShot */
    {"Cinematic Cut: %s",
     "Plan Ciné : %s",
     "Kino-Schnitt: %s",
     "Inquadratura: %s",
     "Plano Cine: %s",
     "Ângulo Cine: %s",
     "Ujęcie Kinowe: %s",
     "Ракурс кинокамеры: %s",
     "시네마틱 컷: %s",
     "シネマティックカット: %s",
     "电影镜头切换：%s",
     "電影鏡頭切換：%s"},
    /* SetVsuMode */
    {"Staged Undressing (VSU)",
     "Déshabillage par Étapes (VSU)",
     "Stufenweises Ausziehen (VSU)",
     "Svestizione a Fasi (VSU)",
     "Desvestido Progresivo (VSU)",
     "Despir por Etapas (VSU)",
     "Stopniowe Rozbieranie (VSU)",
     "Пошаговое раздевание (VSU)",
     "단계별 탈의 (VSU)",
     "段階的脱衣 (VSU)",
     "分阶段脱衣 (VSU)",
     "分階段脫衣 (VSU)"},
    /* SetUndressAnim */
    {"VSU Step Cadence",
     "Cadence des Étapes VSU",
     "VSU-Stufen-Rhythmus",
     "Ritmo Fasi VSU",
     "Ritmo de Pasos VSU",
     "Cadência das Etapas VSU",
     "Tempo Etapów VSU",
     "Плавный ритм раздевания",
     "VSU 단계 간격",
     "VSU ステップ間隔",
     "分阶段脱衣节奏",
     "分階段脫衣節奏"},
    /* VsuOff */
    {"Off (Classic)",
     "Désactivé (Classique)",
     "Aus (Klassisch)",
     "Off (Classico)",
     "Desactivado (Clásico)",
     "Desligado (Clássico)",
     "Wył. (Klasyczny)",
     "Выкл (Классика)",
     "끔 (클래식)",
     "オフ (従来)",
     "关闭 (经典)",
     "關閉 (經典)"},
    /* VsuStaged */
    {"Staged (3 Layers)",
     "Par Étapes (3 Couches)",
     "Stufenweise (3 Ebenen)",
     "A Fasi (3 Strati)",
     "Progresivo (3 Capas)",
     "Por Etapas (3 Camadas)",
     "Stopniowo (3 Warstwy)",
     "По слоям (3 этапа)",
     "단계별 (3단계)",
     "段階的 (3段階)",
     "分阶段 (3层)",
     "分階段 (3層)"},
    /* VsuBottomOnly */
    {"Bottom Only (Quickie)",
     "Bas Seulement (Rapide)",
     "Nur Untenrum (Quickie)",
     "Solo Parte Bassa",
     "Solo Parte Inferior",
     "Apenas Parte de Baixo",
     "Tylko Dół (Szybki)",
     "Только низ (Quickie)",
     "하의만 탈의 (퀵)",
     "ボトムのみ (クイック)",
     "仅脱下装 (快速)",
     "僅脫下裝 (快速)"},
    /* SetCumEffects */
    {"Climax Particle Jets (OCum)",
     "Jets de Particules (OCum)",
     "Höhepunkt-Partikel (OCum)",
     "Effetti Particelle (OCum)",
     "Efectos de Partículas (OCum)",
     "Efeitos de Partículas (OCum)",
     "Efekty Cząsteczek (OCum)",
     "Эффекты частиц оргазма (OCum)",
     "절정 파티클 효과 (OCum)",
     "絶頂パーティクル効果 (OCum)",
     "高潮粒子喷射 (OCum)",
     "高潮粒子噴射 (OCum)"},
    /* SetCumDecals */
    {"Body & Floor Stains (OCum)",
     "Traces Corps & Sol (OCum)",
     "Körper- & Bodenspuren (OCum)",
     "Segni Corpo & Suolo (OCum)",
     "Marcas Cuerpo y Suelo (OCum)",
     "Marcas Corpo e Chão (OCum)",
     "Ślady na Ciele i Podłodze",
     "Следы на теле и полу (OCum)",
     "신체 및 바닥 흔적 (OCum)",
     "体・床の跡 (OCum)",
     "身体与地面痕迹 (OCum)",
     "身體與地面痕跡 (OCum)"},
    /* SetCumStrength */
    {"OCum Intensity",
     "Intensité OCum",
     "OCum-Stärke",
     "Intensità OCum",
     "Intensidad OCum",
     "Intensidade OCum",
     "Siła OCum",
     "Интенсивность OCum",
     "OCum 강도",
     "OCum 強度",
     "OCum 强度",
     "OCum 強度"},
    /* SetCumDuration */
    {"OCum Drying Duration",
     "Durée de Séchage OCum",
     "OCum-Trocknungsdauer",
     "Durata Asciugatura OCum",
     "Duración de Secado OCum",
     "Duração de Secagem OCum",
     "Czas Wysychania OCum",
     "Время высыхания следов",
     "OCum 유지 시간",
     "OCum 持続時間",
     "OCum 干燥时间",
     "OCum 乾燥時間"},
    /* SetSweat */
    {"Dynamic Skin Sweat (OSweat)",
     "Sueur Dynamique (OSweat)",
     "Dynamischer Schweiß (OSweat)",
     "Sudore Dinamico (OSweat)",
     "Sudor Dinámico (OSweat)",
     "Suor Dinâmico (OSweat)",
     "Dynamiczny Pot (OSweat)",
     "Динамический пот и блеск кожи",
     "동적 피부 땀 효과 (OSweat)",
     "動的スキン発汗 (OSweat)",
     "动态皮肤汗湿 (OSweat)",
     "動態皮膚汗濕 (OSweat)"},
    /* SetSweatStrength */
    {"Sweat & Wetness Strength",
     "Intensité Sueur & Humidité",
     "Schweiß- & Nässestärke",
     "Intensità Sudore",
     "Intensidad de Sudor",
     "Intensidade do Suor",
     "Siła Potu i Połysku",
     "Сила пота и влажности",
     "땀 및 윤기 강도",
     "発汗・濡れ強度",
     "汗湿光泽强度",
     "汗濕光澤強度"},
    /* SetBlush */
    {"Dynamic Facial Blush (OBlush)",
     "Rougeur du Visage (OBlush)",
     "Dynamisches Erröten (OBlush)",
     "Rossore Facciale (OBlush)",
     "Rubor Facial Dinámico (OBlush)",
     "Rubor Facial Dinâmico (OBlush)",
     "Dynamiczny Rumieniec (OBlush)",
     "Динамический румянец (OBlush)",
     "동적 얼굴 홍조 (OBlush)",
     "動的頬の紅潮 (OBlush)",
     "动态面部红晕 (OBlush)",
     "動態面部紅暈 (OBlush)"},
    /* SetBlushStrength */
    {"Facial Blush Strength",
     "Intensité de la Rougeur",
     "Errötungsstärke",
     "Intensità Rossore",
     "Intensidad del Rubor",
     "Intensidade do Rubor",
     "Siła Rumieńca",
     "Сила румянца лица",
     "얼굴 홍조 강도",
     "頬の紅潮強度",
     "面部红晕强度",
     "面部紅暈強度"},
    /* SetInflation */
    {"Belly Morph Inflation (OInflation)",
     "Gonflement du Ventre (OInflation)",
     "Bauch-Morphing (OInflation)",
     "Morphing Addome (OInflation)",
     "Inflación Abdominal (OInflation)",
     "Inflação Abdominal (OInflation)",
     "Morfing Brzucha (OInflation)",
     "Морфинг живота (OInflation)",
     "복부 팽창 모핑 (OInflation)",
     "腹部モーフ膨張 (OInflation)",
     "腹部膨胀变形 (OInflation)",
     "腹部膨脹變形 (OInflation)"},
    /* SetInflationStrength */
    {"Belly Inflation Strength",
     "Force de Gonflement",
     "Bauch-Morph-Stärke",
     "Intensità Inflazione",
     "Intensidad de Inflación",
     "Intensidade da Inflação",
     "Siła Morfingu Brzucha",
     "Сила морфинга живота",
     "복부 팽창 강도",
     "腹部膨張強度",
     "腹部膨胀强度",
     "腹部膨脹強度"},
    /* SetInflationDuration */
    {"Belly Deflation Duration",
     "Durée de Dégonflement",
     "Abklingdauer Bauch-Morph",
     "Durata Rientro Addome",
     "Duración de Desinflado",
     "Duração de Desinchar",
     "Czas Powrotu Brzucha",
     "Время спада морфинга живота",
     "복부 복원 시간",
     "腹部復元時間",
     "腹部恢复时间",
     "腹部恢復時間"},
    /* SceneCleanActors */
    {"Clean / Wash Actors",
     "Nettoyer / Laver les Acteurs",
     "Akteure Reinigen / Waschen",
     "Pulisci / Lava Attori",
     "Limpiar / Lavar Actores",
     "Limpar / Lavar Atores",
     "Umyj / Oczyść Postacie",
     "Очистить / помыть актёров",
     "배우 씻기 / 정리",
     "キャラクターを洗浄",
     "清洁 / 清洗角色",
     "清潔 / 清洗角色"},
    /* MsgActorsCleaned */
    {"Actors cleaned (stains, sweat, blush & belly reset).",
     "Acteurs nettoyés (traces, sueur, rougeur et ventre réinitialisés).",
     "Akteure gereinigt (Spuren, Schweiß, Erröten & Bauch zurückgesetzt).",
     "Attori puliti (segni, sudore, rossore e addome ripristinati).",
     "Actores limpiados (marcas, sudor, rubor y abdomen reiniciados).",
     "Atores limpos (marcas, suor, rubor e abdômen redefinidos).",
     "Postacie oczyszczone (ślady, pot, rumieniec i brzuch zresetowane).",
     "Актёры очищены (следы, пот, румянец и живот сброшены).",
     "배우가 깨끗이 씻겨졌습니다.",
     "キャラクターを洗浄しました。",
     "角色已清洁（痕迹、汗湿、红晕与腹部已重置）。",
     "角色已清潔（痕跡、汗濕、紅暈與腹部已重置）。"},
    /* MsgWaterWashed */
    {"Water washed away body stains.",
     "L'eau a lavé les traces corporelles.",
     "Wasser hat Körperspuren abgewaschen.",
     "L'acqua ha lavato via i segni.",
     "El agua lavó las marcas corporales.",
     "A água lavou as marcas corporais.",
     "Woda zmyła ślady z ciała.",
     "Вода смыла следы с тела.",
     "물에 들어가 몸의 흔적이 씻겼습니다.",
     "水に入って体の跡が洗い流されました。",
     "进入水中已冲净身体痕迹。",
     "進入水中已沖淨身體痕跡。"},
};

static_assert(sizeof(kTable) / sizeof(kTable[0]) == kStrCount, "kTable row count mismatch");

// Primary O(1) lookup
inline const char* tr(Str id) {
    const size_t sIdx = static_cast<size_t>(id);
    if (sIdx >= kStrCount) return "";
    const size_t lIdx = static_cast<size_t>(getLang());
    const char* res = kTable[sIdx][lIdx < kLangCount ? lIdx : 0u];
    return (res && *res) ? res : kTable[sIdx][0u];
}

// Formats the Language setting value for SETTINGS_MENU (e.g. "◄ Auto (Русский) ►" or "◄ English ►")
inline void formatLanguageSettingValue(const char* cfgCode, char* outBuf, size_t outSize) {
    if (!outBuf || outSize == 0) return;
    const int opt = configCodeToOptionIndex(cfgCode);
    if (opt == 0) {
        std::snprintf(outBuf, outSize, "◄ %s (%s) ►",
                      tr(Str::LangAuto), langNativeName(getDetectedLang()));
    } else {
        std::snprintf(outBuf, outSize, "◄ %s ►",
                      langNativeName(static_cast<Lang>(opt - 1)));
    }
}

// Translates canonical furniture type ("bed", "bench", "chair", "table", "wall") to active language.
// Returns raw unchanged if unknown, or "" if empty/"none"/"ground".
inline const char* translateFurnitureType(const char* rawType) {
    if (!rawType || !*rawType) return "";
    if (_stricmp(rawType, "none") == 0 || _stricmp(rawType, "ground") == 0) return "";
    if (_stricmp(rawType, "bed") == 0 || _stricmp(rawType, "doublebed") == 0 ||
        _stricmp(rawType, "singlebed") == 0 || _stricmp(rawType, "bedroll") == 0) {
        return tr(Str::FurnBed);
    }
    if (_stricmp(rawType, "bench") == 0) return tr(Str::FurnBench);
    if (_stricmp(rawType, "chair") == 0) return tr(Str::FurnChair);
    if (_stricmp(rawType, "table") == 0 || _stricmp(rawType, "alchemytable") == 0 ||
        _stricmp(rawType, "enchantingtable") == 0) {
        return tr(Str::FurnTable);
    }
    if (_stricmp(rawType, "wall") == 0) return tr(Str::FurnWall);
    return rawType;
}

// Translates common English scene navigation transition labels (case-insensitive, trimmed).
// Returns `raw` unchanged for unique / custom scene descriptions.
inline const char* translateNavLabel(const char* raw) {
    if (!raw || !*raw) return raw ? raw : "";

    // Trim leading/trailing ASCII whitespace into a small stack buffer (zero heap allocs)
    const char* s = raw;
    while (*s && std::isspace(static_cast<unsigned char>(*s))) ++s;
    const char* e = s + std::strlen(s);
    while (e > s && std::isspace(static_cast<unsigned char>(*(e - 1)))) --e;
    const size_t len = static_cast<size_t>(e - s);
    if (len == 0 || len >= 40) return raw;

    char low[40];
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        low[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : static_cast<char>(c);
    }
    low[len] = '\0';

    struct NavMapEntry {
        const char* key;
        Str         strId;
    };
    static constexpr NavMapEntry kNavMap[] = {
        {"return",          Str::NavReturn},
        {"return...",       Str::NavReturn},
        {"back",            Str::NavBack},
        {"go back",         Str::NavBack},
        {"next",            Str::NavNext},
        {"next(climax)",    Str::NavNextClimax},
        {"next (climax)",   Str::NavNextClimax},
        {"switch bed side", Str::NavSwitchBedSide},
        {"exit",            Str::NavExit},
        {"continue",        Str::NavContinue},
        {"keep going",      Str::NavContinue},
        {"finish",          Str::NavFinish},
        {"stop",            Str::NavStop},
        {"undress",         Str::NavUndress},
        {"climax",          Str::NavClimax},
        {"pullout",         Str::NavPullout},
        {"pull out",        Str::NavPullout},
        {"idle",            Str::NavIdle},
        {"regular",         Str::NavRegular},
        {"stand up",        Str::NavStandUp},
        {"sit down",        Str::NavSitDown},
        {"lie down",        Str::NavLieDown},
        {"turn around",     Str::NavTurnAround},
        {"switch positions",Str::NavSwitchPos},
        {"approach",        Str::NavApproach},
        {"undressing menu", Str::NavUndressingMenu},
        {"bathing menu",    Str::NavBathingMenu},
    };

    for (const NavMapEntry& entry : kNavMap) {
        if (std::strcmp(low, entry.key) == 0) {
            return tr(entry.strId);
        }
    }
    return raw;
}

// Plain-language 1-line explanation for the currently highlighted setting in SETTINGS_MENU.
inline const char* settingDesc(Str id) {
    const bool ru = (getLang() == Lang::RU);
    switch (id) {
        case Str::SetContactIK:
            return ru ? "Подтягивает кисти и пальцы к телу партнёра, чтобы руки не висели в воздухе."
                      : "Pulls hands and fingers onto the partner's body so they don't float.";
        case Str::SetHeadIK:
            return ru ? "Плавно доворачивает голову и шею актёров в сторону партнёра."
                      : "Gently turns actors' head and neck toward their partner.";
        case Str::SetLegIK:
            return ru ? "Фиксирует ступни на полу в стоячих позах, убирая скольжение."
                      : "Plants feet onto the floor in standing poses to prevent sliding.";
        case Str::SetBodyPhysics:
            return ru ? "Реалистичная физика груди, ягодиц, живота и мошонки при движении."
                      : "Real-time breast, glute, belly, and scrotum physics during motion.";
        case Str::SetPPA:
            return ru ? "Плавная эрекция по возбуждению, инерция при толчках и пульсация на оргазме."
                      : "Arousal-driven erection, thrust inertia, and climax throbbing.";
        case Str::SetPPAStrength:
            return ru ? "Множитель амплитуды инерции и пульсации пениса (0 = выкл, 1 = норма)."
                      : "Multiplier for penis inertia and climax pulse strength (1.0 = normal).";
        case Str::SetBreathingSpasms:
            return ru ? "Живое движение груди/живота от дыхания и мелкая дрожь тела при оргазме."
                      : "Chest/belly breathing motion and subtle body tremors during climax.";
        case Str::SetHairBaldFix:
            return ru ? "Убирает просвечивание скальпа (лысину) у длинных волос при наклоне головы."
                      : "Prevents strand-hair scalp baldness when the head tilts back.";
        case Str::SetPenetrationAim:
            return ru ? "Автоматически выравнивает направление контакта и не даёт выходить через живот."
                      : "Aligns penetration aim automatically and blocks belly clipping.";
        case Str::SetAutoScaleActors:
            return ru ? "Подгоняет рост партнёров друг под друга, чтобы позы сходились точно."
                      : "Adjusts partner height so poses align cleanly.";
        case Str::SetMaxPartnerScale:
            return ru ? "Максимально допустимое изменение роста партнёра при авто-подгонке."
                      : "Maximum allowed partner height scaling during auto-alignment.";
        case Str::SetPartialUndress:
            return ru ? "Снимает только нужную для текущей позы одежду (верх или низ), а не всё сразу."
                      : "Removes only clothes needed for the current pose instead of everything.";
        case Str::SetApplyAnatomy:
            return ru ? "Включает соски и гениталии (BodyDetails) при раздевании и спавне."
                      : "Applies nipples and genitals (BodyDetails) when undressed.";
        case Str::SetExcDecayRate:
            return ru ? "Как быстро падает шкала возбуждения в паузах и спокойных позах."
                      : "How fast excitement drops during pauses or idle poses.";
        case Str::SetPostOrgasmExc:
            return ru ? "До какого процента опустится шкала возбуждения после оргазма."
                      : "Excitement percentage remaining after an orgasm finishes.";
        case Str::SetAutoClimaxAnims:
            return ru ? "Автоматически переключает на специальную анимацию кульминации при 100%."
                      : "Automatically switches to a climax animation at 100% excitement.";
        case Str::SetAfterglow:
            return ru ? "7.5 сек расслабленной мимики и спокойного дыхания сразу после оргазма."
                      : "7.5s of relaxed facial mood and soft breathing after climax.";
        case Str::SetClimaxAhegao:
            return ru ? "Закатывание глаз вверх и приоткрытый рот на пике оргазма."
                      : "Upward eye-roll and open-mouth expression at orgasm peak.";
        case Str::SetEdging:
            return ru ? "Останавливает шкалу на 96% без авто-оргазма; кончить вручную — клавишей [P]."
                      : "Holds excitement at 96% without auto-orgasm; press [P] for manual climax.";
        case Str::SetClimaxSlowMo:
            return ru ? "Плавное кинематографичное замедление анимации на пике оргазма."
                      : "Subtle cinematic animation slow-motion during climax peak.";
        case Str::SetAutoPullout:
            return ru ? "В авто-режиме сам переходит на финиш снаружи перед оргазмом."
                      : "In Auto-Mode, automatically switches to a pullout finish near climax.";
        case Str::SetAutoPulloutThresh:
            return ru ? "Процент возбуждения, на котором авто-режим запускает финиш снаружи."
                      : "Excitement percentage that triggers automatic pullout in Auto-Mode.";
        case Str::SetAutoForeplayThresh:
            return ru ? "Уровень возбуждения, после которого авто-режим переходит от прелюдии к сексу."
                      : "Excitement threshold where Auto-Mode moves from foreplay to sex.";
        case Str::SetStrokeFoley:
            return ru ? "Синхронные звуки ритма и шлепков кожи в такт анимации."
                      : "Rhythm-synced skin contact and slap sound effects.";
        case Str::SetUseNativeMood:
            return ru ? "Использует встроенные игровые эмоции лица GTA поверх процедурной мимики."
                      : "Layers GTA's built-in facial moods underneath procedural expressions.";
        case Str::SetAutoEyeContact:
            return ru ? "Актёры сами смотрят друг другу в глаза (и в камеру в режиме POV)."
                      : "Actors automatically make eye contact (and look at you in POV).";
        case Str::SetFreeCamOrbit:
            return ru ? "Свободная камера крутится вокруг сцены вместо свободного полёта (Tab — перекл.)."
                      : "FreeCam orbits around the scene instead of free-fly (Tab toggles).";
        case Str::SetCineAutoStart:
            return ru ? "Сразу включает режим кинокамеры (Director) при старте сцены вместо POV."
                      : "Starts scenes directly in Cinematic Director mode instead of POV.";
        case Str::SetCineCutInterval:
            return ru ? "Через сколько секунд кинокамера сама меняет ракурс (вручную — Tab)."
                      : "Seconds between automatic Director shot cuts (manual cut: Tab).";
        case Str::SetCineClimaxFocus:
            return ru ? "Мгновенно переключает кинокамеру на крупный план лица в момент оргазма."
                      : "Cuts straight to a hero face close-up when orgasm triggers.";
        case Str::SetCineHandheld:
            return ru ? "Сила лёгкого живого покачивания камеры, как при съёмке с рук."
                      : "Strength of subtle organic handheld camera sway.";
        case Str::SetCineWallAvoid:
            return ru ? "Подтягивает кинокамеру ближе, чтобы она не проваливалась сквозь стены."
                      : "Pulls the cinematic camera inward to avoid clipping through walls.";
        case Str::SetVsuMode:
            return ru ? "Поэтапное снятие слоёв одежды (верхняя -> бельё -> нагота) или режим Quickie (только низ)."
                      : "Progressive clothing layers (Outerwear -> Underwear -> Nude) or Bottom-Only Quickie mode.";
        case Str::SetUndressAnim:
            return ru ? "Делает короткую паузу между снятием слоёв одежды вместо мгновенного переключения."
                      : "Spaces out VSU clothing layer removals smoothly instead of stripping all at once.";
        case Str::SetCumEffects:
            return ru ? "Направленные частицы в момент оргазма, синхронизированные с пульсацией PPA."
                      : "Directed particle bursts at climax synced to PPA throbbing pulses.";
        case Str::SetCumDecals:
            return ru ? "Контекстные следы на теле (лицо, грудь, живот, спина, бёдра) и полу; смываются в воде."
                      : "Context-aware body and floor stains; dry over time or wash off in water.";
        case Str::SetCumStrength:
            return ru ? "Интенсивность и масштаб эффектов и следов OCum (1.0x = норма)."
                      : "Scale and intensity multiplier for OCum particle jets and stains.";
        case Str::SetCumDuration:
            return ru ? "Через сколько секунд следы высыхают сами (в воде смываются сразу)."
                      : "Seconds before stains dry naturally (entering water washes them instantly).";
        case Str::SetSweat:
            return ru ? "Постепенный пот и влажный блеск кожи от возбуждения, темпа и усталости."
                      : "Progressive skin sweat and glossy wetness driven by excitement, tempo, and fatigue.";
        case Str::SetSweatStrength:
            return ru ? "Множитель скорости и силы появления пота и блеска кожи."
                      : "Multiplier for sweat buildup speed and wet specular sheen.";
        case Str::SetBlush:
            return ru ? "Живой румянец на щеках от возбуждения, усиливающийся на оргазме и в Afterglow."
                      : "Dynamic facial blush rising with arousal and peaking during climax & afterglow.";
        case Str::SetBlushStrength:
            return ru ? "Множитель насыщенности румянца лица."
                      : "Intensity multiplier for the dynamic facial blush overlay.";
        case Str::SetInflation:
            return ru ? "Плавное округление живота через нативные морфы CrExpressions при внутреннем финале."
                      : "Smooth native CrExpressions belly inflation on internal climaxes with gradual deflation.";
        case Str::SetInflationStrength:
            return ru ? "Амплитуда морфинга живота (складывается при повторных оргазмах)."
                      : "Amplitude of belly morph inflation (stacks gently across multiple climaxes).";
        case Str::SetInflationDuration:
            return ru ? "Время плавного возврата живота к исходной форме актёра после оргазма."
                      : "Seconds for belly inflation to deflate smoothly back to the actor's baseline.";
        default:
            return nullptr;
    }
}

}  // namespace ostim::i18n
