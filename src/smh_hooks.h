// src/smh_hooks.h — Strand hair (smh) fixes for scene actors (GTA VI 1.0.2.1).
//
// Strand roots are skinned from the same crSkeleton palette as the body, but in scenes the hair still came out
// wrong (pubic hair sinking under the skin, bald patch on the head). Two game-side causes, the same ones the
// third-party bbc-mods "intimacy" fixes:
//   1. smhGroomInstance::UpdateBBox (0x04EDDD90, groom, outBox, skel, lod, expand): the FP16 quantization box is
//      built from a few attach bones; posed roots outside it are clamped. We grow it to the actor's skeleton
//      bounds +-0.2 m and repack it with PackBBox (0x04EDE010, groom, min*, max*).
//   2. smhGroomInstance::BuildSimDispatch (0x051FC540, groom, outDispatch): clears out[0xE8] bit 0x02 (plain
//      skinned smh_pose instead of smh_sim), out[0xEA] bit 0x40 (sim state reset) and groom[0xAB] (collider
//      count; the body capsules come from the stale idle pose). On scene exit one EA reset per groom.
// Both are post-hooks through job_hook slots with a 3-argument stub that forwards the 5th stack argument.
#pragma once

#include "hook_stub.h"
#include "skeleton_engine.h"

#include <atomic>
#include <cmath>
#include <cstdint>

namespace ostim::smh {

static constexpr uint32_t kBBoxRva     = 0x04EDDD90u;
static constexpr uint32_t kPackBBoxRva = 0x04EDE010u;
static constexpr uint32_t kSimRva      = 0x051FC540u;

static constexpr uint8_t kBBoxOrig[17] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55,
                                          0x53, 0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00};
static constexpr uint8_t kSimOrig[14]  = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56,
                                          0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x60};

// 3-argument x64 post-hook: calls the original with all register args and the 5th stack arg, then
// hook(rcx, rdx, r8); returns the original's RAX.
//   push rbx; push rsi; push rdi; sub rsp,0x30            (prolog, 7 bytes)
//   mov rbx,rcx; mov rdi,rdx; mov [rsp+0x28],r8
//   mov rax,[rsp+0x70]; mov [rsp+0x20],rax                (5th arg: entry rsp+0x28 = rsp+0x48+0x28)
//   call [tramp]; mov rsi,rax
//   lock inc [inFlight]; mov rax,[activeHook]; test rax,rax; jz +13
//   mov rcx,rbx; mov rdx,rdi; mov r8,[rsp+0x28]; call rax
//   lock dec [inFlight]; mov rax,rsi; add rsp,0x30; pop rdi; pop rsi; pop rbx; ret
inline void build3ArgStub(hooks::job_hook::JobStubPage* h, uint64_t magic, uintptr_t target, size_t patchLen,
                          uint64_t chainTarget) {
    using namespace hooks;
    std::memset(h, 0, sizeof(*h));
    h->magic  = magic;
    h->target = target;
    std::memcpy(h->saved, reinterpret_cast<const void*>(target), patchLen);

    uint8_t* t = h->trampCode;
    if (chainTarget != 0) {
        pose_hook::emitBytes(t, {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00});
        std::memcpy(t, &chainTarget, 8);
    } else {
        std::memcpy(t, h->saved, patchLen);
        t += patchLen;
        pose_hook::emitBytes(t, {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00});
        const uint64_t resumeAddr = target + patchLen;
        std::memcpy(t, &resumeAddr, 8);
    }
    h->tramp = reinterpret_cast<uint64_t>(h->trampCode);

    uint8_t* p = h->stub;
    pose_hook::emitBytes(p, {0x53, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x30});
    pose_hook::emitBytes(p, {0x48, 0x89, 0xCB, 0x48, 0x89, 0xD7, 0x4C, 0x89, 0x44, 0x24, 0x28});
    pose_hook::emitBytes(p, {0x48, 0x8B, 0x44, 0x24, 0x70, 0x48, 0x89, 0x44, 0x24, 0x20});
    pose_hook::emitBytes(p, {0xFF, 0x15}); pose_hook::emitRel32(p, &h->tramp);
    pose_hook::emitBytes(p, {0x48, 0x89, 0xC6, 0xF0, 0xFF, 0x05}); pose_hook::emitRel32(p, &h->inFlight);
    pose_hook::emitBytes(p, {0x48, 0x8B, 0x05}); pose_hook::emitRel32(p, &h->activeHook);
    pose_hook::emitBytes(p, {0x48, 0x85, 0xC0, 0x74, 0x0D,
                             0x48, 0x89, 0xD9, 0x48, 0x89, 0xFA, 0x4C, 0x8B, 0x44, 0x24, 0x28, 0xFF, 0xD0});
    pose_hook::emitBytes(p, {0xF0, 0xFF, 0x0D}); pose_hook::emitRel32(p, &h->inFlight);
    pose_hook::emitBytes(p, {0x48, 0x89, 0xF0, 0x48, 0x83, 0xC4, 0x30, 0x5F, 0x5E, 0x5B, 0xC3});

    // UNWIND_INFO v1, prolog 7, 4 codes: [7] alloc small 0x30, [3] push rdi, [2] push rsi, [1] push rbx.
    const uint8_t uw[12] = {0x01, 0x07, 0x04, 0x00, 0x07, 0x52, 0x03, 0x70, 0x02, 0x60, 0x01, 0x30};
    std::memcpy(h->unwind, uw, sizeof(uw));

    const uintptr_t base = reinterpret_cast<uintptr_t>(h);
    h->rf.BeginAddress = static_cast<DWORD>(reinterpret_cast<uintptr_t>(h->stub) - base);
    h->rf.EndAddress   = static_cast<DWORD>(reinterpret_cast<uintptr_t>(p) - base);
    h->rf.UnwindData   = static_cast<DWORD>(reinterpret_cast<uintptr_t>(h->unwind) - base);
}

inline hooks::job_hook::Slot g_bboxSlot = {
    "__OSTIMGTA_SMHBBOX_STUB_V1", 0x31584F4242484D53ULL, kBBoxRva, sizeof(kBBoxOrig), kBBoxOrig, nullptr,
    &build3ArgStub
};
inline hooks::job_hook::Slot g_simSlot = {
    "__OSTIMGTA_SMHSIM_STUB_V1", 0x31204D4953484D53ULL, kSimRva, sizeof(kSimOrig), kSimOrig, nullptr,
    &build3ArgStub
};

inline std::atomic<bool> g_enabled{true};   // Ctrl+Shift+F10 A/B
inline std::atomic<bool> g_installed{false};

struct Diag {
    std::atomic<uint32_t> bboxCalls{0}, bboxActor{0}, bboxGrown{0}, simCalls{0}, simSuppressed{0}, simWasOn{0},
        colCleared{0}, exitResets{0}, faults{0};
};
inline Diag g_diag;

// Grooms seen on scene actors (by UpdateBBox), so BuildSimDispatch can tell them apart.
static constexpr int kMaxGrooms = 32;
inline std::atomic<uintptr_t> g_grooms[kMaxGrooms];

inline bool sceneActive() {
    const auto* st = skel::g_liveState.load(std::memory_order_acquire);
    return st && st->actorCount > 0;
}

inline bool isActorSkel(uintptr_t skelObj) {
    if (skelObj < 0x10000) return false;
    for (int i = 0; i < skel::kMaxActors; ++i) {
        if (skel::g_frameSync[i].skelObj.load(std::memory_order_relaxed) == skelObj) return true;
    }
    return false;
}

inline void trackGroom(uintptr_t g) {
    for (int i = 0; i < kMaxGrooms; ++i) {
        if (g_grooms[i].load(std::memory_order_relaxed) == g) return;
    }
    for (int i = 0; i < kMaxGrooms; ++i) {
        uintptr_t z = 0;
        if (g_grooms[i].compare_exchange_strong(z, g, std::memory_order_acq_rel)) return;
    }
}

inline int findGroom(uintptr_t g) {
    for (int i = 0; i < kMaxGrooms; ++i) {
        if (g_grooms[i].load(std::memory_order_relaxed) == g) return i;
    }
    return -1;
}

// Object-space bounds of the skeleton's posed bones. Pure C, SEH-guarded.
inline bool guardedSkelBounds(uintptr_t skel, float mn[3], float mx[3]) {
    __try {
        const uintptr_t buf = *reinterpret_cast<const uintptr_t*>(skel);
        const int part0  = *reinterpret_cast<const int*>(skel + 0x1D0);
        const int total  = *reinterpret_cast<const int*>(skel + 0x1D4);
        const int n      = *reinterpret_cast<const int*>(skel + 0x1D8);
        if (buf < 0x10000 || part0 <= 0 || n <= 0 || n > 2048) return false;
        const int count = std::min(std::min(part0, total), 640);
        const uintptr_t objBase   = buf + static_cast<size_t>(n) * 0x30 + 0x30;
        const uintptr_t remapBase = buf + static_cast<size_t>(n) * 0x60 + 0x30;
        bool any = false;
        for (int k = 0; k < 3; ++k) { mn[k] = 1e9f; mx[k] = -1e9f; }
        for (int b = 1; b < count; ++b) {
            const int16_t slot = *reinterpret_cast<const int16_t*>(remapBase + static_cast<size_t>(b) * 2);
            if (slot < 0 || slot >= n) continue;
            const float* t = reinterpret_cast<const float*>(objBase + static_cast<size_t>(slot) * 0x30 + 0x10);
            if (!(std::fabs(t[0]) < 10.0f && std::fabs(t[1]) < 10.0f && std::fabs(t[2]) < 10.0f)) continue;
            for (int k = 0; k < 3; ++k) {
                mn[k] = std::min(mn[k], t[k]);
                mx[k] = std::max(mx[k], t[k]);
            }
            any = true;
        }
        return any;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct alignas(16) Vec4 { float v[4]; };

inline bool guardedGrowBox(uintptr_t groom, uintptr_t outBox, const float mn[3], const float mx[3]) {
    __try {
        float* ob = reinterpret_cast<float*>(outBox);
        Vec4 lo{{std::min(ob[0], mn[0]), std::min(ob[1], mn[1]), std::min(ob[2], mn[2]), 0.0f}};
        Vec4 hi{{std::max(ob[4], mx[0]), std::max(ob[5], mx[1]), std::max(ob[6], mx[2]), 0.0f}};
        for (int k = 0; k < 3; ++k) {
            if (!std::isfinite(lo.v[k]) || !std::isfinite(hi.v[k]) || hi.v[k] <= lo.v[k] + 0.01f) return false;
        }
        using PackFn = void(__fastcall*)(uintptr_t, const float*, const float*);
        reinterpret_cast<PackFn>(skel::g_base + kPackBBoxRva)(groom, lo.v, hi.v);
        ob[0] = lo.v[0]; ob[1] = lo.v[1]; ob[2] = lo.v[2]; ob[3] = 0.0f;
        ob[4] = hi.v[0]; ob[5] = hi.v[1]; ob[6] = hi.v[2]; ob[7] = 0.0f;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline void onUpdateBBox(uintptr_t groom, uintptr_t outBox, uintptr_t skelPtr) {
    g_diag.bboxCalls.fetch_add(1u, std::memory_order_relaxed);
    if (!g_enabled.load(std::memory_order_relaxed) || !sceneActive()) return;
    if (groom < 0x10000 || outBox < 0x10000 || !isActorSkel(skelPtr)) return;
    if (g_diag.faults.load(std::memory_order_relaxed) >= 8u) return;
    g_diag.bboxActor.fetch_add(1u, std::memory_order_relaxed);
    trackGroom(groom);
    float mn[3], mx[3];
    if (!guardedSkelBounds(skelPtr, mn, mx)) return;
    for (int k = 0; k < 3; ++k) { mn[k] -= 0.20f; mx[k] += 0.20f; }
    if (guardedGrowBox(groom, outBox, mn, mx)) {
        g_diag.bboxGrown.fetch_add(1u, std::memory_order_relaxed);
    } else {
        g_diag.faults.fetch_add(1u, std::memory_order_relaxed);
    }
}

inline bool guardedSimPatch(uintptr_t groom, uintptr_t out, bool suppress, uint8_t* wasE8, uint8_t* wasAB) {
    __try {
        uint8_t* o = reinterpret_cast<uint8_t*>(out);
        if (suppress) {
            *wasE8 = o[0xE8];
            o[0xE8] = static_cast<uint8_t>(o[0xE8] & ~0x02u);
            o[0xEA] = static_cast<uint8_t>(o[0xEA] & ~0x40u);
            uint8_t* ab = reinterpret_cast<uint8_t*>(groom + 0xAB);
            *wasAB = *ab;
            if (*ab != 0) *ab = 0;
        } else {
            o[0xEA] = static_cast<uint8_t>(o[0xEA] & ~0x40u);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline void onBuildSimDispatch(uintptr_t groom, uintptr_t out, uintptr_t) {
    g_diag.simCalls.fetch_add(1u, std::memory_order_relaxed);
    if (groom < 0x10000 || out < 0x10000) return;
    const int gi = findGroom(groom);
    if (gi < 0) return;
    if (g_diag.faults.load(std::memory_order_relaxed) >= 8u) return;
    const bool suppress = g_enabled.load(std::memory_order_relaxed) && sceneActive();
    uint8_t e8 = 0, ab = 0;
    if (!guardedSimPatch(groom, out, suppress, &e8, &ab)) {
        g_diag.faults.fetch_add(1u, std::memory_order_relaxed);
        return;
    }
    if (suppress) {
        g_diag.simSuppressed.fetch_add(1u, std::memory_order_relaxed);
        if (e8 & 0x02u) g_diag.simWasOn.fetch_add(1u, std::memory_order_relaxed);
        if (ab) g_diag.colCleared.fetch_add(1u, std::memory_order_relaxed);
    } else {
        // One sim-state reset after the scene (or after switching the fix off), then forget the groom.
        g_grooms[gi].store(0, std::memory_order_relaxed);
        g_diag.exitResets.fetch_add(1u, std::memory_order_relaxed);
    }
}

inline bool install(uintptr_t gameBase) {
    if (!gameBase || addr::g_resolution.decision != addr::Decision::KnownBuild) return false;
    const bool a = hooks::job_hook::installSlot(g_bboxSlot, gameBase,
                                                reinterpret_cast<hooks::job_hook::JobCallback>(&onUpdateBBox));
    const bool b = hooks::job_hook::installSlot(g_simSlot, gameBase,
                                                reinterpret_cast<hooks::job_hook::JobCallback>(&onBuildSimDispatch));
    g_installed.store(a || b, std::memory_order_relaxed);
    return a && b;
}

inline void shutdown(uintptr_t gameBase, bool processTerminating) {
    hooks::job_hook::detachSlot(g_bboxSlot, gameBase, !processTerminating);
    hooks::job_hook::detachSlot(g_simSlot, gameBase, !processTerminating);
}

inline void logDiagnostics(void (*log)(const char*)) {
    char buf[320];
    auto u = [](const std::atomic<uint32_t>& a) { return a.load(std::memory_order_relaxed); };
    std::snprintf(buf, sizeof(buf),
                  "SmhFix: on=%d installed=%d bbox calls=%u actor=%u grown=%u | sim calls=%u suppressed=%u wasOn=%u "
                  "colCleared=%u exitResets=%u faults=%u",
                  g_enabled.load() ? 1 : 0, g_installed.load() ? 1 : 0, u(g_diag.bboxCalls), u(g_diag.bboxActor),
                  u(g_diag.bboxGrown), u(g_diag.simCalls), u(g_diag.simSuppressed), u(g_diag.simWasOn),
                  u(g_diag.colCleared), u(g_diag.exitResets), u(g_diag.faults));
    log(buf);
}

}  // namespace ostim::smh
