// src/addr_resolver.h — Central game-address table and build check.
//   Known build   : the hardcoded RVAs stay in force, nothing is scanned.
//   Unknown build : every address is looked up by signature and reported in the log. The result is used only
//                   if [Compatibility] allowSignatureResolve=true AND all core skeleton addresses resolved.
// Signatures live in sig_patterns.inc, written by tools/make_signatures.py --pe.
#pragma once

#include "sigscan.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

// Tests compile the resolver with their own table.
#ifndef OSTIM_SIG_FILE
#define OSTIM_SIG_FILE "sig_patterns.inc"
#endif

namespace ostim::addr {

static constexpr uint32_t kKnownStamp     = 1794606036u;
static constexpr uint32_t kKnownImageSize = 0x0B06D000u;

enum class Kind : uint8_t { Func, Data };
enum class Grade : uint8_t {
    Candidate,     // enough function-specific bytes; whether it is unique is still decided by the scan
    Insufficient,  // too few bytes to trust even a single match: never resolved, only counted for the log
    NoBytes,       // no byte evidence at all
};

enum Id : int {
#define OSTIM_SIG(name, rva, kind, grade, dispOff, endOff, pattern) name,
#include OSTIM_SIG_FILE
#undef OSTIM_SIG
    kIdCount
};

struct Entry {
    const char* name;
    uint32_t    knownRva;
    Kind        kind;
    Grade       grade;
    uint8_t     dispOff;  // endOff != 0: address = match + endOff + int32 at (match + dispOff)
    uint8_t     endOff;   // endOff == 0: address = match
    const char* pattern;
};

inline constexpr Entry kEntries[kIdCount] = {
#define OSTIM_SIG(name, rva, kind, grade, dispOff, endOff, pattern) \
    {#name, rva, Kind::kind, Grade::grade, dispOff, endOff, pattern},
#include OSTIM_SIG_FILE
#undef OSTIM_SIG
};

// A feature is on only if ALL of its addresses resolved.
struct Feature {
    const char* name;
    int         count;
    Id          ids[8];
};
enum FeatureId : int {
    kCore, kFrameSync, kHairFloor, kFaceDriver, kUndress, kRemoval, kDonorPin,
    kWholeLook, kItemLookup, kCensorGate, kBodyExpr, kHairCloth, kFeatureCount
};
inline constexpr Feature kFeatures[kFeatureCount] = {
    {"skeleton engine (core)", 6, {ResolvePed, BoneIndex, SkelPose, SkelUpdate, WorldPos, WorldRot}},
    {"pose/copy job sync", 2, {PoseJob, CopyJob}},
    {"hair floor collider", 1, {HairCollect}},
    {"native face driver", 1, {ExprProcessAll}},
    {"undressing (base)", 8, {ResolvePed, MetaPed, BuildItemKey, AssetResident, RequestAsset,
                              EngineLock, LockAcquire, LockRelease}},
    {"category/item removal", 2, {RemoveCategories, RemoveItem}},
    {"donor pinning", 2, {ModelInfo, DefaultLook}},
    {"whole-look restore", 4, {ModelInfo, DefaultLook, OutfitRecord, DressItem}},
    {"item lookup", 1, {LookupItem}},
    {"censor gate", 1, {IntimateGate}},
    {"body expressions", 5, {AnimRoot, SetExpr, ExprIdx1, ExprIdx2, ExprIdx3}},
    {"hair/cloth pose feed", 2, {PoseJob, ClothJob}},
};

enum class Status : uint8_t { Unresolved, Unique, NotFound, Multiple, Insufficient, NoBytes, BadTarget, Incomplete };
enum class Decision : uint8_t { Undecided, KnownBuild, Refused, SignatureResolved };
using LogFn = void (*)(const char*);

struct Resolution {
    Decision decision         = Decision::Undecided;
    uint32_t imageSize        = 0;
    uint32_t rva[kIdCount]    = {};  // 0 = unresolved
    Status   status[kIdCount] = {};

    bool featureOk(FeatureId f) const {
        for (int i = 0; i < kFeatures[f].count; ++i) {
            if (rva[kFeatures[f].ids[i]] == 0) return false;
        }
        return true;
    }
    // The address, or 0 when any address of the feature is missing.
    uint32_t forFeature(FeatureId f, Id id) const { return featureOk(f) ? rva[id] : 0u; }
};
inline Resolution g_resolution;

// Turns a match of entry `i` into the address it stands for (0 = implausible target).
inline uint32_t targetOf(const sigscan::Image& img, int i, uint32_t matchRva) {
    const Entry& e = kEntries[i];
    int64_t t = matchRva;
    if (e.endOff != 0) {
        int32_t disp = 0;
        if (!sigscan::guardedCopy(&disp, img.base + matchRva + e.dispOff, sizeof(disp))) return 0;
        t += static_cast<int64_t>(e.endOff) + disp;
    }
    if (t <= 0 || t >= static_cast<int64_t>(img.size)) return 0;
    const uint32_t rva = static_cast<uint32_t>(t);
    return (img.inExec(rva) == (e.kind == Kind::Func)) ? rva : 0;
}

// `m` must hold kIdCount elements.
inline void scanTable(const sigscan::Image& img, Resolution& r, sigscan::Match* m) {
    std::vector<sigscan::Pattern> pats(kIdCount);
    for (int i = 0; i < kIdCount; ++i) {
        sigscan::parsePattern(kEntries[i].pattern, pats[static_cast<size_t>(i)]);  // len stays 0 on failure
    }
    const uint64_t skipped = sigscan::scan(img, pats.data(), m, kIdCount);
    for (int i = 0; i < kIdCount; ++i) {
        r.rva[i] = 0;
        if (kEntries[i].grade == Grade::NoBytes || pats[static_cast<size_t>(i)].len == 0) {
            r.status[i] = Status::NoBytes;
        } else if (kEntries[i].grade == Grade::Insufficient) {
            r.status[i] = Status::Insufficient;
        } else if (m[i].count == 0) {
            r.status[i] = Status::NotFound;
        } else if (m[i].count > 1) {
            r.status[i] = Status::Multiple;
        } else if (skipped != 0) {
            r.status[i] = Status::Incomplete;  // a second match could hide in the unread code
        } else {
            r.rva[i]    = targetOf(img, i, m[i].rva);
            r.status[i] = r.rva[i] ? Status::Unique : Status::BadTarget;
        }
    }
    bool clash[kIdCount] = {};  // two entries must never share one address
    for (int i = 0; i < kIdCount; ++i) {
        for (int j = i + 1; j < kIdCount; ++j) {
            if (r.rva[i] && r.rva[i] == r.rva[j]) clash[i] = clash[j] = true;
        }
    }
    for (int i = 0; i < kIdCount; ++i) {
        if (!clash[i]) continue;
        r.rva[i]    = 0;
        r.status[i] = Status::BadTarget;
    }
}

// Our own hooks rewrite some prologues and outlive a ViceHook reload, so a second scan in the same process
// would not find those functions. The first accepted result is therefore kept in the process environment.
static constexpr const char* kCacheVar = "__OSTIMGTA_SIGRVA_V1";

inline std::string cacheKey(const sigscan::Image& img) {
    uint32_t h = 2166136261u;
    for (const Entry& e : kEntries) {
        for (const char* p = e.pattern; *p; ++p) h = (h ^ static_cast<uint8_t>(*p)) * 16777619u;
        h = (h ^ (e.dispOff * 256u + e.endOff)) * 16777619u;
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%08X%08X%08X:", img.stamp, img.size, h);
    return buf;
}

inline void saveCache(const sigscan::Image& img, const Resolution& r) {
    std::string s = cacheKey(img);
    char buf[16];
    for (uint32_t v : r.rva) {
        std::snprintf(buf, sizeof(buf), "%08X", v);
        s += buf;
    }
    SetEnvironmentVariableA(kCacheVar, s.c_str());
}

inline bool loadCache(const sigscan::Image& img, Resolution& r) {
    const std::string key = cacheKey(img);
    char buf[64 + kIdCount * 8] = {};
    const DWORD n = GetEnvironmentVariableA(kCacheVar, buf, static_cast<DWORD>(sizeof(buf)));
    if (n != key.size() + kIdCount * 8u || std::strncmp(buf, key.c_str(), key.size()) != 0) return false;
    for (int i = 0; i < kIdCount; ++i) {
        char one[9] = {};
        std::memcpy(one, buf + key.size() + static_cast<size_t>(i) * 8, 8);
        const uint32_t v  = static_cast<uint32_t>(std::strtoul(one, nullptr, 16));
        const bool     ok = v != 0 && v < img.size && img.inExec(v) == (kEntries[i].kind == Kind::Func);
        r.rva[i]    = ok ? v : 0;
        r.status[i] = ok ? Status::Unique : Status::Unresolved;
    }
    return true;
}

inline void logResolution(const Resolution& r, const sigscan::Match* m, bool allow, LogFn log) {
    static constexpr const char* kText[] = {
        "NOT FOUND", "FOUND", "NOT FOUND", "NOT FOUND (matches more than once)",
        "NOT FOUND (signature too short to trust)", "NOT FOUND (no signature)",
        "NOT FOUND (implausible target)", "NOT FOUND (code not fully readable)"};
    char buf[224];
    int found = 0;
    for (int i = 0; i < kIdCount; ++i) {
        found += (r.rva[i] != 0) ? 1 : 0;
        const char* hits = !m ? "cached" : (m[i].count == 0 ? "0" : (m[i].count == 1 ? "1" : "2+"));
        std::snprintf(buf, sizeof(buf), "[OStimGTA] sig: %-16s %s rva=0x%08X matches=%s",
                      kEntries[i].name, kText[static_cast<int>(r.status[i])], r.rva[i], hits);
        log(buf);
    }
    for (int f = 0; f < kFeatureCount; ++f) {
        const char* state = !r.featureOk(static_cast<FeatureId>(f)) ? "OFF (an address is missing)"
                            : allow ? "addresses complete"
                                    : "addresses complete, not used";
        std::snprintf(buf, sizeof(buf), "[OStimGTA] sig: feature '%s': %s", kFeatures[f].name, state);
        log(buf);
    }
    std::snprintf(buf, sizeof(buf), "[OStimGTA] sig: %d of %d addresses found by signature", found,
                  static_cast<int>(kIdCount));
    log(buf);
}

// Decides which addresses may be used; the result stays in g_resolution.
inline Decision resolve(uintptr_t base, bool allowUnknown, LogFn log) {
    Resolution& r = g_resolution;
    r = Resolution{};
    r.decision = Decision::Refused;
    sigscan::Image img;
    if (!sigscan::parseImage(base, img)) return r.decision;
    r.imageSize = img.size;
    if (img.stamp == kKnownStamp && img.size == kKnownImageSize) {
        for (int i = 0; i < kIdCount; ++i) r.rva[i] = kEntries[i].knownRva;
        r.decision = Decision::KnownBuild;
        return r.decision;
    }

    const bool cached = allowUnknown && loadCache(img, r);
    sigscan::Match m[kIdCount];
    if (!cached) scanTable(img, r, m);
    logResolution(r, cached ? nullptr : m, allowUnknown, log);
    if (!allowUnknown) {
        log("[OStimGTA] sig: unknown game build refused ([Compatibility] allowSignatureResolve=false)");
    } else if (!r.featureOk(kCore)) {
        log("[OStimGTA] sig: unknown game build refused: a required skeleton address is missing");
    } else {
        if (!cached) saveCache(img, r);
        log("[OStimGTA] sig: WARNING: running on an unknown game build; struct offsets are NOT verified");
        r.decision = Decision::SignatureResolved;
    }
    return r.decision;
}

// ============================================================================
//  Debug fallback (known build only): bytes for tools/make_signatures.py. Not needed for 1.0.2.1, whose
//  signatures were made from the game file with --pe; kept for a build whose file cannot be read offline.
// ============================================================================
static constexpr uint32_t kDumpBefore      = 16;
static constexpr uint32_t kDumpAfter       = 160;
static constexpr uint32_t kDumpRefsPerData = 6;

inline std::string hexAt(uintptr_t at, uint32_t n) {
    uint8_t b[256] = {};
    if (n > sizeof(b) || !sigscan::guardedCopy(b, at, n)) return {};
    std::string s;
    char h[4];
    for (uint32_t i = 0; i < n; ++i) {
        std::snprintf(h, sizeof(h), "%02X", b[i]);
        s += h;
    }
    return s;
}

// Writes the bytes at every known function, the code that refers to each data address, and a self-test of
// the compiled-in signatures. Does nothing on another build or when the file already exists.
inline bool dumpKnownBytes(uintptr_t base, const std::string& path, LogFn log) {
    sigscan::Image img;
    if (!sigscan::parseImage(base, img) || img.stamp != kKnownStamp || img.size != kKnownImageSize) return false;
    if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) return false;

    std::string out = "# OStimGTA signature bytes v1 (input for tools/make_signatures.py)\n";
    char buf[256];
    std::snprintf(buf, sizeof(buf), "BUILD stamp=%u image=0x%08X\n", img.stamp, img.size);
    out += buf;
    int modified = 0;
    for (const Entry& e : kEntries) {
        if (e.kind != Kind::Func) continue;
        const uintptr_t at = base + e.knownRva;
        uint8_t head[3] = {};
        sigscan::guardedCopy(head, at, sizeof(head));
        const std::string hex = hexAt(at - kDumpBefore, kDumpBefore + kDumpAfter);
        // A hook (E9 / FF 25) or the gate patch (31 C0 C3) hides the original bytes.
        bool mod = head[0] == 0xE9 || (head[0] == 0xFF && head[1] == 0x25) ||
                   (head[0] == 0x31 && head[1] == 0xC0 && head[2] == 0xC3);
        sigscan::Pattern p;
        uint8_t cur[sigscan::kMaxPatternLen] = {};
        if (e.endOff == 0 && sigscan::parsePattern(e.pattern, p) && sigscan::guardedCopy(cur, at, p.len)) {
            mod = mod || !sigscan::matchesAt(cur, p);
        }
        modified += mod ? 1 : 0;
        std::snprintf(buf, sizeof(buf), "FUNC %s rva=0x%08X state=%s before=%u bytes=", e.name, e.knownRva,
                      hex.empty() ? "unreadable" : (mod ? "modified" : "clean"), kDumpBefore);
        out += buf + hex + "\n";
    }

    uint32_t refs[kIdCount] = {};
    sigscan::forEachExecChunk(img, 3, [&](const uint8_t* b, size_t n, size_t limit, uint32_t rva) {
        for (size_t pos = 0; pos < limit && pos + 4 <= n; ++pos) {
            uint32_t disp = 0;
            std::memcpy(&disp, b + pos, 4);
            const uint32_t site = rva + static_cast<uint32_t>(pos);
            const uint32_t t    = site + 4u + disp;
            for (int i = 0; i < kIdCount; ++i) {
                if (kEntries[i].kind != Kind::Data || t != kEntries[i].knownRva || refs[i] >= kDumpRefsPerData) continue;
                const std::string hex = hexAt(base + site - kDumpBefore, kDumpBefore + 112);
                if (hex.empty()) continue;
                ++refs[i];
                std::snprintf(buf, sizeof(buf), "REF %s rva=0x%08X site=0x%08X before=%u bytes=",
                              kEntries[i].name, t, site, kDumpBefore);
                out += buf + hex + "\n";
            }
        }
    });

    Resolution r;
    sigscan::Match m[kIdCount];
    scanTable(img, r, m);
    for (int i = 0; i < kIdCount; ++i) {
        const uint32_t t = (m[i].count == 1) ? targetOf(img, i, m[i].rva) : 0;
        std::snprintf(buf, sizeof(buf), "SELFTEST %s matches=%s target=0x%08X correct=%d\n", kEntries[i].name,
                      m[i].count == 0 ? "0" : (m[i].count == 1 ? "1" : "2+"), t, t == kEntries[i].knownRva ? 1 : 0);
        out += buf;
    }

    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") != 0 || !f) {
        log("[OStimGTA] sig: could not write the signature byte file");
        return false;
    }
    const bool ok = std::fwrite(out.data(), 1, out.size(), f) == out.size();
    std::fclose(f);
    std::snprintf(buf, sizeof(buf), "[OStimGTA] sig: byte file %s (%d functions hooked/modified by a mod)",
                  ok ? "written" : "INCOMPLETE", modified);
    log(buf);
    return ok;
}

}  // namespace ostim::addr
