// src/cloth_pose_hook.h — Feeds the OStim pose to hair/cloth collision capsules (MotionTreeClothJob, 0x048B0590).
//
// The cloth job computes capsule positions from the motion-tree work frame BEFORE PoseJob runs, so during a scene
// the head/neck capsules stand upright in the idle pose. This hook wraps the job: it writes our last pose into
// the job's own frame, runs the job and puts the original values back. OFF by default ([Compatibility]
// hairClothFix): 0 = not installed, 1 = read-only probe, 2 = write.
//
// Proven by disassembly of game_scarlett_master.exe 1.0.2.1:
//   - 0x04F833B0 is the only code that creates this job. It stores a 32-bit frame INDEX at job+0x28, and
//     0x048AA469..0x048AA49F turns it into a full 64-bit pointer before any job is started (if the arena
//     allocation fails, 0x048AA4ED starts no job at all).
//   - job+0x30 = frame layout; dword [layout+0x34] = frame size in BYTES (stride used by 0x055D4450).
//   - job+0x38 = motion-tree ctx; [ctx+0x98] = creature; [[creature+0x80]+0x40] = skeleton (defaults only).
//   - job+0x58 = ctx+0xB0, the same value PoseJob has at +0x40 (0x048AA6DA..0x048AA6E3).
//   - [ctx+0x88] = bone map object: dword +0x18 = table bytes, table at +0x20, 12 bytes per bone
//     (u16 trans, rot, scale word offsets; mask 0x7FFF). PoseJob uses the same table (0x048AA6C3..0x048AA6D6),
//     and the capsule evaluator reads the frame through it (0x04DE9660).
//   - Jobs of one tree level form a serial chain, so nothing else uses this frame while the job runs.
//   - job+0x40 = cloth object: [+0xCC] count / [+0xD0] array of 0x70-byte colliders, each [+0x5C] count /
//     [+0x60] array of 0xD0-byte capsules (u16 +0xC4 bone, +0x20 position in ped object space).
#pragma once

#include "hook_stub.h"

#include <cmath>

namespace ostim::cloth {

enum Mode : int { kOff = 0, kProbe = 1, kWrite = 2 };

enum class Skip : int {
    Ready = 0, NoPose, OwnerOnly, SkelOnly, BadFrame, BadSize, NoMap, MapMismatch, MapCount, Torn, BadValue,
    Aliased, Unauthored, kCount
};
inline constexpr const char* kSkipName[static_cast<int>(Skip::kCount)] = {
    "ready", "noPose", "ownerOnly", "skelOnly", "badFrame", "badSize", "noMap", "mapDiff", "mapCount", "torn",
    "badValue", "alias", "unauth"};

static constexpr int      kMaxWrites    = 2 * 99;       // 96 mapped bones + root, spine root, pelvis
static constexpr uint32_t kMinFrameSize = 0x200u;
static constexpr uint32_t kMaxFrameSize = 0x20000u;     // 15-bit word offsets cannot reach further
static constexpr uint32_t kMaxFaults    = 4u;

// ---- Pose source (filled by the glue below; the tests supply their own) ----
struct BoneValue {
    int16_t bone;
    bool    hasQ, hasT;
    float   q[4];
    float   t[3];
};
struct PoseSrc {
    uintptr_t map        = 0;  // the bone table PoseJob used for this actor
    int       totalBones = 0;
    int       count      = 0;
    BoneValue bones[99];
};
struct ActorMatch {
    int  actor    = -1;
    bool owner    = false;
    bool skel     = false;
    int  headBone = -1;
};
struct Provider {
    bool (*sceneActive)()                                                 = nullptr;
    ActorMatch (*match)(uintptr_t owner, uintptr_t skel)                  = nullptr;
    Skip (*pose)(int actor, PoseSrc& out)                                 = nullptr;  // Ready, NoPose or Torn
};

struct Diagnostics {
    std::atomic<uint32_t> calls{0}, other{0}, matched{0}, patched{0}, restored{0}, changedByJob{0}, faults{0};
    std::atomic<uint32_t> skip[static_cast<int>(Skip::kCount)] = {};
    std::atomic<int>      lastAuthored{0}, lastWrites{0};
    std::atomic<int>      gapLastMm{-1}, gapMinMm{-1}, gapMaxMm{-1};  // head capsule <-> posed head bone
    std::atomic<uint32_t> headCaps{0}, noHeadCap{0};
    std::atomic<uint32_t> skelOnlyWritten{0};  // jobs matched by skeleton only that went on to be written
    std::atomic<uint32_t> otherMapWritten{0};  // jobs with their own bone table (subset frame)
    // Bone ids the capsules of the first matched cloth object carry (to learn whether +0xC4 is index or tag).
    std::atomic<int> capState{0};  // 0=empty 1=writing 2=ready 3=logged
    int      capHeadBone = -1, capCount = 0, capColliders = 0;
    uint16_t capBones[24] = {};
    // First matched job, for the log. 0=empty 1=writing 2=ready 3=logged
    std::atomic<int> sampleState{0};
    uintptr_t sFrame = 0, sSkel = 0, sMap = 0, sPoseMap = 0;
    uint32_t  sSize = 0, sMapBones = 0, sPoseBones = 0;
    int       sActor = -1, sReadable = 0, sOwner = 0, sSkelOk = 0;
};

inline std::atomic<int> g_mode{kOff};
inline Provider         g_provider;
inline Diagnostics      g_diag;

struct JobView {
    uintptr_t frame, layout, ctx, clothObj, owner, skel, mapObj;
    uint32_t  frameSize, mapBytes;
};

struct Undo {
    uint32_t byteOff;
    uint32_t bytes;  // 16 = rotation, 12 = translation (w is left alone)
    uint32_t mine[4];
    uint32_t orig[4];
};
struct UndoList {
    int  count;
    Undo e[kMaxWrites];
};

// ============================================================================
//  Pure-C SEH helpers (no C++ destructors inside __try)
// ============================================================================
inline uintptr_t ptrAt(uintptr_t a) { return *reinterpret_cast<const uintptr_t*>(a); }
inline uint32_t  u32At(uintptr_t a) { return *reinterpret_cast<const uint32_t*>(a); }
inline bool plausible(uintptr_t p) { return p >= 0x10000u && p < 0x7FFFFFFF0000ull; }

// Reads everything we need from the job. Missing links stay 0. false = access fault.
inline bool readJob(uintptr_t job, JobView& v) {
    v = JobView{};
    __try {
        v.frame    = ptrAt(job + 0x28);
        v.layout   = ptrAt(job + 0x30);
        v.ctx      = ptrAt(job + 0x38);
        v.clothObj = ptrAt(job + 0x40);
        v.owner    = ptrAt(job + 0x58);
        if (plausible(v.layout)) v.frameSize = u32At(v.layout + 0x34);
        if (!plausible(v.ctx) || v.owner != v.ctx + 0xB0) return true;
        const uintptr_t creature = ptrAt(v.ctx + 0x98);
        const uintptr_t holder   = plausible(creature) ? ptrAt(creature + 0x80) : 0;
        if (plausible(holder)) v.skel = ptrAt(holder + 0x40);
        v.mapObj = ptrAt(v.ctx + 0x88);
        if (plausible(v.mapObj)) v.mapBytes = u32At(v.mapObj + 0x18);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline Skip checkJob(const JobView& v) {
    if (!plausible(v.frame) || (v.frame & 15u) != 0) return Skip::BadFrame;
    if (v.frameSize < kMinFrameSize || v.frameSize > kMaxFrameSize) return Skip::BadSize;
    if (!plausible(v.mapObj)) return Skip::NoMap;
    return Skip::Ready;
}

// Validates every target and records its current value. Writes nothing to the game. false = access fault.
inline bool planWrites(const JobView& v, const PoseSrc& src, UndoList& out, Skip& why) {
    out.count = 0;
    // Hair cloth jobs run on their own subset frame with their own bone table (log: mapDiff). Offsets below are
    // always taken from the job's own table, so a different table is fine; it is only counted.
    if (src.map != v.mapObj + 0x20) g_diag.otherMapWritten.fetch_add(1u, std::memory_order_relaxed);
    const uint32_t mapBones = v.mapBytes / 12u;
    if (src.totalBones <= 0 || mapBones < static_cast<uint32_t>(src.totalBones) || mapBones > 4096u ||
        src.count < 0 || src.count > 99) {
        why = Skip::MapCount;
        return true;
    }
    __try {
        for (int i = 0; i < src.count; ++i) {
            const BoneValue& b = src.bones[i];
            if (b.bone < 0 || b.bone >= src.totalBones) { why = Skip::MapCount; return true; }
            const uint16_t* m = reinterpret_cast<const uint16_t*>(v.mapObj + 0x20 + static_cast<size_t>(b.bone) * 12);
            for (int part = 0; part < 2; ++part) {
                const bool     isQ = (part == 1);
                if (!(isQ ? b.hasQ : b.hasT)) continue;
                const uint16_t word = m[part];
                if (word == 0xFFFFu) continue;
                const uint32_t off = static_cast<uint32_t>(word & 0x7FFFu) * 4u;
                if ((off & 15u) != 0 || off + 16u > v.frameSize) { why = Skip::BadSize; return true; }
                Undo& u   = out.e[out.count];
                u.byteOff = off;
                u.bytes   = isQ ? 16u : 12u;
                std::memset(u.mine, 0, sizeof(u.mine));
                std::memcpy(u.mine, isQ ? b.q : b.t, u.bytes);
                std::memcpy(u.orig, reinterpret_cast<const void*>(v.frame + off), 16);
                // 0xFFFFFFFF marks a value the animation did not set; those bones may share one slot.
                bool  authored = true;
                for (uint32_t k = 0; k < u.bytes / 4; ++k) {
                    float f;
                    std::memcpy(&f, &u.mine[k], 4);
                    if (!std::isfinite(f)) { why = Skip::BadValue; return true; }
                    authored = authored && u.orig[k] != 0xFFFFFFFFu;
                }
                if (!authored) continue;
                for (int k = 0; k < out.count; ++k) {
                    if (out.e[k].byteOff == off) { why = Skip::Aliased; return true; }
                }
                ++out.count;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out.count = 0;
        return false;
    }
    why = (out.count > 0) ? Skip::Ready : Skip::Unauthored;
    return true;
}

// Returns how many entries were written; fewer than u.count = access fault.
inline int applyWrites(uintptr_t frame, const UndoList& u) {
    volatile int done = 0;
    __try {
        for (int i = 0; i < u.count; ++i) {
            std::memcpy(reinterpret_cast<void*>(frame + u.e[i].byteOff), u.e[i].mine, u.e[i].bytes);
            done = i + 1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return done;
}

// Puts the original values back, except where the job itself stored something new. false = access fault.
inline bool restoreWrites(uintptr_t frame, const UndoList& u, int count, int& outChanged) {
    outChanged = 0;
    __try {
        for (int i = 0; i < count; ++i) {
            void* at = reinterpret_cast<void*>(frame + u.e[i].byteOff);
            if (std::memcmp(at, u.e[i].mine, u.e[i].bytes) == 0) {
                std::memcpy(at, u.e[i].orig, u.e[i].bytes);
            } else {
                ++outChanged;
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool probeFrame(const JobView& v) {
    uint8_t b[16];
    return hooks::guardedPeek(v.frame, b, 16) && hooks::guardedPeek(v.frame + v.frameSize - 16, b, 16);
}

// Once: the distinct bone ids found in the capsules of a matched cloth object, for the log.
inline void sampleCapsuleBones(const JobView& v, int headBone) {
    if (!plausible(v.clothObj)) return;
    int expected = 0;
    if (!g_diag.capState.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) return;
    int n = 0, cols = 0;
    __try {
        const uint32_t  colliders = u32At(v.clothObj + 0xCC);
        const uintptr_t colArr    = ptrAt(v.clothObj + 0xD0);
        if (colliders > 0 && colliders <= 64u && plausible(colArr)) {
            cols = static_cast<int>(colliders);
            for (uint32_t c = 0; c < colliders; ++c) {
                const uintptr_t col  = colArr + static_cast<size_t>(c) * 0x70;
                const uint32_t  caps = u32At(col + 0x5C);
                const uintptr_t arr  = ptrAt(col + 0x60);
                if (caps == 0 || caps > 512u || !plausible(arr)) continue;
                for (uint32_t k = 0; k < caps && n < 24; ++k) {
                    const uint16_t b = *reinterpret_cast<const uint16_t*>(arr + static_cast<size_t>(k) * 0xD0 + 0xC4);
                    bool seen = false;
                    for (int j = 0; j < n; ++j) seen = seen || g_diag.capBones[j] == b;
                    if (!seen) g_diag.capBones[n++] = b;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    g_diag.capHeadBone  = headBone;
    g_diag.capCount     = n;
    g_diag.capColliders = cols;
    g_diag.capState.store(2, std::memory_order_release);
}

// After the job: distance between the head capsule nearest to the posed head bone and that bone, both in ped
// object space. 1 = measured, 0 = this cloth object has no head capsule, -1 = access fault.
inline int measureHeadGap(const JobView& v, int headBone, float& outGap) {
    if (headBone < 0 || !plausible(v.clothObj) || !plausible(v.skel)) return 0;
    __try {
        const uintptr_t buf   = ptrAt(v.skel);
        const int32_t   total = static_cast<int32_t>(u32At(v.skel + 0x1D4));
        const int32_t   n     = static_cast<int32_t>(u32At(v.skel + 0x1D8));
        if (!plausible(buf) || n <= 0 || n > 2048 || headBone >= total) return 0;
        const int16_t slot = *reinterpret_cast<const int16_t*>(buf + (2 * static_cast<size_t>(n) + 1) * 48 +
                                                               static_cast<size_t>(headBone) * 2);
        if (slot < 0 || slot >= n) return 0;
        const float* head = reinterpret_cast<const float*>(buf + (static_cast<size_t>(n) + 1 + slot) * 48 + 16);

        const uint32_t  colliders = u32At(v.clothObj + 0xCC);
        const uintptr_t colArr    = ptrAt(v.clothObj + 0xD0);
        if (colliders == 0 || colliders > 64u || !plausible(colArr)) return 0;
        float best = -1.0f;
        for (uint32_t c = 0; c < colliders; ++c) {
            const uintptr_t col  = colArr + static_cast<size_t>(c) * 0x70;
            const uint32_t  caps = u32At(col + 0x5C);
            const uintptr_t arr  = ptrAt(col + 0x60);
            if (caps == 0 || caps > 512u || !plausible(arr)) continue;
            for (uint32_t k = 0; k < caps; ++k) {
                const uintptr_t cap = arr + static_cast<size_t>(k) * 0xD0;
                if (*reinterpret_cast<const uint16_t*>(cap + 0xC4) != headBone) continue;
                const float* p  = reinterpret_cast<const float*>(cap + 0x20);
                const float  dx = p[0] - head[0], dy = p[1] - head[1], dz = p[2] - head[2];
                const float  d  = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (std::isfinite(d) && (best < 0.0f || d < best)) best = d;
            }
        }
        if (best < 0.0f) return 0;
        outGap = best;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// ============================================================================
//  Callback
// ============================================================================
using OrigFn = uint64_t (*)(uintptr_t job);

inline void count(std::atomic<uint32_t>& c) { c.fetch_add(1u, std::memory_order_relaxed); }

inline void recordSample(const JobView& v, const ActorMatch& m, const PoseSrc& src) {
    int expected = 0;
    if (!g_diag.sampleState.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) return;
    g_diag.sFrame     = v.frame;
    g_diag.sSize      = v.frameSize;
    g_diag.sSkel      = v.skel;
    g_diag.sMap       = v.mapObj ? v.mapObj + 0x20 : 0;
    g_diag.sPoseMap   = src.map;
    g_diag.sMapBones  = v.mapBytes / 12u;
    g_diag.sPoseBones = static_cast<uint32_t>(src.totalBones);
    g_diag.sActor     = m.actor;
    g_diag.sOwner     = m.owner ? 1 : 0;
    g_diag.sSkelOk    = m.skel ? 1 : 0;
    g_diag.sReadable  = (checkJob(v) == Skip::Ready && probeFrame(v)) ? 1 : 0;
    g_diag.sampleState.store(2, std::memory_order_release);
}

// Everything before the original job. Its large locals are gone from the worker stack when the job runs.
__declspec(noinline) inline Skip prepare(const JobView& v, const ActorMatch& m, UndoList& undo) {
    PoseSrc src;
    Skip why = g_provider.pose(m.actor, src);
    if (why != Skip::Ready) return why;
    recordSample(v, m, src);
    // About half of the cloth jobs of a scene actor come from a motion-tree context whose owner PoseJob never
    // reported (log: owner=0 skel=1 map=same). Hair and 3D body hair are in those, so skipping them left the
    // hair in the idle pose. The skeleton is the actor's and planWrites() still demands the very bone table
    // PoseJob used, so the frame layout is the same: write them too.
    if (!m.skel) return Skip::OwnerOnly;
    if (!m.owner) count(g_diag.skelOnlyWritten);
    why = checkJob(v);
    if (why != Skip::Ready) return why;
    if (!planWrites(v, src, undo, why)) {
        count(g_diag.faults);
        return Skip::BadFrame;
    }
    return why;
}

inline void noteGap(float meters) {
    const int mm = static_cast<int>(std::fmin(meters, 1000.0f) * 1000.0f);
    g_diag.gapLastMm.store(mm, std::memory_order_relaxed);
    int cur = g_diag.gapMinMm.load(std::memory_order_relaxed);
    while ((cur < 0 || mm < cur) && !g_diag.gapMinMm.compare_exchange_weak(cur, mm)) {}
    cur = g_diag.gapMaxMm.load(std::memory_order_relaxed);
    while (mm > cur && !g_diag.gapMaxMm.compare_exchange_weak(cur, mm)) {}
}

// Runs instead of the job and must call `orig` exactly once on every path. The original is never inside a
// __try of ours: an engine exception stays an engine exception.
inline uint64_t onClothJob(uintptr_t job, OrigFn orig) {
    const int mode = g_mode.load(std::memory_order_relaxed);
    if (mode == kOff || job < 0x10000u || !g_provider.sceneActive || !g_provider.sceneActive() ||
        g_diag.faults.load(std::memory_order_relaxed) >= kMaxFaults) {
        return orig(job);
    }
    count(g_diag.calls);

    JobView v;
    if (!readJob(job, v)) {
        count(g_diag.faults);
        return orig(job);
    }
    const ActorMatch m = g_provider.match(v.owner, v.skel);
    if (m.actor < 0) {
        count(g_diag.other);
        return orig(job);
    }
    count(g_diag.matched);

    UndoList undo;
    undo.count = 0;
    const Skip why = prepare(v, m, undo);
    count(g_diag.skip[static_cast<int>(why)]);
    int written = 0;
    if (why == Skip::Ready) {
        g_diag.lastAuthored.store(undo.count, std::memory_order_relaxed);
        if (mode == kWrite) {
            written = applyWrites(v.frame, undo);
            if (written == undo.count) {
                count(g_diag.patched);
                g_diag.lastWrites.store(written, std::memory_order_relaxed);
            } else {
                // Undo a half-written pose now; the job then runs on the original frame.
                int changed = 0;
                restoreWrites(v.frame, undo, written, changed);
                written = 0;
                count(g_diag.faults);
            }
        }
    }

    const uint64_t ret = orig(job);

    if (written > 0) {
        int changed = 0;
        if (restoreWrites(v.frame, undo, written, changed)) {
            count(g_diag.restored);
            if (changed > 0) count(g_diag.changedByJob);
        } else {
            count(g_diag.faults);
        }
    }
    sampleCapsuleBones(v, m.headBone);
    float     gap = 0.0f;
    const int got = measureHeadGap(v, m.headBone, gap);
    if (got > 0) {
        count(g_diag.headCaps);
        noteGap(gap);
    } else if (got == 0) {
        count(g_diag.noHeadCap);
    } else {
        count(g_diag.faults);
    }
    return ret;
}

// ============================================================================
//  Stub: JobStubPage with a wrapper instead of the post-hook
// ============================================================================
static constexpr uint32_t kClothJobRva = 0x048B0590u;
static constexpr size_t   kClothJobLen = 17;
//   push r15; push r14; push r13; push r12; push rsi; push rdi; push rbp; push rbx; mov eax, 0x8438
static constexpr uint8_t  kClothJobOrig[kClothJobLen] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x56, 0x57, 0x55, 0x53,
    0xB8, 0x38, 0x84, 0x00, 0x00,
};

// The job takes one argument (RCX) and returns AL; its first instructions overwrite RDX, R8 and R9.
//   00: 48 83 EC 28           sub  rsp, 0x28
//   04: F0 FF 05 [inFlight]   lock inc dword ptr [inFlight]
//   0B: 48 8B 05 [activeHook] mov  rax, [activeHook]
//   12: 48 85 C0              test rax, rax
//   15: 74 15                 jz   +0x15 -> 2C
//   17: 48 8B 15 [tramp]      mov  rdx, [tramp]
//   1E: FF D0                 call rax                 ; hook(job, original)
//   20: F0 FF 0D [inFlight]   lock dec dword ptr [inFlight]
//   27: 48 83 C4 28           add  rsp, 0x28
//   2B: C3                    ret
//   2C: F0 FF 0D [inFlight]   lock dec dword ptr [inFlight]
//   33: 48 83 C4 28           add  rsp, 0x28
//   37: FF 25 [tramp]         jmp  [tramp]             ; RCX, RDX, R8, R9, XMM0-15 untouched on this path
inline void buildWrapStub(hooks::job_hook::JobStubPage* h, uint64_t magic, uintptr_t target, size_t patchLen,
                          uint64_t chainTarget) {
    using hooks::pose_hook::emitBytes;
    using hooks::pose_hook::emitRel32;
    hooks::job_hook::buildJobStub(h, magic, target, patchLen, chainTarget);  // header and trampoline
    std::memset(h->stub, 0xCC, sizeof(h->stub));
    uint8_t* p = h->stub;
    emitBytes(p, {0x48, 0x83, 0xEC, 0x28, 0xF0, 0xFF, 0x05}); emitRel32(p, &h->inFlight);
    emitBytes(p, {0x48, 0x8B, 0x05}); emitRel32(p, &h->activeHook);
    emitBytes(p, {0x48, 0x85, 0xC0, 0x74, 0x15});
    emitBytes(p, {0x48, 0x8B, 0x15}); emitRel32(p, &h->tramp);
    emitBytes(p, {0xFF, 0xD0, 0xF0, 0xFF, 0x0D}); emitRel32(p, &h->inFlight);
    emitBytes(p, {0x48, 0x83, 0xC4, 0x28, 0xC3});
    emitBytes(p, {0xF0, 0xFF, 0x0D}); emitRel32(p, &h->inFlight);
    emitBytes(p, {0x48, 0x83, 0xC4, 0x28, 0xFF, 0x25}); emitRel32(p, &h->tramp);

    // UNWIND_INFO: Version=1, PrologSize=4, ALLOC_SMALL 0x28 @4
    const uint8_t uw[12] = {0x01, 0x04, 0x01, 0x00, 0x04, 0x42};
    std::memcpy(h->unwind, uw, sizeof(uw));
    h->rf.EndAddress = static_cast<DWORD>(reinterpret_cast<uintptr_t>(p) - reinterpret_cast<uintptr_t>(h));
}

inline hooks::job_hook::Slot g_clothJob = {
    "__OSTIMGTA_CLOTHJOB_STUB_V1", 0x31424F4A48544C43ULL, kClothJobRva, kClothJobLen, kClothJobOrig, nullptr,
    &buildWrapStub
};

// `rva` comes from the address table. Returns false when the code at the address is not what we expect.
inline bool install(uintptr_t gameBase, uint32_t rva, int mode) {
    if (mode <= kOff || rva == 0 || !g_provider.match || !g_provider.pose) return false;
    g_clothJob.rva = rva;
    g_mode.store(mode, std::memory_order_relaxed);
    // The slot type is shared with the one-argument post-hooks; the wrapper stub passes the original as arg 2.
    if (hooks::job_hook::installSlot(g_clothJob, gameBase,
                                     reinterpret_cast<hooks::job_hook::JobCallback>(&onClothJob))) {
        return true;
    }
    g_mode.store(kOff, std::memory_order_relaxed);
    return false;
}

// Must run before the skeleton engine frees its state.
inline void shutdown(uintptr_t gameBase, bool processTerminating) {
    g_mode.store(kOff, std::memory_order_relaxed);
    hooks::job_hook::detachSlot(g_clothJob, gameBase, !processTerminating);
}

}  // namespace ostim::cloth

// ============================================================================
//  Glue to the skeleton engine (left out of the standalone tests)
// ============================================================================
#ifndef OSTIM_CLOTH_STANDALONE
#include "skeleton_engine.h"

#include <string>

namespace ostim::cloth {

inline const skel::ActivePoseState* liveState() {
    const auto* st = skel::g_liveState.load(std::memory_order_acquire);
    return (st && st->actorCount > 0) ? st : nullptr;
}
inline bool skelSceneActive() { return liveState() != nullptr; }

inline ActorMatch skelMatch(uintptr_t owner, uintptr_t skelObj) {
    ActorMatch m;
    const auto* st = liveState();
    if (!st) return m;
    const int n = std::min(st->actorCount, skel::kMaxActors);
    for (int i = 0; i < n; ++i) {
        const skel::ActorPoseSlot& a = st->actors[i];
        if (!a.active) continue;
        const skel::ActorFrameSync& fs = skel::g_frameSync[i];
        const bool sk = plausible(skelObj) && a.skelObj == skelObj;
        // The owner is only trusted while the frame sync still belongs to this actor's skeleton.
        const bool ow = plausible(owner) && fs.owner.load(std::memory_order_acquire) == owner &&
                        fs.skelObj.load(std::memory_order_relaxed) == a.skelObj;
        if (!sk && !ow) continue;
        m.actor    = i;
        m.skel     = sk;
        m.owner    = ow;
        m.headBone = a.headBoneIdx;
        return m;
    }
    return m;
}

// Copies the pose the actor's last PoseJob produced (one frame old) under the frame-sync seqlock.
inline Skip skelPose(int actor, PoseSrc& out) {
    if (actor < 0 || actor >= skel::kMaxActors) return Skip::NoPose;
    const skel::ActorFrameSync& fs = skel::g_frameSync[actor];
    for (int attempt = 0; attempt < 3; ++attempt) {
        const uint32_t s0 = fs.seq.load(std::memory_order_acquire);
        if ((s0 & 1u) != 0u) {
            YieldProcessor();
            continue;
        }
        out.map        = fs.map.load(std::memory_order_relaxed);
        out.totalBones = fs.totalBones;
        out.count      = 0;
        auto add = [&out](int16_t bone, const float* q, const float* t) {
            if (bone < 0 || out.count >= 99) return;
            BoneValue& b = out.bones[out.count++];
            b.bone = bone;
            b.hasQ = q != nullptr;
            b.hasT = t != nullptr;
            if (q) std::memcpy(b.q, q, sizeof(b.q));
            if (t) std::memcpy(b.t, t, sizeof(b.t));
        };
        const int bones = std::clamp(fs.boneCount, 0, skel::kMaxMappedBones);
        if (bones > 0) {
            add(fs.rootBoneIdx, fs.rootQ, fs.rootT);
            add(fs.spineRootBoneIdx, fs.spineRootQ, fs.spineRootT);
            add(fs.pelvisBoneIdx, nullptr, fs.pelvisT);
            for (int b = 0; b < bones; ++b) add(fs.boneIdx[b], fs.boneQ[b], nullptr);
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        if (fs.seq.load(std::memory_order_relaxed) != s0) continue;
        return (bones > 0 && out.map > 0x10000u) ? Skip::Ready : Skip::NoPose;
    }
    return Skip::Torn;
}

// Call once the pose hooks are in. Returns the mode that is really active.
inline int installForEngine(int wantedMode) {
    if (wantedMode <= kOff || !skel::isReady()) return kOff;
    // Struct offsets were only verified on the known build: never write anywhere else.
    const bool known = addr::g_resolution.decision == addr::Decision::KnownBuild;
    const int  mode  = known ? std::min(wantedMode, static_cast<int>(kWrite)) : static_cast<int>(kProbe);
    g_provider = {&skelSceneActive, &skelMatch, &skelPose};
    return install(skel::g_base, addr::g_resolution.forFeature(addr::kHairCloth, addr::ClothJob), mode) ? mode : kOff;
}

inline void logDiagnostics(void (*log)(const char*)) {
    const int mode = g_mode.load(std::memory_order_relaxed);
    if (mode == kOff) return;
    char buf[512];
    auto u = [](const std::atomic<uint32_t>& a) { return a.load(std::memory_order_relaxed); };
    int expected = 2;
    if (g_diag.sampleState.compare_exchange_strong(expected, 3, std::memory_order_acq_rel)) {
        std::snprintf(buf, sizeof(buf),
                      "HairCloth[first]: actor=%d frame=%016llX readable=%d size=%u owner=%d skel=%d(%llX) "
                      "map=%s bones=%u/%u",
                      g_diag.sActor, static_cast<unsigned long long>(g_diag.sFrame), g_diag.sReadable, g_diag.sSize,
                      g_diag.sOwner, g_diag.sSkelOk, static_cast<unsigned long long>(g_diag.sSkel),
                      g_diag.sMap == g_diag.sPoseMap ? "same" : "DIFFERENT", g_diag.sMapBones, g_diag.sPoseBones);
        log(buf);
    }
    expected = 2;
    if (g_diag.capState.compare_exchange_strong(expected, 3, std::memory_order_acq_rel)) {
        std::string ids;
        for (int i = 0; i < g_diag.capCount; ++i) ids += std::to_string(g_diag.capBones[i]) + " ";
        std::snprintf(buf, sizeof(buf), "HairCloth[capsules]: headBone=%d colliders=%d boneIds=[%s]",
                      g_diag.capHeadBone, g_diag.capColliders, ids.c_str());
        log(buf);
    }
    std::string skips;
    for (int i = 1; i < static_cast<int>(Skip::kCount); ++i) {
        if (const uint32_t n = u(g_diag.skip[i])) skips += std::string(kSkipName[i]) + "=" + std::to_string(n) + " ";
    }
    const uint32_t faults = u(g_diag.faults);
    std::snprintf(buf, sizeof(buf),
                  "HairCloth: mode=%d calls=%u otherPeds=%u matched=%u ready=%u patched=%u restored=%u jobWrote=%u "
                  "values=%d skip=[%s] faults=%u%s headGapMm=%d (%d..%d) headCaps=%u noHeadCap=%u skelOnlyWritten=%u otherMap=%u",
                  mode, u(g_diag.calls), u(g_diag.other), u(g_diag.matched), u(g_diag.skip[0]), u(g_diag.patched),
                  u(g_diag.restored), u(g_diag.changedByJob), g_diag.lastAuthored.load(std::memory_order_relaxed),
                  skips.c_str(), faults, faults >= kMaxFaults ? " DISABLED" : "",
                  g_diag.gapLastMm.load(std::memory_order_relaxed), g_diag.gapMinMm.exchange(-1),
                  g_diag.gapMaxMm.exchange(-1), u(g_diag.headCaps), u(g_diag.noHeadCap), u(g_diag.skelOnlyWritten), u(g_diag.otherMapWritten));
    log(buf);
}

}  // namespace ostim::cloth
#endif
