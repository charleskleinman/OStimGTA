// src/photo_scene.h — One-click 4-actor "Photo Shoot 4P" scene spawner, wardrobe dresser,
// body-morph & skin-gloss applicator, and 3-axis auto-oriented prop controller (handbag + smartphone).
// Fully self-contained header-only, zero external prop headers, zero TLS, SEH-safe via undress_metaped.h.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <sstream>
#include <string>
#include <vector>

#include "natives.h"
#include "oanim.h"
#include "saved_characters.h"
#include "undress_metaped.h"

namespace ostim::photo_scene {

// Verified GTA VI 1.0.2.1 object & entity natives (_ref/vi-natives & Kerosene)
namespace prop_nid {
constexpr uint64_t IS_MODEL_VALID                = 0xF848F103C6D37271ull;
constexpr uint64_t SET_ENTITY_COORDS_NO_OFFSET   = 0x53E25C7ADC65CCAEull;
constexpr uint64_t DELETE_ENTITY                 = 0x42E65B68B32C7387ull;
constexpr uint64_t DRAW_LIGHT_WITH_RANGE         = 0xF206D80B2D261FB3ull;
constexpr uint64_t SET_ENTITY_INTERACTION_ENABLED = 0x7B6D151AC33AA2EAull; // (Entity, int slot, BOOL, BOOL)
constexpr uint64_t SET_ENTITY_TARGETTABLE        = 0x618BFCE29642D86Full; // (Entity, BOOL, int mask)
}  // namespace prop_nid

// Verified GTA VI 1.0.2.1 ped wetness & sweat natives (_ref/vi-natives)
namespace wet_nid {
constexpr uint64_t SET_PED_WETNESS_HEIGHT   = 0x2DA8E55FBB349BB8ull;  // (Ped, float height)
constexpr uint64_t SET_PED_WETNESS_AMOUNT   = 0x8F175D3406300A44ull;  // (Ped, float amount)
constexpr uint64_t SET_PED_SWEAT            = 0xA69C82E0D84FBFA0ull;  // (Ped, float sweat)
constexpr uint64_t START_PED_WETNESS_EFFECT = 0x44AA727631184CF8ull;  // (Ped)
}  // namespace wet_nid

// MetaPed category hashes (from Kerosene metaped.cpp & undress_metaped.h)
namespace cat {
constexpr uint32_t kHair             = 0x864B03AEu;
constexpr uint32_t kAltHair          = 0x7C3689DCu;
constexpr uint32_t kProxyHair        = 0xDCEE8C18u;
constexpr uint32_t kHairStrands      = 0x38B84C7Du;
constexpr uint32_t kAltHairStrands   = 0xCDECC238u;
constexpr uint32_t kProxyHairStrands = 0x3C31D8BFu;
constexpr uint32_t kHairColor        = 0x83BC550Au;
constexpr uint32_t kShoes            = 0xD7C6BADDu;
constexpr uint32_t kSocks            = 0x7B420F92u;
constexpr uint32_t kNecklaces        = 0x284F1925u;
constexpr uint32_t kBracelets        = 0xE42FA6F7u;
constexpr uint32_t kPiercings        = 0x1B2AE76Cu;
constexpr uint32_t kPants            = 0x1D4C528Au;
constexpr uint32_t kShades           = 0xD49A5421u;
constexpr uint32_t kSpecs            = 0xAA762282u;
constexpr uint32_t kShirts           = 0x1B3E549Cu;
constexpr uint32_t kTShirts          = 0xB7174333u;
constexpr uint32_t kJackets          = 0xB82D0DBAu;
constexpr uint32_t kBackpacks        = 0xA0D27180u;
constexpr uint32_t kBagStraps        = 0x36F78B53u;
constexpr uint32_t kMakeupLipstick   = 0x9F7CE58Fu;
constexpr uint32_t kMakeupEyeshadow  = 0x8CBFFD53u;
constexpr uint32_t kMakeupEyeliner   = 0x424F80A0u;
}  // namespace cat

// CrExpressions body shape control hashes (from Kerosene bodyshape.cpp)
namespace expr_id {
constexpr uint32_t kBreastSizeMore    = 0x377B0101u;
constexpr uint32_t kBreastSizeLess    = 0x48F90678u;
constexpr uint32_t kBreastHeightMore  = 0xF9BC636Eu;
constexpr uint32_t kBreastHeightLess  = 0x12B6DD5Fu;
constexpr uint32_t kBreastSpacingLess = 0x36C800C8u;
constexpr uint32_t kBreastRoundMore   = 0x8A7D0C78u;
constexpr uint32_t kCleavageMore      = 0xF9DC7B4Cu;
constexpr uint32_t kBellyFatLess      = 0x74A5940Eu;
constexpr uint32_t kButtSizeMore      = 0x5A502AE2u;
constexpr uint32_t kHipWidthMore      = 0x6C83D62Bu;
}  // namespace expr_id

struct Quat {
    float x = 0.0f, y = 0.0f, z = 0.0f, w = 1.0f;
};

// Rotation order 2 (Z * X * Y), angles in radians (matches SET_ENTITY_ROTATION on GTA VI 1.0.2.1)
inline Vector3 quatToEulerZXY(const Quat& q) {
    const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    const Quat  u = n > 1e-6f ? Quat{q.x / n, q.y / n, q.z / n, q.w / n} : Quat{};
    const float m21 = 2.0f * (u.y * u.z + u.x * u.w);
    if (std::fabs(m21) > 0.99999f) {
        const float m10 = 2.0f * (u.x * u.y + u.z * u.w);
        const float m00 = 1.0f - 2.0f * (u.y * u.y + u.z * u.z);
        return {std::copysign(1.5707963f, m21), 0.0f, std::atan2(m10, m00)};
    }
    return {std::asin(m21),
            std::atan2(-2.0f * (u.x * u.z - u.y * u.w), 1.0f - 2.0f * (u.x * u.x + u.y * u.y)),
            std::atan2(-2.0f * (u.x * u.y - u.z * u.w), 1.0f - 2.0f * (u.x * u.x + u.z * u.z))};
}

struct CatalogPieceSpec {
    uint32_t item       = 0;
    uint32_t fallback   = 0;
    uint32_t pack       = metaped_detail::kBasePack;
    uint32_t replaceCat = 0;  // if nonzero, remove any DIFFERENT old item in this category after equipping
};

struct ModelCandidate {
    const char* name    = "";
    int         lookIdx = -1;
    uint32_t    lookId  = 0;
};

struct CharacterRecipe {
    const char*                     label            = "";
    std::vector<ModelCandidate>     candidates;
    bool                            isFemale         = true;
    bool                            stripNude        = false;
    bool                            stripTattoos     = false;
    bool                            stripHeavyMakeup = false;
    bool                            glossyWetSkin    = false;
    FemaleAppearance                femApp{};
    std::vector<SavedCharacterExpr> exprs;
    std::vector<CatalogPieceSpec>   pieces;
};

struct SpawnedActorResult {
    Ped                             ped{};
    std::string                     label;
    std::vector<SavedCharacterExpr> exprs;
    bool                            glossyWetSkin = false;
};

// ============================================================================
//  Safe Ped Spawning & MetaPed Catalog Dressing
// ============================================================================
inline bool streamAndSpawnPed(const char* modelName, Vector3 pos, float headingRad,
                              int lookIdx, uint32_t lookId, Ped& outPed) {
    outPed = Ped{};
    if (!modelName || !modelName[0]) return false;
    const uint64_t key = modelKey64(modelName);
    if (!key || !nat::isModelAPed(key)) return false;

    nat::requestModel(key, false);
    {
        const ULONGLONG t0 = GetTickCount64();
        ULONGLONG nextReq  = t0 + 250ULL;
        while (!nat::hasModelLoaded(key)) {
            if ((GetTickCount64() - t0) >= 3500ULL) break;
            WAIT(20);
            const ULONGLONG now = GetTickCount64();
            if (now >= nextReq) {
                nat::requestModel(key, false);
                nextReq = now + 250ULL;
            }
        }
    }
    if (!nat::hasModelLoaded(key)) {
        nat::setModelAsNoLongerNeeded(key);
        return false;
    }

    const bool ok = (spawnPed(key, pos, headingRad, &outPed) != FALSE) &&
                    outPed.valid() && nat::doesEntityExist(outPed);
    if (!ok) {
        nat::setModelAsNoLongerNeeded(key);
        outPed = Ped{};
        return false;
    }

    nat::setEntityAsMissionEntity(outPed, true, true);
    metaped_detail::waitPedReadyToRender(outPed, 1500);
    nat::setModelAsNoLongerNeeded(key);
    if (!nat::doesEntityExist(outPed)) {
        outPed = Ped{};
        return false;
    }
    nat::setEntityVisible(outPed, true);
    nat::freezeEntityPosition(outPed, true);
    nat::setEntityInvincible(outPed, true);
    nat::setBlockingOfNonTemporaryEvents(outPed, true);
    WAIT(120);
    if (!nat::doesEntityExist(outPed)) {
        outPed = Ped{};
        return false;
    }

    // Apply deterministic OutfitRecord Look if specified
    if (lookIdx >= 0 && metaped_detail::initMetaPed()) {
        std::vector<uint32_t> beforeItems;
        std::vector<metaped_detail::WornItem> bw;
        if (metaped_detail::readWorn(outPed, bw)) {
            for (const auto& w : bw) {
                if (w.item) beforeItems.push_back(w.item);
            }
        }
        if (metaped_detail::applyWholeLook(outPed, key, lookIdx, lookId)) {
            const ULONGLONG t0 = GetTickCount64();
            while ((GetTickCount64() - t0) < 1200ULL) {
                WAIT(70);
                if (!nat::doesEntityExist(outPed)) {
                    outPed = Ped{};
                    return false;
                }
                std::vector<metaped_detail::WornItem> cw;
                if (metaped_detail::readWorn(outPed, cw)) {
                    std::vector<uint32_t> cur;
                    for (const auto& w : cw) {
                        if (w.item) cur.push_back(w.item);
                    }
                    if (cur != beforeItems) break;
                }
            }
            WAIT(100);
        }
    }
    return nat::doesEntityExist(outPed);
}

inline void removeCategoriesDirect(Ped ped, const std::vector<uint32_t>& cats) {
    using namespace metaped_detail;
    if (cats.empty() || !initMetaPed() || !nat::doesEntityExist(ped)) return;
    uint64_t cp = 0, mp = 0;
    if (getObjects(ped, &cp, &mp)) {
        const Slice sl{cats.data(), static_cast<uint32_t>(cats.size()), 0};
        guardedRemove(cp, &sl);
    }
}

inline void removeItemDirect(Ped ped, uint32_t itemHash) {
    using namespace metaped_detail;
    if (!itemHash || !initMetaPed() || !nat::doesEntityExist(ped)) return;
    uint64_t cp = 0, mp = 0;
    if (getObjects(ped, &cp, &mp) && readable(cp + kEcsOff, 4)) {
        uint32_t ecs = 0;
        std::memcpy(&ecs, reinterpret_cast<const void*>(cp + kEcsOff), 4);
        if (ecs) guardedRemoveItem(ecs, itemHash);
    }
    removeItem(ped, itemHash);
}

inline void stripNpcTattoos(Ped ped) {
    // Verified tattoo categories from s_f_y_ff_starlet_00 / tattoo parlour NPCs (keeps face makeup intact)
    static const uint32_t kTattooCats[] = {
        0x399A9C28u, // tattoostomach
        0xED13B364u,
        0x5939FFE0u,
        0x413DA039u,
        0xF3A56B84u,
        0xB249C93Bu,
        0xC3F0FF7Du,
        0xE6DDD8D7u,
        0x2E3FF261u,
    };
    std::vector<uint32_t> cats(std::begin(kTattooCats), std::end(kTattooCats));
    removeCategoriesDirect(ped, cats);
    WAIT(100);
}

// Strips random default male clothing without adding nude anatomy
inline void stripMaleDefaultOutfit(Ped ped) {
    using namespace metaped_detail;
    if (!initMetaPed() || !nat::doesEntityExist(ped)) return;
    std::vector<uint32_t> cats;
    cats.reserve(128);
    for (uint32_t c : kTorsoCats)    cats.push_back(c);
    for (uint32_t c : kLowerCats)    cats.push_back(c);
    for (uint32_t c : kFeetCats)     cats.push_back(c);
    for (uint32_t c : kHandsCats)    cats.push_back(c);
    for (uint32_t c : kHeadgearCats) cats.push_back(c);
    for (uint32_t c : kBodyGearCats) cats.push_back(c);
    removeCategoriesDirect(ped, cats);
    WAIT(160);
}

// State-7 safe catalog item equip matching Kerosene wardrobe.cpp & BodyDetails.cpp:
// - Uses exact pack=0u in BuildItemKey (0x01A67930) for catalog pieces, falling back to kBasePack only if needed
// - Hairstyles MUST be equipped BEFORE Hair Color (strip all 6 hair/hairstrands cats first, wear, waitPedReadyToRender)
// - Hair Color is equipped AFTER Hairstyles (capture beforeWorn, wear new tint, waitPedReadyToRender, remove old haircolor by item hash)
inline bool equipCatalogPieceOnce(Ped ped, uint32_t item, uint32_t pack, uint32_t gender, uint32_t replaceCat,
                                  const std::function<void(const char*)>& logFn = nullptr) {
    using namespace metaped_detail;
    if (!initMetaPed() || !item || !nat::doesEntityExist(ped)) return false;

    // Build native PieceKey with pack=0u first (exact Kerosene & BodyDetails behavior for catalog items!)
    PieceKey pk{};
    bool ready = false;
    {
        alignas(16) uint8_t bkey[16] = {};
        uint32_t got = 0;
        if (guardedBuild(item, gender, pack, bkey) == 1) std::memcpy(&got, bkey, 4);
        if (got != item && pack != kBasePack) {
            if (guardedBuild(item, gender, kBasePack, bkey) == 1) std::memcpy(&got, bkey, 4);
        }
        if (got == item) {
            bkey[10] = 0x0Fu;  // every LOD (matches Kerosene allLods & 0x02F800E0)
            std::memcpy(&pk.lo, bkey, 8);
            std::memcpy(&pk.hi, bkey + 8, 4);
            int res = guardedResident(bkey);
            if (res != 1) {
                const ULONGLONG t0 = GetTickCount64();
                ULONGLONG nextReq  = 0;
                while (res != 1 && (GetTickCount64() - t0) < 3000ULL) {
                    const ULONGLONG now = GetTickCount64();
                    if (now >= nextReq) {
                        guardedRequest(bkey);
                        nextReq = now + 450ULL;
                    }
                    WAIT(70);
                    res = guardedResident(bkey);
                }
            }
            ready = (res == 1);
        }
    }
    if (!ready || !nat::doesEntityExist(ped)) return false;

    // Capture worn items BEFORE equipping so we cleanly replace older items in the same category afterwards
    std::vector<WornItem> beforeWorn;
    readWorn(ped, beforeWorn);

    // For Hairstyles: strip ALL 6 hair + hairstrands categories FIRST (matches Kerosene wardrobe.cpp L1810!)
    // For Hair Color: NEVER remove haircolor before wearing; equip new tint AFTER hairstyle, then remove old haircolor by item hash.
    if (replaceCat == cat::kHair) {
        static const uint32_t kAllHairCats[] = {
            cat::kHair, cat::kAltHair, cat::kProxyHair,
            cat::kHairStrands, cat::kAltHairStrands, cat::kProxyHairStrands,
        };
        for (const WornItem& w : beforeWorn) {
            for (uint32_t hc : kAllHairCats) {
                if (w.cat == hc && w.item && w.item != item) {
                    removeItemDirect(ped, w.item);
                    break;
                }
            }
        }
        removeCategoriesDirect(ped, std::vector<uint32_t>(std::begin(kAllHairCats), std::end(kAllHairCats)));
        WAIT(120);
        waitPedReadyToRender(ped, 900);
        readWorn(ped, beforeWorn);
    }

    waitPedReadyToRender(ped, 700);
    bool wearOk = false;
    for (int retry = 0; retry < 3; ++retry) {
        if (!nat::doesEntityExist(ped)) return false;
        wearOk = nat::wearMetaPedPiece(ped, pk.lo, pk.hi, true);
        if (wearOk) break;
        WAIT(80);
    }
    if (!wearOk) return false;

    uint32_t landedCat = replaceCat;
    bool seen = false;
    for (int poll = 0; poll < 12; ++poll) {
        WAIT(70);
        if (!nat::doesEntityExist(ped)) return false;
        std::vector<WornItem> now;
        if (readWorn(ped, now)) {
            for (const WornItem& w : now) {
                if (w.item == item) {
                    seen = true;
                    if (w.cat) landedCat = w.cat;
                    break;
                }
            }
            if (seen) break;
        }
    }
    if (seen && (replaceCat == cat::kHair || replaceCat == cat::kHairColor)) {
        waitPedReadyToRender(ped, 900);
    }

    // Remove any superseded old piece in the same category via direct engine RemoveMetaPedItem
    int removedCnt = 0;
    if (seen && landedCat != 0 && (replaceCat != 0 || landedCat == cat::kHair || landedCat == cat::kHairColor)) {
        std::vector<WornItem> now;
        if (readWorn(ped, now)) {
            for (const WornItem& w : now) {
                if (w.cat == landedCat && w.item && w.item != item) {
                    removeItemDirect(ped, w.item);
                    ++removedCnt;
                }
            }
        }
        // Also remove any old item recorded in beforeWorn for this exact category (matches BodyDetails.cpp L2361!)
        for (const WornItem& old : beforeWorn) {
            if (old.cat == landedCat && old.item && old.item != item) {
                removeItemDirect(ped, old.item);
                ++removedCnt;
            }
        }
        if (removedCnt > 0) {
            WAIT(100);
            waitPedReadyToRender(ped, 900);
        }
    }
    if (seen && (replaceCat == cat::kHair || replaceCat == cat::kHairColor)) {
        WAIT(160);
        waitPedReadyToRender(ped, 900);
        if (logFn) {
            char buf[224];
            std::snprintf(buf, sizeof(buf),
                          "PhotoScene: equip %s item=%08X key=%016llX:%08X cat=%08X replaced=%d",
                          (replaceCat == cat::kHair) ? "HAIR" : "HAIRCOLOR",
                          item, static_cast<unsigned long long>(pk.lo), pk.hi, landedCat, removedCnt);
            logFn(buf);
        }
    }
    return seen;
}

inline bool equipCatalogPiece(Ped ped, const CatalogPieceSpec& spec, uint32_t gender,
                              const std::function<void(const char*)>& logFn = nullptr) {
    if (spec.item && equipCatalogPieceOnce(ped, spec.item, spec.pack, gender, spec.replaceCat, logFn)) {
        return true;
    }
    if (spec.fallback && equipCatalogPieceOnce(ped, spec.fallback, spec.pack, gender, spec.replaceCat, logFn)) {
        return true;
    }
    return false;
}

inline void applyWetGloss(Ped ped) {
    if (!nat::doesEntityExist(ped)) return;
    if (nativeExists(wet_nid::SET_PED_WETNESS_HEIGHT)) {
        vh::invoke<void>(wet_nid::SET_PED_WETNESS_HEIGHT, ped, 1.95f);
    }
    if (nativeExists(wet_nid::SET_PED_WETNESS_AMOUNT)) {
        vh::invoke<void>(wet_nid::SET_PED_WETNESS_AMOUNT, ped, 0.45f);
    }
    if (nativeExists(wet_nid::SET_PED_SWEAT)) {
        vh::invoke<void>(wet_nid::SET_PED_SWEAT, ped, 0.65f);
    }
    if (nativeExists(wet_nid::START_PED_WETNESS_EFFECT)) {
        vh::invoke<void>(wet_nid::START_PED_WETNESS_EFFECT, ped);
    }
}

// ============================================================================
//  The 4 Reference Scene Characters (Hero Story Faces!)
// ============================================================================
inline std::vector<CharacterRecipe> buildReferenceRecipes() {
    std::vector<CharacterRecipe> out;
    out.reserve(4);

    // ---- Actor 0: Woman 1 (Left) ----
    // Verified gorgeous young face (cs_tr1_influencer), pink ombre hair, large round perky breasts, shaved,
    // pendant necklace, silver bracelet, white socks + pink closed-toe high heels (+ compact black handbag prop).
    {
        CharacterRecipe r{};
        r.label            = "Woman 1 (Pink)";
        r.candidates       = {
            {"cs_tr1_influencer",                        -1, 0u},
            {"a_f_y_aa_sugarbaby_swim_mixed_high_00",    -1, 0u},
            {"a_f_y_aa_touristgeneral_mixed_mixed_mid_00", 10, 0xBF7DBCEAu},
        };
        r.isFemale         = true;
        r.stripNude        = true;
        r.stripTattoos     = true;
        r.stripHeavyMakeup = true;
        r.glossyWetSkin    = false;
        r.femApp.nipples     = true;
        r.femApp.areolaStyle = 0;   // pale pink/fair areolas
        r.femApp.genitals    = true;
        r.femApp.genitalPack = -1;
        r.femApp.pubicStyle  = 0;   // cleanly shaved
        r.exprs = {
            {expr_id::kBreastSizeMore,    0.72f},
            {expr_id::kBreastRoundMore,   0.55f},
            {expr_id::kBreastHeightMore,  0.00f},
            {expr_id::kBreastHeightLess,  0.55f},
            {expr_id::kBreastSpacingLess, 0.25f},
            {expr_id::kCleavageMore,      0.45f},
            {expr_id::kBellyFatLess,      0.55f},
            {expr_id::kButtSizeMore,      0.20f},
        };
        // Hairstyles FIRST, Hair Color SECOND (matches Kerosene & BodyDetails; pack=0u uses default catalog key)
        r.pieces = {
            {0x0099FBBCu, 0xC803C0B1u, 0u, cat::kHair},      // Platinum-Pink Ombre Straight Lob
            {0x2E1280D4u, 0x6478EDA0u, 0u, cat::kHairColor}, // Pastel Pink (barber_women)
            {0xBB637E12u, 0x94BC036Du, 0u, cat::kNecklaces}, // Large Opal Pendant (silver/blue)
            {0xA9B46385u, 0x4AEA826Du, 0u, cat::kBracelets}, // Silver Double Chain Bracelet
            {0x12510F45u, 0xC04F175Au, 0u, cat::kSocks},     // Plain Sports Socks | White
            {0x03A51574u, 0xE4E0AC2Du, 0u, cat::kShoes},     // Pointed Toe Court Shoes | Light Pink
        };
        out.push_back(std::move(r));
    }

    // ---- Actor 1: Woman 2 (Center — Young Tanned Latina) ----
    // Strictly young (age=0x01) tanned Latina beauty (user-saved #16 nightlife_sexy look 4 -> Cuban dancer -> #13 tourist look 27),
    // dark brown high messy bun with wavy face-framing strands, small gold earrings, natural pubic hair,
    // glossy wet skin sheen, gold ankle-strap stilettos.
    {
        CharacterRecipe r{};
        r.label            = "Woman 2 (Bun)";
        r.candidates       = {
            {"a_f_y_aa_nightlife_sexy_mixed_mid_00",       4, 0xCE8DD7BAu}, // Saved #16: young Hispanic/Latina, clean face, 0 tattoos
            {"s_f_y_aa_dancernine1ninecuban_00",          -1, 0u},          // Pure young Cuban Latina club dancer
            {"a_f_y_aa_touristgeneral_mixed_mixed_mid_00", 27, 0x40FB3F0Fu},// Saved #13: young Hispanic/Latina, 0 eye makeup, 0 tattoos
            {"a_f_y_aa_sugarbaby_beachpop_mixed_high_00", -1, 0u},
        };
        r.isFemale         = true;
        r.stripNude        = true;
        r.stripTattoos     = true;
        r.stripHeavyMakeup = true;
        r.glossyWetSkin    = true;
        r.femApp.nipples     = true;
        r.femApp.areolaStyle = -1;
        r.femApp.genitals    = true;
        r.femApp.genitalPack = -1;
        r.femApp.pubicStyle  = 2;   // natural pubic hair
        r.exprs = {
            {expr_id::kBreastSizeMore,   0.45f},
            {expr_id::kBreastRoundMore,  0.38f},
            {expr_id::kBreastHeightMore, 0.00f},
            {expr_id::kBreastHeightLess, 0.25f},
            {expr_id::kBellyFatLess,     0.42f},
        };
        r.pieces = {
            {0x75E3010Bu, 0x79C707CFu, 0u, cat::kHair},      // High Loose Bun & Wavy Framing (FIRST!)
            {0xAFA8B4C2u, 0xCA00E972u, 0u, cat::kHairColor}, // Intense Dark Brown (SECOND!)
            {0x5FFFB2A2u, 0x6851E279u, 0u, cat::kPiercings}, // Earlobe Huggie Hoop Set | Pale Gold
            {0x40BF0C35u, 0x2BEAB321u, 0u, cat::kShoes},     // Ankle Strap Stilettos | Gold
        };
        out.push_back(std::move(r));
    }

    // ---- Actor 2: Woman 3 (Right — Young Fair Redhead) ----
    // Strictly young (age=0x01) fair-skinned beauty (user-saved #6 starlet look 4 clean -> saved #10/#12 tourist look 10),
    // INTENSE RED long center-parted hair (hairstyle FIRST, Intense Red tint SECOND!), slim petite build,
    // small silver earrings, black tights, black ankle-strap stilettos.
    {
        CharacterRecipe r{};
        r.label            = "Woman 3 (Red)";
        r.candidates       = {
            {"s_f_y_ff_starlet_00",                        4, 0x5B7D71B7u}, // Saved #6: young fair starlet, NO heavy eyeshadow, 0 tattoos
            {"a_f_y_aa_touristgeneral_mixed_mixed_mid_00", 10, 0xBF7DBCEAu},// Saved #10/#12: young clean face, 0 tattoos
            {"a_f_y_aa_sugarbaby_swim_mixed_high_00",     -1, 0u},
            {"a_f_y_aa_localbeachpop_sexy_mixed_mid_00",  -1, 0u},
        };
        r.isFemale         = true;
        r.stripNude        = true;
        r.stripTattoos     = true;
        r.stripHeavyMakeup = true;
        r.glossyWetSkin    = false;
        r.femApp.nipples     = true;
        r.femApp.areolaStyle = 0;
        r.femApp.genitals    = true;
        r.femApp.genitalPack = -1;
        r.femApp.pubicStyle  = 0;
        r.exprs = {
            {expr_id::kBreastSizeLess,   0.15f},
            {expr_id::kBreastHeightMore, 0.00f},
            {expr_id::kBreastHeightLess, 0.25f},
            {expr_id::kBellyFatLess,     0.50f},
        };
        r.pieces = {
            {0xC803C0B1u, 0xE5B081A3u, 0u, cat::kHair},      // Long High-Volume Center Part (FIRST!)
            {0x6FCE18C7u, 0x0106D882u, 0u, cat::kHairColor}, // Intense Red (barber_women) — applied AFTER hairstyle!
            {0x0DCFC490u, 0x199D5509u, 0u, cat::kPiercings}, // Small Silver Earrings
            {0x5D61BA5Bu, 0x7D8094C9u, 0u, cat::kPants},     // Fishnet Tights | Black
            {0xFA01D66Fu, 0x6FFAF0AEu, 0u, cat::kShoes},     // Ankle Strap Stilettos | Black Leather
        };
        out.push_back(std::move(r));
    }

    // ---- Actor 3: Man (Photographer, Foreground Right) ----
    // Older grey-haired man, glasses, black long-sleeve jacket over black crewneck, black pants,
    // black loafers, shoulder bag strap (+ smartphone prop held vertically between both hands, screen toward camera).
    {
        CharacterRecipe r{};
        r.label         = "Photographer";
        r.candidates    = {
            {"a_m_o_aa_genpopretireecasual_mixed_mixed_mid_00", -1, 0u},
            {"a_m_o_aa_sugardaddy_mixed_mixed_high_00",         -1, 0u},
        };
        r.isFemale      = false;
        r.stripNude     = false;
        r.glossyWetSkin = false;
        r.pieces = {
            {0xAE893A57u, 0x89D3BD7Cu, 0u, cat::kHair},      // Short Slick Back (FIRST!)
            {0x46D958D3u, 0x74BFAD8Bu, 0u, cat::kHairColor}, // Intense Platinum / silver-grey (SECOND!)
            {0x362FD96Eu, 0xCEE6F64Du, 0u, cat::kShades},    // Square Navigators | Silver & Clear
            {0xF8511DD0u, 0x1DA98913u, 0u, cat::kTShirts},   // Long Sleeve Crew Neck | Black
            {0x89CF7151u, 0x9519B992u, 0u, cat::kJackets},   // Double Pocket Zip Jacket | Black
            {0x7F78BCDDu, 0xA39C3BEAu, 0u, cat::kPants},     // Slim Stretch Chinos | Black
            {0xC6928412u, 0x64C3DC17u, 0u, cat::kShoes},     // Penny Loafers | Black Leather
            {0xBB535BE5u, 0x00000000u, 0u, cat::kBagStraps}, // Backpack Bag Strap 1
        };
        out.push_back(std::move(r));
    }

    return out;
}

inline void deleteSpawnedPed(Ped ped) {
    if (!nat::doesEntityExist(ped)) return;
    nat::setEntityAsMissionEntity(ped, true, true);
    alignas(16) Entity ref = ped;
    if (nativeExists(prop_nid::DELETE_ENTITY)) {
        vh::invoke<void>(prop_nid::DELETE_ENTITY, reinterpret_cast<Any>(&ref));
    }
}

inline bool spawnAndDressCharacter(const CharacterRecipe& r, Vector3 pos, float headingRad,
                                   SpawnedActorResult& out,
                                   const std::function<void(const char*)>& logFn = nullptr) {
    out = SpawnedActorResult{};
    Ped ped{};
    const char* chosenModel = "";
    for (const ModelCandidate& mc : r.candidates) {
        Ped tryPed{};
        if (!streamAndSpawnPed(mc.name, pos, headingRad, mc.lookIdx, mc.lookId, tryPed)) {
            continue;
        }
        // For nude female characters, verify the model actually has base body layers (basetops+basebottoms or bodyuppers+bodylowers)
        if (r.stripNude && !nat::isPedAPlayer(tryPed) && metaped_detail::initMetaPed()) {
            std::vector<metaped_detail::WornItem> w;
            if (!metaped_detail::readWorn(tryPed, w) || !metaped_detail::hasBodyLayers(w)) {
                if (logFn) {
                    char buf[192];
                    std::snprintf(buf, sizeof(buf),
                                  "PhotoScene: skipping '%s' for '%s' (no nude body layers)",
                                  mc.name, r.label);
                    logFn(buf);
                }
                deleteSpawnedPed(tryPed);
                WAIT(60);
                continue;
            }
        }
        ped         = tryPed;
        chosenModel = mc.name;
        break;
    }
    if (!ped.valid() || !nat::doesEntityExist(ped)) {
        if (logFn) {
            char buf[160];
            std::snprintf(buf, sizeof(buf), "PhotoScene: failed to spawn '%s'", r.label);
            logFn(buf);
        }
        return false;
    }

    const int bodyG = metaped_detail::readBodyGender(ped);
    const uint32_t gender = (bodyG >= 0) ? static_cast<uint32_t>(bodyG) : (r.isFemale ? 0u : 1u);

    // 1. Strip existing clothes (and apply nude anatomy for the 3 women)
    if (r.stripNude) {
        undressPed(ped, 0xFFFFFFFFu, /*fullStrip=*/true, /*applyAnatomy=*/true, &r.femApp, nullptr);
        WAIT(140);
    } else {
        stripMaleDefaultOutfit(ped);
    }
    if (r.stripTattoos) {
        stripNpcTattoos(ped);
    }
    if (r.stripHeavyMakeup) {
        removeCategoriesDirect(ped, {cat::kMakeupEyeshadow, cat::kMakeupEyeliner});
        WAIT(80);
    }

    // 2. Equip curated catalog pieces (Hairstyles FIRST, Hair Color SECOND, then accessories/socks/shoes/clothes)
    int equipped = 0;
    for (const CatalogPieceSpec& ps : r.pieces) {
        if (!nat::doesEntityExist(ped)) return false;
        if (equipCatalogPiece(ped, ps, gender, logFn)) {
            ++equipped;
        }
    }

    // 3. Apply CrExpressions body morphs (bust size, roundness, slim waist)
    if (!r.exprs.empty() && nat::doesEntityExist(ped)) {
        metaped_detail::applySavedExprs(ped, r.exprs);
    }

    // 4. Optional wet/glossy skin sheen (Woman 2)
    if (r.glossyWetSkin) {
        applyWetGloss(ped);
    }

    if (logFn) {
        uint32_t hairItem = 0, strandItem = 0, hcItem = 0, shoeItem = 0, sockItem = 0;
        int hairCnt = 0, strandCnt = 0, hcCnt = 0;
        std::vector<metaped_detail::WornItem> fw;
        if (metaped_detail::readWorn(ped, fw)) {
            for (const auto& w : fw) {
                if (w.cat == cat::kHair)        { hairItem   = w.item; ++hairCnt; }
                if (w.cat == cat::kHairStrands) { strandItem = w.item; ++strandCnt; }
                if (w.cat == cat::kHairColor)   { hcItem     = w.item; ++hcCnt; }
                if (w.cat == cat::kShoes)       { shoeItem   = w.item; }
                if (w.cat == cat::kSocks)       { sockItem   = w.item; }
            }
        }
        char buf[352];
        std::snprintf(buf, sizeof(buf),
                      "PhotoScene: ready '%s' model='%s' gender=%u pieces=%d/%zu hair=%08X(%d) strands=%08X(%d) hc=%08X(%d) shoes=%08X socks=%08X exprs=%zu wet=%d",
                      r.label, chosenModel, gender, equipped, r.pieces.size(), hairItem, hairCnt, strandItem, strandCnt,
                      hcItem, hcCnt, shoeItem, sockItem, r.exprs.size(), r.glossyWetSkin ? 1 : 0);
        logFn(buf);
    }

    out.ped           = ped;
    out.label         = r.label;
    out.exprs         = r.exprs;
    out.glossyWetSkin = r.glossyWetSkin;
    return true;
}

// ============================================================================
//  3-Axis Auto-Oriented Live Props Controller (Handbag + Smartphone)
// ============================================================================
class PhotoSceneProps {
public:
    using SlotPosQuery = std::function<bool(Ped ped, int slot, Vector3& outPos)>;

    void init() {
        deleteOrphans();
    }

    void activate(Ped woman1, Ped woman2, Ped photographer,
                  const std::function<void(const char*)>& logFn = nullptr) {
        clear();
        active_       = true;
        woman1_       = woman1;
        woman2_       = woman2;
        photographer_ = photographer;
        lastWetMs_    = 0;

        // Real compact carry handbag (disable all pickup/interaction prompts so [F] СУМОЧКА never shows!)
        spawnProp(bag_,   {"prop_am_com_handbag_carry_01a", "prop_am_con_bag_player_handbag_02a",
                           "prop_am_con_bag_player_tote_classy_01a", "prop_am_bag_clutch_01a"},
                  nat::getEntityCoords(woman1), logFn, "handbag");
        spawnProp(phone_, {"prop_am_smartphone_01a", "prop_am_smartphone_04a", "prop_am_smartphone_02a"},
                  nat::getEntityCoords(photographer), logFn, "smartphone");
        publishOrphans();
    }

    void tick(const SlotPosQuery& querySlotPos, ULONGLONG nowMs) {
        if (!active_) return;

        // Keep Woman 2's skin gloss/wetness fresh
        if (woman2_.valid() && nat::doesEntityExist(woman2_) && (nowMs - lastWetMs_) >= 1500ULL) {
            applyWetGloss(woman2_);
            lastWetMs_ = nowMs;
        }

        // Soft warm front studio fill-light so all 3 faces stay clean, bright, and evenly lit even when backlit!
        if (woman2_.valid() && nat::doesEntityExist(woman2_) && nativeExists(prop_nid::DRAW_LIGHT_WITH_RANGE)) {
            const Vector3 p2  = nat::getEntityCoords(woman2_);
            const float   hdg = nat::getEntityHeading(woman2_);
            const Vector3 cFwd{std::sin(hdg), -std::cos(hdg), 0.0f};
            const Vector3 fillPos{
                p2.x + 1.05f * cFwd.x,
                p2.y + 1.05f * cFwd.y,
                p2.z + 0.65f
            };
            vh::invoke<void>(prop_nid::DRAW_LIGHT_WITH_RANGE, fillPos, 255, 246, 238, 3.8f, 0.85f);
        }

        // ---- 1. Position Woman 1's Compact Handbag hanging cleanly below her right elbow/forearm ----
        if (bag_.live && nat::doesEntityExist(bag_.obj) && nat::doesEntityExist(woman1_)) {
            Vector3 pElbow{}, pHand{};
            if (querySlotPos &&
                querySlotPos(woman1_, SLOT_R_FOREARM, pElbow) &&
                querySlotPos(woman1_, SLOT_R_HAND, pHand)) {
                const float hdg = nat::getEntityHeading(woman1_);
                const Vector3 cFwd{std::sin(hdg), -std::cos(hdg), 0.0f};
                const Vector3 cRight{-std::cos(hdg), -std::sin(hdg), 0.0f};
                const Vector3 cUp{0.0f, 0.0f, 1.0f};

                const Vector3 anchor{
                    0.72f * pElbow.x + 0.28f * pHand.x + 0.040f * cRight.x + 0.025f * cFwd.x,
                    0.72f * pElbow.y + 0.28f * pHand.y + 0.040f * cRight.y + 0.025f * cFwd.y,
                    0.72f * pElbow.z + 0.28f * pHand.z - (bag_.halfMid + 0.015f)
                };
                // Handbag: wide(max)=cRight, height(mid)=cUp, thin(min)=cFwd (flat side faces camera)
                placeOriented(bag_, anchor, /*mapMax=*/cRight, /*mapMid=*/cUp, /*mapMin=*/cFwd);
            }
        }

        // ---- 2. Position Photographer's Black Smartphone vertically between hands (SCREEN facing photographer/camera!) ----
        if (phone_.live && nat::doesEntityExist(phone_.obj) && nat::doesEntityExist(photographer_)) {
            Vector3 pL{}, pR{};
            if (querySlotPos &&
                querySlotPos(photographer_, SLOT_L_HAND, pL) &&
                querySlotPos(photographer_, SLOT_R_HAND, pR)) {
                const float hdg = nat::getEntityHeading(photographer_);
                const Vector3 cFwd{std::sin(hdg), -std::cos(hdg), 0.0f};
                const Vector3 cRight{-std::cos(hdg), -std::sin(hdg), 0.0f};
                const Vector3 cUp{0.0f, 0.0f, 1.0f};
                const Vector3 cBack{-cFwd.x, -cFwd.y, 0.0f};
                const Vector3 cLeft{-cRight.x, -cRight.y, 0.0f};

                const Vector3 anchor{
                    0.5f * (pL.x + pR.x) + 0.042f * cFwd.x,
                    0.5f * (pL.y + pR.y) + 0.042f * cFwd.y,
                    0.5f * (pL.z + pR.z) + 0.078f
                };
                // Verified from v3 crop: mapMid=cRight, mapMin=cFwd puts the BLACK GLASS SCREEN with icons facing photographer & camera!
                placeOriented(phone_, anchor, /*mapMax=*/cUp, /*mapMid=*/cRight, /*mapMin=*/cFwd);
            }
        }
    }

    void clear() {
        deleteProp(bag_);
        deleteProp(phone_);
        active_       = false;
        woman1_       = Ped{};
        woman2_       = Ped{};
        photographer_ = Ped{};
        publishOrphans();
    }

    bool isActive() const { return active_; }

private:
    static constexpr const char* kOrphanEnv = "OSTIMGTA_PHOTO_PROPS";

    struct LiveProp {
        Object   obj{};
        uint64_t key     = 0;
        bool     live    = false;
        Vector3  lo{}, hi{}, mid{};
        int      iMin = 0, iMid = 1, iMax = 2;
        float    halfMin = 0.01f, halfMid = 0.05f, halfMax = 0.08f;
    };

    bool      active_ = false;
    Ped       woman1_{}, woman2_{}, photographer_{};
    ULONGLONG lastWetMs_ = 0;
    LiveProp  bag_{};
    LiveProp  phone_{};

    static void spawnProp(LiveProp& lp, std::initializer_list<const char*> candidates, Vector3 pos,
                          const std::function<void(const char*)>& logFn = nullptr, const char* tag = "prop") {
        lp = LiveProp{};
        for (const char* nm : candidates) {
            const uint64_t key = modelKey64(nm);
            if (!key) continue;
            if (nativeExists(prop_nid::IS_MODEL_VALID) &&
                vh::invoke<BOOL>(prop_nid::IS_MODEL_VALID, key) == FALSE) {
                continue;
            }
            nat::requestModel(key, false);
            const ULONGLONG t0 = GetTickCount64();
            while (!nat::hasModelLoaded(key) && (GetTickCount64() - t0) < 2500ULL) {
                WAIT(20);
            }
            if (!nat::hasModelLoaded(key)) {
                nat::setModelAsNoLongerNeeded(key);
                continue;
            }
            Object obj{};
            const bool ok = (spawnObject(key, pos, &obj) != FALSE) && nat::doesEntityExist(obj);
            nat::setModelAsNoLongerNeeded(key);
            if (!ok) continue;

            nat::setEntityAsMissionEntity(obj, true, true);
            nat::setEntityCollision(obj, false, false, false);
            nat::freezeEntityPosition(obj, true);
            // Suppress all HUD carry/loot/pickup prompts (e.g. "[F] СУМОЧКА") on decorative props!
            if (nativeExists(prop_nid::SET_ENTITY_INTERACTION_ENABLED)) {
                for (int slot = 0; slot < 4; ++slot) {
                    vh::invoke<void>(prop_nid::SET_ENTITY_INTERACTION_ENABLED, obj, slot, FALSE, FALSE);
                }
            }
            if (nativeExists(prop_nid::SET_ENTITY_TARGETTABLE)) {
                vh::invoke<void>(prop_nid::SET_ENTITY_TARGETTABLE, obj, FALSE, 0x1FFF);
            }

            Vector3 lo{}, hi{};
            if (!nat::getModelDimensions(key, lo, hi)) {
                lo = {-0.04f, -0.01f, -0.08f};
                hi = {+0.04f, +0.01f, +0.08f};
            }
            lp.obj  = obj;
            lp.key  = key;
            lp.live = true;
            lp.lo   = lo;
            lp.hi   = hi;
            lp.mid  = {0.5f * (lo.x + hi.x), 0.5f * (lo.y + hi.y), 0.5f * (lo.z + hi.z)};

            const float h[3] = {
                0.5f * std::fabs(hi.x - lo.x),
                0.5f * std::fabs(hi.y - lo.y),
                0.5f * std::fabs(hi.z - lo.z)
            };
            int ord[3] = {0, 1, 2};
            std::sort(ord, ord + 3, [&](int a, int b) { return h[a] < h[b]; });
            lp.iMin    = ord[0];
            lp.iMid    = ord[1];
            lp.iMax    = ord[2];
            lp.halfMin = h[ord[0]];
            lp.halfMid = h[ord[1]];
            lp.halfMax = h[ord[2]];
            if (logFn) {
                char buf[224];
                std::snprintf(buf, sizeof(buf),
                              "PhotoScene: prop[%s]='%s' dim=(%.3f x %.3f x %.3f)m ord=(%d,%d,%d)",
                              tag, nm, 2.0f * lp.halfMax, 2.0f * lp.halfMid, 2.0f * lp.halfMin,
                              lp.iMax, lp.iMid, lp.iMin);
                logFn(buf);
            }
            return;
        }
    }

    static void deleteProp(LiveProp& lp) {
        if (lp.live && nat::doesEntityExist(lp.obj)) {
            nat::setEntityAsMissionEntity(lp.obj, true, true);
            alignas(16) Entity ref = lp.obj;
            if (nativeExists(prop_nid::DELETE_ENTITY)) {
                vh::invoke<void>(prop_nid::DELETE_ENTITY, reinterpret_cast<Any>(&ref));
            }
        }
        lp = LiveProp{};
    }

    static Vector3 cross3(Vector3 a, Vector3 b) {
        return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
    }
    static float dot3(Vector3 a, Vector3 b) {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    static Quat colsToQuat(Vector3 c0, Vector3 c1, Vector3 c2) {
        const float m00 = c0.x, m01 = c1.x, m02 = c2.x;
        const float m10 = c0.y, m11 = c1.y, m12 = c2.y;
        const float m20 = c0.z, m21 = c1.z, m22 = c2.z;
        const float tr = m00 + m11 + m22;
        Quat q{};
        if (tr > 0.0f) {
            const float s = 0.5f / std::sqrt(tr + 1.0f);
            q = {(m21 - m12) * s, (m02 - m20) * s, (m10 - m01) * s, 0.25f / s};
        } else if (m00 > m11 && m00 > m22) {
            const float s = 2.0f * std::sqrt(1.0f + m00 - m11 - m22);
            q = {0.25f * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s};
        } else if (m11 > m22) {
            const float s = 2.0f * std::sqrt(1.0f + m11 - m00 - m22);
            q = {(m01 + m10) / s, 0.25f * s, (m12 + m21) / s, (m02 - m20) / s};
        } else {
            const float s = 2.0f * std::sqrt(1.0f + m22 - m00 - m11);
            q = {(m02 + m20) / s, (m12 + m21) / s, 0.25f * s, (m10 - m01) / s};
        }
        return q;
    }

    static void placeOriented(const LiveProp& lp, Vector3 worldCenter,
                              Vector3 mapMax, Vector3 mapMid, Vector3 mapMin) {
        Vector3 cols[3] = {};
        cols[lp.iMax] = mapMax;
        cols[lp.iMid] = mapMid;
        cols[lp.iMin] = mapMin;

        if (dot3(cross3(cols[0], cols[1]), cols[2]) < 0.0f) {
            cols[lp.iMin] = {-cols[lp.iMin].x, -cols[lp.iMin].y, -cols[lp.iMin].z};
        }

        const Quat    q = colsToQuat(cols[0], cols[1], cols[2]);
        const Vector3 e = quatToEulerZXY(q);

        const Vector3 rMid{
            cols[0].x * lp.mid.x + cols[1].x * lp.mid.y + cols[2].x * lp.mid.z,
            cols[0].y * lp.mid.x + cols[1].y * lp.mid.y + cols[2].y * lp.mid.z,
            cols[0].z * lp.mid.x + cols[1].z * lp.mid.y + cols[2].z * lp.mid.z
        };
        const Vector3 pos{worldCenter.x - rMid.x, worldCenter.y - rMid.y, worldCenter.z - rMid.z};

        if (nativeExists(prop_nid::SET_ENTITY_COORDS_NO_OFFSET)) {
            vh::invoke<void>(prop_nid::SET_ENTITY_COORDS_NO_OFFSET, lp.obj, pos, FALSE, FALSE, FALSE, -1.0f);
        } else {
            nat::setEntityCoords(lp.obj, pos, false, false, false, false, -1.0f);
        }
        nat::setEntityRotation(lp.obj, e);
        nat::freezeEntityPosition(lp.obj, true);
    }

    void publishOrphans() const {
        std::string s;
        char buf[64];
        auto put = [&](const LiveProp& lp) {
            if (!lp.live) return;
            std::snprintf(buf, sizeof(buf), "%llx %llx %llx ",
                          static_cast<unsigned long long>(lp.obj.a),
                          static_cast<unsigned long long>(lp.obj.b),
                          static_cast<unsigned long long>(lp.key));
            s += buf;
        };
        put(bag_);
        put(phone_);
        SetEnvironmentVariableA(kOrphanEnv, s.empty() ? nullptr : s.c_str());
    }

    void deleteOrphans() {
        char buf[512];
        const DWORD n = GetEnvironmentVariableA(kOrphanEnv, buf, sizeof(buf));
        if (n == 0 || n >= sizeof(buf)) return;
        std::istringstream ss(buf);
        Entity e{};
        uint64_t key = 0;
        while (ss >> std::hex >> e.a >> e.b >> key) {
            if (nat::doesEntityExist(e) && nat::getEntityModel(e) == key) {
                nat::setEntityAsMissionEntity(e, true, true);
                alignas(16) Entity ref = e;
                if (nativeExists(prop_nid::DELETE_ENTITY)) {
                    vh::invoke<void>(prop_nid::DELETE_ENTITY, reinterpret_cast<Any>(&ref));
                }
            }
        }
        SetEnvironmentVariableA(kOrphanEnv, nullptr);
    }
};

inline PhotoSceneProps g_photoProps;

}  // namespace ostim::photo_scene
