// src/hair_floor_collider.h — Multi-actor strand-hair floor collider injection for GTA VI (1.0.2.1).
//
// Hooks CollectHairColliders (RVA 0x0518B610) via job_hook::g_hairCollectJob (post-hook) and inserts
// a synthetic 30 m radius sphere collider (packed shape type 2, {30, 30, 0}) at index 0 of the engine's
// HairCollider vector at HairComponent + 0xC0 so GPU strand-hair simulation (smh_sim) rests cleanly on
// floors and furniture surfaces instead of falling through them.
//
// Verified format (game_scarlett_master.exe 1.0.2.1):
//   - HairComponent + 0x08 -> owner ptr; *(uintptr_t*)owner == CPed*
//   - HairComponent + 0xC0 -> ColliderVec { int32_t capacity; int32_t count; Collider* data; } (16 bytes)
//   - Collider stride: 0x54 bytes (0x04DB6760; first 0x50 bytes uploaded to GPU in 0x003B0180)
//   - Collider::pos (+0x10) & prevPos (+0x40) are in UNSCALED PED OBJECT SPACE (relative to CPed + 0x40;
//     0x05090430 writes bone object-space [pos, rot], 0x04DB6760 copies verbatim, 0x0092FC90 scales by S_ent)
//   - Packed shape type = typeBits & 0x3F (0x04DB6950 remaps 0->2, 1->2, 15->16, 18->20)
//   - Priority sort: descending by low byte of +0x50 (highest priority first)
#pragma once
#include "diag_switch.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace ostim::hair {

// One packed collider, 0x54 bytes (built by 0x04DB6760; the first 0x50 go to the GPU).
#pragma pack(push, 1)
struct Collider {
    float    shape[3];    // +0x00 type 2: radius A, radius B, half height (a sphere is {r, r, 0})
    uint32_t typeBits;    // +0x0C low 6 bits: packed shape type
    float    pos[3];      // +0x10 current position, world
    uint32_t layers;      // +0x1C collision layer mask
    float    rot[4];      // +0x20 current rotation quat (xyzw)
    float    prevRot[4];  // +0x30 previous rotation quat
    float    prevPos[3];  // +0x40 previous position, world
    uint32_t flags;       // +0x4C friction and flags
    uint32_t priority;    // +0x50 low byte: sort key, highest first
};
#pragma pack(pop)
static_assert(sizeof(Collider) == 0x54, "HairCollider stride must be 0x54 bytes");

// The engine's collider vector at HairComponent + 0xC0.
struct ColliderVec {
    int32_t   capacity;
    int32_t   count;
    Collider* data;
};
static_assert(sizeof(ColliderVec) == 16, "ColliderVec must be 16 bytes (cap, count, pointer)");

static constexpr uint32_t kShapeMask    = 0x3Fu;
static constexpr uint32_t kShapeCapsule = 2u;
// A 30 m radius sphere whose top touches the surface: 4 mm drop at 0.5 m from the contact point.
static constexpr float    kFloorRadius  = 30.0f;
static constexpr int      kMaxActors    = 8;

struct Floor {
    float point[3]  = {0.0f, 0.0f, 0.0f};
    float normal[3] = {0.0f, 0.0f, 1.0f};
};

enum class Result : int {
    Added         = 0,
    NoColliders   = 1,
    BadVector     = 2,
    NoTemplate    = 3,
    NotWorldSpace = 4,
    BadNormal     = 5,
};

inline Result addFloor(ColliderVec& v,
                       const Floor& f,
                       float floorRadius = kFloorRadius,
                       float outTmplPos[3] = nullptr) {
    if (v.count == 0) return Result::NoColliders;
    if (!v.data || v.count < 0 || v.count > 512 || v.capacity < v.count || v.capacity > 4096) {
        return Result::BadVector;
    }

    const float nx = f.normal[0];
    const float ny = f.normal[1];
    const float nz = f.normal[2];
    const float nLenSq = nx * nx + ny * ny + nz * nz;
    if (!(nLenSq > 1e-6f) || !std::isfinite(nLenSq)) {
        return Result::BadNormal;
    }
    if (!(floorRadius > 1.0f) || !std::isfinite(floorRadius)) {
        floorRadius = kFloorRadius;
    }
    const float invLen = 1.0f / std::sqrt(nLenSq);
    const float unitNormal[3] = {nx * invLen, ny * invLen, nz * invLen};

    // Copy an engine-authored body capsule so layers, friction and unknown bits stay authentic.
    const Collider* tmpl = nullptr;
    for (int i = 0; i < v.count; ++i) {
        if ((v.data[i].typeBits & kShapeMask) == kShapeCapsule) {
            tmpl = &v.data[i];
            break;
        }
    }
    if (!tmpl) return Result::NoTemplate;

    if (outTmplPos) {
        outTmplPos[0] = tmpl->pos[0];
        outTmplPos[1] = tmpl->pos[1];
        outTmplPos[2] = tmpl->pos[2];
    }

    for (int k = 0; k < 3; ++k) {
        // Written so NaN fails too.
        if (!(std::fabs(tmpl->pos[k] - f.point[k]) < 4.0f)) {
            return Result::NotWorldSpace;
        }
    }

    Collider c = *tmpl;
    c.shape[0] = floorRadius;
    c.shape[1] = floorRadius;
    c.shape[2] = 0.0f;
    for (int k = 0; k < 3; ++k) {
        c.pos[k] = c.prevPos[k] = f.point[k] - unitNormal[k] * floorRadius;
    }
    for (int k = 0; k < 4; ++k) {
        c.rot[k] = c.prevRot[k] = (k == 3) ? 1.0f : 0.0f;
    }
    // Highest priority at index 0 so GPU-side collider caps cannot evict the floor.
    c.priority = v.data[0].priority;

    // Never grow the engine's buffer. When full, evict the last (lowest priority) collider.
    const int keep = (v.count < v.capacity) ? v.count : (v.count - 1);
    if (keep > 0) {
        std::memmove(v.data + 1, v.data, static_cast<size_t>(keep) * sizeof(Collider));
    }
    v.data[0] = c;
    v.count   = keep + 1;
    return Result::Added;
}

// Transforms a world-space Floor plane into unscaled ped object space using CPed's Mat34V at cped + 0x40.
// GTA VI Mat34V layout (verified in 0x0092F2C0 / 0x003B0732):
//   m[0..2]  = row0 (local X axis in world space), m[4..6] = row1, m[8..10] = row2
//   m[7], m[11] = uniform entity body scale delta (S = 1.0f + m[7])
//   m[12..14] = sector-local (x_sub, y_sub, z_world); m[15] packs int16_t {secX, secY} (* 32.0f -> world XY)
inline bool worldFloorToPedObjectSpace(const float m[16],
                                       const Floor& worldFloor,
                                       Floor& outObjFloor,
                                       float& outObjRadius) {
    const float r0LenSq = m[0] * m[0] + m[1] * m[1] + m[2] * m[2];
    const float r1LenSq = m[4] * m[4] + m[5] * m[5] + m[6] * m[6];
    const float r2LenSq = m[8] * m[8] + m[9] * m[9] + m[10] * m[10];
    if (!std::isfinite(r0LenSq + r1LenSq + r2LenSq + m[12] + m[13] + m[14]) ||
        r0LenSq < 0.5f || r0LenSq > 2.0f ||
        r1LenSq < 0.5f || r1LenSq > 2.0f ||
        r2LenSq < 0.5f || r2LenSq > 2.0f) {
        return false;
    }

    int16_t sec[2] = {0, 0};
    std::memcpy(sec, &m[15], sizeof(sec));
    const float entPos[3] = {
        m[12] + static_cast<float>(sec[0]) * 32.0f,
        m[13] + static_cast<float>(sec[1]) * 32.0f,
        m[14],
    };

    float S = 1.0f;
    if (std::isfinite(m[7]) && std::isfinite(m[11]) &&
        std::fabs(m[7]) <= 0.30f && std::fabs(m[7] - m[11]) < 1e-3f) {
        S = 1.0f + m[7];
        if (S < 0.70f || S > 1.30f) S = 1.0f;
    }
    const float invS = 1.0f / S;

    const float d[3] = {
        worldFloor.point[0] - entPos[0],
        worldFloor.point[1] - entPos[1],
        worldFloor.point[2] - entPos[2],
    };
    outObjFloor.point[0]  = (d[0] * m[0] + d[1] * m[1] + d[2] * m[2]) * invS;
    outObjFloor.point[1]  = (d[0] * m[4] + d[1] * m[5] + d[2] * m[6]) * invS;
    outObjFloor.point[2]  = (d[0] * m[8] + d[1] * m[9] + d[2] * m[10]) * invS;

    outObjFloor.normal[0] = worldFloor.normal[0] * m[0] + worldFloor.normal[1] * m[1] + worldFloor.normal[2] * m[2];
    outObjFloor.normal[1] = worldFloor.normal[0] * m[4] + worldFloor.normal[1] * m[5] + worldFloor.normal[2] * m[6];
    outObjFloor.normal[2] = worldFloor.normal[0] * m[8] + worldFloor.normal[1] * m[9] + worldFloor.normal[2] * m[10];

    outObjRadius = kFloorRadius * invS;
    return std::isfinite(outObjFloor.point[0] + outObjFloor.point[1] + outObjFloor.point[2] +
                         outObjFloor.normal[0] + outObjFloor.normal[1] + outObjFloor.normal[2]);
}

// ============================================================================
//  Lock-Free Seqlock Multi-Actor Floor Target Buffer (Script -> Hair Workers)
// ============================================================================
struct ActorFloor {
    uintptr_t cped = 0;
    Floor     floor{};
};

struct alignas(64) FloorTargets {
    std::atomic<int>      activeCount{0};  // Checked with relaxed load at hook entry (zero idle overhead!)
    std::atomic<uint32_t> seq{0};
    int                   count = 0;
    ActorFloor            items[kMaxActors]{};

    void publish(const ActorFloor* src, int n) {
        if (!src || n <= 0) {
            n = 0;
        } else if (n > kMaxActors) {
            n = kMaxActors;
        }
        if (n == 0) {
            activeCount.store(0, std::memory_order_relaxed);
        }
        const uint32_t s = seq.load(std::memory_order_relaxed);
        seq.store(s + 1u, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        count = n;
        for (int i = 0; i < n; ++i) {
            items[i] = src[i];
        }
        for (int i = n; i < kMaxActors; ++i) {
            items[i] = ActorFloor{};
        }
        seq.store(s + 2u, std::memory_order_release);
        activeCount.store(n, std::memory_order_release);
    }

    void clear() {
        publish(nullptr, 0);
    }

    bool read(ActorFloor out[kMaxActors], int& outCount) const {
        for (int attempt = 0; attempt < 4; ++attempt) {
            const uint32_t s0 = seq.load(std::memory_order_acquire);
            if ((s0 & 1u) != 0u) continue;
            const int n       = count;
            const int clamped = (n < 0) ? 0 : ((n > kMaxActors) ? kMaxActors : n);
            for (int i = 0; i < clamped; ++i) {
                out[i] = items[i];
            }
            std::atomic_thread_fence(std::memory_order_acquire);
            if (seq.load(std::memory_order_relaxed) == s0) {
                outCount = clamped;
                return true;
            }
        }
        outCount = 0;
        return false;
    }
};

struct Diagnostics {
    std::atomic<uint32_t> calls{0};
    std::atomic<uint32_t> matched{0};
    std::atomic<uint32_t> added{0};
    std::atomic<uint32_t> faults{0};
    std::atomic<uint32_t> bodyDropped{0};
    std::atomic<int>      lastResult{-1};
    std::atomic<int>      lastCount{0};
    std::atomic<int>      lastSpaceMode{0};  // 1=world, 2=ped object space
    std::atomic<int>      tmplCaptured{0};   // 0=none, 1=writing, 2=ready
    float                 firstTmplPos[3] = {0.0f, 0.0f, 0.0f};

    void reset() {
        calls.store(0u, std::memory_order_relaxed);
        matched.store(0u, std::memory_order_relaxed);
        added.store(0u, std::memory_order_relaxed);
        faults.store(0u, std::memory_order_relaxed);
        lastResult.store(-1, std::memory_order_relaxed);
        lastCount.store(0, std::memory_order_relaxed);
        lastSpaceMode.store(0, std::memory_order_relaxed);
        tmplCaptured.store(0, std::memory_order_relaxed);
        firstTmplPos[0] = firstTmplPos[1] = firstTmplPos[2] = 0.0f;
    }
};

inline FloorTargets g_targets;
inline std::atomic<bool> g_dropBodyColliders{false};  // tested: no effect on strand hair
inline std::atomic<void (*)(uintptr_t)> g_postCollectHook{nullptr};
inline Diagnostics  g_diag;

inline void publishTargets(const ActorFloor* items, int count) {
    g_targets.publish(items, count);
}

inline void clearTargets() {
    g_targets.clear();
}

inline bool readTargets(ActorFloor out[kMaxActors], int& outCount) {
    return g_targets.read(out, outCount);
}

// ============================================================================
//  Pure-C SEH Helper & Post-Hook Callback (NO C++ destructors inside __try!)
// ============================================================================
inline bool guardedApplyFloor(uintptr_t comp,
                              const ActorFloor* targets,
                              int count,
                              int* outMatched,
                              int* outResult,
                              int* outCount,
                              int* outSpaceMode = nullptr,
                              float outTmplPos[3] = nullptr,
                              int* outHasTmplPos = nullptr) {
    if (outMatched)    *outMatched    = 0;
    if (outResult)     *outResult     = -1;
    if (outCount)      *outCount      = 0;
    if (outSpaceMode)  *outSpaceMode  = 0;
    if (outHasTmplPos) *outHasTmplPos = 0;
    if (comp <= 0x10000 || !targets || count <= 0) return true;

    __try {
        const uintptr_t owner = *reinterpret_cast<const uintptr_t*>(comp + 0x08);
        if (owner <= 0x10000) return true;
        const uintptr_t cped = *reinterpret_cast<const uintptr_t*>(owner);
        if (cped <= 0x10000) return true;

        for (int i = 0; i < count; ++i) {
            if (targets[i].cped != 0 && targets[i].cped == cped) {
                if (outMatched) *outMatched = 1;
                auto& vec = *reinterpret_cast<ColliderVec*>(comp + 0xC0);

                float tmplPos[3] = {0.0f, 0.0f, 0.0f};
                Result r = addFloor(vec, targets[i].floor, kFloorRadius, outTmplPos ? tmplPos : nullptr);
                int spaceMode = (r == Result::Added) ? 1 : 0;

                if (outTmplPos && outHasTmplPos && r != Result::NoColliders &&
                    r != Result::BadVector && r != Result::NoTemplate && r != Result::BadNormal) {
                    outTmplPos[0]  = tmplPos[0];
                    outTmplPos[1]  = tmplPos[1];
                    outTmplPos[2]  = tmplPos[2];
                    *outHasTmplPos = 1;
                }

                // GTA VI 1.0.2.1 stores HairCollider::pos in UNSCALED PED OBJECT SPACE (0x05090430 -> 0x04DB6760).
                // When world-space direct check returns NotWorldSpace, transform world Floor via CPed + 0x40!
                if (r == Result::NotWorldSpace) {
                    float m[16];
                    std::memcpy(m, reinterpret_cast<const void*>(cped + 0x40), sizeof(m));
                    Floor objFloor{};
                    float objRadius = kFloorRadius;
                    if (worldFloorToPedObjectSpace(m, targets[i].floor, objFloor, objRadius)) {
                        r = addFloor(vec, objFloor, objRadius, nullptr);
                        if (r == Result::Added) spaceMode = 2;
                    }
                }

                // Body capsules are built from the motion-tree frame, i.e. the game's idle pose, not the scene
                // pose: in a scene they cut into the strand hair (pubic hair sinking, bald patch on the head).
                // Keep only our floor sphere at index 0.
                if (g_dropBodyColliders.load(std::memory_order_relaxed)) {
                    vec.count = (r == Result::Added) ? 1 : 0;
                    g_diag.bodyDropped.fetch_add(1u, std::memory_order_relaxed);
                }
                if (outResult)    *outResult    = static_cast<int>(r);
                if (outCount)     *outCount     = vec.count;
                if (outSpaceMode) *outSpaceMode = spaceMode;
                return true;
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ============================================================================
//  Collider recorder (debug, poseRecord): snapshots every hair component's colliders of one ped together with
//  that ped's skeleton object-space bone transforms, read in the same hook call.
// ============================================================================
struct ColRec {
    static constexpr int kMaxComps = 4, kMaxCols = 40, kMaxBones = 64;
    std::atomic<uintptr_t> cped{0};      // 0 = off
    uintptr_t              skelBuf = 0;  // set together with cped by the script thread
    int                    nSlots  = 0;  // posed slot count of that skeleton
    int                    boneCount = 0;
    int16_t                boneSlot[kMaxBones] = {};
    // snapshot (seqlock)
    std::atomic<uint32_t>  seq{0};
    uint32_t               frame = 0;
    int                    comps = 0;
    uintptr_t              compId[kMaxComps] = {};
    int                    colCount[kMaxComps] = {};
    Collider               cols[kMaxComps][kMaxCols];
    float                  bones[kMaxBones][8];
};
inline ColRec g_colRec;

inline void guardedRecordColliders(uintptr_t comp) {
    ColRec& r = g_colRec;
    const uintptr_t want = r.cped.load(std::memory_order_acquire);
    if (want == 0 || comp <= 0x10000) return;
    __try {
        const uintptr_t owner = *reinterpret_cast<const uintptr_t*>(comp + 0x08);
        if (owner <= 0x10000 || *reinterpret_cast<const uintptr_t*>(owner) != want) return;
        const auto& vec = *reinterpret_cast<const ColliderVec*>(comp + 0xC0);
        if (!vec.data || vec.count < 0 || vec.count > 512) return;
        const uint32_t s = r.seq.load(std::memory_order_relaxed);
        r.seq.store(s + 1u, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        int ci = -1;
        for (int i = 0; i < r.comps; ++i) if (r.compId[i] == comp) ci = i;
        if (ci < 0 && r.comps < ColRec::kMaxComps) { ci = r.comps++; r.compId[ci] = comp; }
        if (ci >= 0) {
            const int n = vec.count < ColRec::kMaxCols ? vec.count : ColRec::kMaxCols;
            std::memcpy(r.cols[ci], vec.data, static_cast<size_t>(n) * sizeof(Collider));
            r.colCount[ci] = vec.count;
            if (r.skelBuf > 0x10000) {
                for (int b = 0; b < r.boneCount; ++b) {
                    const int sl = r.boneSlot[b];
                    if (sl < 0 || sl >= r.nSlots) continue;
                    std::memcpy(r.bones[b], reinterpret_cast<const void*>(r.skelBuf + static_cast<size_t>(r.nSlots + 1 + sl) * 48), 32);
                }
            }
            ++r.frame;
        }
        r.seq.store(s + 2u, std::memory_order_release);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        r.cped.store(0, std::memory_order_relaxed);
        r.seq.fetch_add(1u, std::memory_order_relaxed);  // leave it odd: readers give up
    }
}

inline void onAfterHairCollect(uintptr_t comp) {
    guardedRecordColliders(comp);
    if (g_targets.activeCount.load(std::memory_order_relaxed) > 0 && !diag::off(diag::kHair) &&
        g_diag.faults.load(std::memory_order_relaxed) < 4u) {
        g_diag.calls.fetch_add(1u, std::memory_order_relaxed);
        ActorFloor snap[kMaxActors];
        int count = 0;
        if (readTargets(snap, count) && count > 0) {
            const bool wantTmpl = (g_diag.tmplCaptured.load(std::memory_order_relaxed) == 0);
            float tmplPos[3] = {0.0f, 0.0f, 0.0f};
            int hasTmpl   = 0;
            int matched   = 0;
            int res       = -1;
            int vecCnt    = 0;
            int spaceMode = 0;
            if (!guardedApplyFloor(comp, snap, count, &matched, &res, &vecCnt, &spaceMode,
                                   wantTmpl ? tmplPos : nullptr, wantTmpl ? &hasTmpl : nullptr)) {
                g_diag.faults.fetch_add(1u, std::memory_order_relaxed);
            } else if (matched) {
                g_diag.matched.fetch_add(1u, std::memory_order_relaxed);
                g_diag.lastResult.store(res, std::memory_order_relaxed);
                g_diag.lastCount.store(vecCnt, std::memory_order_relaxed);
                if (spaceMode != 0) {
                    g_diag.lastSpaceMode.store(spaceMode, std::memory_order_relaxed);
                }
                if (res == static_cast<int>(Result::Added)) {
                    g_diag.added.fetch_add(1u, std::memory_order_relaxed);
                }
                if (wantTmpl && hasTmpl) {
                    int exp = 0;
                    if (g_diag.tmplCaptured.compare_exchange_strong(exp, 1, std::memory_order_acq_rel)) {
                        g_diag.firstTmplPos[0] = tmplPos[0];
                        g_diag.firstTmplPos[1] = tmplPos[1];
                        g_diag.firstTmplPos[2] = tmplPos[2];
                        g_diag.tmplCaptured.store(2, std::memory_order_release);
                    }
                }
            }
        }
    }
    if (auto* postCb = g_postCollectHook.load(std::memory_order_acquire)) {
        postCb(comp);
    }
}

}  // namespace ostim::hair
