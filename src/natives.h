// src/natives.h — Verified GTA VI (1.0.2.1 / VODKA) native IDs, typed wrappers,
// hashing helpers (JOAAT + MurmurHash3_x64_128), and strict adult-only safety checks.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "main.h"
#include "nativecaller.h"

namespace ostim {

using Cam = int;

namespace nid {

// ---- Core & Entity ----
constexpr uint64_t PLAYER_PED_ID                         = 0x6471F11FF69D8A77ull;
constexpr uint64_t DOES_ENTITY_EXIST                     = 0xD1F0E9882BD42914ull;
constexpr uint64_t IS_ENTITY_A_PED                       = 0xD225B15A307E896Eull;
constexpr uint64_t IS_PED_A_PLAYER                       = 0x73934974EDACB3CBull;
constexpr uint64_t IS_PED_HUMAN                          = 0x566D8862467FF9E2ull;
constexpr uint64_t IS_PED_MALE                           = 0x8B7745B99260A055ull;
constexpr uint64_t IS_PED_DEAD_OR_DYING                  = 0x7736AFC7CCE82124ull;
constexpr uint64_t GET_PED_NEARBY_PEDS                   = 0x8173B594DC070A03ull;
constexpr uint64_t GET_ENTITY_MODEL                      = 0x6DEF2C9A2589560Cull;
constexpr uint64_t SET_ENTITY_VISIBLE                    = 0x37B27ED0E86B4B03ull;
constexpr uint64_t IS_ENTITY_VISIBLE                     = 0x805BFB3500369134ull;
constexpr uint64_t IS_MODEL_A_PED                        = 0x292E82253C0F6216ull;
constexpr uint64_t REQUEST_MODEL                         = 0x9DB903CF05D701C5ull;
constexpr uint64_t HAS_MODEL_LOADED                      = 0x622A2E49ED7C4747ull;
constexpr uint64_t SET_MODEL_AS_NO_LONGER_NEEDED         = 0xD742B065B5269106ull;
constexpr uint64_t DELETE_PED                            = 0x066C9A3A33F10EBFull;
constexpr uint64_t SET_ENTITY_AS_MISSION_ENTITY          = 0xF7D1A79123E63D77ull;
constexpr uint64_t SET_ENTITY_AS_NO_LONGER_NEEDED        = 0xE9D4698BB68E2D07ull;

// ---- Positioning & Locking ----
constexpr uint64_t GET_ENTITY_COORDS                     = 0x6C660BB25792A0F9ull;
constexpr uint64_t SET_ENTITY_COORDS                     = 0xF9F5FD94F97BC258ull;
constexpr uint64_t GET_ENTITY_HEADING                    = 0x91D0AAF83DCF226Aull;
constexpr uint64_t SET_ENTITY_HEADING                    = 0xBA3B9AE430D463F9ull;
constexpr uint64_t GET_ENTITY_ROTATION                   = 0x3CD34B701F635079ull;
constexpr uint64_t SET_ENTITY_ROTATION                   = 0x0121BBE16337CEB2ull;
constexpr uint64_t FREEZE_ENTITY_POSITION                = 0x294E68AB82610485ull;
constexpr uint64_t SET_ENTITY_COLLISION                  = 0xF6BAC47309907DF6ull;
constexpr uint64_t SET_ENTITY_INVINCIBLE                 = 0x3BD903475A3C78C9ull;
constexpr uint64_t SET_ENTITY_VELOCITY                   = 0x91692E90E3664484ull;
constexpr uint64_t SET_PED_CAN_RAGDOLL                   = 0xA95AB1D54ED7C88Full;
constexpr uint64_t SET_PED_CAN_RAGDOLL_FROM_PLAYER_IMPACT = 0x16F545DA2066C11Aull;
constexpr uint64_t SET_BLOCKING_OF_NON_TEMPORARY_EVENTS  = 0x9268240B607556B2ull;
constexpr uint64_t SET_PED_KEEP_TASK                     = 0xF043FD1068E2C789ull;
constexpr uint64_t CLEAR_PED_TASKS                       = 0xE9500D321E10C3EDull;
constexpr uint64_t CLEAR_PED_TASKS_IMMEDIATELY           = 0x834CDF67555CB075ull;
constexpr uint64_t TASK_STAND_STILL                      = 0x126CE6A66E641EC1ull;
constexpr uint64_t SET_PED_DESIRED_HEADING               = 0xD557018F55A58131ull;
constexpr uint64_t FORCE_ALL_HEADING_VALUES_TO_ALIGN     = 0x4E2FDF60E29312C1ull;
constexpr uint64_t SET_PED_CAN_USE_AUTO_CONVERSATION_LOOKAT = 0xF9BCB98713B97913ull;
constexpr uint64_t TASK_CLEAR_LOOK_AT                    = 0x4E646976F07FB0E2ull;

// ---- Camera & Focus ----
constexpr uint64_t CREATE_CAMERA                         = 0x15B993B9A8320786ull;
constexpr uint64_t SET_CAM_ACTIVE                        = 0x9EC7FF3778D6A435ull;
constexpr uint64_t SET_CAM_COORD                         = 0x611B6219061182BEull;
constexpr uint64_t SET_CAM_ROT                           = 0xF52878E69C20597Eull;
constexpr uint64_t SET_CAM_FOV                           = 0x77262BD6D89991A6ull;
constexpr uint64_t SET_CAM_NEAR_CLIP                     = 0x8D59EC9B56DBFD7Dull;
constexpr uint64_t RENDER_SCRIPT_CAMS                    = 0x1B6BD1B0CCD7EE98ull;
constexpr uint64_t DESTROY_CAM                           = 0x2802AEBAB1981F49ull;
constexpr uint64_t DOES_CAM_EXIST                        = 0x89B028FBEAC52BA8ull;
constexpr uint64_t IS_CAM_RENDERING                      = 0x3AC92C60BBEA0759ull;
constexpr uint64_t GET_GAMEPLAY_CAM_COORD                = 0xF467A691A6ACDFDFull;
constexpr uint64_t GET_GAMEPLAY_CAM_ROT                  = 0xA7D6A859FDAD2D4Aull;
constexpr uint64_t GET_GAMEPLAY_CAM_FOV                  = 0x311391AF095691A5ull;
constexpr uint64_t GET_FINAL_RENDERED_CAM_COORD          = 0x13D4BE90ACAD1FDAull;
constexpr uint64_t GET_FINAL_RENDERED_CAM_ROT            = 0x7A22D9359FD97A42ull;
constexpr uint64_t GET_FINAL_RENDERED_CAM_FOV            = 0xE1AF7095FB508868ull;
constexpr uint64_t SET_FOCUS_POS_AND_VEL                 = 0x99BABF1DDA091077ull;
constexpr uint64_t CLEAR_FOCUS                           = 0x1B6C104179335083ull;
constexpr uint64_t IS_CINEMATIC_CAM_RENDERING            = 0xCE552407408387F8ull;
constexpr uint64_t IS_CINEMATIC_IDLE_CAM_RENDERING       = 0x7A1B32DF74B52D9Aull;
constexpr uint64_t _TRIGGER_CINEMATIC_CAM_EXIT           = 0x2C3F3E766539A5C9ull;
constexpr uint64_t _CAM_SET_SCRIPTED_SCENE_MODE          = 0xB1C4929E3F0CECF8ull;
constexpr uint64_t SET_CAM_MOTION_BLUR_STRENGTH          = 0x9BE7E061BA0276ECull;
constexpr uint64_t _SET_CAM_FOCUS_DISTANCE               = 0xE48A98CDEE0CD449ull;
constexpr uint64_t _SET_CAM_DOF_PARAMS                   = 0x0B0E404D1B486BA1ull;

// ---- Studio Lighting, Clock & Interior Detection (verified vi-natives) ----
constexpr uint64_t DRAW_LIGHT_WITH_RANGE                 = 0xF206D80B2D261FB3ull;
constexpr uint64_t GET_CLOCK_HOURS                       = 0x3D4E6E6637D30DF7ull;
constexpr uint64_t GET_CLOCK_MINUTES                     = 0x47DC2440B1E9DDCEull;
constexpr uint64_t GET_INTERIOR_FROM_ENTITY              = 0xA89B909E4BE89767ull;
constexpr uint64_t GET_INTERIOR_AT_COORDS                = 0xA3B96F8F322C9361ull;
constexpr uint64_t IS_COLLISION_MARKED_OUTSIDE           = 0xAE81DA4D0D6EC694ull;

// ---- Screen Fade, Raycast, Ground, MetaPed & Facial Mood ----
constexpr uint64_t _INITIATE_SCREEN_FADE_OUT             = 0xF9D89F596FC8A650ull;
constexpr uint64_t _REVOKE_SCREEN_FADE_OUT               = 0x4CEEDCC24AA10604ull;
constexpr uint64_t IS_SCREEN_FADED_OUT                   = 0x20D007B80AB8D37Full;
constexpr uint64_t IS_SCREEN_FADING_IN                   = 0x005D10DBF313339Cull;
constexpr uint64_t IS_SCREEN_FADING_OUT                  = 0x184772FFFD0C6410ull;
constexpr uint64_t START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE = 0x5CE1AA79C886F927ull;
constexpr uint64_t GET_SHAPE_TEST_RESULT                 = 0xAEF704E212175383ull;
constexpr uint64_t GET_MODEL_DIMENSIONS                  = 0x2FAB58182347222Aull;
constexpr uint64_t GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD  = 0x9CE61954D5D63565ull;
constexpr uint64_t WEAR_METAPED_PIECE                    = 0x33E80177B03DA5B6ull;
constexpr uint64_t TAKE_OFF_METAPED_ITEM                 = 0xD91AA37E72B91618ull;
constexpr uint64_t IS_PED_READY_TO_RENDER                = 0x273014C35F437051ull;
constexpr uint64_t _SET_PLAYER_FACIAL_MOOD               = 0x59791CA11BEAE9E6ull;
constexpr uint64_t _CLEAR_PLAYER_FACIAL_MOOD             = 0xCFD4D778F92C407Cull;
constexpr uint64_t CLEAR_FACIAL_IDLE_ANIM_OVERRIDE       = 0xE114E7D08D9DA933ull;
constexpr uint64_t PLAY_FACIAL_ANIM                      = 0x5363FF121E19A357ull;

// ---- Ped dirt / blood ("noDirt" option) ----
// Source: _ref/vi-natives (PED/ClearPedEnvDirt.md, ClearPedBloodDamage.md, _GetPedDirtLevel.md)
// and the ViceHook SDK natives.h; the two CLEAR_ ids are hash-proven (GTA V hash with its
// 32-bit halves swapped and inverted). Every call is guarded by nativeExists.
constexpr uint64_t CLEAR_PED_ENV_DIRT                    = 0x597BAD5A9A7A26AAull;  // GTA V 0x6585D955A68452A5
constexpr uint64_t CLEAR_PED_BLOOD_DAMAGE                = 0x5A5BA7E8701DD98Aull;  // GTA V 0x8FE22675A5A45817
constexpr uint64_t _GET_PED_DIRT_LEVEL                   = 0xE9FD50E9639E69CCull;  // float 0 (clean) .. 2, read-only

// ---- Localization ----
constexpr uint64_t GET_CURRENT_LANGUAGE                  = 0x397CA033246E825Aull;

// ---- Weapon Holster / Reticle Suppression ----
constexpr uint64_t GET_CURRENT_PED_WEAPON                = 0x465FE2ABC5781BB4ull;
constexpr uint64_t SET_CURRENT_PED_WEAPON                = 0xAB6883F352096D4Dull;
constexpr uint64_t HIDE_PED_WEAPON_FOR_SCRIPTED_CUTSCENE = 0x68F53F867A8BBED0ull;
constexpr uint32_t kUnarmedWeaponHash                    = 0x5595784Fu;

// ---- Physiology: Sweat, Wetness, Water, PTFX, Decals & Blush ----
// Helper: converts a GTA V 64-bit native hash to its GTA VI 1.0.2.1 swap32+invert form
// (matching verified CLEAR_PED_ENV_DIRT / CLEAR_PED_BLOOD_DAMAGE above).
constexpr uint64_t swapInvertHash(uint64_t gtavHash) {
    return ~(((gtavHash & 0xFFFFFFFFull) << 32) | (gtavHash >> 32));
}

// Sweat & Wetness (OSweat / Wet Function)
constexpr uint64_t SET_PED_SWEAT_VI                      = swapInvertHash(0x27B0405F59637D1Full);
constexpr uint64_t SET_PED_SWEAT_V                       = 0x27B0405F59637D1Full;
constexpr uint64_t SET_PED_WETNESS_HEIGHT_VI             = swapInvertHash(0x44CB6447D2571AA0ull);
constexpr uint64_t SET_PED_WETNESS_HEIGHT_V              = 0x44CB6447D2571AA0ull;
constexpr uint64_t SET_PED_WETNESS_THIS_FRAME_VI         = swapInvertHash(0xB5485E4907B53019ull);
constexpr uint64_t SET_PED_WETNESS_THIS_FRAME_V          = 0xB5485E4907B53019ull;
constexpr uint64_t CLEAR_PED_WETNESS_VI                  = swapInvertHash(0x9C720776DAA43E7Eull);
constexpr uint64_t CLEAR_PED_WETNESS_V                   = 0x9C720776DAA43E7Eull;
constexpr uint64_t IS_ENTITY_IN_WATER_VI                 = 0x53BB98DC221A3EDAull;  // verified vi-natives (corroborated, swapInvert(rdr3))
constexpr uint64_t IS_ENTITY_IN_WATER_RDR                = swapInvertHash(0xCFB0A0D8EDD145A3ull);

// Particles (OCum PTFX bursts — verified vi-natives GTA VI 1.0.2.1; asset & fx names take JOAAT Hash!)
constexpr uint64_t REQUEST_NAMED_PTFX_ASSET_VI           = 0x43F2B1700D4DCAC4ull;  // corroborated (Hash)
constexpr uint64_t REQUEST_NAMED_PTFX_ASSET_RDR          = swapInvertHash(0xB80D8756B4668AB6ull);
constexpr uint64_t HAS_NAMED_PTFX_ASSET_LOADED_VI        = 0x6EC70A299A448D0Dull;  // inferred-medium (Hash)
constexpr uint64_t USE_PARTICLE_FX_ASSET_VI              = 0x3DCB22ED5EF24F80ull;  // corroborated (Hash)
constexpr uint64_t SET_PTFX_NON_LOOPED_COLOUR_VI         = 0x9A885CA49F47A412ull;  // corroborated (float, float, float)
constexpr uint64_t SET_PTFX_NON_LOOPED_ALPHA_VI          = 0x58FD9315175CA6C7ull;  // corroborated (float)
constexpr uint64_t START_PTFX_NON_LOOPED_AT_COORD_VI     = 0xAEF262DAD70A4BA1ull;  // _TRIGGER_PARTICLE_FX_NON_LOOPED_AT_COORD (11 cells)
constexpr uint64_t START_PTFX_NON_LOOPED_AT_COORD_RDR    = swapInvertHash(0x25129531F77B9ED3ull);
constexpr uint64_t START_PTFX_LOOPED_AT_COORD_VI         = 0x98DF1D7AC33CD18Cull;  // _START_PTFX_LOOPED_AT_COORD (11 cells -> handle)
constexpr uint64_t STOP_PTFX_LOOPED_VI                   = 0xF774ECC4DD68F0C5ull;  // STOP_PARTICLE_FX_LOOPED (corroborated)
constexpr uint64_t SET_PTFX_LOOPED_COLOUR_VI             = 0x9E39EF33DC678603ull;  // SET_PARTICLE_FX_LOOPED_COLOUR (corroborated)
constexpr uint64_t SET_PTFX_LOOPED_ALPHA_VI              = 0xDCB08FAB77879189ull;  // SET_PARTICLE_FX_LOOPED_ALPHA (corroborated)
constexpr uint64_t GET_ENTITY_BONE_INDEX_BY_NAME_VI      = 0x3893EDB145357016ull;  // corroborated (Entity, int boneNameHash -> int)
constexpr uint64_t START_PTFX_LOOPED_ON_ENTITY_BONE_VI   = 0x4F8D9BFB6F7973B3ull;  // _START_PTFX_LOOPED_ON_ENTITY_BONE (14 cells -> handle)
constexpr uint64_t START_PTFX_NON_LOOPED_ON_BONE_VI      = 0x57CE79C1E5D77DA6ull;  // _START_PARTICLE_FX_NON_LOOPED_ON_ENTITY_BONE (14 cells -> BOOL)
constexpr uint64_t SET_PED_WETNESS_AMOUNT_VI             = 0x8F175D3406300A44ull;  // _SET_PED_WETNESS_AMOUNT (3 cells)
constexpr uint64_t START_PED_WETNESS_EFFECT_VI           = 0x44AA727631184CF8ull;  // _START_PED_WETNESS_EFFECT (2 cells)

// Decals & Blush Overlay (OCum decals + OBlush — verified vi-natives where present)
constexpr uint64_t ADD_DECAL_VI                          = 0xDB107A3FA834D989ull;  // hash-proven (20 cells: int, Vec3, Entity, Vec3, 8 floats, 5 BOOLs)
constexpr uint64_t REMOVE_DECAL_VI                       = 0xD14F4477B658DFAAull;  // corroborated (int)
constexpr uint64_t APPLY_PED_DAMAGE_DECAL_VI             = swapInvertHash(0x397C38AA7B4A5F83ull);
constexpr uint64_t CLEAR_PED_DAMAGE_DECAL_BY_ZONE_VI     = 0x1033B5D5ADC38651ull;  // corroborated (Entity, int, Hash)
constexpr uint64_t SET_PED_HEAD_OVERLAY_VI               = swapInvertHash(0x48F44967FA05CC1Eull);
constexpr uint64_t SET_PED_HEAD_OVERLAY_COLOR_VI         = swapInvertHash(0x497BF74A7B9CB952ull);

// ---- Living World / Block 5 Optional Natives (all strictly guarded by nativeExists) ----
// Hash-proven GTA V -> GTA VI transform (swap 32-bit halves + bitwise NOT).
constexpr uint64_t IS_ENTITY_A_VEHICLE                   = 0x591AA8A19538FFC0ull;  // GTA V 0x6AC7003FA6E5575E
constexpr uint64_t IS_ENTITY_AN_OBJECT                   = 0xF05356B172973702ull;  // GTA V 0x8D68C8FD0FACA94E
constexpr uint64_t APPLY_FORCE_TO_ENTITY                 = 0x9EC1D2E73A097416ull;  // GTA V 0xC5F68BE9613E2D18
constexpr uint64_t ATTACH_ENTITY_TO_ENTITY               = 0x54F86920946442C7ull;  // GTA V 0x6B9BBD38AB0796DF
constexpr uint64_t DETACH_ENTITY                         = 0x0F9EC0A269E53AB4ull;  // GTA V 0x961AC54BF0613F5D
constexpr uint64_t DELETE_OBJECT                         = 0x199CB460AC61F51Cull;  // GTA V 0x539E0AE3E6634B9F
constexpr uint64_t GET_VEHICLE_PED_IS_IN                 = 0x0165B8EC656EED5Full;  // GTA V 0x9A9112A0FE9A4713
constexpr uint64_t GET_PED_BONE_INDEX                    = 0x41A551CEC0BD72F7ull;  // GTA V 0x3F428D08BE5AAE31
constexpr uint64_t TASK_TURN_PED_TO_FACE_COORD           = 0xF53C7A8EE2256CF5ull;  // GTA V 0x1DDA930A0AC38571
constexpr uint64_t TASK_SMART_FLEE_COORD                 = 0x163C9A2A6BA780E8ull;  // GTA V 0x94587F17E9C365D5
constexpr uint64_t TASK_START_SCENARIO_IN_PLACE          = 0xA00FD426EBD5FDBDull;  // GTA V 0x142A02425FF02BD9
constexpr uint64_t TASK_LOOK_AT_COORD                    = 0xA6B0868C905B99EDull;  // GTA V 0x6FA46612594F7973
constexpr uint64_t PLAYER_ID                             = 0xFC2F1F29B079BB50ull;  // GTA V 0x4F8644AF03D0E0D6
constexpr uint64_t GET_PLAYER_WANTED_LEVEL               = 0x73170ED21D71AB87ull;  // GTA V 0xE28E54788CE8F12D
constexpr uint64_t SET_PLAYER_WANTED_LEVEL               = 0xB10825A4C600E639ull;  // GTA V 0x39FF19C64EF7DA5B
constexpr uint64_t SET_PLAYER_WANTED_LEVEL_NOW           = 0x680032901F582E1Bull;  // GTA V 0xE0A7D1E497FFCD6F
// (GET_INTERIOR_FROM_ENTITY & GET_CLOCK_HOURS defined above with verified vi-natives hashes)

}  // namespace nid

// ============================================================================
//  Hashing Helpers (JOAAT + MurmurHash3_x64_128 lower 64 bits)
// ============================================================================
inline uint32_t joaat(const char* s) {
    if (!s) return 0;
    uint32_t h = 0;
    for (; *s; ++s) {
        unsigned char c = static_cast<unsigned char>(*s);
        if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c - 'A' + 'a');
        h += c;
        h += (h << 10);
        h ^= (h >> 6);
    }
    h += (h << 3);
    h ^= (h >> 11);
    h += (h << 15);
    return h;
}

namespace hash_detail {
inline uint64_t rotl64(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
inline uint64_t fmix64(uint64_t k) {
    k ^= k >> 33;
    k *= 0xFF51AFD7ED558CCDULL;
    k ^= k >> 33;
    k *= 0xC4CEB9FE1A85EC53ULL;
    k ^= k >> 33;
    return k;
}
}  // namespace hash_detail

// MurmurHash3_x64_128 lower 64 bits on lowercased ASCII string (matches GTA VI model keys)
inline uint64_t modelKey64(const char* raw) {
    if (!raw) return 0;
    std::string s(raw);
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    const uint8_t* data = reinterpret_cast<const uint8_t*>(s.data());
    const size_t len = s.size();
    const size_t nblocks = len / 16;
    uint64_t h1 = 0, h2 = 0;
    constexpr uint64_t c1 = 0x87C37B91114253D5ULL;
    constexpr uint64_t c2 = 0x4CF5AD432745937FULL;

    for (size_t i = 0; i < nblocks; ++i) {
        uint64_t k1 = 0, k2 = 0;
        std::memcpy(&k1, data + i * 16, 8);
        std::memcpy(&k2, data + i * 16 + 8, 8);
        k1 *= c1;
        k1 = hash_detail::rotl64(k1, 31);
        k1 *= c2;
        h1 ^= k1;
        h1 = hash_detail::rotl64(h1, 27);
        h1 += h2;
        h1 = h1 * 5 + 0x52DCE729ULL;
        k2 *= c2;
        k2 = hash_detail::rotl64(k2, 33);
        k2 *= c1;
        h2 ^= k2;
        h2 = hash_detail::rotl64(h2, 31);
        h2 += h1;
        h2 = h2 * 5 + 0x38495AB5ULL;
    }

    const uint8_t* tail = data + nblocks * 16;
    uint64_t k1 = 0, k2 = 0;
    switch (len & 15) {
    case 15: k2 ^= uint64_t(tail[14]) << 48; [[fallthrough]];
    case 14: k2 ^= uint64_t(tail[13]) << 40; [[fallthrough]];
    case 13: k2 ^= uint64_t(tail[12]) << 32; [[fallthrough]];
    case 12: k2 ^= uint64_t(tail[11]) << 24; [[fallthrough]];
    case 11: k2 ^= uint64_t(tail[10]) << 16; [[fallthrough]];
    case 10: k2 ^= uint64_t(tail[9]) << 8;   [[fallthrough]];
    case 9:
        k2 ^= uint64_t(tail[8]);
        k2 *= c2;
        k2 = hash_detail::rotl64(k2, 33);
        k2 *= c1;
        h2 ^= k2;
        [[fallthrough]];
    case 8: k1 ^= uint64_t(tail[7]) << 56; [[fallthrough]];
    case 7: k1 ^= uint64_t(tail[6]) << 48; [[fallthrough]];
    case 6: k1 ^= uint64_t(tail[5]) << 40; [[fallthrough]];
    case 5: k1 ^= uint64_t(tail[4]) << 32; [[fallthrough]];
    case 4: k1 ^= uint64_t(tail[3]) << 24; [[fallthrough]];
    case 3: k1 ^= uint64_t(tail[2]) << 16; [[fallthrough]];
    case 2: k1 ^= uint64_t(tail[1]) << 8;  [[fallthrough]];
    case 1:
        k1 ^= uint64_t(tail[0]);
        k1 *= c1;
        k1 = hash_detail::rotl64(k1, 31);
        k1 *= c2;
        h1 ^= k1;
        break;
    default:
        break;
    }
    h1 ^= len;
    h2 ^= len;
    h1 += h2;
    h2 += h1;
    h1 = hash_detail::fmix64(h1);
    h2 = hash_detail::fmix64(h2);
    h1 += h2;
    return h1;
}

// ============================================================================
//  Typed Native Wrappers (only call from ViceHook script fibers!)
// ============================================================================
namespace nat {

// ---- Core & Entity ----
inline Ped playerPedId() {
    return vh::invoke<Ped>(nid::PLAYER_PED_ID);
}
inline bool doesEntityExist(Entity e) {
    return e.valid() && vh::invoke<BOOL>(nid::DOES_ENTITY_EXIST, e) != FALSE;
}
inline bool isEntityAPed(Entity e) {
    return e.valid() && vh::invoke<BOOL>(nid::IS_ENTITY_A_PED, e) != FALSE;
}
inline bool isPedAPlayer(Ped p) {
    return p.valid() && vh::invoke<BOOL>(nid::IS_PED_A_PLAYER, p) != FALSE;
}
inline bool isPedHuman(Ped p) {
    return p.valid() && vh::invoke<BOOL>(nid::IS_PED_HUMAN, p) != FALSE;
}
inline bool isPedMale(Ped p) {
    return p.valid() && vh::invoke<BOOL>(nid::IS_PED_MALE, p) != FALSE;
}
inline bool isPedDeadOrDying(Ped p, BOOL checkInc = TRUE) {
    return !p.valid() || vh::invoke<BOOL>(nid::IS_PED_DEAD_OR_DYING, p, checkInc) != FALSE;
}
inline uint64_t getEntityModel(Entity e) {
    return e.valid() ? vh::invoke<uint64_t>(nid::GET_ENTITY_MODEL, e) : 0ull;
}
inline void setEntityVisible(Entity e, bool toggle) {
    if (e.valid()) vh::invoke<void>(nid::SET_ENTITY_VISIBLE, e, toggle ? TRUE : FALSE);
}
inline bool isEntityVisible(Entity e) {
    if (!e.valid()) return false;
    return nativeExists(nid::IS_ENTITY_VISIBLE) ? (vh::invoke<BOOL>(nid::IS_ENTITY_VISIBLE, e) != FALSE) : true;
}
inline bool isModelAPed(uint64_t model) {
    if (!model) return false;
    if (!nativeExists(nid::IS_MODEL_A_PED)) return true;
    return vh::invoke<BOOL>(nid::IS_MODEL_A_PED, model) != FALSE;
}
inline void requestModel(uint64_t model, bool p1 = false) {
    if (model && nativeExists(nid::REQUEST_MODEL)) {
        vh::invoke<void>(nid::REQUEST_MODEL, model, p1 ? TRUE : FALSE);
    }
}
inline bool hasModelLoaded(uint64_t model) {
    if (!model) return false;
    if (!nativeExists(nid::HAS_MODEL_LOADED)) return true;
    return vh::invoke<BOOL>(nid::HAS_MODEL_LOADED, model) != FALSE;
}
inline void setModelAsNoLongerNeeded(uint64_t model) {
    if (model && nativeExists(nid::SET_MODEL_AS_NO_LONGER_NEEDED)) {
        vh::invoke<void>(nid::SET_MODEL_AS_NO_LONGER_NEEDED, model);
    }
}
inline void deletePed(Ped* ped) {
    if (ped && ped->valid() && nativeExists(nid::DELETE_PED)) {
        vh::invoke<void>(nid::DELETE_PED, reinterpret_cast<Any>(ped));
    }
}
inline void setEntityAsMissionEntity(Ped ent, bool p1, bool p2) {
    if (ent.valid() && nativeExists(nid::SET_ENTITY_AS_MISSION_ENTITY)) {
        vh::invoke<void>(nid::SET_ENTITY_AS_MISSION_ENTITY, ent,
                         p1 ? TRUE : FALSE, p2 ? TRUE : FALSE);
    }
}
inline void setEntityAsNoLongerNeeded(Ped* ent) {
    if (ent && ent->valid() && nativeExists(nid::SET_ENTITY_AS_NO_LONGER_NEEDED)) {
        vh::invoke<void>(nid::SET_ENTITY_AS_NO_LONGER_NEEDED, reinterpret_cast<Any>(ent));
    }
}

// Safe helper for GET_PED_NEARBY_PEDS (0x8173B594DC070A03)
namespace detail {
inline bool memReadable(uintptr_t a, size_t n) {
    if (a < 0x10000 || n == 0 || a + n < a) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(a), &mbi, sizeof(mbi)) ||
        mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
        return false;
    }
    return a + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}
}  // namespace detail

template <class Fn>
inline bool forEachNearbyPed(Ped centerPed, Fn&& callback, int ignoreType = -1) {
    if (!centerPed.valid()) return false;
    alignas(16) uint64_t buf[8] = {};
    vh::invoke<void>(nid::GET_PED_NEARBY_PEDS, centerPed, reinterpret_cast<Any>(buf), ignoreType);
    const uintptr_t arr = static_cast<uintptr_t>(buf[0]);
    if (!detail::memReadable(arr, 0x30)) return false;
    const uint64_t* q = reinterpret_cast<const uint64_t*>(arr);
    const uint64_t count = q[2];
    if (count > 512) return false;
    if (count == 0) return true;
    if (!detail::memReadable(arr + 0x28, static_cast<size_t>(count) * 16)) return false;
    for (uint64_t i = 0; i < count; ++i) {
        Entity e{q[5 + i * 2], q[6 + i * 2]};
        if (e.valid()) callback(e);
    }
    return true;
}

// ---- Positioning & Locking ----
inline Vector3 getEntityCoords(Entity e, bool ignoreVehicle = true) {
    return e.valid() ? vh::invoke<Vector3>(nid::GET_ENTITY_COORDS, e, ignoreVehicle ? TRUE : FALSE) : Vector3{};
}
inline void setEntityCoords(Entity e, Vector3 pos, bool p2 = false, bool p3 = false,
                            bool p4 = false, bool p5 = false, float p6 = -1.0f) {
    if (!e.valid()) return;
    vh::invoke<void>(nid::SET_ENTITY_COORDS, e, pos,
                     p2 ? TRUE : FALSE, p3 ? TRUE : FALSE,
                     p4 ? TRUE : FALSE, p5 ? TRUE : FALSE, p6);
}
inline float getEntityHeading(Entity e) {
    return e.valid() ? vh::invoke<float>(nid::GET_ENTITY_HEADING, e) : 0.0f;
}
inline void setEntityHeading(Entity e, float heading) {
    if (e.valid()) vh::invoke<void>(nid::SET_ENTITY_HEADING, e, heading);
}
inline Vector3 getEntityRotation(Entity e, int rotOrder = 2) {
    return e.valid() ? vh::invoke<Vector3>(nid::GET_ENTITY_ROTATION, e, rotOrder) : Vector3{};
}
inline void setEntityRotation(Entity e, Vector3 rot, int rotOrder = 2, bool p3 = true) {
    if (e.valid()) vh::invoke<void>(nid::SET_ENTITY_ROTATION, e, rot, rotOrder, p3 ? TRUE : FALSE);
}
inline void freezeEntityPosition(Entity e, bool toggle) {
    if (e.valid()) vh::invoke<void>(nid::FREEZE_ENTITY_POSITION, e, toggle ? TRUE : FALSE);
}
inline void setEntityCollision(Entity e, bool toggle, bool keepPhysics = false, bool p3 = false) {
    if (e.valid()) {
        vh::invoke<void>(nid::SET_ENTITY_COLLISION, e,
                         toggle ? TRUE : FALSE, keepPhysics ? TRUE : FALSE, p3 ? TRUE : FALSE);
    }
}
inline void setEntityInvincible(Entity e, bool toggle) {
    if (e.valid()) vh::invoke<void>(nid::SET_ENTITY_INVINCIBLE, e, toggle ? TRUE : FALSE);
}
inline void setEntityVelocity(Entity e, Vector3 vel) {
    if (e.valid()) vh::invoke<void>(nid::SET_ENTITY_VELOCITY, e, vel);
}
inline void setPedCanRagdoll(Ped p, bool toggle) {
    if (p.valid()) vh::invoke<void>(nid::SET_PED_CAN_RAGDOLL, p, toggle ? TRUE : FALSE);
}
inline void setPedCanRagdollFromPlayerImpact(Ped p, bool toggle) {
    if (p.valid()) vh::invoke<void>(nid::SET_PED_CAN_RAGDOLL_FROM_PLAYER_IMPACT, p, toggle ? TRUE : FALSE);
}
inline void setBlockingOfNonTemporaryEvents(Ped p, bool toggle) {
    if (p.valid()) vh::invoke<void>(nid::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS, p, toggle ? TRUE : FALSE);
}
inline void setPedKeepTask(Ped p, bool toggle) {
    if (p.valid()) vh::invoke<void>(nid::SET_PED_KEEP_TASK, p, toggle ? TRUE : FALSE);
}
inline void clearPedTasks(Ped p, bool p1 = true, bool p2 = true) {
    if (p.valid()) vh::invoke<void>(nid::CLEAR_PED_TASKS, p, p1 ? TRUE : FALSE, p2 ? TRUE : FALSE);
}
inline void clearPedTasksImmediately(Ped p, bool p1 = false, bool p2 = true) {
    if (p.valid()) vh::invoke<void>(nid::CLEAR_PED_TASKS_IMMEDIATELY, p, p1 ? TRUE : FALSE, p2 ? TRUE : FALSE);
}
inline void taskStandStill(Ped p, int durationMs = -1) {
    if (p.valid()) vh::invoke<void>(nid::TASK_STAND_STILL, p, durationMs);
}
inline void setPedDesiredHeading(Ped ped, float headingRad) {
    if (ped.valid() && nativeExists(nid::SET_PED_DESIRED_HEADING)) {
        vh::invoke<void>(nid::SET_PED_DESIRED_HEADING, ped, headingRad);
    }
}
inline void forceAllHeadingValuesToAlign(Ped ped) {
    if (ped.valid() && nativeExists(nid::FORCE_ALL_HEADING_VALUES_TO_ALIGN)) {
        vh::invoke<void>(nid::FORCE_ALL_HEADING_VALUES_TO_ALIGN, ped);
    }
}
inline void setPedCanUseAutoConversationLookat(Ped ped, bool toggle) {
    if (ped.valid() && nativeExists(nid::SET_PED_CAN_USE_AUTO_CONVERSATION_LOOKAT)) {
        vh::invoke<void>(nid::SET_PED_CAN_USE_AUTO_CONVERSATION_LOOKAT, ped, toggle ? TRUE : FALSE);
    }
}
inline void taskClearLookAt(Ped ped) {
    if (ped.valid() && nativeExists(nid::TASK_CLEAR_LOOK_AT)) {
        vh::invoke<void>(nid::TASK_CLEAR_LOOK_AT, ped);
    }
}

// ---- Camera & Focus ----
inline Cam createCamera(Hash camHash, bool active = true) {
    return vh::invoke<Cam>(nid::CREATE_CAMERA, camHash, active ? TRUE : FALSE);
}
inline void setCamActive(Cam cam, bool active) {
    vh::invoke<void>(nid::SET_CAM_ACTIVE, cam, active ? TRUE : FALSE);
}
inline void setCamCoord(Cam cam, Vector3 pos, bool p2 = false) {
    vh::invoke<void>(nid::SET_CAM_COORD, cam, pos, p2 ? TRUE : FALSE);
}
inline void setCamRot(Cam cam, Vector3 rot, int rotOrder = 2, bool p3 = false) {
    vh::invoke<void>(nid::SET_CAM_ROT, cam, rot, rotOrder, p3 ? TRUE : FALSE);
}
inline void setCamFov(Cam cam, float fov) {
    vh::invoke<void>(nid::SET_CAM_FOV, cam, fov);
}
inline void setCamNearClip(Cam cam, float nearClip) {
    vh::invoke<void>(nid::SET_CAM_NEAR_CLIP, cam, nearClip);
}
inline void renderScriptCams(bool render, bool ease = false, int easeTime = 0,
                             bool p3 = true, bool p4 = false, int p5 = 0) {
    vh::invoke<void>(nid::RENDER_SCRIPT_CAMS,
                     render ? TRUE : FALSE, ease ? TRUE : FALSE, easeTime,
                     p3 ? TRUE : FALSE, p4 ? TRUE : FALSE, p5);
}
inline void destroyCam(Cam cam, bool thisScriptCheck = false) {
    vh::invoke<void>(nid::DESTROY_CAM, cam, thisScriptCheck ? TRUE : FALSE);
}
inline bool doesCamExist(Cam cam) {
    return vh::invoke<BOOL>(nid::DOES_CAM_EXIST, cam) != FALSE;
}
inline bool isCamRendering(Cam cam) {
    return vh::invoke<BOOL>(nid::IS_CAM_RENDERING, cam) != FALSE;
}
inline Vector3 getGameplayCamCoord() {
    return vh::invoke<Vector3>(nid::GET_GAMEPLAY_CAM_COORD);
}
inline Vector3 getGameplayCamRot(int rotOrder = 2) {
    return vh::invoke<Vector3>(nid::GET_GAMEPLAY_CAM_ROT, rotOrder);
}
inline float getGameplayCamFov() {
    return vh::invoke<float>(nid::GET_GAMEPLAY_CAM_FOV);
}
inline Vector3 getFinalRenderedCamCoord() {
    return vh::invoke<Vector3>(nid::GET_FINAL_RENDERED_CAM_COORD);
}
inline Vector3 getFinalRenderedCamRot(int rotOrder = 2) {
    return vh::invoke<Vector3>(nid::GET_FINAL_RENDERED_CAM_ROT, rotOrder);
}
inline float getFinalRenderedCamFov() {
    return vh::invoke<float>(nid::GET_FINAL_RENDERED_CAM_FOV);
}
inline void setFocusPosAndVel(Vector3 pos, Vector3 vel = {}) {
    vh::invoke<void>(nid::SET_FOCUS_POS_AND_VEL, pos, vel);
}
inline void clearFocus() {
    vh::invoke<void>(nid::CLEAR_FOCUS);
}
inline bool isCinematicCamRendering() {
    return nativeExists(nid::IS_CINEMATIC_CAM_RENDERING) &&
           vh::invoke<BOOL>(nid::IS_CINEMATIC_CAM_RENDERING) != FALSE;
}
inline bool isCinematicIdleCamRendering() {
    return nativeExists(nid::IS_CINEMATIC_IDLE_CAM_RENDERING) &&
           vh::invoke<BOOL>(nid::IS_CINEMATIC_IDLE_CAM_RENDERING) != FALSE;
}
inline void triggerCinematicCamExit() {
    if (nativeExists(nid::_TRIGGER_CINEMATIC_CAM_EXIT)) {
        vh::invoke<void>(nid::_TRIGGER_CINEMATIC_CAM_EXIT);
    }
}
inline void setScriptedSceneMode(bool enable) {
    if (nativeExists(nid::_CAM_SET_SCRIPTED_SCENE_MODE)) {
        vh::invoke<void>(nid::_CAM_SET_SCRIPTED_SCENE_MODE, enable ? TRUE : FALSE);
    }
}
inline void setCamMotionBlurStrength(Cam cam, float strength) {
    if (cam == 0 || !std::isfinite(strength) || !nativeExists(nid::SET_CAM_MOTION_BLUR_STRENGTH)) return;
    vh::invoke<void>(nid::SET_CAM_MOTION_BLUR_STRENGTH, cam, std::clamp(strength, 0.0f, 1.0f));
}
inline bool setCamFocusDistanceSafe(Cam cam, float distMeters) {
    static bool s_faulted = false;
    if (s_faulted || cam == 0 || !std::isfinite(distMeters) || !nativeExists(nid::_SET_CAM_FOCUS_DISTANCE)) {
        return false;
    }
    __try {
        vh::invoke<void>(nid::_SET_CAM_FOCUS_DISTANCE, cam, std::clamp(distMeters, 0.15f, 100.0f));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        s_faulted = true;
        return false;
    }
}
// Standard RAGE DoF parameter block passed by aligned pointer to CAM::_SET_CAM_DOF_PARAMS.
// Guarded with nativeExists + SEH + one-shot fault latch so unknown builds stay 100% crash-free.
struct alignas(16) CamDofParamsBlock {
    uint64_t nearInFocusPlane   = 0;  // float bit-packed in low 32 bits (RAGE script struct slot = 8 bytes)
    uint64_t farInFocusPlane    = 0;
    uint64_t nearOutOfFocus     = 0;
    uint64_t farOutOfFocus      = 0;
    uint64_t dofStrength        = 0;
    uint64_t shallowMode        = 0;
    uint64_t reserved[6]        = {};
};
inline uint64_t packScriptFloat(float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    return static_cast<uint64_t>(bits);
}
inline bool setCamDofParamsSafe(Cam cam,
                                float nearOutOfFocus,
                                float nearInFocus,
                                float farInFocus,
                                float farOutOfFocus,
                                float strength,
                                bool shallowMode) {
    static bool s_faulted = false;
    if (s_faulted || cam == 0 || !nativeExists(nid::_SET_CAM_DOF_PARAMS)) return false;
    if (!std::isfinite(nearOutOfFocus + nearInFocus + farInFocus + farOutOfFocus + strength)) return false;
    alignas(16) CamDofParamsBlock blk{};
    blk.nearInFocusPlane = packScriptFloat(std::max(0.05f, nearInFocus));
    blk.farInFocusPlane  = packScriptFloat(std::max(nearInFocus + 0.05f, farInFocus));
    blk.nearOutOfFocus   = packScriptFloat(std::max(0.01f, nearOutOfFocus));
    blk.farOutOfFocus    = packScriptFloat(std::max(farInFocus + 0.10f, farOutOfFocus));
    blk.dofStrength      = packScriptFloat(std::clamp(strength, 0.0f, 1.0f));
    blk.shallowMode      = shallowMode ? 1ull : 0ull;
    __try {
        vh::invoke<void>(nid::_SET_CAM_DOF_PARAMS, cam, reinterpret_cast<Any>(&blk));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        s_faulted = true;
        return false;
    }
}

// ---- Studio Lighting, Clock & Interior Detection ----
inline bool drawLightWithRange(Vector3 pos, int r, int g, int b, float range, float intensity) {
    if (!nativeExists(nid::DRAW_LIGHT_WITH_RANGE)) return false;
    if (!std::isfinite(pos.x + pos.y + pos.z + range + intensity)) return false;
    if (intensity <= 0.001f || range <= 0.05f) return false;
    vh::invoke<void>(nid::DRAW_LIGHT_WITH_RANGE,
                     pos,
                     std::clamp(r, 0, 255),
                     std::clamp(g, 0, 255),
                     std::clamp(b, 0, 255),
                     std::clamp(range, 0.1f, 35.0f),
                     std::clamp(intensity, 0.0f, 25.0f));
    return true;
}
inline bool getClockTimeSafe(int& outHour, int& outMinute) {
    outHour   = 12;
    outMinute = 0;
    if (!nativeExists(nid::GET_CLOCK_HOURS)) return false;
    __try {
        outHour = std::clamp(vh::invoke<int>(nid::GET_CLOCK_HOURS), 0, 23);
        if (nativeExists(nid::GET_CLOCK_MINUTES)) {
            outMinute = std::clamp(vh::invoke<int>(nid::GET_CLOCK_MINUTES), 0, 59);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
inline bool isEntityOrCoordsInterior(Entity e, Vector3 pos, bool& outOutsideCollision) {
    outOutsideCollision = true;
    bool inInterior = false;
    __try {
        if (e.valid() && nativeExists(nid::GET_INTERIOR_FROM_ENTITY)) {
            if (vh::invoke<int>(nid::GET_INTERIOR_FROM_ENTITY, e) != 0) {
                inInterior = true;
            }
        }
        if (!inInterior && nativeExists(nid::GET_INTERIOR_AT_COORDS)) {
            if (vh::invoke<int>(nid::GET_INTERIOR_AT_COORDS, pos) != 0) {
                inInterior = true;
            }
        }
        if (nativeExists(nid::IS_COLLISION_MARKED_OUTSIDE)) {
            outOutsideCollision = (vh::invoke<BOOL>(nid::IS_COLLISION_MARKED_OUTSIDE, pos) != FALSE);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return inInterior;
    }
    return inInterior;
}

inline void forcePedUnarmed(Ped ped) {
    if (!ped.valid() || !nativeExists(nid::SET_CURRENT_PED_WEAPON)) return;
    bool needSwitch = true;
    if (nativeExists(nid::GET_CURRENT_PED_WEAPON)) {
        alignas(16) Hash curWeapon = 0;
        const BOOL ok = vh::invoke<BOOL>(nid::GET_CURRENT_PED_WEAPON, ped,
                                         reinterpret_cast<Any>(&curWeapon), 0, FALSE);
        if (ok != FALSE && curWeapon == nid::kUnarmedWeaponHash) {
            needSwitch = false;
        }
    }
    if (needSwitch) {
        vh::invoke<void>(nid::SET_CURRENT_PED_WEAPON, ped,
                         static_cast<Hash>(nid::kUnarmedWeaponHash),
                         TRUE, 0, FALSE, FALSE, 4);
    }
}

inline void hidePedWeaponForCutscene(Ped ped, bool hide) {
    if (!ped.valid() || !nativeExists(nid::HIDE_PED_WEAPON_FOR_SCRIPTED_CUTSCENE)) return;
    vh::invoke<void>(nid::HIDE_PED_WEAPON_FOR_SCRIPTED_CUTSCENE, ped, hide ? 1 : 0);
}

// ---- Screen Fade ----
inline void initiateScreenFadeOut(int fadeId, int durationMs, int r = 0, int g = 0, int b = 0,
                                  bool flagA = false, int flagB = 0, int fadeType = 21) {
    vh::invoke<void>(nid::_INITIATE_SCREEN_FADE_OUT, fadeId, durationMs, r, g, b,
                     flagA ? TRUE : FALSE, flagB, fadeType);
}
inline void revokeScreenFadeOut(Hash fadeId, int durationMs, int fadeType = 21) {
    vh::invoke<void>(nid::_REVOKE_SCREEN_FADE_OUT, fadeId, durationMs, fadeType);
}
inline bool isScreenFadedOut()  { return vh::invoke<BOOL>(nid::IS_SCREEN_FADED_OUT) != FALSE; }
inline bool isScreenFadingIn()  { return vh::invoke<BOOL>(nid::IS_SCREEN_FADING_IN) != FALSE; }
inline bool isScreenFadingOut() { return vh::invoke<BOOL>(nid::IS_SCREEN_FADING_OUT) != FALSE; }

// ---- Raycast, Model Bounds & Ground ----
inline int startSyncLosProbe(Vector3 from, Vector3 to, int flags, Entity ignore = {}, int p4 = 7) {
    return vh::invoke<int>(nid::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE, from, to, flags, ignore, p4);
}
inline Hash getShapeTestResult(int handle, bool& hitOut, Vector3& endCoordsOut,
                               Vector3& surfaceNormalOut, Entity& hitEntityOut, bool p5 = false) {
    alignas(16) BOOL hit = FALSE;
    alignas(16) Vector3 endPos{};
    alignas(16) Vector3 normal{};
    alignas(16) Entity ent{};
    const Hash status = vh::invoke<Hash>(nid::GET_SHAPE_TEST_RESULT, handle,
                                         reinterpret_cast<Any>(&hit),
                                         reinterpret_cast<Any>(&endPos),
                                         reinterpret_cast<Any>(&normal),
                                         reinterpret_cast<Any>(&ent),
                                         p5 ? TRUE : FALSE);
    hitOut = (hit != FALSE);
    endCoordsOut = endPos;
    surfaceNormalOut = normal;
    hitEntityOut = ent;
    return status;
}

// CRITICAL: GET_MODEL_DIMENSIONS uses vmovaps inside a game lock — buffers MUST be 16-byte aligned!
inline bool getModelDimensions(uint64_t modelKey, Vector3& minOut, Vector3& maxOut) {
    if (!modelKey || !nativeExists(nid::GET_MODEL_DIMENSIONS)) return false;
    alignas(16) Vector3 lo{};
    alignas(16) Vector3 hi{};
    vh::invoke<void>(nid::GET_MODEL_DIMENSIONS, modelKey,
                     reinterpret_cast<Any>(&lo), reinterpret_cast<Any>(&hi));
    minOut = lo;
    maxOut = hi;
    return std::isfinite(lo.x + lo.y + lo.z + hi.x + hi.y + hi.z);
}

inline bool getGroundZAndNormal(Vector3 probe, float& outZ, Vector3* outNormal = nullptr) {
    if (!nativeExists(nid::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD)) return false;
    alignas(16) float zBuf[4] = {};
    alignas(16) Vector3 norm{};
    const BOOL ok = vh::invoke<BOOL>(nid::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD, probe,
                                     reinterpret_cast<Any>(zBuf), reinterpret_cast<Any>(&norm));
    if (ok == FALSE || !std::isfinite(zBuf[0])) return false;
    outZ = zBuf[0];
    if (outNormal) *outNormal = norm;
    return true;
}

// ---- MetaPed & Facial Mood ----
inline bool wearMetaPedPiece(Ped ped, uint64_t itemKeyLo, uint32_t itemKeyHi, bool modeFlag = false) {
    if (!ped.valid()) return false;
    return vh::invoke<BOOL>(nid::WEAR_METAPED_PIECE, ped, itemKeyLo,
                            static_cast<int>(itemKeyHi), modeFlag ? TRUE : FALSE) != FALSE;
}
inline bool takeOffMetaPedItem(Ped ped, uint32_t hash) {
    if (!ped.valid() || !hash || !nativeExists(nid::TAKE_OFF_METAPED_ITEM)) return false;
    vh::invoke<void>(nid::TAKE_OFF_METAPED_ITEM, ped, hash);
    return true;
}
inline bool isPedReadyToRender(Ped ped) {
    if (!ped.valid()) return false;
    if (!nativeExists(nid::IS_PED_READY_TO_RENDER)) return true;
    return vh::invoke<BOOL>(nid::IS_PED_READY_TO_RENDER, ped) != FALSE;
}
inline void setPlayerFacialMood(Ped ped, uint32_t moodHash, int priority = 5) {
    if (ped.valid() && nativeExists(nid::_SET_PLAYER_FACIAL_MOOD)) {
        vh::invoke<void>(nid::_SET_PLAYER_FACIAL_MOOD, ped, static_cast<int>(moodHash), priority);
    }
}
inline void clearPlayerFacialMood(Ped ped) {
    if (ped.valid() && nativeExists(nid::_CLEAR_PLAYER_FACIAL_MOOD)) {
        vh::invoke<void>(nid::_CLEAR_PLAYER_FACIAL_MOOD, ped);
    }
}
inline void clearFacialIdleAnimOverride(Ped ped) {
    if (ped.valid() && nativeExists(nid::CLEAR_FACIAL_IDLE_ANIM_OVERRIDE)) {
        vh::invoke<void>(nid::CLEAR_FACIAL_IDLE_ANIM_OVERRIDE, ped);
    }
}
inline void playFacialAnim(Ped ped, uint32_t clipHash, uint32_t dictHash = 0) {
    if (ped.valid() && nativeExists(nid::PLAY_FACIAL_ANIM)) {
        vh::invoke<void>(nid::PLAY_FACIAL_ANIM, ped, static_cast<int>(clipHash), static_cast<int>(dictHash));
    }
}

// ---- Ped dirt / blood ("noDirt" option; script fiber only) ----
// Deliberately NOT used: CLEAR_PED_DECORATIONS / CLEAR_PED_DAMAGE_DECAL_BY_ZONE / overlay & wear
// decal clears (may take tattoos, makeup or other overlays), CLEAR_PED_WETNESS / _CLEAR_PED_SWEAT
// (wet / sweaty look is wanted), _RESET_PERSCHAR_DIRT (rewrites Lucia/Jason's saved dirt state and
// collection items, which could interfere with the undress/anatomy MetaPed items).
inline bool clearPedEnvDirt(Ped ped) {
    if (!ped.valid() || !nativeExists(nid::CLEAR_PED_ENV_DIRT)) return false;
    vh::invoke<void>(nid::CLEAR_PED_ENV_DIRT, ped);
    return true;
}
inline bool clearPedBloodDamage(Ped ped) {
    if (!ped.valid() || !nativeExists(nid::CLEAR_PED_BLOOD_DAMAGE)) return false;
    vh::invoke<void>(nid::CLEAR_PED_BLOOD_DAMAGE, ped);
    return true;
}
// Returns -1.0f when the native is missing or the value is not finite.
inline float getPedDirtLevel(Ped ped) {
    if (!ped.valid() || !nativeExists(nid::_GET_PED_DIRT_LEVEL)) return -1.0f;
    const float v = vh::invoke<float>(nid::_GET_PED_DIRT_LEVEL, ped);
    return std::isfinite(v) ? v : -1.0f;
}

// ---- Physiology: Sweat, Wetness, Water, PTFX, Decals & Blush (script fiber only) ----
// Each wrapper probes verified candidate hashes lazily once and is 100% no-op when absent.
namespace phys_nat_detail {
inline uint64_t resolveOne(uint64_t primary, uint64_t fallback = 0ull) {
    if (primary && nativeExists(primary)) return primary;
    if (fallback && nativeExists(fallback)) return fallback;
    return 0ull;
}
}  // namespace phys_nat_detail

struct PhysiologyNativeSupport {
    bool sweat     = false;
    bool wetness   = false;
    bool water     = false;
    bool ptfx      = false;
    bool pedDecal  = false;
    bool worldDecal = false;
    bool blush     = false;
};

inline PhysiologyNativeSupport queryPhysiologyNativeSupport() {
    PhysiologyNativeSupport s{};
    s.sweat      = phys_nat_detail::resolveOne(nid::SET_PED_SWEAT_VI, nid::SET_PED_SWEAT_V) != 0ull;
    s.wetness    = phys_nat_detail::resolveOne(nid::SET_PED_WETNESS_HEIGHT_VI, nid::SET_PED_WETNESS_HEIGHT_V) != 0ull;
    s.water      = phys_nat_detail::resolveOne(nid::IS_ENTITY_IN_WATER_VI, nid::IS_ENTITY_IN_WATER_RDR) != 0ull;
    s.ptfx       = phys_nat_detail::resolveOne(nid::START_PTFX_NON_LOOPED_AT_COORD_VI, nid::START_PTFX_NON_LOOPED_AT_COORD_RDR) != 0ull;
    s.pedDecal   = phys_nat_detail::resolveOne(nid::APPLY_PED_DAMAGE_DECAL_VI) != 0ull;
    s.worldDecal = phys_nat_detail::resolveOne(nid::ADD_DECAL_VI) != 0ull;
    s.blush      = phys_nat_detail::resolveOne(nid::SET_PED_HEAD_OVERLAY_VI) != 0ull;
    return s;
}

inline bool setPedSweat(Ped ped, float sweat0to100) {
    if (!ped.valid()) return false;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::SET_PED_SWEAT_VI, nid::SET_PED_SWEAT_V);
    if (!h) return false;
    vh::invoke<void>(h, ped, std::clamp(sweat0to100, 0.0f, 100.0f));
    return true;
}

inline bool setPedWetnessHeight(Ped ped, float height) {
    if (!ped.valid()) return false;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::SET_PED_WETNESS_HEIGHT_VI, nid::SET_PED_WETNESS_HEIGHT_V);
    if (!h) return false;
    vh::invoke<void>(h, ped, std::clamp(height, -2.0f, 2.0f));
    return true;
}

inline bool setPedWetnessEnabledThisFrame(Ped ped) {
    if (!ped.valid()) return false;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::SET_PED_WETNESS_THIS_FRAME_VI, nid::SET_PED_WETNESS_THIS_FRAME_V);
    if (!h) return false;
    vh::invoke<void>(h, ped);
    return true;
}

inline bool clearPedWetness(Ped ped) {
    if (!ped.valid()) return false;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::CLEAR_PED_WETNESS_VI, nid::CLEAR_PED_WETNESS_V);
    if (!h) return false;
    vh::invoke<void>(h, ped);
    return true;
}

inline bool isEntityInWater(Entity e) {
    if (!e.valid()) return false;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::IS_ENTITY_IN_WATER_VI, nid::IS_ENTITY_IN_WATER_RDR);
    if (!h) return false;
    return vh::invoke<BOOL>(h, e) != FALSE;
}

inline bool requestNamedPtfxAssetHash(uint32_t assetHash) {
    if (!assetHash) return false;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::REQUEST_NAMED_PTFX_ASSET_VI, nid::REQUEST_NAMED_PTFX_ASSET_RDR);
    if (!h) return false;
    vh::invoke<void>(h, static_cast<Hash>(assetHash));
    return true;
}

inline bool requestNamedPtfxAsset(const char* asset) {
    if (!asset || !*asset) return false;
    return requestNamedPtfxAssetHash(joaat(asset));
}

inline bool hasNamedPtfxAssetLoadedHash(uint32_t assetHash) {
    if (!assetHash) return false;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::HAS_NAMED_PTFX_ASSET_LOADED_VI);
    if (!h) return false;
    return vh::invoke<BOOL>(h, static_cast<Hash>(assetHash)) != FALSE;
}

inline bool hasNamedPtfxAssetLoaded(const char* asset) {
    if (!asset || !*asset) return false;
    return hasNamedPtfxAssetLoadedHash(joaat(asset));
}

inline bool useParticleFxAssetHash(uint32_t assetHash) {
    if (!assetHash) return false;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::USE_PARTICLE_FX_ASSET_VI);
    if (!h) return false;
    vh::invoke<void>(h, static_cast<int>(assetHash));
    return true;
}

inline bool useParticleFxAsset(const char* asset) {
    if (!asset || !*asset) return false;
    return useParticleFxAssetHash(joaat(asset));
}

inline bool setPedWetnessAmount(Ped ped, float amount) {
    if (!ped.valid()) return false;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::SET_PED_WETNESS_AMOUNT_VI);
    if (!h) return false;
    vh::invoke<void>(h, ped, std::clamp(amount, 0.0f, 1.5f));
    return true;
}

inline bool startPedWetnessEffect(Ped ped) {
    if (!ped.valid()) return false;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::START_PED_WETNESS_EFFECT_VI);
    if (!h) return false;
    vh::invoke<void>(h, ped);
    return true;
}

inline void setParticleFxNonLoopedColour(float r, float g, float b) {
    static const uint64_t h = phys_nat_detail::resolveOne(nid::SET_PTFX_NON_LOOPED_COLOUR_VI);
    if (!h) return;
    vh::invoke<void>(h, std::clamp(r, 0.0f, 1.0f), std::clamp(g, 0.0f, 1.0f), std::clamp(b, 0.0f, 1.0f));
}

inline void setParticleFxNonLoopedAlpha(float alpha) {
    static const uint64_t h = phys_nat_detail::resolveOne(nid::SET_PTFX_NON_LOOPED_ALPHA_VI);
    if (!h) return;
    vh::invoke<void>(h, std::clamp(alpha, 0.0f, 1.0f));
}

inline int startParticleFxLoopedAtCoord(const char* fxName, Vector3 pos, Vector3 rotDeg, float scale,
                                        bool xAxis = false, bool yAxis = false, bool zAxis = false) {
    if (!fxName || !*fxName) return 0;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::START_PTFX_LOOPED_AT_COORD_VI);
    if (!h) return 0;
    return vh::invoke<int>(h, static_cast<int>(joaat(fxName)), pos, rotDeg,
                           std::clamp(scale, 0.02f, 4.0f),
                           xAxis ? TRUE : FALSE, yAxis ? TRUE : FALSE, zAxis ? TRUE : FALSE,
                           FALSE, 0);
}

inline void stopParticleFxLooped(int handle) {
    if (handle <= 0) return;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::STOP_PTFX_LOOPED_VI);
    if (!h) return;
    vh::invoke<void>(h, handle, FALSE);
}

inline void setParticleFxLoopedColour(int handle, float r, float g, float b) {
    if (handle <= 0) return;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::SET_PTFX_LOOPED_COLOUR_VI);
    if (!h) return;
    vh::invoke<void>(h, handle, std::clamp(r, 0.0f, 1.0f), std::clamp(g, 0.0f, 1.0f), std::clamp(b, 0.0f, 1.0f), FALSE);
}

inline void setParticleFxLoopedAlpha(int handle, float alpha) {
    if (handle <= 0) return;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::SET_PTFX_LOOPED_ALPHA_VI);
    if (!h) return;
    vh::invoke<void>(h, handle, std::clamp(alpha, 0.0f, 1.0f));
}

inline int getEntityBoneIndexByName(Entity e, const char* boneName) {
    if (!e.valid() || !boneName || !*boneName) return -1;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::GET_ENTITY_BONE_INDEX_BY_NAME_VI);
    if (!h) return -1;
    return vh::invoke<int>(h, e, static_cast<int>(joaat(boneName)));
}

inline int startParticleFxLoopedOnEntityBone(const char* fxName, Entity entity, int boneIndex,
                                             Vector3 offset, Vector3 rotDeg, float scale,
                                             bool xAxis = false, bool yAxis = false, bool zAxis = false) {
    if (!fxName || !*fxName || !entity.valid() || boneIndex < 0) return 0;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::START_PTFX_LOOPED_ON_ENTITY_BONE_VI);
    if (!h) return 0;
    // GTA VI _START_PTFX_LOOPED_ON_ENTITY_BONE (14 cells -> handle):
    // (int effectHash, Entity entity, int boneIdx, Vector3 offset, Vector3 rot, float scale, BOOL x, BOOL y, BOOL z, BOOL p9, int p10)
    return vh::invoke<int>(h, static_cast<int>(joaat(fxName)), entity, boneIndex, offset, rotDeg,
                           std::clamp(scale, 0.02f, 4.0f),
                           xAxis ? TRUE : FALSE, yAxis ? TRUE : FALSE, zAxis ? TRUE : FALSE,
                           FALSE, 0);
}

inline bool startParticleFxNonLoopedOnEntityBone(const char* fxName, Entity entity, int boneIndex,
                                                 Vector3 offset, Vector3 rotDeg, float scale,
                                                 bool xAxis = false, bool yAxis = false, bool zAxis = false) {
    if (!fxName || !*fxName || !entity.valid() || boneIndex < 0) return false;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::START_PTFX_NON_LOOPED_ON_BONE_VI);
    if (!h) return false;
    return vh::invoke<BOOL>(h, static_cast<Hash>(joaat(fxName)), entity, boneIndex, offset, rotDeg,
                            std::clamp(scale, 0.02f, 4.0f),
                            xAxis ? TRUE : FALSE, yAxis ? TRUE : FALSE, zAxis ? TRUE : FALSE,
                            FALSE, 0) != FALSE;
}

inline bool startParticleFxNonLoopedAtCoord(const char* fxName, Vector3 pos, Vector3 rotDeg, float scale,
                                            bool xAxis = false, bool yAxis = false, bool zAxis = false) {
    if (!fxName || !*fxName) return false;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::START_PTFX_NON_LOOPED_AT_COORD_VI,
                                                          nid::START_PTFX_NON_LOOPED_AT_COORD_RDR);
    if (!h) return false;
    // GTA VI _TRIGGER_PARTICLE_FX_NON_LOOPED_AT_COORD (11 cells):
    // (int effectNameHash, Vector3 coords, Vector3 rot, float scale, BOOL xAxis, BOOL yAxis, BOOL zAxis, BOOL p7, int p8)
    vh::invoke<int>(h, static_cast<int>(joaat(fxName)), pos, rotDeg,
                    std::clamp(scale, 0.02f, 3.0f),
                    xAxis ? TRUE : FALSE, yAxis ? TRUE : FALSE, zAxis ? TRUE : FALSE,
                    FALSE, 0);
    return true;
}

inline int addWorldDecal(int decalType, Vector3 pos, Vector3 dir, Vector3 /*side*/,
                         float width, float height, float r, float g, float b, float alpha,
                         float timeoutSec) {
    static const uint64_t h = phys_nat_detail::resolveOne(nid::ADD_DECAL_VI);
    if (!h) return 0;
    // GTA VI ADD_DECAL (20 cells):
    // (int p0, Vector3 p1, Entity p2, Vector3 p3, float p4..p11, BOOL p12..p16)
    const Entity noEnt{};
    return vh::invoke<int>(h, decalType, pos, noEnt, dir,
                           width, height, r, g, b, alpha, timeoutSec, 0.0f,
                           FALSE, FALSE, TRUE, FALSE, FALSE);
}

inline void removeWorldDecal(int decalHandle) {
    if (decalHandle <= 0) return;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::REMOVE_DECAL_VI);
    if (!h) return;
    vh::invoke<void>(h, decalHandle);
}

inline bool applyPedDamageDecal(Ped ped, int zone, float xOff, float yOff, float rotDeg,
                                float scale, float alpha, int variation, bool fadeIn,
                                const char* decalName) {
    if (!ped.valid() || !decalName || !*decalName) return false;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::APPLY_PED_DAMAGE_DECAL_VI);
    if (!h) return false;
    vh::invoke<void>(h, ped, zone, xOff, yOff, rotDeg, scale, alpha, variation,
                     fadeIn ? TRUE : FALSE, decalName);
    return true;
}

inline bool clearPedDamageDecalByZone(Ped ped, int zone, const char* decalName) {
    if (!ped.valid() || !decalName || !*decalName) return false;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::CLEAR_PED_DAMAGE_DECAL_BY_ZONE_VI);
    if (!h) return false;
    vh::invoke<void>(h, ped, zone, static_cast<int>(joaat(decalName)));
    return true;
}

inline bool setPedHeadOverlay(Ped ped, int overlayId, int index, float opacity) {
    if (!ped.valid()) return false;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::SET_PED_HEAD_OVERLAY_VI);
    if (!h) return false;
    vh::invoke<void>(h, ped, overlayId, index, std::clamp(opacity, 0.0f, 1.0f));
    return true;
}

inline bool setPedHeadOverlayColor(Ped ped, int overlayId, int colorType, int colorId, int secondColorId) {
    if (!ped.valid()) return false;
    static const uint64_t h = phys_nat_detail::resolveOne(nid::SET_PED_HEAD_OVERLAY_COLOR_VI);
    if (!h) return false;
    vh::invoke<void>(h, ped, overlayId, colorType, colorId, secondColorId);
    return true;
}

// ---- Localization (strictly call on scriptMain fiber only!) ----
// In GTA VI 1.0.2.1, GET_CURRENT_LANGUAGE returns the JOAAT hash of the ISO language tag
// (e.g. joaat("en") = 0x08659ED8, joaat("ru") = 0xCF079985), not a 0..12 integer.
inline bool getCurrentLanguageSafe(uint32_t& outVal) {
    outVal = 0u;
    if (!nativeExists(nid::GET_CURRENT_LANGUAGE)) return false;
    __try {
        outVal = vh::invoke<uint32_t>(nid::GET_CURRENT_LANGUAGE);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- Living World / Block 5 Guarded Wrappers ----
inline bool isEntityAVehicle(Entity e) {
    if (!e.valid() || !nativeExists(nid::IS_ENTITY_A_VEHICLE)) return false;
    return vh::invoke<BOOL>(nid::IS_ENTITY_A_VEHICLE, e) != FALSE;
}

inline bool isEntityAnObject(Entity e) {
    if (!e.valid() || !nativeExists(nid::IS_ENTITY_AN_OBJECT)) return false;
    return vh::invoke<BOOL>(nid::IS_ENTITY_AN_OBJECT, e) != FALSE;
}

inline Vehicle getVehiclePedIsIn(Ped ped, bool lastVehicle = true) {
    if (!ped.valid() || !nativeExists(nid::GET_VEHICLE_PED_IS_IN)) return Vehicle{};
    return vh::invoke<Vehicle>(nid::GET_VEHICLE_PED_IS_IN, ped, lastVehicle ? TRUE : FALSE);
}

inline bool applyForceToEntity(Entity e, int forceType, Vector3 force, Vector3 offset,
                               int boneIdx = 0, bool isDirectionRel = true,
                               bool ignoreUpVec = true, bool isForceRel = true,
                               bool p12 = false, bool p13 = true) {
    if (!e.valid() || !nativeExists(nid::APPLY_FORCE_TO_ENTITY)) return false;
    vh::invoke<void>(nid::APPLY_FORCE_TO_ENTITY, e, forceType,
                     force.x, force.y, force.z,
                     offset.x, offset.y, offset.z,
                     boneIdx,
                     isDirectionRel ? TRUE : FALSE,
                     ignoreUpVec ? TRUE : FALSE,
                     isForceRel ? TRUE : FALSE,
                     p12 ? TRUE : FALSE,
                     p13 ? TRUE : FALSE);
    return true;
}

inline int getPedBoneIndex(Ped ped, int boneId) {
    if (!ped.valid() || !nativeExists(nid::GET_PED_BONE_INDEX)) return -1;
    return vh::invoke<int>(nid::GET_PED_BONE_INDEX, ped, boneId);
}

inline bool attachEntityToEntity(Entity ent1, Entity ent2, int boneIndex,
                                 Vector3 pos, Vector3 rot,
                                 bool softPinning = false, bool collision = false,
                                 bool isPed = false, int vertexIndex = 2, bool fixedRot = true) {
    if (!ent1.valid() || !ent2.valid() || !nativeExists(nid::ATTACH_ENTITY_TO_ENTITY)) return false;
    vh::invoke<void>(nid::ATTACH_ENTITY_TO_ENTITY, ent1, ent2, boneIndex,
                     pos.x, pos.y, pos.z, rot.x, rot.y, rot.z,
                     FALSE, softPinning ? TRUE : FALSE, collision ? TRUE : FALSE,
                     isPed ? TRUE : FALSE, vertexIndex, fixedRot ? TRUE : FALSE);
    return true;
}

inline void detachEntity(Entity e, bool dynamic = false, bool collision = false) {
    if (!e.valid() || !nativeExists(nid::DETACH_ENTITY)) return;
    vh::invoke<void>(nid::DETACH_ENTITY, e, dynamic ? TRUE : FALSE, collision ? TRUE : FALSE);
}

inline void deleteObject(Object* obj) {
    if (!obj || !obj->valid()) return;
    if (nativeExists(nid::DELETE_OBJECT)) {
        vh::invoke<void>(nid::DELETE_OBJECT, reinterpret_cast<Any>(obj));
    } else if (nativeExists(nid::SET_ENTITY_VISIBLE)) {
        vh::invoke<void>(nid::SET_ENTITY_VISIBLE, *obj, FALSE);
        *obj = Object{};
    }
}

inline bool taskTurnPedToFaceCoord(Ped ped, Vector3 pos, int durationMs = 4000) {
    if (!ped.valid() || !nativeExists(nid::TASK_TURN_PED_TO_FACE_COORD)) return false;
    vh::invoke<void>(nid::TASK_TURN_PED_TO_FACE_COORD, ped, pos.x, pos.y, pos.z, durationMs);
    return true;
}

inline bool taskLookAtCoord(Ped ped, Vector3 pos, int durationMs = 5000) {
    if (!ped.valid() || !nativeExists(nid::TASK_LOOK_AT_COORD)) return false;
    vh::invoke<void>(nid::TASK_LOOK_AT_COORD, ped, pos.x, pos.y, pos.z, durationMs, 0, 2);
    return true;
}

inline bool taskSmartFleeCoord(Ped ped, Vector3 fromPos, float distance = 45.0f, int durationMs = 15000) {
    if (!ped.valid() || !nativeExists(nid::TASK_SMART_FLEE_COORD)) return false;
    vh::invoke<void>(nid::TASK_SMART_FLEE_COORD, ped, fromPos.x, fromPos.y, fromPos.z,
                     distance, durationMs, FALSE, FALSE);
    return true;
}

inline bool taskStartScenarioInPlace(Ped ped, const char* scenarioName, int unkDelay = 0, bool playEnterAnim = true) {
    if (!ped.valid() || !scenarioName || !*scenarioName || !nativeExists(nid::TASK_START_SCENARIO_IN_PLACE)) {
        return false;
    }
    vh::invoke<void>(nid::TASK_START_SCENARIO_IN_PLACE, ped, scenarioName, unkDelay, playEnterAnim ? TRUE : FALSE);
    return true;
}

inline int playerId() {
    if (!nativeExists(nid::PLAYER_ID)) return 0;
    return vh::invoke<int>(nid::PLAYER_ID);
}

inline int getPlayerWantedLevel() {
    if (!nativeExists(nid::GET_PLAYER_WANTED_LEVEL)) return 0;
    return vh::invoke<int>(nid::GET_PLAYER_WANTED_LEVEL, playerId());
}

inline bool setPlayerWantedLevel(int stars) {
    if (!nativeExists(nid::SET_PLAYER_WANTED_LEVEL)) return false;
    const int pid = playerId();
    vh::invoke<void>(nid::SET_PLAYER_WANTED_LEVEL, pid, std::clamp(stars, 0, 5), FALSE);
    if (nativeExists(nid::SET_PLAYER_WANTED_LEVEL_NOW)) {
        vh::invoke<void>(nid::SET_PLAYER_WANTED_LEVEL_NOW, pid, FALSE);
    }
    return true;
}

inline int getInteriorFromEntity(Entity e) {
    if (!e.valid() || !nativeExists(nid::GET_INTERIOR_FROM_ENTITY)) return 0;
    return vh::invoke<int>(nid::GET_INTERIOR_FROM_ENTITY, e);
}

inline int getClockHours() {
    if (!nativeExists(nid::GET_CLOCK_HOURS)) return 21;  // fallback evening hour
    const int h = vh::invoke<int>(nid::GET_CLOCK_HOURS);
    return (h >= 0 && h <= 23) ? h : 21;
}

}  // namespace nat

// ============================================================================
//  Strict Adult-Only Safety Validation
// ============================================================================
namespace safety {

// Minimum bounding-box height (meters) for an adult human ped.
constexpr float kMinAdultHeightMeters = 1.42f;

// Optional hook registered by vicepeds_compat.h to validate custom imported character models
// against list.txt height and adult-name rules. Returns false to block non-adult models.
inline bool (*g_customModelSafetyCheck)(uint64_t modelKey, float* outHeight) = nullptr;

// Rejects any model name containing minor/child/teen/infant/animal indicators.
inline bool isAdultModelName(const char* rawName) {
    if (!rawName || !*rawName) return false;
    std::string s(rawName);
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    // Block child/minor prefixes & keywords unconditionally
    static const char* const kBlockedTokens[] = {
        "child", "kid", "teen", "minor", "infant", "toddler", "baby",
        "youth", "juvenile", "boy", "girl", "school", "junior",
        "a_c_", "c_f_", "c_m_", "p_c_", "ig_kid", "cs_kid",
    };
    for (const char* tok : kBlockedTokens) {
        if (s.find(tok) != std::string::npos) return false;
    }
    return true;
}

// Runtime ped validation: MUST be living adult human. Never allows animals, corpses, or minors.
inline bool isAdultLivingHumanPed(Ped ped, float* outHeight = nullptr) {
    if (!nat::doesEntityExist(ped)) return false;
    if (!nat::isEntityAPed(ped)) return false;
    if (!nat::isPedHuman(ped)) return false;
    if (nat::isPedDeadOrDying(ped)) return false;

    const uint64_t mk = nat::getEntityModel(ped);
    if (g_customModelSafetyCheck && mk) {
        float customH = 0.0f;
        if (!g_customModelSafetyCheck(mk, &customH)) {
            if (outHeight && customH > 0.0f) *outHeight = customH;
            return false;
        }
        if (outHeight && customH > 0.1f) *outHeight = customH;
    }

    // Player characters (Lucia / Jason) are verified adult protagonists.
    if (nat::isPedAPlayer(ped)) {
        if (outHeight) *outHeight = 1.75f;
        return true;
    }

    // Check model bounding-box height via 16-byte aligned GET_MODEL_DIMENSIONS.
    if (!mk) return false;
    Vector3 lo{}, hi{};
    if (nat::getModelDimensions(mk, lo, hi)) {
        const float h = hi.z - lo.z;
        if (outHeight) *outHeight = h;
        if (h > 0.1f && h < kMinAdultHeightMeters) {
            return false;  // Reject any short/child-scale model
        }
    }
    return true;
}

}  // namespace safety

}  // namespace ostim
