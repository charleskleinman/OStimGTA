// src/undress_metaped.h — Safe GTA VI (1.0.2.1 / VODKA) MetaPed undress/redress & skin-matched anatomy.
// Reuses verified RVAs, struct offsets, State-7 streaming protection, donor pinning, and hole-free
// stripping rules from BodyDetails.cpp & MODDING_GUIDE.md.
// All SEH (__try/__except) is strictly isolated in pure-C guardedXxx() helpers (zero C++ destructors).
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

#include "addr_resolver.h"
#include "appearance_config.h"
#include "natives.h"
#include "saved_characters.h"
#include "vicepeds_compat.h"
#include "vsu_undress.h"

namespace ostim {

namespace metaped_detail {

// ---- Verified GTA VI 1.0.2.1 Build Fingerprint & RVAs ----
constexpr uint32_t kBuildStamp     = 1794606036u;
constexpr uint32_t kImageSize      = 0x0B06D000u;

// Known-build values; replaced only by applyResolvedAddresses() on an opted-in unknown build.
inline    uint64_t kResolveRva     = 0x0526E340ull;  // ResolvePed(const uint64_t ref[2]) -> CPed*
inline    uint64_t kMetaRva        = 0x00FE83B0ull;  // GetMetaPed(uint32_t ecs) -> CMetaPed*
inline    uint64_t kRemoveRva      = 0x027AB720ull;  // RemoveCategories(CPed*, const Slice*, void*, uint8_t flags=0)
inline    uint64_t kKeyRva         = 0x01A67930ull;  // BuildItemKey(uint8_t key16[16], uint32_t item, uint32_t gender, uint32_t pack)
inline    uint64_t kResidentRva    = 0x019E4DD0ull;  // IsMetaPedAssetResident(const uint8_t key16[16]) -> uint8_t
inline    uint64_t kRequestRva     = 0x007A0E80ull;  // RequestMetaPedAsset(...)
inline    uint64_t kModelRva       = 0x000BF810ull;  // ModelInfo(uint64_t key, uint32_t* numOut, uint8_t skipCheck)
inline    uint64_t kLookRva        = 0x05B56080ull;  // DefaultLook(uint8_t key16[16], uint32_t modelNum, uint32_t lookIdx)
inline    uint64_t kRecordRva      = 0x02778940ull;  // OutfitRecord(const uint8_t key16[16]) -> rec*
inline    uint64_t kDressRva       = 0x019E4E60ull;  // DirectEquipItem(CPed*, const uint8_t key16[16], mode=2, stamp, del, del)
inline    uint64_t kRemoveItemRva  = 0x019E50C0ull;  // RemoveMetaPedItem(uint32_t ecs, uint32_t item, uint32_t hideProxy)
inline    uint64_t kLookupRva      = 0x00065FB0ull;  // LookupItem(uint32_t gender, uint32_t item) -> itemDef*
inline    uint64_t kGateRva        = 0x03E49960ull;  // LookupIntimateGate (tag 0x92F4B557)
inline    uint64_t kExprObjRva     = 0x04D9FA40ull;  // GetAnimRoot(uint32_t ecs) -> void*
inline    uint64_t kSetExprRva     = 0x04F95310ull;  // SetExpr(void* realExprObj, uint32_t hash, float val)
inline    uint64_t kExprIdx1Rva    = 0x0ABC3B18ull;  // CrExpressions layer 1 node type byte
inline    uint64_t kExprIdx2Rva    = 0x099A9FE8ull;  // CrExpressions layer 2 node type byte
inline    uint64_t kExprIdx3Rva    = 0x0A95DF30ull;  // CrExpressions layer 3 expr slot type byte
inline    uint64_t kRvaEngineLock  = 0x0AAD44E0ull;  // Global recursive engine lock struct (void*)
inline    uint64_t kRvaLockAcquire = 0x00004B40ull;  // EngineLockAcquire(void* lock)
inline    uint64_t kRvaLockRelease = 0x04D9DAB0ull;  // EngineLockRelease(void* lock)

// ---- Verified Struct Offsets ----
constexpr uint32_t kModelInfoOff   = 0x20u;
constexpr uint32_t kFiledOff       = 0x21Cu;
constexpr uint32_t kGenderOff      = 0x264u;
constexpr uint32_t kGenderOther    = 0xF6A70676u;
constexpr uint32_t kStampOff       = 0x3D8u;
constexpr uint32_t kEcsOff         = 0x9Cu;
constexpr uint32_t kCountOff       = 0x160u;
constexpr uint32_t kBlocksOff      = 0x168u;
constexpr uint32_t kEntrySize      = 0x28u;
constexpr uint32_t kRecordOff      = 0x08u;
constexpr uint32_t kRecordScan     = 0x20u;
constexpr uint32_t kItemOff        = 0x50u;
constexpr uint32_t kCatOff         = 0x54u;
constexpr uint32_t kMaxComp        = 512u;
constexpr uint32_t kNoModel        = 0x3FFFFFu;
// r9b=0 makes 0x027AB720 load [0x04E59150(ecs)+0x2A] (0x027AB74E..0x027AB759), matching 0x019E50C0 & TAKE_OFF native.
constexpr uint8_t  kRemoveFlags    = 0x00u;
constexpr uint32_t kExprSetPed     = 0x2DEEFADDu;

// ---- Verified Prologue Signatures ----
inline constexpr uint8_t kResolveSig[]    = {0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8};
inline constexpr uint8_t kMetaSig[]       = {0x89, 0xC8, 0x25, 0x00, 0x00, 0x3E, 0x00, 0x3D, 0x00, 0x00, 0x06, 0x00};
inline constexpr uint8_t kRemoveSig[]     = {0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x85, 0xC9,
                                             0x74, 0x48, 0x83, 0x7A, 0x08, 0x00, 0x48, 0x89, 0xD7, 0x74, 0x3F, 0x8B, 0xA9, 0x9C, 0x00, 0x00, 0x00};
inline constexpr uint8_t kKeySig[]        = {0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x44, 0x89, 0xC0, 0x44, 0x89, 0xC5,
                                             0x89, 0x11, 0x44, 0x89, 0x49, 0x04, 0x66, 0xC7, 0x41, 0x09};
inline constexpr uint8_t kResidentSig[]   = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xCE, 0x48, 0x8D, 0x7C, 0x24, 0x20,
                                             0x48, 0x89, 0xF9, 0x48, 0x89, 0xF2, 0xE8};
inline constexpr uint8_t kRequestSig[]    = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x78, 0x4C, 0x89, 0xC8, 0x4C, 0x8B, 0x8C, 0x24, 0xB8, 0x00,
                                             0x00, 0x00, 0x48, 0x89, 0xCF, 0x48, 0x8B, 0x8C, 0x24, 0xB0, 0x00, 0x00, 0x00};
inline constexpr uint8_t kModelSig[]      = {0x56, 0x57, 0x55, 0x53, 0x48, 0x85, 0xC9, 0x74, 0x4B, 0x44, 0x8B, 0x15};
inline constexpr uint8_t kLookSig[]       = {0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xCE, 0xC7, 0x41, 0x08, 0x00, 0x00, 0x03, 0xFF};
inline constexpr uint8_t kRecordSig[]     = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8D, 0x74, 0x24, 0x28, 0x48, 0x89, 0xCA};
inline constexpr uint8_t kDressSig[]      = {0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xB4, 0x24, 0xD8, 0x00, 0x00, 0x00};
inline constexpr uint8_t kRemoveItemSig[] = {0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x44, 0x89, 0xC3, 0x89, 0xD6, 0x89, 0xCD, 0xE8};
inline constexpr uint8_t kLookupSig[]     = {0x0F, 0xB6, 0xC1, 0x48, 0x8D, 0x0C, 0x40, 0xC1, 0xE1, 0x04, 0x48, 0x03, 0x0D};
inline constexpr uint8_t kGateSig[]       = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x89, 0xD6, 0x89, 0xCA, 0x44, 0x89, 0xC3, 0x44, 0x89};
inline constexpr uint8_t kGatePatch[3]    = {0x31, 0xC0, 0xC3};  // xor eax, eax; ret
inline constexpr uint8_t kExprObjSig[]    = {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x17, 0x00, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x09, 0x48, 0x8B};
inline constexpr uint8_t kSetExprSig[]    = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x58};
inline constexpr uint8_t kLockAcquireSig[] = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53};
inline constexpr uint8_t kLockReleaseSig[] = {0x48, 0x8B, 0x01, 0xFF, 0x49, 0x10, 0x75, 0x2A};

// ---- Anatomy, Body & Skin Categories ----
constexpr uint32_t kCatFemaleNipples  = 0x560BFB65u;
constexpr uint32_t kCatAreolaA        = 0x0458B227u;
constexpr uint32_t kCatAreolaB        = 0x88F6A116u;
constexpr uint32_t kCatFemaleGenitals = 0xC8BC4E01u;
constexpr uint32_t kCatMaleGenitals   = 0x2A7A13A4u;
constexpr uint32_t kCatGenitalHair    = 0x8C8F5410u;
constexpr uint32_t kCatBodyHair       = 0xA228CC57u;
constexpr uint32_t kCatSkinTone       = 0x2B7F9BC8u;
constexpr uint32_t kCatBaseTops       = 0x34596CE1u;
constexpr uint32_t kCatBaseBottoms    = 0x4E347DC1u;
constexpr uint32_t kCatBodyUppers     = 0x3817131Du;
constexpr uint32_t kCatBodyLowers     = 0x44925BFDu;

constexpr uint32_t kTagSkinGroup      = 0x0E56E910u;
constexpr uint32_t kSkinWhite         = 3168376647u;
constexpr uint32_t kSkinAsian         = 3330976425u;
constexpr uint32_t kSkinHispanic      = 2467382287u;
constexpr uint32_t kSkinBlack         = 2707087522u;
constexpr uint32_t kSkinOlder         = 3925111164u;

constexpr uint32_t kBlParB            = 0x9E820110u;
constexpr uint32_t kBlParC            = 0x1A0A7F6Cu;

constexpr uint32_t kBasePack             = 0x44E21C90u;
inline constexpr uint32_t kFemaleNudistPacks[3] = {0xC152FDC0u, 0x8F1D1955u, 0x9D90363Bu};
constexpr uint32_t kMaleNudistPack       = 0x339EBDBAu;

inline constexpr const char* kFemaleDonor1 = "a_f_y_aa_nudist_nude_mixed_mid_00";
inline constexpr const char* kFemaleDonor2 = "a_f_y_aa_nudistswingersexy_nude_mixed_mid_00";
inline constexpr const char* kMaleDonor1   = "a_m_m_aa_nudist_nude_mixed_mid_00";
inline constexpr const char* kMaleDonor2   = "a_m_y_aa_nudistsexy_nude_mixed_mid_00";

constexpr uint32_t kLuciaNippleItem   = 0xC4A50FF5u;
constexpr uint32_t kLuciaAreolaAItem  = 0x9DF06B83u;
constexpr uint32_t kLuciaAreolaBItem  = 0x446B58A5u;
constexpr uint32_t kLuciaGenitalItem  = 0x5BA5864Bu;
constexpr uint32_t kJasonGenitalItem  = 0x7D49E472u;

inline constexpr uint32_t kAreolaAAll[6] = {
    0xBA216314u, 0xB6EB5CA8u, 0x7998A2D4u, 0xB3ACD627u, 0xC66BFBA5u, 0xB3339615u
};
inline constexpr uint32_t kAreolaBAll[6] = {
    0x20150FF9u, 0x0E356C3Au, 0x446B58A5u, 0x32A23513u, 0x0E356C3Au, 0x32A23513u
};

constexpr uint32_t kFemGenHair1Par    = 0xC2F009E2u;
constexpr uint32_t kFemGenHair1Child  = 0x3ABED547u;
constexpr uint32_t kFemGenHair2Par    = 0xF05464AAu;
constexpr uint32_t kFemGenHair2Child  = 0x7E843F4Du;
constexpr uint32_t kFemBodyHairPar    = 0xFB4EB459u;
constexpr uint32_t kFemBodyHairChild  = 0x87F58D72u;
constexpr uint32_t kMaleGenHair1Par   = 0x04B7A85Fu;
constexpr uint32_t kMaleGenHair1Child = 0x5A0A328Bu;
constexpr uint32_t kMaleGenHair2Par   = 0x6068D8B6u;
constexpr uint32_t kMaleGenHair2Child = 0xD3D9803Du;

// ---- Clothing Category Groups (mapped from Skyrim OStim slots) ----
inline constexpr uint32_t kTorsoCats[] = {
    0xA997270Cu, 0x05028601u, 0xF8B760F6u, // bras
    0x96B79275u, 0xCD8BFF11u, 0x30D230E5u, // bodice
    0xB4489362u, 0xD274D9B8u, 0x9B85576Fu, // tapes
    0xB26E035Du, 0x156C4292u, 0x8BE5B104u, // lingerie
    0x1FA32872u, 0x12E116B2u, 0xDBF778A1u, // swimsuit
    0x1B3E549Cu, 0xD0C4E8D3u, 0xC4F25EB5u, // shirts
    0xB7174333u, 0x2530336Du, 0x1D36A415u, // tshirts
    0x3F50F104u, 0xCDC8E407u, 0xC18815D6u, // tanktops
    0x690FFEE0u, 0x2CAA4535u, 0x332E92D8u, // sweatshirts
    0x70D4BE6Au, 0x0818A780u, 0x7C3C43E7u, // hoodies
    0xB82D0DBAu, 0xAD664D61u, 0x53D302D9u, // jackets
    0xE06D30CEu, 0xECE2D351u, 0x9DEBFCC2u, // coats
    0x485EE834u, 0x52B16A2Eu, 0x995B4F19u, // vests
    0xAC641C9Au, 0x69BE105Fu, 0x58FED40Cu, // gilets
    0xE067789Fu, 0xF6DA9DB6u, 0x98647411u, // dress
    0x596DBAB8u, 0x9C8E8332u, 0xA5314752u, // costume
    0xF6D4976Du, 0xF9DC7A39u, 0xC97D976Au, // cycling
    0x76F0E272u, 0x35C97FE3u, 0x1D59E7C9u, // aprons
    0xF8BB65BEu, 0xD61925EEu, 0x67C09EC8u, // armortorso
    0x23858DCEu, 0xDF42DDF8u, 0x12805080u, // armorarm
};

inline constexpr uint32_t kLowerCats[] = {
    0x768BC00Au, 0x3E3E663Eu, 0xC78A7E1Bu, // undies
    0xB26E035Du, 0x156C4292u, 0x8BE5B104u, // lingerie
    0x1FA32872u, 0x12E116B2u, 0xDBF778A1u, // swimsuit
    0xE067789Fu, 0xF6DA9DB6u, 0x98647411u, // dress
    0x596DBAB8u, 0x9C8E8332u, 0xA5314752u, // costume
    0xF6D4976Du, 0xF9DC7A39u, 0xC97D976Au, // cycling
    0x76F0E272u, 0x35C97FE3u, 0x1D59E7C9u, // aprons
    0x1D4C528Au, 0xC9A23663u, 0xAED56539u, // pants
    0x917311A8u, 0x49C12CE0u, 0xF5D208E9u, // shorts
    0xA0E3AB7Fu, 0xDAB87ACEu, 0xFC364CF7u, // skirts
    0x8E88BCDEu, 0xF31023B4u, 0xD8814344u, // armorleg
};

// ---- VSU (Various States of Undress) Layered Category Groups ----
// Stage 1 (Outerwear): jackets, coats, hoodies, sweatshirts, vests, gilets, aprons, armor
inline constexpr uint32_t kOuterUpperCats[] = {
    0x690FFEE0u, 0x2CAA4535u, 0x332E92D8u, // sweatshirts
    0x70D4BE6Au, 0x0818A780u, 0x7C3C43E7u, // hoodies
    0xB82D0DBAu, 0xAD664D61u, 0x53D302D9u, // jackets
    0xE06D30CEu, 0xECE2D351u, 0x9DEBFCC2u, // coats
    0x485EE834u, 0x52B16A2Eu, 0x995B4F19u, // vests
    0xAC641C9Au, 0x69BE105Fu, 0x58FED40Cu, // gilets
    0x76F0E272u, 0x35C97FE3u, 0x1D59E7C9u, // aprons
    0xF8BB65BEu, 0xD61925EEu, 0x67C09EC8u, // armortorso
    0x23858DCEu, 0xDF42DDF8u, 0x12805080u, // armorarm
};

// Stage 2 (Main upper): shirts, tshirts, tanktops, dresses, costumes, cycling
inline constexpr uint32_t kMidUpperCats[] = {
    0x1B3E549Cu, 0xD0C4E8D3u, 0xC4F25EB5u, // shirts
    0xB7174333u, 0x2530336Du, 0x1D36A415u, // tshirts
    0x3F50F104u, 0xCDC8E407u, 0xC18815D6u, // tanktops
    0xE067789Fu, 0xF6DA9DB6u, 0x98647411u, // dress
    0x596DBAB8u, 0x9C8E8332u, 0xA5314752u, // costume
    0xF6D4976Du, 0xF9DC7A39u, 0xC97D976Au, // cycling
};

// Stage 3 (Underwear upper): bras, bodice, tapes, lingerie, swimsuit
inline constexpr uint32_t kUnderUpperCats[] = {
    0xA997270Cu, 0x05028601u, 0xF8B760F6u, // bras
    0x96B79275u, 0xCD8BFF11u, 0x30D230E5u, // bodice
    0xB4489362u, 0xD274D9B8u, 0x9B85576Fu, // tapes
    0xB26E035Du, 0x156C4292u, 0x8BE5B104u, // lingerie
    0x1FA32872u, 0x12E116B2u, 0xDBF778A1u, // swimsuit
};

// Stage 2 (Main lower): pants, shorts, skirts, armorleg, dress, costume, cycling, aprons
inline constexpr uint32_t kMidLowerCats[] = {
    0x1D4C528Au, 0xC9A23663u, 0xAED56539u, // pants
    0x917311A8u, 0x49C12CE0u, 0xF5D208E9u, // shorts
    0xA0E3AB7Fu, 0xDAB87ACEu, 0xFC364CF7u, // skirts
    0x8E88BCDEu, 0xF31023B4u, 0xD8814344u, // armorleg
    0xE067789Fu, 0xF6DA9DB6u, 0x98647411u, // dress
    0x596DBAB8u, 0x9C8E8332u, 0xA5314752u, // costume
    0xF6D4976Du, 0xF9DC7A39u, 0xC97D976Au, // cycling
    0x76F0E272u, 0x35C97FE3u, 0x1D59E7C9u, // aprons
};

// Stage 3 (Underwear lower): undies, lingerie, swimsuit
inline constexpr uint32_t kUnderLowerCats[] = {
    0x768BC00Au, 0x3E3E663Eu, 0xC78A7E1Bu, // undies
    0xB26E035Du, 0x156C4292u, 0x8BE5B104u, // lingerie
    0x1FA32872u, 0x12E116B2u, 0xDBF778A1u, // swimsuit
};

inline constexpr uint32_t kFeetCats[] = {
    0xD7C6BADDu, 0xC694E875u, 0xF861E7CAu, // shoes
    0x777EC6EFu, 0x2393DFC8u, 0xABDEF141u, // boots
    0x7B420F92u, 0x0F8C1911u, 0x6034E61Eu, // socks
};

inline constexpr uint32_t kHandsCats[] = {
    0xEABE0032u, 0xBF41715Du, 0x8947A41Cu, // gloves
    0x23858DCEu, 0xDF42DDF8u, 0x12805080u, // armorarm
};

inline constexpr uint32_t kHeadgearCats[] = {
    0x9925C067u, 0x1D79B81Cu, 0xF9C3EB12u, // hats
    0x119F1244u, 0xFC12C26Eu, 0x6AA98185u, // helmets
    0x7505EF42u, 0xAD29236Eu, 0xD06BD5B2u, // masks
    0xD49A5421u, 0xBE054C73u, 0x1C1DD8CEu, // glasses
    0xAA762282u, 0x429C8851u, 0xC783FBDCu, // specs (prescription glasses)
};

// Holsters, belts, pouches, bags, straps & body gear (stripped on fullStrip / lower strip, restored on redress)
inline constexpr uint32_t kBodyGearCats[] = {
    0x7A4CDFC3u, 0xBD36AE49u, 0x3599A872u, 0xBCC9A791u, 0xC721C2ABu, 0x29972BF5u,
    0xCDD4AEB5u, 0x1B59D99Eu, 0x589AD0AEu, 0x83258230u, 0x515C25F5u, 0xD252B18Fu,
    0xB8F8D0AEu, 0x2406AF37u, 0x5519B61Au, 0x5FC29285u, 0xFE75E818u, 0xE55253E8u,
    0x284F1925u, 0xC9789984u, 0x357638EAu, 0x7939AA29u, 0x804BC50Du, 0x7B434C9Au,
    0xE42FA6F7u, 0x7FE84E9Eu, 0xFA35111Fu, 0x5B72184Au, 0x1B2AE76Cu, 0x0F334493u,
    0x4835F342u, 0x3F7F3587u, 0x35BC0933u, 0x3ABFC3EEu, 0xF833735Au, 0xF463F569u,
    0x3620668Eu, 0x5374A87Eu, 0x98C1C4CEu, 0xAE0CADF3u, 0x2BBA24D3u, 0x71C2EC23u,
    0x041E206Du, 0x877A2CF7u, 0x81332D8Cu, 0x507C807Du, 0x76F0E272u, 0x35C97FE3u,
    0x1D59E7C9u, 0x9BD332FBu, 0x2BEF17A5u, 0x3EFBF17Au, 0xE193801Eu, 0xF6C29CF8u,
    0x423D8367u, 0xECA1A362u, 0x95C392B3u, 0x813B3D06u, 0xA0D27180u, 0x874E227Fu,
    0x1C25FCFFu, 0x8D150D40u, 0xB699A081u, 0x5FA93914u, 0xB57E3AA1u, 0x9B20585Au,
    0x6A3525F3u, 0xBC87A0F7u, 0xF8F6EA7Du, 0xB6AA477Fu, 0x36F78B53u, 0x198C9A6Eu,
    0xBB96160Du, 0x1ED4D745u, 0x75060BEDu, 0x9899D996u, 0xA478703Eu, 0x6D7004FEu,
    0x3E433B5Fu, 0xEF9F3DC2u, 0x46B0D46Fu, 0x25EDE02Au, 0xBF718B3Au, 0xD2F55047u,
    0x398A31B5u,
    0xCB9390D3u, 0xB4D1B198u, 0x499877B7u, // beltattachments (fanny pack, waist gear)
    0x0BEFAAF4u, 0x2E012B8Eu, 0xD20D04A5u, // holsterswaist
    0x62835DE4u, 0xEA5195CAu, 0x53C9F582u, // armorloadout
    0xC612EE21u, 0xDBD1BC65u, 0x70D18ACEu, // anklets
};

// Stripped ONLY when base skin (bodyuppers 0x3817131D + bodylowers 0x44925BFD) is present!
inline constexpr uint32_t kSkinBackedFullCats[] = {
    0xAC82AD6Bu, 0x20AAFA4Du, 0x5E03C64Bu, // fullbody
};
inline constexpr uint32_t kSkinBackedUpperCats[] = {
    0x34596CE1u, 0xB094E700u, 0x05DCC7A8u, // basetops
};
inline constexpr uint32_t kSkinBackedLowerCats[] = {
    0x4E347DC1u, 0x6EDE472Eu, 0x121D2B2Bu, // basebottoms
};

// ---- Pure POD Structs for SEH-Isolated Engine Calls ----
struct Slice {
    const uint32_t* categories;
    uint32_t        count;
    uint32_t        reserved;
};

struct Delegate {
    const void* ctx;
    uint64_t    invoke;
    uint64_t    copy;
    uint64_t    destroy;
};

struct PieceKey {
    uint64_t lo = 0;
    uint32_t hi = 0;
};

struct WornItem {
    uint32_t item   = 0;
    uint32_t cat    = 0;
    uint64_t keyLo  = 0;
    uint32_t keyHi  = 0;
    bool     hasKey = false;
};

struct RegionsCache {
    uint64_t lo[64];
    uint64_t hi[64];
    int      n;
};

struct SkinInfo {
    uint32_t e56      = 0;
    uint32_t blItem   = 0;
    uint32_t blParent = 0;
    uint32_t skinTone = 0;
};

enum DonorSlot {
    DONOR_NONE = 0,
    DONOR_F1   = 1,
    DONOR_F2   = 2,
    DONOR_M1   = 3,
    DONOR_M2   = 4
};

using ResolveFn    = uint64_t(__fastcall*)(const void*);
using MetaFn       = uint64_t(__fastcall*)(uint32_t);
using RemoveFn     = void(__fastcall*)(uint64_t, const Slice*, void*, uint8_t);
using RemoveItemFn = void(__fastcall*)(uint32_t, uint32_t, uint32_t);
using KeyFn        = uint8_t*(__fastcall*)(uint8_t*, uint32_t, uint32_t, uint32_t);
using ResidentFn   = uint8_t(__fastcall*)(const uint8_t*);
using RequestFn    = void*(__fastcall*)(uint8_t*, const uint8_t*, uint32_t, const float*, const Delegate*, const Delegate*);
using ModelFn      = uint64_t(__fastcall*)(uint64_t, uint32_t*, uint8_t);
using LookFn       = uint8_t*(__fastcall*)(uint8_t*, uint32_t, uint32_t);
using RecordFn     = uint64_t(__fastcall*)(const uint8_t*);
using DressFn      = uint8_t(__fastcall*)(uint64_t, const uint8_t*, uint8_t, uint64_t, const Delegate*, const Delegate*);
using LookupFn     = uint64_t(__fastcall*)(uint32_t, uint32_t);
using ExprObjFn    = uint64_t(__fastcall*)(uint32_t);
using SetExprFn    = void(__fastcall*)(uint64_t, uint32_t, float);
using LockFn       = void(__fastcall*)(void*);

struct BodyMorphChannel {
    uint32_t posHash;
    uint32_t negHash;  // 0 for single-input controls (signed value written directly to posHash)
};

// Synthetic virtual expression hash for direct bone-level Breast Lift (persisted in SavedCharacter::exprs,
// never sent to RAGE CrExpressions, applied directly to SEC_L/R_Full_Breast in skeleton_engine pose_hook).
inline constexpr uint32_t kBreastLiftVirtHash = 0x4F53424Cu;  // "OSBL"
inline std::unordered_map<uint64_t, float> g_pedBreastLift;
struct LowerUndressCacheEntry {
    bool      lowerUndressed = false;
    ULONGLONG expireMs       = 0;
};
inline std::unordered_map<uint64_t, LowerUndressCacheEntry> g_lowerUndressCache;
inline std::unordered_map<uint64_t, std::vector<SavedCharacterExpr>> g_heldBodyMorphs;
// Transient runtime morph offsets (e.g. OInflation belly round/fat) that compose additively
// over the ped's baseline without modifying saved wardrobes or user-edited morph profiles.
inline std::unordered_map<uint64_t, std::unordered_map<int, float>> g_transientMorphOffsets;
inline std::unordered_map<uint64_t, std::unordered_map<int, float>> g_transientMorphBase;

inline uint64_t pedLiftKey(Ped p) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(p.a)) << 32) |
            static_cast<uint64_t>(static_cast<uint32_t>(p.b));
}

// All 36 native GTA VI CrExpressions body shape controls + 1 virtual bone-level Breast Lift control (37 total).
inline constexpr BodyMorphChannel kBodyMorphChannels[37] = {
    // 0..7: Chest & Breasts (8)
    {0x377B0101u, 0x48F90678u}, // 0:  breast_size
    {0x12B6DD5Fu, 0xF9BC636Eu}, // 1:  breast_height (+ = higher, - = lower)
    {0xB3E7142Fu, 0x36C800C8u}, // 2:  breast_spacing
    {0x8A7D0C78u, 0xB2EFCB7Fu}, // 3:  breast_round
    {0xF9DC7B4Cu, 0xC7717EDFu}, // 4:  cleavage
    {0x9B89A2B0u, 0xA064C82Bu}, // 5:  chest_height (+ = higher, - = lower)
    {0xFBC18785u, 0x47164EB7u}, // 6:  chest_fat
    {0xF8CA1901u, 0x00000000u}, // 7:  chest_muscle
    // 8..12: Belly & Waist (5)
    {0xEFC858C0u, 0x74A5940Eu}, // 8:  belly_fat
    {0x860A629Au, 0x00000000u}, // 9:  belly_muscle
    {0xA1AEDE2Au, 0x00000000u}, // 10: belly_round
    {0xB0C81E7Fu, 0x9FFEC641u}, // 11: love_handles
    {0x3F088CD7u, 0x00000000u}, // 12: love_handles_muscle
    // 13..19: Hips & Butt (7)
    {0x6C83D62Bu, 0x00000000u}, // 13: hip_width
    {0xA64A2B22u, 0xEE16A69Cu}, // 14: hip_height
    {0x0978BF99u, 0x596B89F1u}, // 15: hip_fat
    {0xFC1AAED3u, 0x00000000u}, // 16: hip_muscle
    {0x5A502AE2u, 0x00000000u}, // 17: butt_size
    {0xB65F7951u, 0x1D70BFC2u}, // 18: butt_fat
    {0x2267FEEBu, 0x00000000u}, // 19: butt_muscle
    // 20..23: Legs (4)
    {0x525A6395u, 0x7636CA63u}, // 20: thigh_fat
    {0x9E37DC2Eu, 0x00000000u}, // 21: thigh_muscle
    {0x4C92B04Au, 0xB3925C52u}, // 22: calf_fat
    {0x798AA11Fu, 0x00000000u}, // 23: calf_muscle
    // 24..31: Arms & Shoulders (8)
    {0x6D8264CAu, 0xFB039566u}, // 24: shoulder_fat
    {0xAB82DA7Bu, 0x00000000u}, // 25: shoulder_muscle
    {0xC8A41369u, 0x5A7029E5u}, // 26: upper_arm_fat
    {0x37657A6Bu, 0x00000000u}, // 27: upper_arm_muscle
    {0xC0FD5915u, 0x00000000u}, // 28: biceps
    {0xA981E727u, 0x00000000u}, // 29: triceps
    {0x7E5F130Bu, 0x49C5AC98u}, // 30: forearm_fat
    {0x33C4E1EAu, 0x00000000u}, // 31: forearm_muscle
    // 32..35: Back & Neck (4)
    {0x722B3991u, 0xE79422CFu}, // 32: back_fat
    {0x083E8443u, 0x00000000u}, // 33: back_muscle
    {0x334633C1u, 0xEFC4DBFFu}, // 34: neck_fat
    {0x97D111CFu, 0x00000000u}, // 35: neck_muscle
    // 36: Virtual direct bone-level Breast Lift (pose_hook)
    {kBreastLiftVirtHash, 0x00000000u}, // 36: breast_lift (virtual)
};

// ---- Module-Local Runtime State ----
inline uint64_t     g_base             = 0;
inline int          g_initState        = 0;  // 0=uninit, 1=ok, -1=failed
inline bool         g_faulted          = false;
inline bool         g_canRemove        = false;
inline bool         g_canRemoveItem    = false;
inline bool         g_canPin           = false;
inline bool         g_canWholeLook     = false;
inline bool         g_canLookup        = false;
inline bool         g_canExpr          = false;
inline LockFn       g_fnLockAcquire    = nullptr;
inline LockFn       g_fnLockRelease    = nullptr;
inline void*        g_pEngineLock      = nullptr;
inline bool         g_gatePatched      = false;
inline bool         g_wePatchedGate    = false;
inline uint8_t      g_gateOrig[3]      = {0x56, 0x57, 0x53};
inline RegionsCache g_regions          = {};
inline ULONGLONG    g_nextPinTick[5]   = {};
inline ULONGLONG    g_pinExpireTick[5] = {};

inline bool inList(const uint32_t* arr, size_t n, uint32_t v) {
    for (size_t i = 0; i < n; ++i) {
        if (arr[i] == v) return true;
    }
    return false;
}

inline const char* donorName(DonorSlot slot) {
    switch (slot) {
    case DONOR_F1: return kFemaleDonor1;
    case DONOR_F2: return kFemaleDonor2;
    case DONOR_M1: return kMaleDonor1;
    case DONOR_M2: return kMaleDonor2;
    default:       return nullptr;
    }
}

inline uint64_t pedSeed(const Ped& p) {
    return hash_detail::fmix64(p.a ^ (p.b * 0x9E3779B97F4A7C15ULL));
}

inline bool readable(uint64_t p, size_t n) {
    if (p < 0x10000 || n == 0 || p + n < p) return false;
    for (uint64_t q = p & ~0xFFFull; q < p + n; q += 0x1000) {
        bool known = false;
        for (int i = 0; i < g_regions.n; ++i) {
            if (q >= g_regions.lo[i] && q < g_regions.hi[i]) {
                known = true;
                break;
            }
        }
        if (known) continue;
        MEMORY_BASIC_INFORMATION mi{};
        if (!VirtualQuery(reinterpret_cast<void*>(q), &mi, sizeof(mi)) ||
            mi.State != MEM_COMMIT ||
            (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) ||
            !(mi.Protect & 0xEEu)) {
            return false;
        }
        const uint64_t lo = reinterpret_cast<uint64_t>(mi.BaseAddress);
        const uint64_t hi = lo + mi.RegionSize;
        const int slot = (g_regions.n < 64) ? g_regions.n++ : static_cast<int>((q >> 12) % 64);
        g_regions.lo[slot] = lo;
        g_regions.hi[slot] = hi;
    }
    return true;
}

inline bool executable(uint64_t p) {
    if (p < 0x10000) return false;
    MEMORY_BASIC_INFORMATION mi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(p), &mi, sizeof(mi)) ||
        mi.State != MEM_COMMIT || (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
        return false;
    }
    constexpr DWORD kExecMask =
        PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (mi.Protect & kExecMask) != 0;
}

inline bool same(uint64_t rva, const uint8_t* sig, size_t n) {
    return readable(g_base + rva, n) &&
           std::memcmp(reinterpret_cast<const void*>(g_base + rva), sig, n) == 0;
}

inline bool sameOrDetoured(uint64_t rva, const uint8_t* sig, size_t n, size_t prefix = 0) {
    if (rva == 0) return false;  // unresolved on an unknown build
    if (same(rva, sig, n)) return true;
    const uint64_t addr = g_base + rva;
    if (!readable(addr, 5)) return false;
    const uint8_t* p = reinterpret_cast<const uint8_t*>(addr);

    // 5-byte near jump detour: E9 <rel32> (VISF / larp_loader::detour / MinHook / etc.)
    if (p[0] == 0xE9) {
        int32_t rel = 0;
        std::memcpy(&rel, p + 1, 4);
        const uint64_t dest = static_cast<uint64_t>(
            static_cast<int64_t>(addr + 5) + static_cast<int64_t>(rel));
        if (executable(dest)) return true;
        if (prefix >= 5 && prefix < n && readable(addr, n)) {
            bool nops = true;
            for (size_t i = 5; i < prefix; ++i) nops = nops && (p[i] == 0x90);
            if (nops && std::memcmp(p + prefix, sig + prefix, n - prefix) == 0) {
                return true;
            }
        }
        return false;
    }

    // 14-byte absolute jump detour: FF 25 00 00 00 00 <abs64>
    if (readable(addr, 14) &&
        p[0] == 0xFF && p[1] == 0x25 &&
        p[2] == 0x00 && p[3] == 0x00 && p[4] == 0x00 && p[5] == 0x00) {
        uint64_t dest = 0;
        std::memcpy(&dest, p + 6, 8);
        return executable(dest);
    }

    return false;
}

inline bool patchIntimateGate() {
    if (g_gatePatched) return true;
    if (!g_base || !kGateRva || !readable(g_base + kGateRva, sizeof(kGateSig))) return false;
    uint8_t* p = reinterpret_cast<uint8_t*>(g_base + kGateRva);

    // Idempotent if BodyDetails.asi already patched 0x03E49960 -> 31 C0 C3
    if (std::memcmp(p, kGatePatch, 3) == 0 &&
        std::memcmp(p + 3, kGateSig + 3, sizeof(kGateSig) - 3) == 0) {
        g_gatePatched   = true;
        g_wePatchedGate = false;
        return true;
    }
    if (std::memcmp(p, kGateSig, sizeof(kGateSig)) != 0) return false;

    std::memcpy(g_gateOrig, p, 3);
    DWORD oldProt = 0;
    if (!VirtualProtect(p, 16, PAGE_EXECUTE_READWRITE, &oldProt)) return false;

    // Atomic 32-bit CAS preserving byte 3 (0x48) — safe against concurrent execution / BodyDetails race.
    volatile LONG* slot = reinterpret_cast<volatile LONG*>(p);
    LONG origDw = 0;
    std::memcpy(&origDw, p, 4);
    uint8_t patchedBytes[4];
    std::memcpy(patchedBytes, &origDw, 4);
    patchedBytes[0] = kGatePatch[0];
    patchedBytes[1] = kGatePatch[1];
    patchedBytes[2] = kGatePatch[2];
    LONG patchedDw = 0;
    std::memcpy(&patchedDw, patchedBytes, 4);

    const LONG prev = InterlockedCompareExchange(slot, patchedDw, origDw);
    FlushInstructionCache(GetCurrentProcess(), p, 16);
    VirtualProtect(p, 16, oldProt, &oldProt);

    if (prev == origDw) {
        g_gatePatched   = true;
        g_wePatchedGate = true;
        return true;
    }
    if (std::memcmp(p, kGatePatch, 3) == 0 &&
        std::memcmp(p + 3, kGateSig + 3, sizeof(kGateSig) - 3) == 0) {
        g_gatePatched   = true;
        g_wePatchedGate = false;
        return true;
    }
    return false;
}

inline void restoreIntimateGate() {
    if (!g_wePatchedGate || !g_base) return;
    uint8_t* p = reinterpret_cast<uint8_t*>(g_base + kGateRva);
    if (!readable(g_base + kGateRva, sizeof(kGateSig))) return;
    if (std::memcmp(p, kGatePatch, 3) == 0 &&
        std::memcmp(p + 3, kGateSig + 3, sizeof(kGateSig) - 3) == 0) {
        DWORD oldProt = 0;
        if (VirtualProtect(p, 16, PAGE_EXECUTE_READWRITE, &oldProt)) {
            volatile LONG* slot = reinterpret_cast<volatile LONG*>(p);
            LONG curDw = 0;
            std::memcpy(&curDw, p, 4);
            uint8_t origBytes[4];
            std::memcpy(origBytes, &curDw, 4);
            origBytes[0] = g_gateOrig[0];
            origBytes[1] = g_gateOrig[1];
            origBytes[2] = g_gateOrig[2];
            LONG origDw = 0;
            std::memcpy(&origDw, origBytes, 4);
            InterlockedCompareExchange(slot, origDw, curDw);
            FlushInstructionCache(GetCurrentProcess(), p, 16);
            VirtualProtect(p, 16, oldProt, &oldProt);
        }
    }
    g_gatePatched   = false;
    g_wePatchedGate = false;
}

// Points every MetaPed address at its signature-resolved value (0 = feature off). Unknown builds only.
// False when undressing cannot run at all: unlike the known build, the engine lock is mandatory here.
inline bool applyResolvedAddresses(const addr::Resolution& r) {
    if (r.decision != addr::Decision::SignatureResolved || !r.featureOk(addr::kUndress)) return false;
    kResolveRva     = r.rva[addr::ResolvePed];
    kMetaRva        = r.rva[addr::MetaPed];
    kKeyRva         = r.rva[addr::BuildItemKey];
    kResidentRva    = r.rva[addr::AssetResident];
    kRequestRva     = r.rva[addr::RequestAsset];
    kRvaEngineLock  = r.rva[addr::EngineLock];
    kRvaLockAcquire = r.rva[addr::LockAcquire];
    kRvaLockRelease = r.rva[addr::LockRelease];
    kRemoveRva      = r.forFeature(addr::kRemoval, addr::RemoveCategories);
    kRemoveItemRva  = r.forFeature(addr::kRemoval, addr::RemoveItem);
    kModelRva       = r.forFeature(addr::kDonorPin, addr::ModelInfo);
    kLookRva        = r.forFeature(addr::kDonorPin, addr::DefaultLook);
    kRecordRva      = r.forFeature(addr::kWholeLook, addr::OutfitRecord);
    kDressRva       = r.forFeature(addr::kWholeLook, addr::DressItem);
    kLookupRva      = r.rva[addr::LookupItem];
    kGateRva        = r.rva[addr::IntimateGate];
    kExprObjRva     = r.forFeature(addr::kBodyExpr, addr::AnimRoot);
    kSetExprRva     = r.forFeature(addr::kBodyExpr, addr::SetExpr);
    kExprIdx1Rva    = r.forFeature(addr::kBodyExpr, addr::ExprIdx1);
    kExprIdx2Rva    = r.forFeature(addr::kBodyExpr, addr::ExprIdx2);
    kExprIdx3Rva    = r.forFeature(addr::kBodyExpr, addr::ExprIdx3);
    return true;
}

inline bool initMetaPed() {
    if (g_faulted) return false;
    if (g_initState != 0) return g_initState > 0;
    g_initState = -1;

    g_base = reinterpret_cast<uint64_t>(getGameBase());
    if (!g_base || !readable(g_base, 0x400)) return false;

    uint32_t pe = 0, stamp = 0, imgSize = 0;
    std::memcpy(&pe, reinterpret_cast<const void*>(g_base + 0x3C), 4);
    if (pe > 0x400 || !readable(g_base + pe, 0x60)) return false;
    std::memcpy(&stamp, reinterpret_cast<const void*>(g_base + pe + 8), 4);
    std::memcpy(&imgSize, reinterpret_cast<const void*>(g_base + pe + 0x50), 4);
    const bool knownBuild = (stamp == kBuildStamp && imgSize == kImageSize);
    if (!knownBuild && !applyResolvedAddresses(addr::g_resolution)) return false;
    if (!nativeExists(nid::WEAR_METAPED_PIECE)) return false;

    const bool okCore =
        sameOrDetoured(kResolveRva, kResolveSig, sizeof(kResolveSig)) &&
        sameOrDetoured(kMetaRva, kMetaSig, sizeof(kMetaSig)) &&
        sameOrDetoured(kKeyRva, kKeySig, sizeof(kKeySig)) &&
        sameOrDetoured(kResidentRva, kResidentSig, sizeof(kResidentSig)) &&
        sameOrDetoured(kRequestRva, kRequestSig, sizeof(kRequestSig));
    if (!okCore) return false;

    g_canRemove     = sameOrDetoured(kRemoveRva, kRemoveSig, sizeof(kRemoveSig), 10);
    g_canRemoveItem = sameOrDetoured(kRemoveItemRva, kRemoveItemSig, sizeof(kRemoveItemSig));
    g_canPin        = sameOrDetoured(kModelRva, kModelSig, sizeof(kModelSig)) &&
                      sameOrDetoured(kLookRva, kLookSig, sizeof(kLookSig));
    g_canWholeLook  = g_canPin &&
                      sameOrDetoured(kRecordRva, kRecordSig, sizeof(kRecordSig)) &&
                      sameOrDetoured(kDressRva, kDressSig, sizeof(kDressSig));
    g_canLookup     = sameOrDetoured(kLookupRva, kLookupSig, sizeof(kLookupSig));
    g_canExpr       = sameOrDetoured(kExprObjRva, kExprObjSig, sizeof(kExprObjSig)) &&
                      sameOrDetoured(kSetExprRva, kSetExprSig, sizeof(kSetExprSig));

    const bool okLock =
        sameOrDetoured(kRvaLockAcquire, kLockAcquireSig, sizeof(kLockAcquireSig)) &&
        sameOrDetoured(kRvaLockRelease, kLockReleaseSig, sizeof(kLockReleaseSig)) &&
        readable(g_base + kRvaEngineLock, 0x18);
    if (!okLock && !knownBuild) return false;
    if (okLock) {
        g_fnLockAcquire = reinterpret_cast<LockFn>(g_base + kRvaLockAcquire);
        g_fnLockRelease = reinterpret_cast<LockFn>(g_base + kRvaLockRelease);
        g_pEngineLock   = reinterpret_cast<void*>(g_base + kRvaEngineLock);
    } else {
        g_fnLockAcquire = nullptr;
        g_fnLockRelease = nullptr;
        g_pEngineLock   = nullptr;
    }

    g_initState = 1;
    {
        char logBuf[224];
        std::snprintf(logBuf, sizeof(logBuf),
                      "[OStimGTA] MetaPed init: remove=%d removeItem=%d takeOff=%d pin=%d look=%d lookup=%d expr=%d lock=%d",
                      g_canRemove ? 1 : 0,
                      g_canRemoveItem ? 1 : 0,
                      nativeExists(nid::TAKE_OFF_METAPED_ITEM) ? 1 : 0,
                      g_canPin ? 1 : 0,
                      g_canWholeLook ? 1 : 0,
                      g_canLookup ? 1 : 0,
                      g_canExpr ? 1 : 0,
                      okLock ? 1 : 0);
        logLine(logBuf);
    }
    return true;
}

// ============================================================================
//  Pure-C SEH-Isolated Engine Wrappers (ZERO C++ objects with destructors!)
// ============================================================================
__declspec(noinline) inline bool guardedLockAcquire() {
    if (!g_fnLockAcquire || !g_pEngineLock) return false;
    __try {
        g_fnLockAcquire(g_pEngineLock);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_faulted = true;
        return false;
    }
}

__declspec(noinline) inline void guardedLockRelease() {
    if (!g_fnLockRelease || !g_pEngineLock) return;
    __try {
        g_fnLockRelease(g_pEngineLock);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_faulted = true;
    }
}

__declspec(noinline) inline uint64_t guardedResolveSeh(uint64_t a, uint64_t b) {
    alignas(16) uint64_t ref[2] = {a, b};
    __try {
        return reinterpret_cast<ResolveFn>(g_base + kResolveRva)(ref);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_faulted = true;
        return 0;
    }
}

__declspec(noinline) inline uint64_t guardedMetaSeh(uint32_t ecs) {
    __try {
        return reinterpret_cast<MetaFn>(g_base + kMetaRva)(ecs);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_faulted = true;
        return 0;
    }
}

__declspec(noinline) inline bool guardedRemoveSeh(uint64_t ped, const Slice* s) {
    __try {
        reinterpret_cast<RemoveFn>(g_base + kRemoveRva)(ped, s, nullptr, kRemoveFlags);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_faulted = true;
        return false;
    }
}

__declspec(noinline) inline bool guardedRemoveItemSeh(uint32_t ecs, uint32_t item) {
    if (!g_canRemoveItem || !ecs || !item) return false;
    __try {
        reinterpret_cast<RemoveItemFn>(g_base + kRemoveItemRva)(ecs, item, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

__declspec(noinline) inline int guardedBuildSeh(uint32_t item, uint32_t gender, uint32_t pack, uint8_t* key16) {
    __try {
        std::memset(key16, 0, 16);
        reinterpret_cast<KeyFn>(g_base + kKeyRva)(key16, item, gender, pack);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_faulted = true;
        return -1;
    }
}

__declspec(noinline) inline int guardedResidentSeh(const uint8_t* key16) {
    __try {
        return reinterpret_cast<ResidentFn>(g_base + kResidentRva)(key16) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_faulted = true;
        return -1;
    }
}

__declspec(noinline) inline int guardedRequestSeh(const uint8_t* key16) {
    alignas(16) uint8_t out[16] = {};
    alignas(16) float pos[4] = {};
    alignas(16) Delegate none[2] = {};
    __try {
        reinterpret_cast<RequestFn>(g_base + kRequestRva)(out, key16, 0, pos, &none[0], &none[1]);
        return std::memcmp(out, key16, 12) == 0 ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_faulted = true;
        return -1;
    }
}

__declspec(noinline) inline int guardedModelRecSeh(uint64_t key, uint32_t* number, uint64_t* outRec) {
    __try {
        uint32_t n = kNoModel;
        const uint64_t r = reinterpret_cast<ModelFn>(g_base + kModelRva)(key, &n, 1);
        *number = n & kNoModel;
        if (outRec) *outRec = r;
        return (r && *number != kNoModel) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_faulted = true;
        return -1;
    }
}

__declspec(noinline) inline int guardedModelSeh(uint64_t key, uint32_t* number) {
    return guardedModelRecSeh(key, number, nullptr);
}

__declspec(noinline) inline int guardedLookSeh(uint32_t number, uint32_t index, uint8_t* key16) {
    __try {
        std::memset(key16, 0, 16);
        reinterpret_cast<LookFn>(g_base + kLookRva)(key16, number, index);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// 1 = taken, 0 = queue busy / not taken yet, 2 = no outfit record yet, -1 = fault
__declspec(noinline) inline int guardedDressLookSeh(uint64_t ped, const uint8_t* key16) {
    alignas(16) Delegate none[2] = {};
    __try {
        const uint64_t rec = reinterpret_cast<RecordFn>(g_base + kRecordRva)(key16);
        if (!rec || !readable(rec + kStampOff, 8)) return 2;
        const uint64_t stamp = *reinterpret_cast<const uint64_t*>(rec + kStampOff);
        return reinterpret_cast<DressFn>(g_base + kDressRva)(ped, key16, 2, stamp, &none[0], &none[1]) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// Reads expanded item hashes from a resident OutfitRecord (rec +0x274/+0x278 defs stride 0x80 +0x50,
// and rec +0x18C/+0x190 pieces stride 0x18 +0x00). Returns count >= 0, or -1 if not resident/unreadable.
__declspec(noinline) inline int guardedOutfitItemsSeh(const uint8_t* key16, uint32_t* outItems, uint32_t maxItems) {
    __try {
        const uint64_t rec = reinterpret_cast<RecordFn>(g_base + kRecordRva)(key16);
        if (!rec || !readable(rec, 0x288)) return -1;
        uint32_t n = 0;
        const uint32_t defCount = *reinterpret_cast<const uint32_t*>(rec + 0x274);
        const uint64_t defsPtr  = *reinterpret_cast<const uint64_t*>(rec + 0x278);
        if (defCount > 0 && defCount <= 256 && defsPtr && readable(defsPtr, size_t(defCount) * 0x80)) {
            for (uint32_t i = 0; i < defCount && n < maxItems; ++i) {
                const uint32_t it = *reinterpret_cast<const uint32_t*>(defsPtr + uint64_t(i) * 0x80 + 0x50);
                if (!it) continue;
                bool dup = false;
                for (uint32_t k = 0; k < n; ++k) {
                    if (outItems[k] == it) { dup = true; break; }
                }
                if (!dup) outItems[n++] = it;
            }
        }
        const uint32_t pcCount = *reinterpret_cast<const uint32_t*>(rec + 0x18C);
        const uint64_t pcsPtr  = *reinterpret_cast<const uint64_t*>(rec + 0x190);
        if (pcCount > 0 && pcCount <= 256 && pcsPtr && readable(pcsPtr, size_t(pcCount) * 0x18)) {
            for (uint32_t i = 0; i < pcCount && n < maxItems; ++i) {
                const uint32_t it = *reinterpret_cast<const uint32_t*>(pcsPtr + uint64_t(i) * 0x18);
                if (!it) continue;
                bool dup = false;
                for (uint32_t k = 0; k < n; ++k) {
                    if (outItems[k] == it) { dup = true; break; }
                }
                if (!dup) outItems[n++] = it;
            }
        }
        return static_cast<int>(n);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// 3-layer CrExpressions pointer walk (GTA VI 1.0.2.1):
//   root = GetAnimRoot(ecs) [0x04D9FA40]
//   n1   = findExprNodeSlot(root, *(u8*)(base + 0xABC3B18)) -> p1 = *(u64*)(n1 + 0x08)
//   n2   = findExprNodeSlot(p1,   *(u8*)(base + 0x99A9FE8)) -> p2 = *(u64*)(n2 + 0x18)
//   s3   = *(u8*)(p2 + 0xC0 + *(u8*)(base + 0xA95DF30))     -> realExprObj = *(u64*)(p2 + (s3 + 2) * 8)
inline uint64_t findExprNodeSlot(uint64_t obj, uint8_t typeIdx) {
    if (!obj) return 0;
    const uint64_t base = uint64_t(typeIdx + 4u) * 6u;
    if (!readable(obj + base, 6)) return 0;
    for (int i = 0; i < 6; ++i) {
        const uint8_t slot = *reinterpret_cast<const uint8_t*>(obj + base + static_cast<uint64_t>(i));
        if (slot != 0x1Eu) {
            const uint64_t ptrAt = obj + uint64_t(slot + 0x14u) * 8u;
            if (!readable(ptrAt, 8)) return 0;
            return *reinterpret_cast<const uint64_t*>(ptrAt);
        }
    }
    return 0;
}

__declspec(noinline) inline uint64_t guardedRealExprObjSeh(uint32_t ecs) {
    if (!g_canExpr || !ecs) return 0;
    __try {
        const uint64_t root = reinterpret_cast<ExprObjFn>(g_base + kExprObjRva)(ecs);
        if (!root) return 0;
        if (!readable(g_base + kExprIdx1Rva, 1) ||
            !readable(g_base + kExprIdx2Rva, 1) ||
            !readable(g_base + kExprIdx3Rva, 1)) return 0;
        const uint8_t idx1 = *reinterpret_cast<const uint8_t*>(g_base + kExprIdx1Rva);
        const uint8_t idx2 = *reinterpret_cast<const uint8_t*>(g_base + kExprIdx2Rva);
        const uint8_t idx3 = *reinterpret_cast<const uint8_t*>(g_base + kExprIdx3Rva);

        const uint64_t n1 = findExprNodeSlot(root, idx1);
        if (!n1 || !readable(n1 + 0x08, 8)) return 0;
        const uint64_t p1 = *reinterpret_cast<const uint64_t*>(n1 + 0x08);
        if (!p1) return 0;

        const uint64_t n2 = findExprNodeSlot(p1, idx2);
        if (!n2 || !readable(n2 + 0x18, 8)) return 0;
        const uint64_t p2 = *reinterpret_cast<const uint64_t*>(n2 + 0x18);
        if (!p2 || !readable(p2 + 0xC0u + idx3, 1)) return 0;

        const uint8_t slot3 = *reinterpret_cast<const uint8_t*>(p2 + 0xC0u + idx3);
        if (slot3 == 0xFFu) return 0;
        const uint64_t finalAt = p2 + uint64_t(slot3 + 2u) * 8u;
        if (!readable(finalAt, 8)) return 0;
        const uint64_t realExpr = *reinterpret_cast<const uint64_t*>(finalAt);
        return (realExpr && readable(realExpr, 0xF0)) ? realExpr : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

inline void putExprValPod(SavedCharacterExpr* out, uint32_t& n, uint32_t maxOut, uint32_t h, float v) {
    if (!h) return;
    for (uint32_t i = 0; i < n; ++i) {
        if (out[i].hash == h) {
            out[i].val = v;
            return;
        }
    }
    if (n < maxOut) {
        out[n].hash = h;
        out[n].val  = v;
        ++n;
    }
}

__declspec(noinline) inline int guardedReadExprsSeh(uint32_t ecs, SavedCharacterExpr* out, uint32_t maxOut) {
    if (!g_canExpr || !ecs || !out || !maxOut) return -1;
    const uint64_t exprObj = guardedRealExprObjSeh(ecs);
    if (!exprObj) return -1;
    __try {
        uint32_t n = 0;

        // 1. Live descriptor array (exprObj + 0x70 -> {entries +0x00, count +0x30}, values at exprObj + 0x68)
        const uint8_t rA = *reinterpret_cast<const uint8_t*>(exprObj + 0xE8);
        const uint8_t rB = *reinterpret_cast<const uint8_t*>(exprObj + 0xE9);
        if (rA == 1 && rB == 1) {
            const uint64_t vals = *reinterpret_cast<const uint64_t*>(exprObj + 0x68);
            const uint64_t desc = *reinterpret_cast<const uint64_t*>(exprObj + 0x70);
            if (vals && desc && readable(desc, 0x38)) {
                const uint64_t entries = *reinterpret_cast<const uint64_t*>(desc);
                const uint32_t cnt     = *reinterpret_cast<const uint32_t*>(desc + 0x30);
                if (entries && cnt > 0 && cnt <= 2048 && readable(entries, size_t(cnt) * 12)) {
                    for (uint32_t i = 0; i < cnt; ++i) {
                        const uint64_t e    = entries + uint64_t(i) * 12;
                        const uint32_t sh   = *reinterpret_cast<const uint32_t*>(e + 4);
                        if (sh != kExprSetPed) continue;
                        const uint32_t eh   = *reinterpret_cast<const uint32_t*>(e);
                        const uint16_t slot = *reinterpret_cast<const uint16_t*>(e + 10);
                        if (slot < 4096 && readable(vals + uint64_t(slot) * 4, 4)) {
                            const float v = *reinterpret_cast<const float*>(vals + uint64_t(slot) * 4);
                            putExprValPod(out, n, maxOut, eh, v);
                        }
                    }
                }
            }
        }

        // 2. Dynamic Swiss-table overrides (exprObj + 0xA8 numGroups, +0xB0 groupsPtr, stride 0x190)
        const uint32_t numGroups = *reinterpret_cast<const uint32_t*>(exprObj + 0xA8);
        const uint64_t groups    = *reinterpret_cast<const uint64_t*>(exprObj + 0xB0);
        if (numGroups > 0 && numGroups <= 256 && groups && readable(groups, size_t(numGroups) * 0x190)) {
            for (uint32_t g = 0; g < numGroups; ++g) {
                const uint64_t grp = groups + uint64_t(g) * 0x190;
                for (uint32_t j = 0; j < 16; ++j) {
                    const int8_t ctrl = *reinterpret_cast<const int8_t*>(grp + j);
                    if (ctrl < 0) continue;
                    const uint64_t entry = grp + 0x10 + uint64_t(j) * 24;
                    const uint64_t key64 = *reinterpret_cast<const uint64_t*>(entry);
                    if (static_cast<uint32_t>(key64 >> 32) != kExprSetPed) continue;
                    const uint32_t eh = static_cast<uint32_t>(key64);
                    const float v     = *reinterpret_cast<const float*>(entry + 8);
                    putExprValPod(out, n, maxOut, eh, v);
                }
            }
        }
        return static_cast<int>(n);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

__declspec(noinline) inline bool guardedSetExprListSeh(uint64_t exprObj, const SavedCharacterExpr* exprs, uint32_t count) {
    __try {
        auto setFn = reinterpret_cast<SetExprFn>(g_base + kSetExprRva);
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t h = exprs[i].hash;
            const float v    = exprs[i].val;
            if (h && std::isfinite(v)) {
                setFn(exprObj, h, v);
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

__declspec(noinline) inline int guardedBodyGender(uint64_t ped, int* outGender) {
    __try {
        if (!ped || !readable(ped + kModelInfoOff, 8)) return 0;
        const uint64_t mi = *reinterpret_cast<const uint64_t*>(ped + kModelInfoOff);
        if (!mi || !readable(mi + kGenderOff, 4)) return 0;
        const uint32_t h = *reinterpret_cast<const uint32_t*>(mi + kGenderOff);
        *outGender = (h != 0 && h != kGenderOther) ? 1 : 0;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

__declspec(noinline) inline int guardedWorn(uint64_t meta, WornItem* out, uint32_t max) {
    __try {
        if (!readable(meta + kCountOff, 8)) return -1;
        const uint32_t count = *reinterpret_cast<const uint32_t*>(meta + kCountOff);
        if (count > kMaxComp || count > max) return -1;
        for (uint32_t i = 0; i < count; ++i) {
            const uint64_t blockAt = meta + kBlocksOff + uint64_t(i / 3) * 8;
            if (!readable(blockAt, 8)) return -1;
            const uint64_t entry = *reinterpret_cast<const uint64_t*>(blockAt) + uint64_t(i % 3) * kEntrySize;
            if (!readable(entry, 16)) return -1;
            const uint64_t def = *reinterpret_cast<const uint64_t*>(entry);
            if (!readable(def + kItemOff, 8)) return -1;
            WornItem& w = out[i];
            w = WornItem{};
            w.item = *reinterpret_cast<const uint32_t*>(def + kItemOff);
            w.cat  = *reinterpret_cast<const uint32_t*>(def + kCatOff);
            const uint64_t rec = *reinterpret_cast<const uint64_t*>(entry + kRecordOff);
            if (w.item && rec && readable(rec, kRecordScan + 12)) {
                for (uint32_t o = 0; o <= kRecordScan; o += 4) {
                    const uint8_t* kb = reinterpret_cast<const uint8_t*>(rec + o);
                    uint32_t kit = 0;
                    std::memcpy(&kit, kb, 4);
                    if (kit == w.item && kb[11] == 0xFF) {
                        std::memcpy(&w.keyLo, kb, 8);
                        std::memcpy(&w.keyHi, kb + 8, 4);
                        w.hasKey = true;
                        break;
                    }
                }
            }
        }
        return static_cast<int>(count);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_regions.n = 0;
        return -1;
    }
}

__declspec(noinline) inline bool guardedReadItemSkinTagSeh(uint32_t item, uint32_t* outParent, uint32_t* outE56) {
    if (outParent) *outParent = 0;
    if (outE56) *outE56 = 0;
    if (!g_canLookup || !item) return false;
    __try {
        uint32_t cur = item;
        for (int hop = 0; hop < 4 && cur; ++hop) {
            const uint64_t def = reinterpret_cast<LookupFn>(g_base + kLookupRva)(0, cur);
            if (!def || !readable(def, 0x40)) break;
            const uint32_t parent = *reinterpret_cast<const uint32_t*>(def + 0x04);
            if (hop == 0 && outParent) *outParent = parent;
            const uint16_t tagCount = *reinterpret_cast<const uint16_t*>(def + 0x38);
            const uint64_t tagPtr   = *reinterpret_cast<const uint64_t*>(def + 0x30);
            if (tagCount > 0 && tagCount < 128 && tagPtr && readable(tagPtr, size_t(tagCount) * 0x18)) {
                for (uint16_t i = 0; i < tagCount; ++i) {
                    const uint64_t entry = tagPtr + uint64_t(i) * 0x18;
                    const uint32_t key   = *reinterpret_cast<const uint32_t*>(entry);
                    if (key == kTagSkinGroup) {
                        const uint32_t valCount = *reinterpret_cast<const uint32_t*>(entry + 0x0C);
                        const uint64_t valPtr   = *reinterpret_cast<const uint64_t*>(entry + 0x10);
                        if (valCount > 0 && valPtr && readable(valPtr, 4)) {
                            if (outE56) *outE56 = *reinterpret_cast<const uint32_t*>(valPtr);
                            return true;
                        }
                    }
                }
            }
            cur = parent;
        }
        return (outParent && *outParent != 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ============================================================================
//  Engine-Lock RAII Guard & Locked Non-SEH Wrappers (OUTSIDE __try/__except!)
// ============================================================================
// Acquires RAGE's global recursive engine lock (base + 0x0AAD44E0) matching all
// script natives. NEVER instantiate inside __try/__except and NEVER hold across WAIT().
struct ScopedEngineLock {
    bool locked = false;
    ScopedEngineLock() {
        if (g_fnLockAcquire && g_fnLockRelease && g_pEngineLock) {
            locked = guardedLockAcquire();
        }
    }
    ~ScopedEngineLock() {
        if (locked) {
            guardedLockRelease();
        }
    }
    ScopedEngineLock(const ScopedEngineLock&) = delete;
    ScopedEngineLock& operator=(const ScopedEngineLock&) = delete;
};

inline uint64_t guardedResolve(uint64_t a, uint64_t b) {
    ScopedEngineLock lock;
    return guardedResolveSeh(a, b);
}

inline uint64_t guardedMeta(uint32_t ecs) {
    ScopedEngineLock lock;
    return guardedMetaSeh(ecs);
}

inline bool guardedRemove(uint64_t ped, const Slice* s) {
    ScopedEngineLock lock;
    return guardedRemoveSeh(ped, s);
}

inline bool guardedRemoveItem(uint32_t ecs, uint32_t item) {
    if (!g_canRemoveItem || !ecs || !item) return false;
    ScopedEngineLock lock;
    return guardedRemoveItemSeh(ecs, item);
}

inline int guardedBuild(uint32_t item, uint32_t gender, uint32_t pack, uint8_t* key16) {
    ScopedEngineLock lock;
    return guardedBuildSeh(item, gender, pack, key16);
}

inline int guardedResident(const uint8_t* key16) {
    ScopedEngineLock lock;
    return guardedResidentSeh(key16);
}

inline int guardedRequest(const uint8_t* key16) {
    ScopedEngineLock lock;
    return guardedRequestSeh(key16);
}

inline int guardedModelRec(uint64_t key, uint32_t* number, uint64_t* outRec) {
    ScopedEngineLock lock;
    return guardedModelRecSeh(key, number, outRec);
}

inline int guardedModel(uint64_t key, uint32_t* number) {
    ScopedEngineLock lock;
    return guardedModelSeh(key, number);
}

inline int guardedLook(uint32_t number, uint32_t index, uint8_t* key16) {
    ScopedEngineLock lock;
    return guardedLookSeh(number, index, key16);
}

inline int guardedDressLook(uint64_t ped, const uint8_t* key16) {
    if (!g_canWholeLook || !ped) return -1;
    ScopedEngineLock lock;
    return guardedDressLookSeh(ped, key16);
}

inline int guardedOutfitItems(const uint8_t* key16, uint32_t* outItems, uint32_t maxItems) {
    if (!g_canWholeLook || !key16 || !outItems || !maxItems) return -1;
    ScopedEngineLock lock;
    return guardedOutfitItemsSeh(key16, outItems, maxItems);
}

inline int guardedReadExprs(uint32_t ecs, SavedCharacterExpr* out, uint32_t maxOut) {
    if (!g_canExpr || !ecs || !out || !maxOut) return -1;
    ScopedEngineLock lock;
    return guardedReadExprsSeh(ecs, out, maxOut);
}

inline bool guardedSetExprList(uint32_t ecs, const SavedCharacterExpr* exprs, uint32_t count) {
    if (!g_canExpr || !ecs || !exprs || count == 0) return true;
    ScopedEngineLock lock;
    const uint64_t exprObj = guardedRealExprObjSeh(ecs);
    if (!exprObj) return false;
    return guardedSetExprListSeh(exprObj, exprs, count);
}

inline bool guardedReadItemSkinTag(uint32_t item, uint32_t* outParent, uint32_t* outE56) {
    if (outParent) *outParent = 0;
    if (outE56) *outE56 = 0;
    if (!g_canLookup || !item) return false;
    ScopedEngineLock lock;
    return guardedReadItemSkinTagSeh(item, outParent, outE56);
}

// ============================================================================
//  High-Level MetaPed Helpers (outside __try, safe for C++ containers)
// ============================================================================
// Cooperatively waits for RAGE's asynchronous MetaPed GPU composite build to settle
// (IS_PED_READY_TO_RENDER, 0x273014C35F437051) before issuing another MetaPed mutation.
inline bool waitPedReadyToRender(Ped ped, uint32_t maxMs = 1000) {
    if (!nat::doesEntityExist(ped)) return false;
    if (nat::isPedReadyToRender(ped)) return true;
    const ULONGLONG t0 = GetTickCount64();
    while ((GetTickCount64() - t0) < static_cast<ULONGLONG>(maxMs)) {
        WAIT(25);
        if (!nat::doesEntityExist(ped)) return false;
        if (nat::isPedReadyToRender(ped)) return true;
    }
    return nat::doesEntityExist(ped) && nat::isPedReadyToRender(ped);
}

inline bool getObjects(const Ped& p, uint64_t* ped, uint64_t* meta) {
    *ped = *meta = 0;
    if (!initMetaPed() || !p.valid()) return false;
    *ped = guardedResolve(p.a, p.b);
    if (!*ped || !readable(*ped + kEcsOff, 4)) return false;
    uint32_t ecs = 0;
    std::memcpy(&ecs, reinterpret_cast<const void*>(*ped + kEcsOff), 4);
    if (!ecs) return false;
    *meta = guardedMeta(ecs);
    return *meta != 0;
}

// Removes a single MetaPed item by hash: prefers script native TAKE_OFF_METAPED_ITEM
// (0xD91AA37E72B91618, which acquires 0x0AAD44E0 internally and sets meta+0x3CD),
// falling back to locked guardedRemoveItem (0x019E50C0) only if the native is unavailable.
inline bool removeItem(const Ped& p, uint32_t itemHash) {
    if (!p.valid() || !itemHash) return false;
    if (nat::takeOffMetaPedItem(p, itemHash)) return true;
    uint64_t cped = 0, meta = 0;
    if (!getObjects(p, &cped, &meta) || !readable(cped + kEcsOff, 4)) return false;
    uint32_t ecs = 0;
    std::memcpy(&ecs, reinterpret_cast<const void*>(cped + kEcsOff), 4);
    return ecs ? guardedRemoveItem(ecs, itemHash) : false;
}

inline bool readWorn(const Ped& p, std::vector<WornItem>& out) {
    out.clear();
    uint64_t ped = 0, meta = 0;
    if (!getObjects(p, &ped, &meta)) return false;
    std::vector<WornItem> buf(kMaxComp);
    const int n = guardedWorn(meta, buf.data(), kMaxComp);
    if (n < 0) return false;
    out.assign(buf.begin(), buf.begin() + n);
    return true;
}

// Reads the MetaPed DB table slot from CPedModelInfo + 0x264 (0 = all human catalog pieces,
// both male and female; 1 = non-human/other). This is NOT biological sex — use !nat::isPedMale(p)
// for biological sex! Fallback when unreadable is 0 (human DB slot).
inline int readBodyGender(const Ped& p) {
    if (!initMetaPed() || !p.valid()) return 0;
    const uint64_t ped = guardedResolve(p.a, p.b);
    int g = 0;
    if (ped && guardedBodyGender(ped, &g) == 1) return g;
    return 0;
}

inline bool hasSkinBody(const std::vector<WornItem>& w) {
    bool bu = false, bl = false;
    for (const auto& x : w) {
        if (x.cat == kCatBodyUppers) bu = true;
        else if (x.cat == kCatBodyLowers) bl = true;
    }
    return bu && bl;
}

inline bool hasBodyLayers(const std::vector<WornItem>& w) {
    bool bt = false, bb = false, bu = false, bl = false;
    for (const auto& x : w) {
        if (x.cat == kCatBaseTops) bt = true;
        else if (x.cat == kCatBaseBottoms) bb = true;
        else if (x.cat == kCatBodyUppers) bu = true;
        else if (x.cat == kCatBodyLowers) bl = true;
    }
    return (bt && bb) || (bu && bl);
}

inline bool hasCategory(const std::vector<WornItem>& w, uint32_t cat) {
    for (const auto& x : w) {
        if (x.cat == cat) return true;
    }
    return false;
}

inline SkinInfo readPedSkinInfo(const std::vector<WornItem>& w) {
    SkinInfo info{};
    uint32_t buItem = 0;
    for (const auto& x : w) {
        if (x.cat == kCatBodyLowers && !info.blItem) info.blItem = x.item;
        else if (x.cat == kCatBodyUppers && !buItem) buItem = x.item;
        else if (x.cat == kCatSkinTone && !info.skinTone) info.skinTone = x.item;
    }
    if (info.blItem) {
        guardedReadItemSkinTag(info.blItem, &info.blParent, &info.e56);
    }
    if (!info.e56 && buItem) {
        uint32_t buPar = 0;
        guardedReadItemSkinTag(buItem, &buPar, &info.e56);
    }
    return info;
}

inline bool pinDonorOnce(DonorSlot slot) {
    const char* name = donorName(slot);
    if (!initMetaPed() || !g_canPin || !name) return false;
    uint32_t num = 0;
    if (guardedModel(modelKey64(name), &num) != 1) return false;
    alignas(16) uint8_t key[16] = {};
    int got = -1;
    for (int i = 0; i < 3 && got < 0; ++i) got = guardedLook(num, 0, key);
    uint32_t id = 0;
    std::memcpy(&id, key, 4);
    if (got < 0 || !id) return false;
    return guardedRequest(key) == 1;
}

// State-7 safe: ALWAYS confirms item exists in DB via BuildItemKey BEFORE RequestMetaPedAsset!
// Preserves exact BuildItemKey (0x01A67930) output bytes and sets only bkey[10] = 0x0F (every LOD),
// matching Kerosene's guardedKey() instead of hand-crafting 0xFF0F0401u.
inline bool ensurePieceReady(DonorSlot donor, uint32_t item, uint32_t pack, PieceKey& outKey, uint32_t gender = 0) {
    outKey = PieceKey{};
    const uint32_t effPack = pack ? pack : kBasePack;

    alignas(16) uint8_t bkey[16] = {};
    uint32_t got = 0;
    if (guardedBuild(item, gender, effPack, bkey) == 1) std::memcpy(&got, bkey, 4);
    if (got != item && donor != DONOR_NONE) {
        const ULONGLONG t0 = GetTickCount64();
        ULONGLONG nextAsk  = 0;
        while (got != item && (GetTickCount64() - t0) < 3500ULL) {
            const ULONGLONG now = GetTickCount64();
            if (now >= nextAsk) {
                pinDonorOnce(donor);
                nextAsk = now + 900ULL;
            }
            WAIT(80);
            if (guardedBuild(item, gender, effPack, bkey) == 1) std::memcpy(&got, bkey, 4);
        }
    }
    if (got != item) return false;

    if (donor != DONOR_NONE) {
        const ULONGLONG now = GetTickCount64();
        g_nextPinTick[donor]   = now + 3000ULL;
        g_pinExpireTick[donor] = now + 20000ULL;
    }

    bkey[10] = 0x0F;  // every LOD (matches 0x02F800E0 & Kerosene)
    std::memcpy(&outKey.lo, bkey, 8);
    std::memcpy(&outKey.hi, bkey + 8, 4);

    int res = guardedResident(bkey);
    if (res != 1) {
        const ULONGLONG t0 = GetTickCount64();
        ULONGLONG nextReq  = 0;
        while (res != 1 && (GetTickCount64() - t0) < 2500ULL) {
            const ULONGLONG now = GetTickCount64();
            if (now >= nextReq) {
                guardedRequest(bkey);
                nextReq = now + 450ULL;
            }
            WAIT(80);
            res = guardedResident(bkey);
        }
    }
    return res == 1;
}

inline bool equipCategoryItem(const Ped& p, uint32_t cat, DonorSlot donor,
                              uint32_t item, uint32_t pack, uint32_t gender = 0) {
    if (!initMetaPed() || !item) return false;
    std::vector<WornItem> w;
    if (readWorn(p, w) && hasCategory(w, cat)) return true;

    PieceKey k{};
    if (!ensurePieceReady(donor, item, pack, k, gender)) return false;
    if (!nat::doesEntityExist(p)) return false;

    bool wearOk = false;
    for (int retry = 0; retry < 4; ++retry) {
        wearOk = nat::wearMetaPedPiece(p, k.lo, k.hi, true);
        if (wearOk) break;
        WAIT(100);
        if (!nat::doesEntityExist(p)) return false;
    }
    if (!wearOk) return false;

    for (int i = 0; i < 6; ++i) {
        WAIT(80);
        if (!nat::doesEntityExist(p)) return false;
        if (readWorn(p, w) && hasCategory(w, cat)) return true;
    }
    return false;
}

inline bool equipRawPieceKey(const Ped& p, uint64_t keyLo, uint32_t keyHi, uint32_t expectItem) {
    if (!initMetaPed() || !keyLo || !keyHi || !expectItem) return false;
    const uint32_t item   = static_cast<uint32_t>(keyLo);
    const uint32_t pack   = static_cast<uint32_t>(keyLo >> 32);
    const uint32_t gender = (keyHi & 0xFFu) >> 4;
    if (!item) return false;

    // Confirm registered via BuildItemKey before requesting (zero State-7 poisoning)
    alignas(16) uint8_t bkey[16] = {};
    uint32_t got = 0;
    if (guardedBuild(item, gender, pack ? pack : kBasePack, bkey) == 1) {
        std::memcpy(&got, bkey, 4);
    }
    if (got != item) return false;

    alignas(16) uint8_t key16[16] = {};
    std::memcpy(key16, &keyLo, 8);
    std::memcpy(key16 + 8, &keyHi, 4);
    int res = guardedResident(key16);
    if (res != 1) {
        const ULONGLONG t0 = GetTickCount64();
        ULONGLONG nextReq  = 0;
        while (res != 1 && (GetTickCount64() - t0) < 2500ULL) {
            const ULONGLONG now = GetTickCount64();
            if (now >= nextReq) {
                guardedRequest(key16);
                nextReq = now + 450ULL;
            }
            WAIT(70);
            if (!nat::doesEntityExist(p)) return false;
            res = guardedResident(key16);
        }
    }
    if (res != 1) return false;

    for (int attempt = 0; attempt < 3; ++attempt) {
        if (!nat::doesEntityExist(p)) return false;
        if (nat::wearMetaPedPiece(p, keyLo, keyHi, true)) {
            for (int poll = 0; poll < 5; ++poll) {
                WAIT(70);
                if (!nat::doesEntityExist(p)) return false;
                std::vector<WornItem> w;
                if (readWorn(p, w)) {
                    for (const auto& x : w) {
                        if (x.item == expectItem) return true;
                    }
                }
            }
        } else {
            WAIT(100);
        }
    }
    return false;
}

inline uint32_t nippleItemForSkin(uint32_t e56) {
    switch (e56) {
    case kSkinWhite:
    case kSkinOlder:    return 0x768F20FBu;
    case kSkinAsian:    return 0x1E0360B1u;
    case kSkinHispanic: return 0xC13281A0u;
    case kSkinBlack:    return 0x42D6759Au;
    default:            return 0xC13281A0u;
    }
}

inline void addUniqueCat(std::vector<uint32_t>& cats, uint32_t cat) {
    if (std::find(cats.begin(), cats.end(), cat) == cats.end()) {
        cats.push_back(cat);
    }
}

inline void applyMatchedAnatomy(const Ped& p, bool isFemale, bool isPlayer,
                                bool needUpper, bool needLower, uint32_t keyGender,
                                std::vector<uint32_t>& outAddedCats,
                                const FemaleAppearance* femApp = nullptr,
                                const MaleAppearance* maleApp = nullptr) {
    if (!initMetaPed()) return;
    std::vector<WornItem> w;
    if (!readWorn(p, w)) return;
    const SkinInfo skin = readPedSkinInfo(w);
    const uint64_t seed = pedSeed(p);
    const uint32_t kg   = (keyGender == 1u) ? 1u : 0u;

    FemaleAppearance fem = femApp ? *femApp : FemaleAppearance{};
    fem.clamp();
    MaleAppearance male = maleApp ? *maleApp : MaleAppearance{};
    male.clamp();

    if (isFemale) {
        if (needUpper && fem.nipples) {
            if (!hasCategory(w, kCatFemaleNipples)) {
                bool ok = isPlayer && equipCategoryItem(p, kCatFemaleNipples, DONOR_NONE, kLuciaNippleItem, kBasePack, kg);
                if (!ok) ok = equipCategoryItem(p, kCatFemaleNipples, DONOR_F1, nippleItemForSkin(skin.e56), kBasePack, kg);
                if (ok) addUniqueCat(outAddedCats, kCatFemaleNipples);
            }
            if (!hasCategory(w, kCatAreolaA)) {
                bool ok = false;
                if (fem.areolaStyle >= 0 && fem.areolaStyle <= 5) {
                    ok = equipCategoryItem(p, kCatAreolaA, DONOR_F1, kAreolaAAll[fem.areolaStyle], kBasePack, kg);
                } else {
                    ok = isPlayer && equipCategoryItem(p, kCatAreolaA, DONOR_NONE, kLuciaAreolaAItem, kBasePack, kg);
                    if (!ok) {
                        uint32_t cands[4] = {};
                        size_t nCands = 0;
                        if (skin.e56 == kSkinWhite || skin.e56 == kSkinOlder) {
                            cands[0] = 0xBA216314u; cands[1] = 0xB6EB5CA8u; cands[2] = 0x7998A2D4u; nCands = 3;
                        } else if (skin.e56 == kSkinBlack) {
                            cands[0] = 0xB3339615u; cands[1] = 0xB3ACD627u; cands[2] = 0x7998A2D4u; nCands = 3;
                        } else if (skin.e56 == kSkinAsian) {
                            cands[0] = 0xB3ACD627u; cands[1] = 0xC66BFBA5u; cands[2] = 0xB6EB5CA8u; nCands = 3;
                        } else {
                            cands[0] = 0xB6EB5CA8u; cands[1] = 0x7998A2D4u; cands[2] = 0xB3ACD627u; cands[3] = 0xB3339615u; nCands = 4;
                        }
                        ok = equipCategoryItem(p, kCatAreolaA, DONOR_F1, cands[seed % nCands], kBasePack, kg);
                    }
                }
                if (ok) addUniqueCat(outAddedCats, kCatAreolaA);
            }
            if (!hasCategory(w, kCatAreolaB)) {
                bool ok = false;
                if (fem.areolaStyle >= 0 && fem.areolaStyle <= 5) {
                    ok = equipCategoryItem(p, kCatAreolaB, DONOR_F1, kAreolaBAll[fem.areolaStyle], kBasePack, kg);
                } else {
                    ok = isPlayer && equipCategoryItem(p, kCatAreolaB, DONOR_NONE, kLuciaAreolaBItem, kBasePack, kg);
                    if (!ok) {
                        uint32_t cands[3] = {};
                        size_t nCands = 0;
                        if (skin.e56 == kSkinWhite || skin.e56 == kSkinOlder) {
                            cands[0] = 0x20150FF9u; cands[1] = 0x0E356C3Au; cands[2] = 0x446B58A5u; nCands = 3;
                        } else if (skin.e56 == kSkinBlack || skin.e56 == kSkinAsian) {
                            cands[0] = 0x32A23513u; cands[1] = 0x446B58A5u; nCands = 2;
                        } else {
                            cands[0] = 0x32A23513u; cands[1] = 0x0E356C3Au; cands[2] = 0x446B58A5u; nCands = 3;
                        }
                        ok = equipCategoryItem(p, kCatAreolaB, DONOR_F1, cands[(seed >> 5) % nCands], kBasePack, kg);
                    }
                }
                if (ok) addUniqueCat(outAddedCats, kCatAreolaB);
            }
        }
        if (needLower && fem.genitals) {
            const bool hadGenitals = hasCategory(w, kCatFemaleGenitals);
            if (!hadGenitals) {
                bool ok = isPlayer && equipCategoryItem(p, kCatFemaleGenitals, DONOR_NONE, kLuciaGenitalItem, kBasePack, kg);
                if (!ok) {
                    struct Cand { uint32_t item; DonorSlot donor; };
                    std::vector<Cand> cands;
                    if (skin.e56 == kSkinWhite || skin.e56 == kSkinOlder) {
                        if (skin.blParent == kBlParB)      cands.push_back({0x85011F05u, DONOR_F1});
                        else if (skin.blParent == kBlParC) cands.push_back({0x692AEB3Fu, DONOR_F1});
                        cands.push_back({0x2DD24E78u, DONOR_F1});
                        cands.push_back({0x1EE1EFB2u, DONOR_F1});
                    } else if (skin.e56 == kSkinAsian) {
                        if (skin.blParent == kBlParC)      cands.push_back({0x4B78FC1Du, DONOR_F1});
                        cands.push_back({0xF4E0C036u, DONOR_F1});
                        cands.push_back({0x4B78FC1Du, DONOR_F1});
                    } else if (skin.e56 == kSkinHispanic) {
                        if (skin.blParent == kBlParB)      cands.push_back({0x879FF23Du, DONOR_F2});
                        else if (skin.blParent == kBlParC) cands.push_back({0x2B55A578u, DONOR_F1});
                        cands.push_back({0xD292A2E0u, DONOR_F2});
                        cands.push_back({0x2B55A578u, DONOR_F1});
                    } else if (skin.e56 == kSkinBlack) {
                        if (skin.blParent == kBlParB)      cands.push_back({0xE427873Bu, DONOR_F1});
                        cands.push_back({0xCDA1A082u, DONOR_F1});
                        cands.push_back({0xE427873Bu, DONOR_F1});
                    } else {
                        cands.push_back({0xD292A2E0u, DONOR_F2});
                        cands.push_back({0x2DD24E78u, DONOR_F1});
                    }
                    uint32_t packs[4] = {};
                    size_t nPacks = 0;
                    if (fem.genitalPack >= 0 && fem.genitalPack <= 2) {
                        packs[0] = kFemaleNudistPacks[fem.genitalPack];
                        packs[1] = kBasePack;
                        nPacks   = 2;
                    } else {
                        const size_t pkStart = static_cast<size_t>((seed >> 11) % 3);
                        packs[0] = kFemaleNudistPacks[pkStart];
                        packs[1] = kFemaleNudistPacks[(pkStart + 1) % 3];
                        packs[2] = kFemaleNudistPacks[(pkStart + 2) % 3];
                        packs[3] = kBasePack;
                        nPacks   = 4;
                    }
                    for (const auto& c : cands) {
                        for (size_t pi = 0; pi < nPacks; ++pi) {
                            if (equipCategoryItem(p, kCatFemaleGenitals, c.donor, c.item, packs[pi], kg)) {
                                ok = true;
                                break;
                            }
                        }
                        if (ok) break;
                    }
                }
                if (ok) addUniqueCat(outAddedCats, kCatFemaleGenitals);
            }
            if (fem.pubicStyle == 0) {
                // Shaved — intentionally equip no pubic hair
            } else if (fem.pubicStyle == 1) {
                if (!hasCategory(w, kCatBodyHair)) {
                    if (equipCategoryItem(p, kCatBodyHair, DONOR_F1, kFemBodyHairPar, kBasePack, kg) ||
                        equipCategoryItem(p, kCatBodyHair, DONOR_F1, kFemBodyHairChild, kBasePack, kg)) {
                        addUniqueCat(outAddedCats, kCatBodyHair);
                    }
                }
            } else if (fem.pubicStyle == 2) {
                if (!hasCategory(w, kCatGenitalHair)) {
                    if (equipCategoryItem(p, kCatGenitalHair, DONOR_F1, kFemGenHair1Par, kBasePack, kg) ||
                        equipCategoryItem(p, kCatGenitalHair, DONOR_F1, kFemGenHair1Child, kBasePack, kg)) {
                        addUniqueCat(outAddedCats, kCatGenitalHair);
                    }
                }
            } else if (fem.pubicStyle == 3) {
                if (!hasCategory(w, kCatGenitalHair)) {
                    if (equipCategoryItem(p, kCatGenitalHair, DONOR_F1, kFemGenHair2Par, kBasePack, kg) ||
                        equipCategoryItem(p, kCatGenitalHair, DONOR_F1, kFemGenHair2Child, kBasePack, kg)) {
                        addUniqueCat(outAddedCats, kCatGenitalHair);
                    }
                }
            } else {
                // Auto (-1): only roll pubic hair when we newly equipped genitals (never override BodyDetails shaved setting)
                if (!hadGenitals && !hasCategory(w, kCatGenitalHair) && !hasCategory(w, kCatBodyHair)) {
                    const uint64_t roll = (seed >> 23) % 100;
                    if (roll >= 25 && roll < 50) {
                        if (equipCategoryItem(p, kCatBodyHair, DONOR_F1, kFemBodyHairPar, kBasePack, kg) ||
                            equipCategoryItem(p, kCatBodyHair, DONOR_F1, kFemBodyHairChild, kBasePack, kg)) {
                            addUniqueCat(outAddedCats, kCatBodyHair);
                        }
                    } else if (roll >= 50 && roll < 80) {
                        if (equipCategoryItem(p, kCatGenitalHair, DONOR_F1, kFemGenHair1Par, kBasePack, kg) ||
                            equipCategoryItem(p, kCatGenitalHair, DONOR_F1, kFemGenHair1Child, kBasePack, kg)) {
                            addUniqueCat(outAddedCats, kCatGenitalHair);
                        }
                    } else if (roll >= 80) {
                        if (equipCategoryItem(p, kCatGenitalHair, DONOR_F1, kFemGenHair2Par, kBasePack, kg) ||
                            equipCategoryItem(p, kCatGenitalHair, DONOR_F1, kFemGenHair2Child, kBasePack, kg)) {
                            addUniqueCat(outAddedCats, kCatGenitalHair);
                        }
                    }
                }
            }
        }
    } else {
        // Proactively strip any stuck female anatomy (e.g. Lucia 3D nipples/areolas/genitals
        // mistakenly applied before biological-sex fix) on male peds immediately.
        if (g_canRemove) {
            static constexpr uint32_t kWrongFemCats[4] = {
                kCatFemaleNipples, kCatAreolaA, kCatAreolaB, kCatFemaleGenitals
            };
            std::vector<uint32_t> wrongFemCats;
            for (uint32_t c : kWrongFemCats) {
                if (hasCategory(w, c)) wrongFemCats.push_back(c);
            }
            if (!wrongFemCats.empty()) {
                uint64_t cped = 0, meta = 0;
                if (getObjects(p, &cped, &meta)) {
                    const Slice sl{wrongFemCats.data(), static_cast<uint32_t>(wrongFemCats.size()), 0};
                    if (guardedRemove(cped, &sl) && needLower) {
                        waitPedReadyToRender(p, 600);
                        if (!nat::doesEntityExist(p)) return;
                    }
                }
            }
        }
        if (needLower && male.genitals) {
            const bool hadGenitals = hasCategory(w, kCatMaleGenitals);
            if (!hadGenitals) {
                bool ok = false;
                if (isPlayer) {
                    ok = equipCategoryItem(p, kCatMaleGenitals, DONOR_NONE, kJasonGenitalItem, kMaleNudistPack, kg) ||
                         equipCategoryItem(p, kCatMaleGenitals, DONOR_NONE, kJasonGenitalItem, kBasePack, kg);
                }
                if (!ok) {
                    uint32_t primary = 0xF0B420A0u;
                    if (skin.e56 == kSkinHispanic)   primary = 0x1D30F999u;
                    else if (skin.e56 == kSkinBlack) primary = 0x557EEA34u;
                    else if (skin.e56 == kSkinAsian) primary = 0x0E675C06u;

                    ok = equipCategoryItem(p, kCatMaleGenitals, DONOR_M1, primary, kMaleNudistPack, kg) ||
                         equipCategoryItem(p, kCatMaleGenitals, DONOR_M1, primary, kBasePack, kg);
                    if (!ok && primary != 0xF0B420A0u) {
                        ok = equipCategoryItem(p, kCatMaleGenitals, DONOR_M1, 0xF0B420A0u, kMaleNudistPack, kg);
                    }
                }
                if (ok) addUniqueCat(outAddedCats, kCatMaleGenitals);
            }
            if (male.pubicStyle == 0) {
                // Shaved — intentionally equip no pubic hair
            } else if (male.pubicStyle == 1) {
                if (!hasCategory(w, kCatGenitalHair)) {
                    if (equipCategoryItem(p, kCatGenitalHair, DONOR_M2, kMaleGenHair1Par, kBasePack, kg) ||
                        equipCategoryItem(p, kCatGenitalHair, DONOR_M2, kMaleGenHair1Child, kBasePack, kg)) {
                        addUniqueCat(outAddedCats, kCatGenitalHair);
                    }
                }
            } else if (male.pubicStyle == 2) {
                if (!hasCategory(w, kCatGenitalHair)) {
                    if (equipCategoryItem(p, kCatGenitalHair, DONOR_M2, kMaleGenHair2Par, kBasePack, kg) ||
                        equipCategoryItem(p, kCatGenitalHair, DONOR_M2, kMaleGenHair2Child, kBasePack, kg)) {
                        addUniqueCat(outAddedCats, kCatGenitalHair);
                    }
                }
            } else {
                // Auto (-1)
                if (!hadGenitals && !hasCategory(w, kCatGenitalHair)) {
                    const uint64_t roll = (seed >> 23) % 100;
                    if (roll >= 25 && roll < 70) {
                        if (equipCategoryItem(p, kCatGenitalHair, DONOR_M2, kMaleGenHair1Par, kBasePack, kg) ||
                            equipCategoryItem(p, kCatGenitalHair, DONOR_M2, kMaleGenHair1Child, kBasePack, kg)) {
                            addUniqueCat(outAddedCats, kCatGenitalHair);
                        }
                    } else if (roll >= 70) {
                        if (equipCategoryItem(p, kCatGenitalHair, DONOR_M2, kMaleGenHair2Par, kBasePack, kg) ||
                            equipCategoryItem(p, kCatGenitalHair, DONOR_M2, kMaleGenHair2Child, kBasePack, kg)) {
                            addUniqueCat(outAddedCats, kCatGenitalHair);
                        }
                    }
                }
            }
        }
    }
}

// ---- 1:1 Look Detection, Whole-Look Equip, Exact Piece Diff & CrExpressions Helpers ----
inline bool isAnatomyCat(uint32_t c) {
    return c == kCatFemaleNipples || c == kCatAreolaA || c == kCatAreolaB ||
           c == kCatFemaleGenitals || c == kCatMaleGenitals ||
           c == kCatGenitalHair || c == kCatBodyHair;
}

inline bool isIdentityCat(uint32_t c) {
    switch (c) {
    case 0x378AD10Cu: // heads
    case 0xEA24B45Eu: // eyes
    case 0x3817131Du: // bodyuppers
    case 0x44925BFDu: // bodylowers
    case 0x34596CE1u: // basetops
    case 0x4E347DC1u: // basebottoms
    case 0x864B03AEu: // hair
    case 0x83BC550Au: // haircolor
    case 0x2B7F9BC8u: // skintone
    case 0x7C50AD43u: // brows
    case 0xBC5D1108u: // browscolor
    case 0x83A664E7u: // lashes
    case 0xBB5A1E47u: // lashescolor
    case 0x9F7CE58Fu: // makeuplipstick
    case 0x8CBFFD53u: // makeupeyeshadow
    case 0x424F80A0u: // makeupeyeliner
    case 0xB7F3ECA1u: // fingernails
        return true;
    default:
        return false;
    }
}

inline bool isCoreBuildCat(uint32_t c) {
    switch (c) {
    case 0x378AD10Cu: case 0xC43CD230u: case 0x61326BC9u: // heads
    case 0x3817131Du: case 0xCFDFF07Du: case 0x71D870ADu: // bodyuppers
    case 0x44925BFDu: case 0x4B894C48u: case 0xA684DF51u: // bodylowers
    case 0x34596CE1u: case 0xB094E700u: case 0x05DCC7A8u: // basetops
    case 0x4E347DC1u: case 0x6EDE472Eu: case 0x121D2B2Bu: // basebottoms
        return true;
    default:
        return false;
    }
}

inline bool isRemovableCoveringCat(uint32_t c) {
    return inList(kTorsoCats, std::size(kTorsoCats), c) ||
           inList(kLowerCats, std::size(kLowerCats), c) ||
           inList(kFeetCats, std::size(kFeetCats), c) ||
           inList(kHandsCats, std::size(kHandsCats), c);
}

inline bool isRemovableSkinBackedCat(uint32_t c) {
    return inList(kSkinBackedFullCats, std::size(kSkinBackedFullCats), c) ||
           inList(kSkinBackedUpperCats, std::size(kSkinBackedUpperCats), c) ||
           inList(kSkinBackedLowerCats, std::size(kSkinBackedLowerCats), c);
}

inline bool isRemovableAccessoryCat(uint32_t c) {
    return inList(kHeadgearCats, std::size(kHeadgearCats), c) ||
           inList(kBodyGearCats, std::size(kBodyGearCats), c);
}

// Skin detail/overlay categories (freckles, sunspots, aging/wrinkles, pores, blemishes, mottling, tattoos).
// Only stripped during spawnSavedCharacter1to1 when intentionally absent from a saved character's pieces list.
constexpr uint32_t kSkinOverlayCats[] = {
    0xE740422Fu, 0xE52A2D00u, 0x1F4B44FBu, 0x7BEA1930u, 0xE6DDD8D7u,
    0xFC5DB08Du, 0x89082BAEu, 0x127BFC6Au, 0x4267DD15u, 0x90DCC65Au,
    0x1BF7ABF8u, 0x6A110F78u, 0x472D14AFu, 0x767601EEu, 0xB9CB66E9u,
    0x6DD0C267u, 0x5CD3731Au,
    0x06ACE83Bu, 0xA0247E2Du, 0xBD8B3095u, 0xC3F0FF7Du, 0xFABD7980u,
    0xD9FD195Au, 0xE52CCFE4u, 0x9DCAFACAu,
    0x2B0A99CEu, 0x4123FD21u, 0x42C0027Au, 0x58ED0E60u, 0x6B8CCA4Bu,
    0xD5BF26C2u, 0xEA89141Bu,
    0x0FB7213Cu, 0x2F4A4518u, 0xAF401FA6u, 0x0D1E1E17u, 0xC14BD9A6u,
    0xF3A56B84u, 0x7FEA21F5u, 0x28286D14u, 0xED13B364u, 0xD5CF893Bu,
    0x1509EAFFu, 0x8EC4F0AAu, 0x75EB5122u, 0x2E3FF261u,
};

inline bool isRemovableSkinOverlayCat(uint32_t c) {
    return inList(kSkinOverlayCats, std::size(kSkinOverlayCats), c);
}

inline bool detectLookFromItems(uint64_t modelKey, const std::vector<SavedCharacterPiece>& pieces,
                                int* outIdx, uint32_t* outId, uint32_t* outFiled,
                                int* outMatched = nullptr, int* outTotal = nullptr) {
    if (outIdx) *outIdx = -1;
    if (outId) *outId = 0;
    if (outFiled) *outFiled = 0;
    if (outMatched) *outMatched = 0;
    if (outTotal) *outTotal = 0;
    if (!initMetaPed() || !g_canWholeLook || !modelKey || pieces.empty()) return false;

    uint32_t modelNum = 0;
    uint64_t modelRec = 0;
    if (guardedModelRec(modelKey, &modelNum, &modelRec) != 1 || !modelRec) return false;
    if (!readable(modelRec + kFiledOff, 4)) return false;
    uint32_t filed = 0;
    std::memcpy(&filed, reinterpret_cast<const void*>(modelRec + kFiledOff), 4);
    if (!filed) return false;
    if (outFiled) *outFiled = filed;

    int nonAnatTotal = 0;
    for (const auto& sp : pieces) {
        if (sp.item && !isAnatomyCat(sp.cat)) ++nonAnatTotal;
    }
    if (outTotal) *outTotal = nonAnatTotal;
    if (nonAnatTotal == 0) return false;

    std::vector<uint32_t> lookItems(256);
    uint32_t firstId = 0;
    int bestIdx = -1;
    uint32_t bestId = 0;
    int bestScore = 0;
    int bestMatches = 0;
    int bestLookSize = 999999;

    for (int idx = 0; idx < 128; ++idx) {
        alignas(16) uint8_t key16[16] = {};
        if (guardedLook(modelNum, static_cast<uint32_t>(idx), key16) < 0) break;
        uint32_t id = 0, under = 0;
        std::memcpy(&id, key16, 4);
        std::memcpy(&under, key16 + 4, 4);
        if (!id || under != filed || (idx > 0 && id == firstId)) break;
        if (idx == 0) firstId = id;

        const int n = guardedOutfitItems(key16, lookItems.data(), 256);
        if (n <= 0) continue;

        int score = 0;
        int matches = 0;
        for (const auto& sp : pieces) {
            if (!sp.item || isAnatomyCat(sp.cat)) continue;
            bool found = false;
            for (int j = 0; j < n; ++j) {
                if (lookItems[static_cast<size_t>(j)] == sp.item) {
                    found = true;
                    break;
                }
            }
            if (found) {
                ++matches;
                score += isIdentityCat(sp.cat) ? 3 : 1;
            }
        }
        if (score > bestScore ||
            (score == bestScore && matches > bestMatches) ||
            (score == bestScore && matches == bestMatches && n < bestLookSize)) {
            bestScore    = score;
            bestMatches  = matches;
            bestLookSize = n;
            bestIdx      = idx;
            bestId       = id;
        }
    }

    if (bestIdx >= 0 && bestMatches >= std::max(3, nonAnatTotal / 4)) {
        if (outIdx) *outIdx = bestIdx;
        if (outId) *outId = bestId;
        if (outMatched) *outMatched = bestMatches;
        return true;
    }
    return false;
}

inline bool applyWholeLook(const Ped& p, uint64_t modelKey, int lookIdx, uint32_t expectedLookId = 0) {
    if (!initMetaPed() || !g_canWholeLook || !modelKey || lookIdx < 0) return false;
    if (!nat::doesEntityExist(p)) return false;

    uint32_t modelNum = 0;
    uint64_t modelRec = 0;
    if (guardedModelRec(modelKey, &modelNum, &modelRec) != 1 || !modelRec) return false;
    if (!readable(modelRec + kFiledOff, 4)) return false;
    uint32_t filed = 0;
    std::memcpy(&filed, reinterpret_cast<const void*>(modelRec + kFiledOff), 4);
    if (!filed) return false;

    alignas(16) uint8_t key16[16] = {};
    bool haveKey = false;
    if (guardedLook(modelNum, static_cast<uint32_t>(lookIdx), key16) > 0) {
        uint32_t id = 0, under = 0;
        std::memcpy(&id, key16, 4);
        std::memcpy(&under, key16 + 4, 4);
        if (id && under == filed && (!expectedLookId || id == expectedLookId)) haveKey = true;
    }
    // Fallback by expectedLookId in case index shifted
    if (!haveKey && expectedLookId) {
        uint32_t firstId = 0;
        for (int idx = 0; idx < 128; ++idx) {
            if (guardedLook(modelNum, static_cast<uint32_t>(idx), key16) < 0) break;
            uint32_t id = 0, under = 0;
            std::memcpy(&id, key16, 4);
            std::memcpy(&under, key16 + 4, 4);
            if (!id || under != filed || (idx > 0 && id == firstId)) break;
            if (idx == 0) firstId = id;
            if (id == expectedLookId) {
                haveKey = true;
                break;
            }
        }
    }
    if (!haveKey) return false;

    // Stream look asset if not already resident
    const ULONGLONG t0 = GetTickCount64();
    ULONGLONG nextReq  = 0;
    int res = guardedResident(key16);
    while (res != 1 && (GetTickCount64() - t0) < 4500ULL) {
        const ULONGLONG now = GetTickCount64();
        if (now >= nextReq) {
            guardedRequest(key16);
            nextReq = now + 500ULL;
        }
        WAIT(80);
        if (!nat::doesEntityExist(p)) return false;
        res = guardedResident(key16);
    }

    // Equip whole look (mode 2), retrying briefly if the game's equip queue is busy
    waitPedReadyToRender(p, 800);
    for (int tries = 0; tries < 18; ++tries) {
        if (!nat::doesEntityExist(p)) return false;
        const uint64_t cped = guardedResolve(p.a, p.b);
        if (!cped) return false;
        const int r = guardedDressLook(cped, key16);
        if (r == 1) return true;
        if (r < 0) return false;
        if (r == 2) guardedRequest(key16);
        WAIT(120);
    }
    return false;
}

inline bool applyExprTargets(uint32_t ecs, const std::vector<SavedCharacterExpr>& desired, bool onlyIfChanged) {
    if (!g_canExpr || !ecs) return false;
    if (desired.empty()) return true;

    std::vector<SavedCharacterExpr> toWrite;
    toWrite.reserve(desired.size());

    if (onlyIfChanged) {
        std::vector<SavedCharacterExpr> curBuf(512);
        const int curCount = guardedReadExprs(ecs, curBuf.data(), 512);
        if (curCount < 0) return false;

        auto findCur = [&](uint32_t h) -> float {
            for (int i = 0; i < curCount; ++i) {
                if (curBuf[static_cast<size_t>(i)].hash == h) {
                    return curBuf[static_cast<size_t>(i)].val;
                }
            }
            return 0.0f;
        };

        for (const auto& d : desired) {
            if (!d.hash || d.hash == kBreastLiftVirtHash || !std::isfinite(d.val)) continue;
            const float cur = findCur(d.hash);
            if (!std::isfinite(cur) || std::fabs(cur - d.val) > 0.002f) {
                toWrite.push_back(d);
            }
        }
        if (toWrite.empty()) return true;
    } else {
        for (const auto& d : desired) {
            if (d.hash && d.hash != kBreastLiftVirtHash && std::isfinite(d.val)) toWrite.push_back(d);
        }
        if (toWrite.empty()) return true;
    }

    return guardedSetExprList(ecs, toWrite.data(), static_cast<uint32_t>(toWrite.size()));
}

inline bool readAllExprs(Ped ped, std::vector<SavedCharacterExpr>& out) {
    out.clear();
    if (!initMetaPed() || !g_canExpr || !ped.valid()) return false;
    const uint64_t cped = guardedResolve(ped.a, ped.b);
    if (!cped || !readable(cped + kEcsOff, 4)) return false;
    uint32_t ecs = 0;
    std::memcpy(&ecs, reinterpret_cast<const void*>(cped + kEcsOff), 4);
    if (!ecs) return false;

    std::vector<SavedCharacterExpr> buf(512);
    const int n = guardedReadExprs(ecs, buf.data(), 512);
    if (n < 0) return false;

    for (int i = 0; i < n; ++i) {
        const float v = buf[static_cast<size_t>(i)].val;
        if (std::isfinite(v) && std::fabs(v) > 0.001f && std::fabs(v) <= 10.0f) {
            out.push_back(buf[static_cast<size_t>(i)]);
        }
    }
    std::sort(out.begin(), out.end(), [](const SavedCharacterExpr& a, const SavedCharacterExpr& b) {
        return a.hash < b.hash;
    });
    if (out.size() > 127) out.resize(127);
    auto itLift = g_pedBreastLift.find(pedLiftKey(ped));
    if (itLift != g_pedBreastLift.end() && std::isfinite(itLift->second) && std::fabs(itLift->second) > 0.001f) {
        out.push_back(SavedCharacterExpr{kBreastLiftVirtHash, std::clamp(itLift->second, -2.0f, 2.0f)});
    }
    return true;
}

inline bool applySavedExprs(Ped ped, const std::vector<SavedCharacterExpr>& exprs,
                            bool resetFat = true, bool onlyIfChanged = false) {
    if (!initMetaPed() || !g_canExpr || !ped.valid()) return false;
    const uint64_t cped = guardedResolve(ped.a, ped.b);
    if (!cped || !readable(cped + kEcsOff, 4)) return false;
    uint32_t ecs = 0;
    std::memcpy(&ecs, reinterpret_cast<const void*>(cped + kEcsOff), 4);
    if (!ecs) return false;

    std::vector<SavedCharacterExpr> desired;
    desired.reserve(exprs.size() + (resetFat ? std::size(kBodyMorphChannels) * 2 : 0));

    auto upsert = [&](uint32_t h, float v) {
        if (!h || h == kBreastLiftVirtHash || !std::isfinite(v)) return;
        for (auto& d : desired) {
            if (d.hash == h) {
                d.val = v;
                return;
            }
        }
        desired.push_back(SavedCharacterExpr{h, v});
    };

    if (resetFat) {
        for (const auto& ch : kBodyMorphChannels) {
            if (ch.posHash) upsert(ch.posHash, 0.0f);
            if (ch.negHash) upsert(ch.negHash, 0.0f);
        }
    }
    bool foundLift = false;
    for (const auto& e : exprs) {
        if (e.hash == kBreastLiftVirtHash && std::isfinite(e.val)) {
            const float lv = std::clamp(e.val, -2.0f, 2.0f);
            if (std::fabs(lv) > 0.001f) g_pedBreastLift[pedLiftKey(ped)] = lv;
            else                        g_pedBreastLift.erase(pedLiftKey(ped));
            foundLift = true;
            continue;
        }
        upsert(e.hash, e.val);
    }
    if (resetFat && !foundLift) {
        g_pedBreastLift.erase(pedLiftKey(ped));
    }
    return applyExprTargets(ecs, desired, onlyIfChanged);
}

inline bool wearPieceAndVerify(const Ped& p, uint64_t keyLo, uint32_t keyHi,
                               uint32_t expectItem, uint32_t expectCat) {
    if (!nat::doesEntityExist(p)) return false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (nat::wearMetaPedPiece(p, keyLo, keyHi, true)) {
            for (int poll = 0; poll < 6; ++poll) {
                WAIT(80);
                if (!nat::doesEntityExist(p)) return false;
                std::vector<WornItem> w;
                if (readWorn(p, w)) {
                    for (const auto& x : w) {
                        if (x.item == expectItem || (expectCat && isAnatomyCat(expectCat) && x.cat == expectCat)) {
                            waitPedReadyToRender(p, 500);
                            return true;
                        }
                    }
                }
            }
            waitPedReadyToRender(p, 500);
        } else {
            WAIT(120);
        }
        if (!nat::doesEntityExist(p)) return false;
    }
    return false;
}

inline bool equipRawKeyWithDonor(const Ped& p, uint64_t keyLo, uint32_t keyHi,
                                 uint32_t expectCat, DonorSlot donor) {
    if (!initMetaPed() || !keyLo || !keyHi) return false;
    const uint32_t item   = static_cast<uint32_t>(keyLo);
    const uint32_t pack   = static_cast<uint32_t>(keyLo >> 32);
    const uint32_t gender = (keyHi & 0xFFu) >> 4;
    if (!item) return false;

    // CRITICAL: ALWAYS confirm item is registered via BuildItemKey BEFORE calling RequestMetaPedAsset
    // so an unregistered piece never poisons its MetaPed asset slot to State 7.
    alignas(16) uint8_t bkey[16] = {};
    uint32_t got = 0;
    if (guardedBuild(item, gender, pack ? pack : kBasePack, bkey) == 1) std::memcpy(&got, bkey, 4);
    if (got != item && donor != DONOR_NONE) {
        const ULONGLONG t0 = GetTickCount64();
        ULONGLONG nextAsk  = 0;
        while (got != item && (GetTickCount64() - t0) < 4000ULL) {
            const ULONGLONG now = GetTickCount64();
            if (now >= nextAsk) {
                pinDonorOnce(donor);
                nextAsk = now + 1000ULL;
            }
            WAIT(100);
            if (!nat::doesEntityExist(p)) return false;
            if (guardedBuild(item, gender, pack ? pack : kBasePack, bkey) == 1) std::memcpy(&got, bkey, 4);
        }
    }
    if (got != item) return false;
    if (donor != DONOR_NONE) {
        const ULONGLONG now = GetTickCount64();
        g_nextPinTick[donor]   = now + 3000ULL;
        g_pinExpireTick[donor] = now + 20000ULL;
    }

    alignas(16) uint8_t key16[16] = {};
    std::memcpy(key16, &keyLo, 8);
    std::memcpy(key16 + 8, &keyHi, 4);
    key16[10] = 0x0Fu;
    std::memcpy(&keyHi, key16 + 8, 4);

    int res = guardedResident(key16);
    if (res != 1) {
        const ULONGLONG t0 = GetTickCount64();
        ULONGLONG nextReq  = 0;
        while (res != 1 && (GetTickCount64() - t0) < 3000ULL) {
            const ULONGLONG now = GetTickCount64();
            if (now >= nextReq) {
                guardedRequest(key16);
                nextReq = now + 500ULL;
            }
            WAIT(80);
            if (!nat::doesEntityExist(p)) return false;
            res = guardedResident(key16);
        }
    }
    if (res != 1) return false;
    return wearPieceAndVerify(p, keyLo, keyHi, item, expectCat);
}

inline bool equipExactSavedPiece(const Ped& p, const SavedCharacterPiece& sp,
                                 uint32_t pedGender, bool isFemale) {
    if (!initMetaPed() || !sp.item) return false;
    waitPedReadyToRender(p, 800);
    if (!nat::doesEntityExist(p)) return false;
    const uint32_t g = (pedGender == 1u) ? 1u : 0u;

    DonorSlot donor1 = DONOR_NONE, donor2 = DONOR_NONE;
    if (sp.cat == kCatFemaleNipples || sp.cat == kCatAreolaA || sp.cat == kCatAreolaB ||
        sp.cat == kCatFemaleGenitals || sp.cat == kCatBodyHair) {
        donor1 = DONOR_F1;
        donor2 = DONOR_F2;
    } else if (sp.cat == kCatMaleGenitals) {
        donor1 = DONOR_M1;
        donor2 = DONOR_M2;
    } else if (sp.cat == kCatGenitalHair) {
        donor1 = isFemale ? DONOR_F1 : DONOR_M2;
        donor2 = isFemale ? DONOR_F2 : DONOR_M1;
    }

    if (sp.hasKey && sp.keyLo && sp.keyHi) {
        if (equipRawKeyWithDonor(p, sp.keyLo, sp.keyHi, sp.cat, donor1)) return true;
        if (donor2 != DONOR_NONE && equipRawKeyWithDonor(p, sp.keyLo, sp.keyHi, sp.cat, donor2)) return true;
    }

    const uint32_t savedPack = sp.keyLo ? static_cast<uint32_t>(sp.keyLo >> 32) : 0u;
    auto tryPack = [&](uint32_t pk, DonorSlot d) -> bool {
        PieceKey k{};
        if (!ensurePieceReady(d, sp.item, pk, k, g)) return false;
        return wearPieceAndVerify(p, k.lo, k.hi, sp.item, sp.cat);
    };

    if (savedPack && tryPack(savedPack, donor1)) return true;
    if (sp.cat == kCatFemaleGenitals) {
        for (uint32_t pk : kFemaleNudistPacks) {
            if (tryPack(pk, donor1) || tryPack(pk, donor2)) return true;
        }
    } else if (sp.cat == kCatMaleGenitals) {
        if (tryPack(kMaleNudistPack, donor1)) return true;
    }
    if (tryPack(kBasePack, donor1)) return true;
    if (donor2 != DONOR_NONE && tryPack(kBasePack, donor2)) return true;
    return false;
}

struct PedMapKey {
    uint64_t a = 0;
    uint64_t b = 0;
    bool operator==(const PedMapKey& o) const { return a == o.a && b == o.b; }
};

struct PedMapHash {
    size_t operator()(const PedMapKey& k) const {
        return static_cast<size_t>(k.a ^ (k.b * 0x9E3779B97F4A7C15ULL));
    }
};

}  // namespace metaped_detail

// ============================================================================
//  Public SavedWardrobe Types & Undress/Redress API (namespace ostim)
// ============================================================================
struct SavedPieceKey {
    uint32_t item   = 0;
    uint32_t cat    = 0;
    uint64_t keyLo  = 0;
    uint32_t keyHi  = 0;
    bool     hasKey = false;
};

struct SavedWardrobe {
    uint32_t                        keyGender     = 0;      // MetaPed DB table slot (0 = human male & female, 1 = non-human)
    bool                            isFemale      = false;  // Biological sex from !nat::isPedMale(ped)
    std::vector<SavedPieceKey>      removedItems;
    std::vector<uint32_t>           addedAnatomyCats;
    bool                            hasSavedExprs = false;  // Live CrExpressions body morphs captured before MetaPed mutation
    std::vector<SavedCharacterExpr> savedExprs;
};

namespace metaped_detail {
inline std::unordered_map<PedMapKey, SavedWardrobe, PedMapHash> g_savedWardrobes;
}  // namespace metaped_detail

// Expose cooperative render-ready gate in namespace ostim as well
using metaped_detail::waitPedReadyToRender;

// Helper to convert Skyrim BipedObjectSlot number (30..61) to OStim slot mask bit.
constexpr uint32_t skyrimSlotBit(int slotNumber) {
    return (slotNumber >= 30 && slotNumber <= 61) ? (1u << (slotNumber - 30)) : 0u;
}

// ---- TEMPORARY DIAGNOSTICS (Lucia undress investigation) ----
// Logs the ped's appearance layer kinds (meta+0x150 list, kind = [layer+0x3E8] & 0xF, 3 = composed
// outfit) and, after a strip, whether the removed pieces come back. Read only, changes nothing.
namespace metaped_detail {
struct UndressDiag {
    Ped                        ped;
    std::vector<SavedPieceKey> removed;
    ULONGLONG                  t0   = 0;
    int                        step = 0;
};
inline std::vector<UndressDiag> g_undressDiag;
inline constexpr ULONGLONG kDiagAtMs[] = {250, 1000, 2000, 4000, 8000};

__declspec(noinline) inline int readLayerKindsSeh(uint64_t meta, uint8_t* kinds, int max) {
    __try {
        const uint32_t n   = *reinterpret_cast<const uint32_t*>(meta + 0x154);
        const uint64_t arr = *reinterpret_cast<const uint64_t*>(meta + 0x158);
        if (n > 64 || (n && !arr)) return -1;
        int k = 0;
        for (uint32_t i = 0; i < n && k < max; ++i) {
            const uint64_t layer = reinterpret_cast<const uint64_t*>(arr)[i];
            kinds[k++] = layer ? static_cast<uint8_t>(*reinterpret_cast<const uint8_t*>(layer + 0x3E8) & 0xF)
                               : static_cast<uint8_t>(0xFF);
        }
        return k;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

inline void describeLayers(const Ped& p, char* out, size_t cap) {
    uint64_t cped = 0, meta = 0;
    if (!getObjects(p, &cped, &meta)) {
        std::snprintf(out, cap, "unreadable");
        return;
    }
    uint8_t kinds[32] = {};
    int n = -1;
    {
        ScopedEngineLock lock;
        n = readLayerKindsSeh(meta, kinds, 32);
    }
    if (n < 0) {
        std::snprintf(out, cap, "fault");
        return;
    }
    size_t len = static_cast<size_t>(std::snprintf(out, cap, "n=%d [", n));
    for (int i = 0; i < n && len + 4 < cap; ++i) {
        len += static_cast<size_t>(std::snprintf(out + len, cap - len, i ? " %u" : "%u", kinds[i]));
    }
    if (len + 2 < cap) std::snprintf(out + len, cap - len, "]");
}
}  // namespace metaped_detail

inline void tickUndressDiag() {
    using namespace metaped_detail;
    if (g_undressDiag.empty()) return;
    const ULONGLONG now = GetTickCount64();
    for (size_t i = 0; i < g_undressDiag.size();) {
        UndressDiag& d = g_undressDiag[i];
        if (now - d.t0 < kDiagAtMs[d.step]) {
            ++i;
            continue;
        }
        if (!nat::doesEntityExist(d.ped)) {
            g_undressDiag.erase(g_undressDiag.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        std::vector<WornItem> worn;
        const bool ok = readWorn(d.ped, worn);
        int back = 0, catRefilled = 0;
        char items[256] = {};
        size_t len = 0;
        for (const auto& r : d.removed) {
            bool sameItem = false, sameCat = false;
            for (const auto& w : worn) {
                if (w.item == r.item) sameItem = true;
                if (w.cat == r.cat) sameCat = true;
            }
            if (sameItem) {
                ++back;
                if (len + 20 < sizeof(items)) {
                    len += static_cast<size_t>(std::snprintf(items + len, sizeof(items) - len, "%s%08X:%08X",
                                                             len ? " " : "", r.cat, r.item));
                }
            } else if (sameCat) {
                ++catRefilled;
            }
        }
        char layers[128] = {};
        describeLayers(d.ped, layers, sizeof(layers));
        char logBuf[512];
        std::snprintf(logBuf, sizeof(logBuf),
                      "[OStimGTA] DIAG undress: ped=%016llX t=%llums worn=%d back=%d/%d catOther=%d layers=%s items=[%s]",
                      static_cast<unsigned long long>(d.ped.b), static_cast<unsigned long long>(now - d.t0),
                      ok ? static_cast<int>(worn.size()) : -1, back, static_cast<int>(d.removed.size()), catRefilled,
                      layers, items);
        logLine(logBuf);
        if (++d.step >= static_cast<int>(std::size(kDiagAtMs))) {
            g_undressDiag.erase(g_undressDiag.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
}

// Strips requested Skyrim slot mask categories (or fullStrip) from an adult living human ped,
// saving every removed item's 12-byte PieceKey first so redressPed() cleanly restores the outfit.
// Returns the number of categories stripped.
inline int undressPed(Ped ped, uint32_t skyrimSlotMask, bool fullStrip, bool applyAnatomy = true,
                      const FemaleAppearance* femApp = nullptr,
                      const MaleAppearance* maleApp = nullptr) {
    using namespace metaped_detail;
    if (!safety::isAdultLivingHumanPed(ped)) return 0;
    if (vicepeds::isCustomPed(ped)) {
        // VicePeds custom characters store their entire 3D body mesh in a lower-body "carrier"
        // MetaPed garment; stripping kLowerCats or applying vanilla anatomy turns them invisible.
        char logBuf[192];
        std::snprintf(logBuf, sizeof(logBuf),
                      "[OStimGTA] MetaPed undress: skipped VicePeds custom character ped=%016llX (protecting carrier mesh)",
                      static_cast<unsigned long long>(ped.a));
        logLine(logBuf);
        return 0;
    }
    if (!initMetaPed() || !g_canRemove) return 0;

    // Safely patch censor gate 0x03E49960 on first strip (idempotent if BodyDetails.asi already patched it)
    patchIntimateGate();

    std::vector<WornItem> worn;
    if (!readWorn(ped, worn) || worn.empty()) return 0;

    const bool isPlayer   = nat::isPedAPlayer(ped);
    const bool skinBody   = hasSkinBody(worn);
    const bool bodySafe   = isPlayer || hasBodyLayers(worn);

    // Map Skyrim OStim slot masks (bit = 1 << (slot - 30)):
    //   slot 30/31 = head/hairgear, slot 32 = torso/body, slot 33/34 = hands/forearms,
    //   slot 37/38 = feet/calves, slot 52/53/54 = lower/pelvis, slot 56 = chest/bra.
    const bool stripHead  = (skyrimSlotMask & (skyrimSlotBit(30) | skyrimSlotBit(31))) != 0;
    const bool stripTorso = fullStrip || ((skyrimSlotMask & (skyrimSlotBit(32) | skyrimSlotBit(56))) != 0);
    const bool stripLower = fullStrip || ((skyrimSlotMask & (skyrimSlotBit(32) | skyrimSlotBit(52) |
                                                             skyrimSlotBit(53) | skyrimSlotBit(54))) != 0);
    const bool stripHands = fullStrip || ((skyrimSlotMask & (skyrimSlotBit(33) | skyrimSlotBit(34))) != 0);
    const bool stripFeet  = fullStrip || ((skyrimSlotMask & (skyrimSlotBit(37) | skyrimSlotBit(38))) != 0);

    std::vector<uint32_t> catsToRemove;
    std::vector<SavedPieceKey> newlyRemoved;

    for (const auto& x : worn) {
        bool take = false;
        if (stripHead && inList(kHeadgearCats, std::size(kHeadgearCats), x.cat)) {
            take = true;
        }
        if (stripHands && inList(kHandsCats, std::size(kHandsCats), x.cat)) {
            take = true;
        }
        if ((fullStrip || stripLower) && inList(kBodyGearCats, std::size(kBodyGearCats), x.cat)) {
            take = true;
        }
        if (stripFeet && inList(kFeetCats, std::size(kFeetCats), x.cat)) {
            take = true;
        }
        if (bodySafe) {
            if (stripTorso && inList(kTorsoCats, std::size(kTorsoCats), x.cat)) take = true;
            if (stripLower && inList(kLowerCats, std::size(kLowerCats), x.cat)) take = true;
        }
        // NEVER remove fullbody/basetops/basebottoms unless base skin (bodyuppers+bodylowers) is confirmed!
        if (skinBody) {
            if ((stripTorso || stripLower) && inList(kSkinBackedFullCats, std::size(kSkinBackedFullCats), x.cat)) {
                take = true;
            }
            if (stripTorso && inList(kSkinBackedUpperCats, std::size(kSkinBackedUpperCats), x.cat)) {
                take = true;
            }
            if (stripLower && inList(kSkinBackedLowerCats, std::size(kSkinBackedLowerCats), x.cat)) {
                take = true;
            }
        }

        if (take) {
            if (std::find(catsToRemove.begin(), catsToRemove.end(), x.cat) == catsToRemove.end()) {
                catsToRemove.push_back(x.cat);
            }
            if (x.item != 0) {
                SavedPieceKey sp{};
                sp.item   = x.item;
                sp.cat    = x.cat;
                sp.keyLo  = x.keyLo;
                sp.keyHi  = x.keyHi;
                sp.hasKey = x.hasKey;
                newlyRemoved.push_back(sp);
            }
        }
    }

    const uint32_t keyGender = (readBodyGender(ped) == 1) ? 1u : 0u;
    const bool     isFemale  = !nat::isPedMale(ped);
    const bool hasWrongFemAnatomy = !isFemale && (
        hasCategory(worn, kCatFemaleNipples) ||
        hasCategory(worn, kCatAreolaA) ||
        hasCategory(worn, kCatAreolaB) ||
        hasCategory(worn, kCatFemaleGenitals));
    const bool wantAnatomyEquip = applyAnatomy && bodySafe;
    const bool femWantNipples   = femApp ? femApp->nipples : true;
    const bool femWantGenitals  = femApp ? femApp->genitals : true;
    const int  femPubic         = femApp ? femApp->pubicStyle : -1;
    const bool maleWantGenitals = maleApp ? maleApp->genitals : true;
    const int  malePubic        = maleApp ? maleApp->pubicStyle : -1;
    const bool needAnatomyPass = hasWrongFemAnatomy ||
        (wantAnatomyEquip && (stripTorso || stripLower) &&
         (isFemale
             ? ((stripTorso && femWantNipples &&
                 (!hasCategory(worn, kCatFemaleNipples) ||
                  !hasCategory(worn, kCatAreolaA) ||
                  !hasCategory(worn, kCatAreolaB))) ||
                (stripLower && femWantGenitals &&
                 (!hasCategory(worn, kCatFemaleGenitals) ||
                  (femPubic == 1 && !hasCategory(worn, kCatBodyHair)) ||
                  ((femPubic == 2 || femPubic == 3) && !hasCategory(worn, kCatGenitalHair)))))
             : (stripLower && maleWantGenitals &&
                (!hasCategory(worn, kCatMaleGenitals) ||
                 ((malePubic == 1 || malePubic == 2) && !hasCategory(worn, kCatGenitalHair))))));

    if (catsToRemove.empty() && !needAnatomyPass) {
        return 0;  // Already stripped & anatomy present (e.g. by BodyDetails) — zero WAITs
    }

    // Wait for any in-flight RAGE GPU MetaPed composite build to finish before mutating
    const bool readyBefore = waitPedReadyToRender(ped, 800);
    if (!nat::doesEntityExist(ped)) return 0;
    metaped_detail::g_lowerUndressCache.erase(metaped_detail::pedLiftKey(ped));

    const PedMapKey mapKey{ped.a, ped.b};
    SavedWardrobe& saved = g_savedWardrobes[mapKey];
    saved.keyGender = keyGender;
    saved.isFemale  = isFemale;
    if (!saved.hasSavedExprs && readAllExprs(ped, saved.savedExprs)) {
        saved.hasSavedExprs = true;
    }
    const size_t addedBefore = saved.addedAnatomyCats.size();

    int strippedCount = 0;
    if (!catsToRemove.empty()) {
        // Save every removed PieceKey BEFORE mutating MetaPed
        for (const auto& sp : newlyRemoved) {
            bool exists = false;
            for (const auto& prev : saved.removedItems) {
                if (prev.item == sp.item && prev.cat == sp.cat) {
                    exists = true;
                    break;
                }
            }
            if (!exists) saved.removedItems.push_back(sp);
        }

        uint64_t cped = 0, meta = 0;
        if (getObjects(ped, &cped, &meta)) {
            const Slice sl{catsToRemove.data(), static_cast<uint32_t>(catsToRemove.size()), 0};
            if (guardedRemove(cped, &sl)) {
                strippedCount = static_cast<int>(catsToRemove.size());
            }
        }
    }

    int readyMid = -1;
    if (needAnatomyPass) {
        if (strippedCount > 0) {
            readyMid = waitPedReadyToRender(ped, 600) ? 1 : 0;
        }
        if (nat::doesEntityExist(ped)) {
            applyMatchedAnatomy(ped, saved.isFemale, isPlayer,
                                wantAnatomyEquip && stripTorso,
                                wantAnatomyEquip && stripLower,
                                saved.keyGender, saved.addedAnatomyCats,
                                femApp, maleApp);
        }
    }

    // MetaPed composite rebuild can reset live CrExpressions body morphs (e.g. Kerosene / NPC shapes):
    // restore any drifted channels once the rebuild settles.
    if ((strippedCount > 0 || needAnatomyPass) && saved.hasSavedExprs && !saved.savedExprs.empty() &&
        nat::doesEntityExist(ped)) {
        waitPedReadyToRender(ped, 600);
        if (nat::doesEntityExist(ped)) {
            applySavedExprs(ped, saved.savedExprs, /*resetFat=*/false, /*onlyIfChanged=*/true);
        }
    }

    const int equippedCount = static_cast<int>(saved.addedAnatomyCats.size() - addedBefore);
    {
        char logBuf[256];
        std::snprintf(logBuf, sizeof(logBuf),
                      "[OStimGTA] MetaPed undress: ped=%016llX mask=0x%08X full=%d ready=%d/%d skin=%d stripped=%d equipped=%d",
                      static_cast<unsigned long long>(ped.a),
                      skyrimSlotMask,
                      fullStrip ? 1 : 0,
                      readyBefore ? 1 : 0,
                      readyMid,
                      skinBody ? 1 : 0,
                      strippedCount,
                      equippedCount);
        logLine(logBuf);
    }

    // TEMPORARY DIAGNOSTICS
    {
        char layers[128] = {};
        describeLayers(ped, layers, sizeof(layers));
        char logBuf[256];
        std::snprintf(logBuf, sizeof(logBuf), "[OStimGTA] DIAG undress: ped=%016llX/%016llX player=%d layers=%s",
                      static_cast<unsigned long long>(ped.a), static_cast<unsigned long long>(ped.b),
                      isPlayer ? 1 : 0, layers);
        logLine(logBuf);
        if (strippedCount > 0 && !newlyRemoved.empty()) {
            for (size_t i = 0; i < g_undressDiag.size(); ++i) {
                if (g_undressDiag[i].ped.a == ped.a && g_undressDiag[i].ped.b == ped.b) {
                    g_undressDiag.erase(g_undressDiag.begin() + static_cast<std::ptrdiff_t>(i));
                    break;
                }
            }
            g_undressDiag.push_back(UndressDiag{ped, newlyRemoved, GetTickCount64(), 0});
        }
    }

    return strippedCount;
}

// VSU (Various States of Undress): strips clothing progressively by stage (Outerwear -> Underwear -> Nude)
// or in BottomOnly (Quickie) mode while preserving exact PieceKeys for clean redressPed() restoration
// and honoring hole-free skinBody guards + VicePeds custom character protection.
inline int undressPedVsuStage(Ped ped, vsu::UndressStage stage, bool bottomOnly,
                              bool applyAnatomy = true,
                              const FemaleAppearance* femApp = nullptr,
                              const MaleAppearance* maleApp = nullptr) {
    using namespace metaped_detail;
    if (stage == vsu::UndressStage::Dressed) return 0;
    if (!safety::isAdultLivingHumanPed(ped)) return 0;
    if (vicepeds::isCustomPed(ped)) {
        char logBuf[192];
        std::snprintf(logBuf, sizeof(logBuf),
                      "[OStimGTA] VSU undress: skipped VicePeds custom character ped=%016llX",
                      static_cast<unsigned long long>(ped.a));
        logLine(logBuf);
        return 0;
    }
    if (!initMetaPed() || !g_canRemove) return 0;

    patchIntimateGate();

    std::vector<WornItem> worn;
    if (!readWorn(ped, worn) || worn.empty()) return 0;

    const bool isPlayer = nat::isPedAPlayer(ped);
    const bool skinBody = hasSkinBody(worn);
    const bool bodySafe = isPlayer || hasBodyLayers(worn);
    const vsu::StageCategoryFlags fl = vsu::computeStageFlags(stage, bottomOnly);

    // Check whether the ped actually wears separate underwear beneath outer/mid layers.
    // Most GTA VI peds have no separate panties/boxers under shorts/pants; at Stage 2 (Underwear),
    // never strip lower garments (or one-piece dresses/costumes) unless underwear is actually worn,
    // so Stage 2 stays genuinely half-undressed instead of accidentally stripping 100% nude.
    bool hasUnderLower = false;
    for (const auto& x : worn) {
        if (inList(kUnderLowerCats, std::size(kUnderLowerCats), x.cat)) {
            hasUnderLower = true;
            break;
        }
    }
    static constexpr uint32_t kOnePieceCats[] = {
        0xE067789Fu, 0xF6DA9DB6u, 0x98647411u, // dress
        0x596DBAB8u, 0x9C8E8332u, 0xA5314752u, // costume
        0xF6D4976Du, 0xF9DC7A39u, 0xC97D976Au, // cycling
    };
    const bool allowLowerMidStrip = fl.stripMidLower && (fl.stripUnderLower || hasUnderLower);

    std::vector<uint32_t> catsToRemove;
    std::vector<SavedPieceKey> newlyRemoved;

    for (const auto& x : worn) {
        bool take = false;
        if (fl.stripHeadgear && inList(kHeadgearCats, std::size(kHeadgearCats), x.cat)) take = true;
        if (fl.stripHands && inList(kHandsCats, std::size(kHandsCats), x.cat)) take = true;
        if (fl.stripBodyGear && inList(kBodyGearCats, std::size(kBodyGearCats), x.cat)) take = true;
        if (fl.stripFeet && inList(kFeetCats, std::size(kFeetCats), x.cat)) take = true;

        if (bodySafe) {
            if (fl.stripOuterUpper && inList(kOuterUpperCats, std::size(kOuterUpperCats), x.cat)) take = true;
            if (fl.stripMidUpper && inList(kMidUpperCats, std::size(kMidUpperCats), x.cat)) {
                if (!inList(kOnePieceCats, std::size(kOnePieceCats), x.cat) || fl.stripUnderLower || hasUnderLower) {
                    take = true;
                }
            }
            if (fl.stripUnderUpper && inList(kUnderUpperCats, std::size(kUnderUpperCats), x.cat)) take = true;
            if (allowLowerMidStrip && inList(kMidLowerCats, std::size(kMidLowerCats), x.cat)) take = true;
            if (fl.stripUnderLower && inList(kUnderLowerCats, std::size(kUnderLowerCats), x.cat)) take = true;
        }
        if (skinBody) {
            if ((fl.stripUnderUpper || fl.stripUnderLower) &&
                inList(kSkinBackedFullCats, std::size(kSkinBackedFullCats), x.cat)) {
                take = true;
            }
            if (fl.stripUnderUpper && inList(kSkinBackedUpperCats, std::size(kSkinBackedUpperCats), x.cat)) {
                take = true;
            }
            if (fl.stripUnderLower && inList(kSkinBackedLowerCats, std::size(kSkinBackedLowerCats), x.cat)) {
                take = true;
            }
        }

        if (take) {
            if (std::find(catsToRemove.begin(), catsToRemove.end(), x.cat) == catsToRemove.end()) {
                catsToRemove.push_back(x.cat);
            }
            if (x.item != 0) {
                SavedPieceKey sp{};
                sp.item   = x.item;
                sp.cat    = x.cat;
                sp.keyLo  = x.keyLo;
                sp.keyHi  = x.keyHi;
                sp.hasKey = x.hasKey;
                newlyRemoved.push_back(sp);
            }
        }
    }

    const uint32_t keyGender = (readBodyGender(ped) == 1) ? 1u : 0u;
    const bool     isFemale  = !nat::isPedMale(ped);
    const bool hasWrongFemAnatomy = !isFemale && (
        hasCategory(worn, kCatFemaleNipples) ||
        hasCategory(worn, kCatAreolaA) ||
        hasCategory(worn, kCatAreolaB) ||
        hasCategory(worn, kCatFemaleGenitals));
    const bool wantAnatomyEquip = applyAnatomy && bodySafe;
    const bool femWantNipples   = femApp ? femApp->nipples : true;
    const bool femWantGenitals  = femApp ? femApp->genitals : true;
    const int  femPubic         = femApp ? femApp->pubicStyle : -1;
    const bool maleWantGenitals = maleApp ? maleApp->genitals : true;
    const int  malePubic        = maleApp ? maleApp->pubicStyle : -1;
    const bool needAnatomyPass  = hasWrongFemAnatomy ||
        (wantAnatomyEquip && (fl.equipUpperAnatomy || fl.equipLowerAnatomy) &&
         (isFemale
             ? ((fl.equipUpperAnatomy && femWantNipples &&
                 (!hasCategory(worn, kCatFemaleNipples) ||
                  !hasCategory(worn, kCatAreolaA) ||
                  !hasCategory(worn, kCatAreolaB))) ||
                (fl.equipLowerAnatomy && femWantGenitals &&
                 (!hasCategory(worn, kCatFemaleGenitals) ||
                  (femPubic == 1 && !hasCategory(worn, kCatBodyHair)) ||
                  ((femPubic == 2 || femPubic == 3) && !hasCategory(worn, kCatGenitalHair)))))
             : (fl.equipLowerAnatomy && maleWantGenitals &&
                (!hasCategory(worn, kCatMaleGenitals) ||
                 ((malePubic == 1 || malePubic == 2) && !hasCategory(worn, kCatGenitalHair))))));

    if (catsToRemove.empty() && !needAnatomyPass) {
        return 0;
    }

    waitPedReadyToRender(ped, 800);
    if (!nat::doesEntityExist(ped)) return 0;

    const PedMapKey mapKey{ped.a, ped.b};
    SavedWardrobe& saved = g_savedWardrobes[mapKey];
    saved.keyGender = keyGender;
    saved.isFemale  = isFemale;
    if (!saved.hasSavedExprs && readAllExprs(ped, saved.savedExprs)) {
        saved.hasSavedExprs = true;
    }
    const size_t addedBefore = saved.addedAnatomyCats.size();

    int strippedCount = 0;
    if (!catsToRemove.empty()) {
        for (const auto& sp : newlyRemoved) {
            bool exists = false;
            for (const auto& prev : saved.removedItems) {
                if (prev.item == sp.item && prev.cat == sp.cat) {
                    exists = true;
                    break;
                }
            }
            if (!exists) saved.removedItems.push_back(sp);
        }

        uint64_t cped = 0, meta = 0;
        if (getObjects(ped, &cped, &meta)) {
            const Slice sl{catsToRemove.data(), static_cast<uint32_t>(catsToRemove.size()), 0};
            if (guardedRemove(cped, &sl)) {
                strippedCount = static_cast<int>(catsToRemove.size());
            }
        }
    }

    if (needAnatomyPass) {
        if (strippedCount > 0) {
            waitPedReadyToRender(ped, 600);
        }
        if (nat::doesEntityExist(ped)) {
            applyMatchedAnatomy(ped, saved.isFemale, isPlayer,
                                wantAnatomyEquip && fl.equipUpperAnatomy,
                                wantAnatomyEquip && fl.equipLowerAnatomy,
                                saved.keyGender, saved.addedAnatomyCats,
                                femApp, maleApp);
        }
    }

    if ((strippedCount > 0 || needAnatomyPass) && saved.hasSavedExprs && !saved.savedExprs.empty() &&
        nat::doesEntityExist(ped)) {
        waitPedReadyToRender(ped, 600);
        if (nat::doesEntityExist(ped)) {
            applySavedExprs(ped, saved.savedExprs, /*resetFat=*/false, /*onlyIfChanged=*/true);
        }
    }

    const int equippedCount = static_cast<int>(saved.addedAnatomyCats.size() - addedBefore);
    {
        char logBuf[256];
        std::snprintf(logBuf, sizeof(logBuf),
                      "[OStimGTA] VSU undress: ped=%016llX stage=%s(%u) bottomOnly=%d stripped=%d equipped=%d",
                      static_cast<unsigned long long>(ped.a),
                      vsu::vsuStageShortName(stage, false),
                      static_cast<unsigned>(stage),
                      bottomOnly ? 1 : 0,
                      strippedCount,
                      equippedCount);
        logLine(logBuf);
    }
    return strippedCount;
}

// Returns true if `ped` currently has a tracked wardrobe / anatomy record.
inline bool hasSavedWardrobe(Ped ped) {
    using namespace metaped_detail;
    if (!ped.valid()) return false;
    return g_savedWardrobes.find(PedMapKey{ped.a, ped.b}) != g_savedWardrobes.end();
}

// Live-applies updated anatomy appearance profile to an active scene actor.
// MUST be called strictly on the scriptMain fiber.
inline bool applyPedAppearanceLive(Ped ped, bool isFemale, bool isPlayer,
                                   const FemaleAppearance& fem, const MaleAppearance& male) {
    using namespace metaped_detail;
    if (!ped.valid() || !nat::doesEntityExist(ped)) return false;
    if (vicepeds::isCustomPed(ped)) return false;
    if (!initMetaPed() || !g_canRemove) return false;

    patchIntimateGate();
    waitPedReadyToRender(ped, 800);
    if (!nat::doesEntityExist(ped)) return false;

    const uint32_t keyGender = (readBodyGender(ped) == 1) ? 1u : 0u;
    const PedMapKey mapKey{ped.a, ped.b};
    SavedWardrobe& saved = g_savedWardrobes[mapKey];
    saved.keyGender = keyGender;
    saved.isFemale  = isFemale;
    if (!saved.hasSavedExprs && readAllExprs(ped, saved.savedExprs)) {
        saved.hasSavedExprs = true;
    }

    static constexpr uint32_t kFemAnatomyCats[6] = {
        kCatFemaleNipples, kCatAreolaA, kCatAreolaB,
        kCatFemaleGenitals, kCatBodyHair, kCatGenitalHair
    };
    static constexpr uint32_t kMaleAnatomyCats[6] = {
        kCatMaleGenitals, kCatGenitalHair,
        kCatFemaleNipples, kCatAreolaA, kCatAreolaB, kCatFemaleGenitals
    };

    const uint32_t* stripArr = isFemale ? kFemAnatomyCats : kMaleAnatomyCats;
    const uint32_t  stripCnt = 6u;

    uint64_t cped = 0, meta = 0;
    if (getObjects(ped, &cped, &meta)) {
        const Slice sl{stripArr, stripCnt, 0};
        guardedRemove(cped, &sl);
    }

    // Remove stripped anatomy categories from saved.addedAnatomyCats before re-equipping
    saved.addedAnatomyCats.erase(
        std::remove_if(saved.addedAnatomyCats.begin(), saved.addedAnatomyCats.end(),
                       [stripArr, stripCnt](uint32_t c) {
                           return inList(stripArr, stripCnt, c);
                       }),
        saved.addedAnatomyCats.end());

    WAIT(70);
    waitPedReadyToRender(ped, 800);
    if (!nat::doesEntityExist(ped)) return false;

    FemaleAppearance femClamped = fem;
    femClamped.clamp();
    MaleAppearance maleClamped = male;
    maleClamped.clamp();

    const size_t beforeCnt = saved.addedAnatomyCats.size();
    applyMatchedAnatomy(ped, isFemale, isPlayer,
                        isFemale, true,
                        saved.keyGender, saved.addedAnatomyCats,
                        &femClamped, &maleClamped);

    if (saved.hasSavedExprs && !saved.savedExprs.empty() && nat::doesEntityExist(ped)) {
        waitPedReadyToRender(ped, 600);
        if (nat::doesEntityExist(ped)) {
            applySavedExprs(ped, saved.savedExprs, /*resetFat=*/false, /*onlyIfChanged=*/true);
        }
    }

    {
        char logBuf[256];
        std::snprintf(logBuf, sizeof(logBuf),
                      "[OStimGTA] MetaPed live appearance: ped=%016llX female=%d nip=%d areola=%d gen=%d pack=%d pub=%d added=%zu",
                      static_cast<unsigned long long>(ped.a),
                      isFemale ? 1 : 0,
                      isFemale ? (femClamped.nipples ? 1 : 0) : 0,
                      isFemale ? femClamped.areolaStyle : -1,
                      isFemale ? (femClamped.genitals ? 1 : 0) : (maleClamped.genitals ? 1 : 0),
                      isFemale ? femClamped.genitalPack : -1,
                      isFemale ? femClamped.pubicStyle : maleClamped.pubicStyle,
                      saved.addedAnatomyCats.size() - beforeCnt);
        logLine(logBuf);
    }
    return true;
}

// Re-equips all saved PieceKeys for `ped` via BuildItemKey + RequestMetaPedAsset + WEAR_METAPED_PIECE,
// cleanly restoring the ped's original outfit when the scene ends.
inline int redressPed(Ped ped) {
    using namespace metaped_detail;
    if (!ped.valid()) return 0;

    const PedMapKey mapKey{ped.a, ped.b};
    auto it = g_savedWardrobes.find(mapKey);
    if (it == g_savedWardrobes.end()) return 0;

    if (!nat::doesEntityExist(ped) || !initMetaPed()) {
        g_savedWardrobes.erase(it);
        return 0;
    }

    SavedWardrobe saved = std::move(it->second);
    g_savedWardrobes.erase(it);

    if (saved.addedAnatomyCats.empty() && saved.removedItems.empty()) {
        return 0;
    }

    // Wait for any in-flight RAGE MetaPed composite build before mutating
    const bool readyBefore = waitPedReadyToRender(ped, 800);
    if (!nat::doesEntityExist(ped)) return 0;
    metaped_detail::g_lowerUndressCache.erase(metaped_detail::pedLiftKey(ped));

    // Remove anatomy pieces (both added ones and any pre-existing genitals/nipples when restoring
    // covering garments) so they never clip through restored shorts/pants/shirts.
    bool restoringLower = false;
    bool restoringUpper = false;
    for (const auto& sp : saved.removedItems) {
        if (inList(kMidLowerCats, std::size(kMidLowerCats), sp.cat) ||
            inList(kUnderLowerCats, std::size(kUnderLowerCats), sp.cat) ||
            inList(kSkinBackedLowerCats, std::size(kSkinBackedLowerCats), sp.cat) ||
            inList(kSkinBackedFullCats, std::size(kSkinBackedFullCats), sp.cat)) {
            restoringLower = true;
        }
        if (inList(kMidUpperCats, std::size(kMidUpperCats), sp.cat) ||
            inList(kUnderUpperCats, std::size(kUnderUpperCats), sp.cat) ||
            inList(kOuterUpperCats, std::size(kOuterUpperCats), sp.cat) ||
            inList(kSkinBackedUpperCats, std::size(kSkinBackedUpperCats), sp.cat) ||
            inList(kSkinBackedFullCats, std::size(kSkinBackedFullCats), sp.cat)) {
            restoringUpper = true;
        }
    }
    std::vector<uint32_t> anatToRemove = saved.addedAnatomyCats;
    auto pushUniqueAnat = [&](uint32_t c) {
        if (std::find(anatToRemove.begin(), anatToRemove.end(), c) == anatToRemove.end()) {
            anatToRemove.push_back(c);
        }
    };
    if (restoringLower) {
        pushUniqueAnat(kCatMaleGenitals);
        pushUniqueAnat(kCatFemaleGenitals);
    }
    if (restoringUpper && saved.isFemale) {
        pushUniqueAnat(kCatFemaleNipples);
        pushUniqueAnat(kCatAreolaA);
        pushUniqueAnat(kCatAreolaB);
    }

    bool removedAnatomy = false;
    if (!anatToRemove.empty() && g_canRemove) {
        uint64_t cped = 0, meta = 0;
        if (getObjects(ped, &cped, &meta)) {
            const Slice sl{anatToRemove.data(),
                           static_cast<uint32_t>(anatToRemove.size()), 0};
            removedAnatomy = guardedRemove(cped, &sl);
        }
    }

    int readyMid = -1;
    if (removedAnatomy && !saved.removedItems.empty()) {
        readyMid = waitPedReadyToRender(ped, 600) ? 1 : 0;
    }

    // Restore inner layers before outer layers (especially socks before shoes/boots).
    // On player ped (Jason), slip-on footwear originally hides his socks; re-equipping socks via
    // wearMetaPedPiece exposes tall white crew socks over his bare ankles, so skip socks when
    // restoring shoes/boots on the player.
    static constexpr uint32_t kSockCats[] = { 0x7B420F92u, 0x0F8C1911u, 0x6034E61Eu };
    static constexpr uint32_t kFootwearCats[] = {
        0xD7C6BADDu, 0xC694E875u, 0xF861E7CAu, // shoes
        0x777EC6EFu, 0x2393DFC8u, 0xABDEF141u, // boots
    };
    bool restoringFootwear = false;
    for (const auto& sp : saved.removedItems) {
        if (inList(kFootwearCats, std::size(kFootwearCats), sp.cat)) {
            restoringFootwear = true;
            break;
        }
    }
    const bool skipPlayerSocks = restoringFootwear && nat::isPedAPlayer(ped);
    auto layerPriority = [&](uint32_t cat) -> int {
        if (inList(kSockCats, std::size(kSockCats), cat)) return 0;
        if (inList(kUnderLowerCats, std::size(kUnderLowerCats), cat) ||
            inList(kUnderUpperCats, std::size(kUnderUpperCats), cat)) return 1;
        if (inList(kSkinBackedLowerCats, std::size(kSkinBackedLowerCats), cat) ||
            inList(kSkinBackedUpperCats, std::size(kSkinBackedUpperCats), cat) ||
            inList(kSkinBackedFullCats, std::size(kSkinBackedFullCats), cat)) return 2;
        if (inList(kMidLowerCats, std::size(kMidLowerCats), cat) ||
            inList(kMidUpperCats, std::size(kMidUpperCats), cat)) return 3;
        if (inList(kFeetCats, std::size(kFeetCats), cat)) return 4;  // shoes/boots AFTER socks
        if (inList(kOuterUpperCats, std::size(kOuterUpperCats), cat)) return 5;
        if (inList(kBodyGearCats, std::size(kBodyGearCats), cat)) return 6;
        return 7;
    };
    std::stable_sort(saved.removedItems.begin(), saved.removedItems.end(),
                     [&](const SavedPieceKey& a, const SavedPieceKey& b) {
                         return layerPriority(a.cat) < layerPriority(b.cat);
                     });

    int restored = 0;
    const uint32_t g = (saved.keyGender == 1u) ? 1u : 0u;
    for (const auto& sp : saved.removedItems) {
        if (!nat::doesEntityExist(ped)) break;
        if (!sp.item) continue;
        if (skipPlayerSocks && inList(kSockCats, std::size(kSockCats), sp.cat)) continue;

        bool ok = false;
        if (sp.hasKey && sp.keyLo && sp.keyHi) {
            ok = equipRawPieceKey(ped, sp.keyLo, sp.keyHi, sp.item);
        }
        if (!ok) {
            const uint32_t savedPack = sp.keyLo ? static_cast<uint32_t>(sp.keyLo >> 32) : kBasePack;
            PieceKey pk{};
            if (ensurePieceReady(DONOR_NONE, sp.item, savedPack, pk, g)) {
                ok = nat::wearMetaPedPiece(ped, pk.lo, pk.hi, true);
            }
            if (!ok && savedPack != kBasePack) {
                if (ensurePieceReady(DONOR_NONE, sp.item, kBasePack, pk, g)) {
                    ok = nat::wearMetaPedPiece(ped, pk.lo, pk.hi, true);
                }
            }
        }
        if (ok) ++restored;
    }

    if ((removedAnatomy || restored > 0) && saved.hasSavedExprs && !saved.savedExprs.empty() &&
        nat::doesEntityExist(ped)) {
        waitPedReadyToRender(ped, 600);
        if (nat::doesEntityExist(ped)) {
            applySavedExprs(ped, saved.savedExprs, /*resetFat=*/false, /*onlyIfChanged=*/true);
        }
    }

    {
        char logBuf[256];
        std::snprintf(logBuf, sizeof(logBuf),
                      "[OStimGTA] MetaPed redress: ped=%016llX ready=%d/%d removedAnat=%zu restored=%d/%zu",
                      static_cast<unsigned long long>(ped.a),
                      readyBefore ? 1 : 0,
                      readyMid,
                      removedAnatomy ? saved.addedAnatomyCats.size() : 0u,
                      restored,
                      saved.removedItems.size());
        logLine(logBuf);
    }

    return restored;
}

// Restores all currently tracked undressed peds (e.g. on scene end or plugin shutdown).
inline void redressAllPeds() {
    using namespace metaped_detail;
    std::vector<Ped> peds;
    peds.reserve(g_savedWardrobes.size());
    for (const auto& kv : g_savedWardrobes) {
        peds.push_back(Ped{kv.first.a, kv.first.b});
    }
    for (const Ped& p : peds) {
        redressPed(p);
    }
}

// ============================================================================
//  1:1 Saved Character Capture, Spawn & Morph Reapply API (namespace ostim)
// ============================================================================

// Captures a live ped's complete 1:1 appearance (modelKey, OutfitRecord Look, full original outfit
// reconstructing stripped garments from g_savedWardrobes while excluding OStim-added anatomy,
// all live CrExpressions morphs, and current anatomy appearance settings).
inline bool capturePedCharacter1to1(Ped ped, const FemaleAppearance& femApp,
                                    const MaleAppearance& maleApp,
                                    const std::string& suggestedName,
                                    SavedCharacter& out) {
    using namespace metaped_detail;
    out = SavedCharacter{};
    if (!ped.valid() || !nat::doesEntityExist(ped)) return false;
    if (!initMetaPed()) return false;

    const uint64_t modelKey = nat::getEntityModel(ped);
    if (!modelKey) return false;

    out.name      = suggestedName;
    out.modelKey  = modelKey;
    out.isFemale  = vicepeds::isPedFemaleSmart(ped);
    out.keyGender = (readBodyGender(ped) == 1) ? 1u : 0u;
    out.femaleApp = femApp;
    out.femaleApp.clamp();
    out.maleApp   = maleApp;
    out.maleApp.clamp();

    std::vector<WornItem> worn;
    readWorn(ped, worn);

    const auto wIt = g_savedWardrobes.find(PedMapKey{ped.a, ped.b});
    const SavedWardrobe* tracked = (wIt != g_savedWardrobes.end()) ? &wIt->second : nullptr;

    auto isAddedAnatomy = [&](uint32_t cat) -> bool {
        if (!tracked) return false;
        return std::find(tracked->addedAnatomyCats.begin(),
                         tracked->addedAnatomyCats.end(), cat) != tracked->addedAnatomyCats.end();
    };
    auto hasPieceItem = [&](uint32_t item) -> bool {
        for (const auto& p : out.pieces) {
            if (p.item == item) return true;
        }
        return false;
    };

    for (const auto& w : worn) {
        if (!w.item || isAddedAnatomy(w.cat)) continue;
        if (hasPieceItem(w.item)) continue;
        out.pieces.push_back(SavedCharacterPiece{w.item, w.cat, w.keyLo, w.keyHi, w.hasKey});
    }
    if (tracked) {
        for (const auto& sp : tracked->removedItems) {
            if (!sp.item || hasPieceItem(sp.item)) continue;
            out.pieces.push_back(SavedCharacterPiece{sp.item, sp.cat, sp.keyLo, sp.keyHi, sp.hasKey});
        }
    }

    int matched = 0, total = 0;
    detectLookFromItems(modelKey, out.pieces, &out.lookIdx, &out.lookId, &out.filedHash, &matched, &total);
    readAllExprs(ped, out.exprs);

    {
        char logBuf[256];
        std::snprintf(logBuf, sizeof(logBuf),
                      "[OStimGTA] capturePedCharacter1to1: model=%016llX fem=%d look=%d(0x%08X %d/%d) pieces=%zu exprs=%zu",
                      static_cast<unsigned long long>(out.modelKey),
                      out.isFemale ? 1 : 0,
                      out.lookIdx,
                      out.lookId,
                      matched,
                      total,
                      out.pieces.size(),
                      out.exprs.size());
        logLine(logBuf);
    }
    return true;
}

// Spawns a saved 1:1 character on the scriptMain fiber, restoring its exact OutfitRecord Look,
// 1:1 piece diff (removing unwanted non-core items & equipping missing saved pieces with
// State-7 BuildItemKey protection), and live CrExpressions morphs.
inline bool spawnSavedCharacter1to1(const SavedCharacter& sc, Vector3 pos, float headingRad, Ped& outPed) {
    using namespace metaped_detail;
    outPed = Ped{};
    if (!sc.modelKey) return false;
    if (!nat::isModelAPed(sc.modelKey)) return false;

    // 1. Stream model (up to 3000 ms)
    nat::requestModel(sc.modelKey, false);
    {
        const ULONGLONG t0 = GetTickCount64();
        ULONGLONG nextReq  = t0 + 250ULL;
        while (!nat::hasModelLoaded(sc.modelKey)) {
            if ((GetTickCount64() - t0) >= 3000ULL) break;
            WAIT(20);
            const ULONGLONG now = GetTickCount64();
            if (now >= nextReq) {
                nat::requestModel(sc.modelKey, false);
                nextReq = now + 250ULL;
            }
        }
    }
    if (!nat::hasModelLoaded(sc.modelKey)) {
        nat::setModelAsNoLongerNeeded(sc.modelKey);
        return false;
    }

    // 2. Spawn ped via ViceHook, lock as mission entity, wait for initial render readiness
    const bool spawned = (spawnPed(sc.modelKey, pos, headingRad, &outPed) != FALSE) &&
                         outPed.valid() && nat::doesEntityExist(outPed);
    if (!spawned) {
        nat::setModelAsNoLongerNeeded(sc.modelKey);
        outPed = Ped{};
        return false;
    }

    nat::setEntityAsMissionEntity(outPed, true, true);
    waitPedReadyToRender(outPed, 1500);
    nat::setModelAsNoLongerNeeded(sc.modelKey);
    if (!nat::doesEntityExist(outPed)) {
        outPed = Ped{};
        return false;
    }
    nat::setEntityVisible(outPed, true);
    WAIT(150);
    if (!nat::doesEntityExist(outPed)) {
        outPed = Ped{};
        return false;
    }

    // VicePeds custom characters already spawn with their carrier garment active; skip MetaPed
    // Look/piece-diffing so we never strip or alter the imported mesh.
    if (vicepeds::isCustomModel(sc.modelKey)) {
        char logBuf[192];
        std::snprintf(logBuf, sizeof(logBuf),
                      "[OStimGTA] spawnSavedCharacter1to1: VicePeds model=%016llX spawned intact",
                      static_cast<unsigned long long>(sc.modelKey));
        logLine(logBuf);
        return true;
    }

    const bool mpOk = initMetaPed();

    // 3. Apply whole OutfitRecord Look (mode 2) if known
    if (mpOk && sc.lookIdx >= 0) {
        std::vector<uint32_t> beforeItems;
        std::vector<WornItem> bw;
        if (readWorn(outPed, bw)) {
            beforeItems.reserve(bw.size());
            for (const auto& x : bw) {
                if (x.item) beforeItems.push_back(x.item);
            }
        }

        if (applyWholeLook(outPed, sc.modelKey, sc.lookIdx, sc.lookId)) {
            const ULONGLONG t0 = GetTickCount64();
            while ((GetTickCount64() - t0) < 1200ULL) {
                WAIT(80);
                if (!nat::doesEntityExist(outPed)) {
                    outPed = Ped{};
                    return false;
                }
                std::vector<WornItem> cw;
                if (readWorn(outPed, cw)) {
                    std::vector<uint32_t> cur;
                    cur.reserve(cw.size());
                    for (const auto& x : cw) {
                        if (x.item) cur.push_back(x.item);
                    }
                    if (cur != beforeItems) break;
                }
            }
            WAIT(120);
            waitPedReadyToRender(outPed, 800);
        }
    }

    if (!nat::doesEntityExist(outPed)) {
        outPed = Ped{};
        return false;
    }

    // 4. 1:1 piece diff: remove unwanted non-core items & equip missing saved pieces
    int equippedCnt = 0;
    if (mpOk && !sc.pieces.empty()) {
        waitPedReadyToRender(outPed, 800);
        if (!nat::doesEntityExist(outPed)) {
            outPed = Ped{};
            return false;
        }

        auto inSaved = [&](uint32_t it) -> bool {
            for (const auto& sp : sc.pieces) {
                if (sp.item == it) return true;
            }
            return false;
        };
        auto catInSaved = [&](uint32_t c) -> bool {
            for (const auto& sp : sc.pieces) {
                if (sp.cat == c) return true;
            }
            return false;
        };

        // Removal pass 1
        bool removedAny = false;
        std::vector<WornItem> cur;
        if (readWorn(outPed, cur)) {
            const bool skinBody   = hasSkinBody(cur);
            const bool bodyLayers = hasBodyLayers(cur);
            std::vector<uint32_t> fallbackCats;

            for (const auto& w : cur) {
                if (!w.item || inSaved(w.item) || isCoreBuildCat(w.cat)) continue;
                const bool removable =
                    (bodyLayers && isRemovableCoveringCat(w.cat)) ||
                    (skinBody && isRemovableSkinBackedCat(w.cat)) ||
                    isRemovableAccessoryCat(w.cat) ||
                    isRemovableSkinOverlayCat(w.cat) ||
                    isAnatomyCat(w.cat) ||
                    catInSaved(w.cat);
                if (!removable) continue;

                if (removeItem(outPed, w.item)) {
                    removedAny = true;
                } else if (std::find(fallbackCats.begin(), fallbackCats.end(), w.cat) == fallbackCats.end()) {
                    fallbackCats.push_back(w.cat);
                }
            }
            if (!fallbackCats.empty() && g_canRemove) {
                uint64_t cped = 0, meta = 0;
                if (getObjects(outPed, &cped, &meta)) {
                    const Slice sl{fallbackCats.data(), static_cast<uint32_t>(fallbackCats.size()), 0};
                    if (guardedRemove(cped, &sl)) removedAny = true;
                }
            }
        }
        if (removedAny) {
            WAIT(180);
            waitPedReadyToRender(outPed, 800);
        }

        // Removal pass 2 (in case look-bundled clothes reappeared during rebuild)
        bool removedAny2 = false;
        if (nat::doesEntityExist(outPed) && readWorn(outPed, cur)) {
            const bool skinBody   = hasSkinBody(cur);
            const bool bodyLayers = hasBodyLayers(cur);
            for (const auto& w : cur) {
                if (!w.item || inSaved(w.item) || isCoreBuildCat(w.cat)) continue;
                const bool removable =
                    (bodyLayers && isRemovableCoveringCat(w.cat)) ||
                    (skinBody && isRemovableSkinBackedCat(w.cat)) ||
                    isRemovableAccessoryCat(w.cat) ||
                    isRemovableSkinOverlayCat(w.cat) ||
                    isAnatomyCat(w.cat);
                if (removable && removeItem(outPed, w.item)) {
                    removedAny2 = true;
                }
            }
        }
        if (removedAny2) {
            WAIT(100);
            waitPedReadyToRender(outPed, 800);
        }

        // Equip missing saved pieces (State-7 protected via BuildItemKey)
        if (nat::doesEntityExist(outPed)) {
            cur.clear();
            readWorn(outPed, cur);
            const uint32_t pedGender = (sc.keyGender == 1u) ? 1u : static_cast<uint32_t>(readBodyGender(outPed) == 1 ? 1 : 0);

            for (const auto& sp : sc.pieces) {
                if (!nat::doesEntityExist(outPed)) {
                    outPed = Ped{};
                    return false;
                }
                if (!sp.item || isCoreBuildCat(sp.cat)) continue;
                bool already = false;
                for (const auto& w : cur) {
                    if (w.item == sp.item) {
                        already = true;
                        break;
                    }
                }
                if (already) continue;
                if (equipExactSavedPiece(outPed, sp, pedGender, sc.isFemale)) {
                    ++equippedCnt;
                }
            }
            if (equippedCnt > 0) {
                WAIT(150);
                waitPedReadyToRender(outPed, 800);
            }
        }
    }

    if (!nat::doesEntityExist(outPed)) {
        outPed = Ped{};
        return false;
    }

    // 4b. Equip saved anatomy (nipples/areolas/genitals/pubic hair) whenever the spawned
    // character has an exposed torso or lower body (e.g. saved nude/topless and spawned into
    // an idle scene where undressPed() has not been triggered yet). Done BEFORE step 5 so
    // applySavedExprs() restores any CrExpressions morphs reset by the MetaPed rebuild.
    int anatomyCnt = 0;
    if (mpOk) {
        std::vector<WornItem> cur;
        if (readWorn(outPed, cur)) {
            const bool skinBody = hasSkinBody(cur);
            const bool bodySafe = hasBodyLayers(cur);
            bool torsoCovered = false;
            bool lowerCovered = false;
            for (const auto& w : cur) {
                if (inList(kTorsoCats, std::size(kTorsoCats), w.cat)) torsoCovered = true;
                if (inList(kLowerCats, std::size(kLowerCats), w.cat)) lowerCovered = true;
                if (skinBody) {
                    if (inList(kSkinBackedFullCats, std::size(kSkinBackedFullCats), w.cat)) {
                        torsoCovered = true;
                        lowerCovered = true;
                    }
                    if (inList(kSkinBackedUpperCats, std::size(kSkinBackedUpperCats), w.cat)) torsoCovered = true;
                    if (inList(kSkinBackedLowerCats, std::size(kSkinBackedLowerCats), w.cat)) lowerCovered = true;
                }
            }

            if (bodySafe && (!torsoCovered || !lowerCovered)) {
                patchIntimateGate();
                waitPedReadyToRender(outPed, 800);
                if (nat::doesEntityExist(outPed)) {
                    const uint32_t kg = (sc.keyGender == 1u)
                        ? 1u
                        : static_cast<uint32_t>(readBodyGender(outPed) == 1 ? 1 : 0);
                    FemaleAppearance femClamped = sc.femaleApp;
                    femClamped.clamp();
                    MaleAppearance maleClamped = sc.maleApp;
                    maleClamped.clamp();

                    SavedWardrobe& saved = g_savedWardrobes[PedMapKey{outPed.a, outPed.b}];
                    saved.keyGender = kg;
                    saved.isFemale  = sc.isFemale;
                    const size_t beforeCnt = saved.addedAnatomyCats.size();

                    applyMatchedAnatomy(outPed, sc.isFemale, /*isPlayer=*/false,
                                        !torsoCovered, !lowerCovered,
                                        kg, saved.addedAnatomyCats,
                                        &femClamped, &maleClamped);

                    anatomyCnt = static_cast<int>(saved.addedAnatomyCats.size() - beforeCnt);
                    if (anatomyCnt > 0 && nat::doesEntityExist(outPed)) {
                        waitPedReadyToRender(outPed, 600);
                    }
                }
            }
        }
    }

    if (!nat::doesEntityExist(outPed)) {
        outPed = Ped{};
        return false;
    }

    // 5. Apply saved CrExpressions morphs + reinforce after rebuild settles
    if (mpOk && !sc.exprs.empty()) {
        applySavedExprs(outPed, sc.exprs, true, false);
        WAIT(250);
        if (nat::doesEntityExist(outPed)) {
            applySavedExprs(outPed, sc.exprs, true, false);
        }
    }

    {
        char logBuf[256];
        std::snprintf(logBuf, sizeof(logBuf),
                      "[OStimGTA] spawnSavedCharacter1to1: model=%016llX look=%d equipped=%d anatomy=%d exprs=%zu ok=%d",
                      static_cast<unsigned long long>(sc.modelKey),
                      sc.lookIdx,
                      equippedCnt,
                      anatomyCnt,
                      sc.exprs.size(),
                      nat::doesEntityExist(outPed) ? 1 : 0);
        logLine(logBuf);
    }

    if (!nat::doesEntityExist(outPed)) {
        outPed = Ped{};
        return false;
    }
    return true;
}

// Reapplies saved CrExpressions morphs after undressPed() (since MetaPed rebuild can reset morphs).
inline void reapplySavedExprs(Ped ped, const std::vector<SavedCharacterExpr>& exprs) {
    if (!ped.valid() || exprs.empty() || !nat::doesEntityExist(ped)) return;
    metaped_detail::applySavedExprs(ped, exprs, true, false);
}

// Body morph channels (36 native CrExpressions + 1 virtual direct bone-level Breast Lift = 37).
constexpr int kBodyMorphChannelCount = 37;
constexpr int kBreastLiftChannelIdx  = 36;

// Reads the current signed body morph values [-2..+2] for all 37 channels from live CrExpressions + virtual lift.
inline bool readBodyMorphs(Ped ped, float out[kBodyMorphChannelCount]) {
    for (int i = 0; i < kBodyMorphChannelCount; ++i) out[i] = 0.0f;
    if (!ped.valid() || !nat::doesEntityExist(ped)) return false;
    std::vector<SavedCharacterExpr> exprs;
    const bool gotExprs = metaped_detail::readAllExprs(ped, exprs);
    if (gotExprs) {
        for (int i = 0; i < kBodyMorphChannelCount; ++i) {
            const auto& ch = metaped_detail::kBodyMorphChannels[i];
            float posV = 0.0f;
            float negV = 0.0f;
            for (const auto& e : exprs) {
                if (e.hash == ch.posHash) posV = e.val;
                else if (ch.negHash && e.hash == ch.negHash) negV = e.val;
            }
            out[i] = std::clamp(ch.negHash ? (posV - negV) : posV, -2.0f, 2.0f);
        }
    }
    auto itLift = metaped_detail::g_pedBreastLift.find(metaped_detail::pedLiftKey(ped));
    if (itLift != metaped_detail::g_pedBreastLift.end() && std::isfinite(itLift->second)) {
        out[kBreastLiftChannelIdx] = std::clamp(itLift->second, -2.0f, 2.0f);
    }
    return gotExprs;
}

// Updates a single body morph channel live on the ped AND keeps saved wardrobes & actor savedExprs in sync.
inline bool setBodyMorphChannel(Ped ped, int chIdx, float val,
                                std::vector<SavedCharacterExpr>* ioSavedExprs = nullptr) {
    using namespace metaped_detail;
    if (chIdx < 0 || chIdx >= kBodyMorphChannelCount) return false;
    if (!ped.valid() || !nat::doesEntityExist(ped)) return false;

    const float clamped = std::clamp(val, -2.0f, 2.0f);
    const auto& ch      = kBodyMorphChannels[chIdx];

    auto upsertVec = [&](std::vector<SavedCharacterExpr>& vec, uint32_t h, float v) {
        if (!h) return;
        for (auto& e : vec) {
            if (e.hash == h) {
                e.val = v;
                return;
            }
        }
        if (std::fabs(v) > 0.0005f) {
            vec.push_back(SavedCharacterExpr{h, v});
        }
    };

    // Virtual direct bone-level Breast Lift channel (applied in skeleton_engine pose_hook)
    if (chIdx == kBreastLiftChannelIdx) {
        if (std::fabs(clamped) > 0.0005f) g_pedBreastLift[pedLiftKey(ped)] = clamped;
        else                              g_pedBreastLift.erase(pedLiftKey(ped));
        auto it = g_savedWardrobes.find(PedMapKey{ped.a, ped.b});
        if (it != g_savedWardrobes.end() && it->second.hasSavedExprs) {
            upsertVec(it->second.savedExprs, kBreastLiftVirtHash, clamped);
        }
        if (ioSavedExprs) {
            upsertVec(*ioSavedExprs, kBreastLiftVirtHash, clamped);
        }
        return true;
    }

    if (!initMetaPed() || !g_canExpr) return false;

    const float posV = ch.negHash ? ((clamped > 0.0f) ? clamped : 0.0f) : clamped;
    const float negV = ch.negHash ? ((clamped < 0.0f) ? -clamped : 0.0f) : 0.0f;

    // If a transient morph offset (e.g. OInflation) is active on this channel, update its stored
    // baseline and compose effective = clamp(clamped + transientDelta, -2, +2) for live CrExpressions.
    float effVal = clamped;
    const uint64_t lKey = pedLiftKey(ped);
    auto tBaseIt = g_transientMorphBase.find(lKey);
    if (tBaseIt != g_transientMorphBase.end() && tBaseIt->second.count(chIdx)) {
        tBaseIt->second[chIdx] = clamped;
    }
    auto tOffIt = g_transientMorphOffsets.find(lKey);
    if (tOffIt != g_transientMorphOffsets.end()) {
        auto chOffIt = tOffIt->second.find(chIdx);
        if (chOffIt != tOffIt->second.end()) {
            effVal = std::clamp(clamped + chOffIt->second, -2.0f, 2.0f);
        }
    }
    const float effPosV = ch.negHash ? ((effVal > 0.0f) ? effVal : 0.0f) : effVal;
    const float effNegV = ch.negHash ? ((effVal < 0.0f) ? -effVal : 0.0f) : 0.0f;

    const uint64_t cped = guardedResolve(ped.a, ped.b);
    if (!cped || !readable(cped + kEcsOff, 4)) return false;
    uint32_t ecs = 0;
    std::memcpy(&ecs, reinterpret_cast<const void*>(cped + kEcsOff), 4);
    if (!ecs) return false;

    std::vector<SavedCharacterExpr> desired;
    desired.push_back(SavedCharacterExpr{ch.posHash, effPosV});
    if (ch.negHash) desired.push_back(SavedCharacterExpr{ch.negHash, effNegV});
    const bool ok = applyExprTargets(ecs, desired, false);

    // Record in per-ped hold table so story peds (Lucia / Jason), whose CrExpressions are
    // periodically reset by the game's story/fitness system, keep the user's morph edits.
    {
        auto& held = g_heldBodyMorphs[lKey];
        auto upsertHeld = [&](uint32_t h, float v) {
            if (!h) return;
            for (auto& e : held) {
                if (e.hash == h) { e.val = v; return; }
            }
            held.push_back(SavedCharacterExpr{h, v});
        };
        upsertHeld(ch.posHash, posV);
        if (ch.negHash) upsertHeld(ch.negHash, negV);
    }

    // Keep saved wardrobe exprs in sync so undress/redress never reverts user morph edits
    auto it = g_savedWardrobes.find(PedMapKey{ped.a, ped.b});
    if (it != g_savedWardrobes.end() && it->second.hasSavedExprs) {
        upsertVec(it->second.savedExprs, ch.posHash, posV);
        if (ch.negHash) upsertVec(it->second.savedExprs, ch.negHash, negV);
    }
    if (ioSavedExprs) {
        upsertVec(*ioSavedExprs, ch.posHash, posV);
        if (ch.negHash) upsertVec(*ioSavedExprs, ch.negHash, negV);
    }
    return ok;
}

// Applies a transient additive offset to a CrExpressions body morph channel (used by OInflation)
// without modifying g_savedWardrobes, g_heldBodyMorphs, or actor savedExprs.
inline bool setTransientBodyMorphOffset(Ped ped, int chIdx, float delta) {
    using namespace metaped_detail;
    if (chIdx < 0 || chIdx >= kBodyMorphChannelCount || chIdx == kBreastLiftChannelIdx) return false;
    if (!ped.valid() || !nat::doesEntityExist(ped)) return false;
    if (!initMetaPed() || !g_canExpr) return false;

    const uint64_t lKey = pedLiftKey(ped);
    const auto& ch = kBodyMorphChannels[chIdx];
    auto& baseMap = g_transientMorphBase[lKey];
    if (baseMap.find(chIdx) == baseMap.end()) {
        // Capture current ped baseline once before applying any transient offset
        float baseVal = 0.0f;
        bool foundInHeld = false;
        auto hIt = g_heldBodyMorphs.find(lKey);
        if (hIt != g_heldBodyMorphs.end()) {
            float posV = 0.0f, negV = 0.0f;
            for (const auto& e : hIt->second) {
                if (e.hash == ch.posHash) { posV = e.val; foundInHeld = true; }
                else if (ch.negHash && e.hash == ch.negHash) { negV = e.val; foundInHeld = true; }
            }
            if (foundInHeld) baseVal = std::clamp(ch.negHash ? (posV - negV) : posV, -2.0f, 2.0f);
        }
        if (!foundInHeld) {
            std::vector<SavedCharacterExpr> exprs;
            if (readAllExprs(ped, exprs)) {
                float posV = 0.0f, negV = 0.0f;
                for (const auto& e : exprs) {
                    if (e.hash == ch.posHash) posV = e.val;
                    else if (ch.negHash && e.hash == ch.negHash) negV = e.val;
                }
                baseVal = std::clamp(ch.negHash ? (posV - negV) : posV, -2.0f, 2.0f);
            }
        }
        baseMap[chIdx] = baseVal;
    }

    const float clampedDelta = std::clamp(delta, -2.0f, 2.0f);
    if (std::fabs(clampedDelta) > 0.0005f) {
        g_transientMorphOffsets[lKey][chIdx] = clampedDelta;
    } else {
        auto oIt = g_transientMorphOffsets.find(lKey);
        if (oIt != g_transientMorphOffsets.end()) {
            oIt->second.erase(chIdx);
            if (oIt->second.empty()) g_transientMorphOffsets.erase(oIt);
        }
    }

    const float effVal = std::clamp(baseMap[chIdx] + clampedDelta, -2.0f, 2.0f);
    const float posV = ch.negHash ? ((effVal > 0.0f) ? effVal : 0.0f) : effVal;
    const float negV = ch.negHash ? ((effVal < 0.0f) ? -effVal : 0.0f) : 0.0f;

    const uint64_t cped = guardedResolve(ped.a, ped.b);
    if (!cped || !readable(cped + kEcsOff, 4)) return false;
    uint32_t ecs = 0;
    std::memcpy(&ecs, reinterpret_cast<const void*>(cped + kEcsOff), 4);
    if (!ecs) return false;

    std::vector<SavedCharacterExpr> desired;
    desired.push_back(SavedCharacterExpr{ch.posHash, posV});
    if (ch.negHash) desired.push_back(SavedCharacterExpr{ch.negHash, negV});
    return applyExprTargets(ecs, desired, false);
}

// Clears a transient morph offset for `chIdx` and restores the ped's exact pre-offset baseline.
inline void clearTransientBodyMorphOffset(Ped ped, int chIdx) {
    using namespace metaped_detail;
    if (chIdx < 0 || chIdx >= kBodyMorphChannelCount || chIdx == kBreastLiftChannelIdx) return;
    if (!ped.valid()) return;

    const uint64_t lKey = pedLiftKey(ped);
    bool hadOffset = false;
    auto oIt = g_transientMorphOffsets.find(lKey);
    if (oIt != g_transientMorphOffsets.end()) {
        if (oIt->second.erase(chIdx) > 0) hadOffset = true;
        if (oIt->second.empty()) g_transientMorphOffsets.erase(oIt);
    }

    float baseVal = 0.0f;
    bool hadBase = false;
    auto bIt = g_transientMorphBase.find(lKey);
    if (bIt != g_transientMorphBase.end()) {
        auto cbIt = bIt->second.find(chIdx);
        if (cbIt != bIt->second.end()) {
            baseVal = cbIt->second;
            hadBase = true;
            bIt->second.erase(cbIt);
        }
        if (bIt->second.empty()) g_transientMorphBase.erase(bIt);
    }

    if (!hadOffset && !hadBase) return;
    if (!nat::doesEntityExist(ped) || !g_canExpr || g_initState <= 0) return;

    const auto& ch = kBodyMorphChannels[chIdx];
    const float posV = ch.negHash ? ((baseVal > 0.0f) ? baseVal : 0.0f) : baseVal;
    const float negV = ch.negHash ? ((baseVal < 0.0f) ? -baseVal : 0.0f) : 0.0f;

    const uint64_t cped = guardedResolve(ped.a, ped.b);
    if (!cped || !readable(cped + kEcsOff, 4)) return;
    uint32_t ecs = 0;
    std::memcpy(&ecs, reinterpret_cast<const void*>(cped + kEcsOff), 4);
    if (!ecs) return;

    std::vector<SavedCharacterExpr> desired;
    desired.push_back(SavedCharacterExpr{ch.posHash, posV});
    if (ch.negHash) desired.push_back(SavedCharacterExpr{ch.negHash, negV});
    applyExprTargets(ecs, desired, false);
}

// Re-applies any user-edited body morphs and active transient morph offsets (e.g. OInflation)
// that the game (e.g. Lucia/Jason story/fitness tick) reset.
// Returns true if at least one control had drifted and was re-written.
inline bool holdBodyMorphsForPed(Ped ped) {
    using namespace metaped_detail;
    if (!ped.valid() || !g_canExpr || g_initState <= 0) return false;
    const uint64_t lKey = pedLiftKey(ped);
    auto it = g_heldBodyMorphs.find(lKey);
    auto tIt = g_transientMorphOffsets.find(lKey);
    const bool hasHeld = (it != g_heldBodyMorphs.end() && !it->second.empty());
    const bool hasTrans = (tIt != g_transientMorphOffsets.end() && !tIt->second.empty());
    if (!hasHeld && !hasTrans) return false;

    if (!nat::doesEntityExist(ped)) {
        if (hasHeld) g_heldBodyMorphs.erase(it);
        if (hasTrans) g_transientMorphOffsets.erase(tIt);
        g_transientMorphBase.erase(lKey);
        return false;
    }

    const uint64_t cped = guardedResolve(ped.a, ped.b);
    if (!cped || !readable(cped + kEcsOff, 4)) return false;
    uint32_t ecs = 0;
    std::memcpy(&ecs, reinterpret_cast<const void*>(cped + kEcsOff), 4);
    if (!ecs) return false;

    std::vector<SavedCharacterExpr> curBuf(512);
    const int curCount = guardedReadExprs(ecs, curBuf.data(), 512);
    if (curCount < 0) return false;

    auto findCur = [&](uint32_t h) -> float {
        for (int i = 0; i < curCount; ++i) {
            if (curBuf[static_cast<size_t>(i)].hash == h) {
                return curBuf[static_cast<size_t>(i)].val;
            }
        }
        return 0.0f;
    };

    // Compose effective target list: held user morphs + additive transient offsets
    std::vector<SavedCharacterExpr> targets;
    auto upsertTarget = [&](uint32_t h, float v) {
        if (!h || h == kBreastLiftVirtHash || !std::isfinite(v)) return;
        for (auto& e : targets) {
            if (e.hash == h) { e.val = v; return; }
        }
        targets.push_back(SavedCharacterExpr{h, v});
    };

    if (hasHeld) {
        targets.reserve(it->second.size() + 4);
        for (const auto& d : it->second) {
            upsertTarget(d.hash, d.val);
        }
    }
    if (hasTrans) {
        auto bIt = g_transientMorphBase.find(lKey);
        for (const auto& kv : tIt->second) {
            const int chIdx = kv.first;
            if (chIdx < 0 || chIdx >= kBodyMorphChannelCount || chIdx == kBreastLiftChannelIdx) continue;
            float baseVal = 0.0f;
            if (bIt != g_transientMorphBase.end()) {
                auto cbIt = bIt->second.find(chIdx);
                if (cbIt != bIt->second.end()) baseVal = cbIt->second;
            }
            const float effVal = std::clamp(baseVal + kv.second, -2.0f, 2.0f);
            const auto& ch = kBodyMorphChannels[chIdx];
            const float posV = ch.negHash ? ((effVal > 0.0f) ? effVal : 0.0f) : effVal;
            const float negV = ch.negHash ? ((effVal < 0.0f) ? -effVal : 0.0f) : 0.0f;
            upsertTarget(ch.posHash, posV);
            if (ch.negHash) upsertTarget(ch.negHash, negV);
        }
    }

    std::vector<SavedCharacterExpr> toWrite;
    toWrite.reserve(targets.size());
    for (const auto& d : targets) {
        const float cur = findCur(d.hash);
        if (!std::isfinite(cur) || std::fabs(cur - d.val) > 0.002f) {
            toWrite.push_back(d);
        }
    }
    if (toWrite.empty()) return false;
    return guardedSetExprList(ecs, toWrite.data(), static_cast<uint32_t>(toWrite.size()));
}

// Resets all 37 body morph channels to 0.0f on the ped AND in saved wardrobes / actor savedExprs.
inline bool resetBodyMorphs(Ped ped, std::vector<SavedCharacterExpr>* ioSavedExprs = nullptr) {
    using namespace metaped_detail;
    if (!ped.valid() || !nat::doesEntityExist(ped)) return false;
    const uint64_t lKey = pedLiftKey(ped);
    g_pedBreastLift.erase(lKey);
    g_heldBodyMorphs.erase(lKey);
    g_transientMorphOffsets.erase(lKey);
    g_transientMorphBase.erase(lKey);
    if (!initMetaPed() || !g_canExpr) return false;

    const uint64_t cped = guardedResolve(ped.a, ped.b);
    if (!cped || !readable(cped + kEcsOff, 4)) return false;
    uint32_t ecs = 0;
    std::memcpy(&ecs, reinterpret_cast<const void*>(cped + kEcsOff), 4);
    if (!ecs) return false;

    std::vector<SavedCharacterExpr> desired;
    desired.reserve(kBodyMorphChannelCount * 2);
    for (int i = 0; i < kBodyMorphChannelCount; ++i) {
        if (kBodyMorphChannels[i].posHash && kBodyMorphChannels[i].posHash != kBreastLiftVirtHash) {
            desired.push_back(SavedCharacterExpr{kBodyMorphChannels[i].posHash, 0.0f});
        }
        if (kBodyMorphChannels[i].negHash) {
            desired.push_back(SavedCharacterExpr{kBodyMorphChannels[i].negHash, 0.0f});
        }
    }
    const bool ok = applyExprTargets(ecs, desired, false);

    auto zeroMorphsIn = [&](std::vector<SavedCharacterExpr>& vec) {
        for (auto& e : vec) {
            for (int i = 0; i < kBodyMorphChannelCount; ++i) {
                if (e.hash == kBodyMorphChannels[i].posHash ||
                    (kBodyMorphChannels[i].negHash && e.hash == kBodyMorphChannels[i].negHash)) {
                    e.val = 0.0f;
                    break;
                }
            }
        }
    };
    auto it = g_savedWardrobes.find(PedMapKey{ped.a, ped.b});
    if (it != g_savedWardrobes.end() && it->second.hasSavedExprs) {
        zeroMorphsIn(it->second.savedExprs);
    }
    if (ioSavedExprs) {
        zeroMorphsIn(*ioSavedExprs);
    }
    return ok;
}

// Removes a ped's entry from g_savedWardrobes without redressing (used before deleting temporary spawned peds).
inline void forgetSavedWardrobe(Ped ped) {
    if (!ped.valid()) return;
    const uint64_t lKey = metaped_detail::pedLiftKey(ped);
    metaped_detail::g_savedWardrobes.erase(metaped_detail::PedMapKey{ped.a, ped.b});
    metaped_detail::g_pedBreastLift.erase(lKey);
    metaped_detail::g_heldBodyMorphs.erase(lKey);
    metaped_detail::g_transientMorphOffsets.erase(lKey);
    metaped_detail::g_transientMorphBase.erase(lKey);
    metaped_detail::g_lowerUndressCache.erase(lKey);
}

// Live MetaPed check (cached ~400 ms per ped) for whether the ped's lower body is currently
// uncovered — catches actors undressed externally by other mods (e.g. BodyDetails / Kerosene /
// wardrobe mods) even when OStimGTA's own Auto-Undress is off or hasn't run yet.
inline bool isPedLowerUndressedCached(Ped ped) {
    using namespace metaped_detail;
    if (!ped.valid() || !nat::doesEntityExist(ped)) return false;

    const uint64_t key = pedLiftKey(ped);
    const ULONGLONG now = GetTickCount64();
    if (auto it = g_lowerUndressCache.find(key); it != g_lowerUndressCache.end() && now < it->second.expireMs) {
        return it->second.lowerUndressed;
    }

    if (g_initState <= 0) {
        initMetaPed();
        if (g_initState <= 0) {
            g_lowerUndressCache[key] = LowerUndressCacheEntry{false, now + 500ULL};
            return false;
        }
    }

    std::vector<WornItem> cur;
    if (!readWorn(ped, cur) || cur.empty()) {
        g_lowerUndressCache[key] = LowerUndressCacheEntry{false, now + 400ULL};
        return false;
    }

    const bool skinBody = hasSkinBody(cur);
    const bool hasBodyOrPlayer = (ped == nat::playerPedId()) || hasBodyLayers(cur) || skinBody;
    bool lowerCovered = false;
    for (const auto& w : cur) {
        if (inList(kLowerCats, std::size(kLowerCats), w.cat)) {
            lowerCovered = true;
            break;
        }
        if (skinBody && (inList(kSkinBackedFullCats, std::size(kSkinBackedFullCats), w.cat) ||
                         inList(kSkinBackedLowerCats, std::size(kSkinBackedLowerCats), w.cat))) {
            lowerCovered = true;
            break;
        }
    }

    const bool undressedNow = hasBodyOrPlayer && !lowerCovered;
    g_lowerUndressCache[key] = LowerUndressCacheEntry{undressedNow, now + 400ULL};
    return undressedNow;
}

inline void invalidateLowerUndressedCache(Ped ped) {
    if (!ped.valid()) return;
    metaped_detail::g_lowerUndressCache.erase(metaped_detail::pedLiftKey(ped));
}

// Lightweight periodic refresh of pinned donor kits when active (keeps anatomy assets resident).
inline void tickDonorPins() {
    using namespace metaped_detail;
    if (!g_canPin || g_initState <= 0) return;
    const ULONGLONG now = GetTickCount64();
    for (int s = 1; s <= 4; ++s) {
        if (!g_nextPinTick[s]) continue;
        if (now >= g_pinExpireTick[s]) {
            g_nextPinTick[s]   = 0;
            g_pinExpireTick[s] = 0;
            continue;
        }
        if (now >= g_nextPinTick[s]) {
            g_nextPinTick[s] = now + 3000ULL;
            pinDonorOnce(static_cast<DonorSlot>(s));
        }
    }
}

// Safe cleanup helper on DLL unload.
// Intentionally leaves the 3-byte intimate-gate patch (0x03E49960 -> 31 C0 C3) persistent across
// hot-reloads rather than unpatching live game code without suspending threads under Loader Lock
// (patchIntimateGate() is idempotent on reload).
inline void shutdownUndresser(bool processTerminating = false) {
    if (!processTerminating) {
        metaped_detail::g_savedWardrobes.clear();
        metaped_detail::g_transientMorphOffsets.clear();
        metaped_detail::g_transientMorphBase.clear();
        metaped_detail::g_lowerUndressCache.clear();
    }
}

}  // namespace ostim
