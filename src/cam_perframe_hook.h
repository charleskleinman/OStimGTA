// src/cam_perframe_hook.h — Per-Render-Frame Camera Hook (80+ FPS) for OStimGTA (GTA VI 1.0.2.1).
//
// Why this exists:
//   ViceHook 0.9.1 wakes script fibers (WAIT(0)) on game script thread 6 at ~11-16 Hz with
//   40-170 ms gaps, causing any script-driven camera (FreeCam & CinematicCam) to stutter.
//   This module installs a reload-safe pre-hook on camManager::Update (RVA 0x00A81940) that
//   runs once per render frame (every frame, 60-240+ FPS) on the main camera thread, evaluates
//   FreeCam or CinematicCam/POV with exact QPC dt and live 80-FPS skeleton poses, and writes
//   the orthonormal matrix, 32m-sector packed position, and FOV straight into the active
//   camScriptedCamera object right before GTA VI builds the rendered frame.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "cinematic_cam.h"
#include "hook_stub.h"
#include "skeleton_engine.h"

namespace ostim::cam_hook {

// Verified GTA VI 1.0.2.1 (Xbox Series / VODKA) RVAs:
//   camManager::Update()             @ 0x00A81940 (14-byte clean non-RIP prologue)
//   camManager::ResolveCamHandle(id) @ 0x05855030 (jmp 0x1B3A9E0 -> camBaseCamera*)
static constexpr uint32_t kCamUpdateRva        = 0x00A81940u;
static constexpr size_t   kCamUpdateLen        = 14;
static constexpr uint8_t  kCamUpdateOrig[14]   = {
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53,
    0x48, 0x81, 0xEC, 0x00, 0x01, 0x00, 0x00
};
static constexpr uint32_t kResolveCamHandleRva = 0x05855030u;

enum class HookCamMode : uint8_t {
    Off               = 0,
    CinematicDirector = 1,
    CinematicPOV      = 2,
    FreeCam           = 3,
};

struct PerFrameActorSlot {
    int8_t                    skelSlotIdx = -1;
    cine_math::ActorPoseBrief fallback{};
};

// Seqlock-protected snapshot published by scriptMain (11-16 Hz) and consumed by camManager::Update (80+ FPS).
struct CamHookSnapshot {
    std::atomic<uint32_t> seq{0};

    HookCamMode mode      = HookCamMode::Off;
    int         camHandle = -1;

    // ---- Cinematic Director / First-Person POV ----
    cine_math::ShotSpec currentShot{};
    double              shotStartQpcSec  = 0.0;
    uint32_t            shotSerial       = 0;
    bool                shotHardCut      = true;
    int                 povActorIdx      = 0;
    float               povFovDeg        = 68.0f;
    float               fovOffsetDeg     = 0.0f;
    float               distMult         = 1.0f;
    float               handheldStrength = 0.70f;
    float               wallMaxDist      = 1e6f;  // max distance from focusPos allowed by LOS wall probe
    bool                cineAllowLook    = true;
    cine_math::Vec3     sceneCenter{};
    float               sceneHeadingRad  = 0.0f;
    int                 actorCount       = 0;
    bool                isOral           = false;
    bool                isKiss           = false;
    bool                anyClimax        = false;
    bool                anyAfterglow     = false;
    int                 climaxActorIdx   = -1;
    float               climaxProgress01 = 0.0f;
    float               normSpeed01      = 0.35f;
    PerFrameActorSlot   actors[8]{};

    // ---- FreeCam (FreeFly / Orbit) ----
    uint32_t        fcInitSerial    = 0;
    bool            fcOrbit         = true;
    float           fcSpeed         = 3.0f;
    float           fcFov           = 55.0f;
    cine_math::Vec3 fcSceneCenter{};
    bool            fcAllowLook     = true;
    bool            fcAllowMove     = true;
    bool            fcAllowArrow    = true;
    bool            fcAllowQE       = true;
    cine_math::Vec3 fcInitPos{};
    float           fcInitYawRad    = 0.0f;
    float           fcInitPitchRad  = 0.0f;
    float           fcInitRollRad   = 0.0f;
    float           fcInitOrbAz     = 0.0f;
    float           fcInitOrbElev   = 0.14f;
    float           fcInitOrbRad    = 2.35f;
    float           fcOrbitPivotZ   = 0.85f;
};

struct CamHookState {
    uintptr_t               gameBase{0};
    std::atomic<bool>       installed{false};
    std::atomic<uint32_t>   calls{0};
    std::atomic<uint32_t>   writes{0};
    std::atomic<uint32_t>   faults{0};

    // Pending wheel/FOV/Roll impulses from scriptMain -> per-frame hook
    std::atomic<int>        fcWheelDelta{0};
    std::atomic<int>        fcFovDeltaCenti{0};   // degrees * 100
    std::atomic<int>        fcRollDeltaCenti{0};  // degrees * 100
    std::atomic<bool>       fcRollReset{false};

    // Fallback look deltas from scriptMain (nat::getGameplayCamRot(2)) in micro-radians.
    // Automatically takes over when Raw Input IAT hooks do not deliver mouse deltas
    // (e.g. another mod's IAT bypasses like vi-emotes-pose, or gamepad right stick).
    std::atomic<int32_t>    fbLookYawMicro{0};
    std::atomic<int32_t>    fbLookPitchMicro{0};
    std::atomic<uint32_t>   fbLookUses{0};

    // Latest FreeCam pose written back to scriptMain for setFocusPosAndVel / UI
    std::atomic<float>      fcOutPosX{0.0f};
    std::atomic<float>      fcOutPosY{0.0f};
    std::atomic<float>      fcOutPosZ{0.0f};
    std::atomic<float>      fcOutYaw{0.0f};
    std::atomic<float>      fcOutPitch{0.0f};
    std::atomic<float>      fcOutRoll{0.0f};
    std::atomic<float>      fcOutFov{55.0f};
    std::atomic<uint32_t>   fcOutSerial{0};
    std::atomic<bool>       fcOutValid{false};

    CamHookSnapshot         snap{};

    // Hook-thread-only integration state (never touched outside camManager::Update)
    double                  lastQpcSec       = 0.0;
    double                  totalTimeSec     = 0.0;
    HookCamMode             lastMode         = HookCamMode::Off;
    uint32_t                lastShotSerial   = 0;
    int                     lastPovActorIdx  = -1;
    cine_math::CameraPose   cineCurPose{};
    bool                    cinePoseInit     = false;
    cine_math::ActorPoseBrief povSmoothActor{};
    bool                    povHeadInit      = false;
    float                   povGlanceYaw     = 0.0f;
    float                   povGlancePitch   = 0.0f;
    float                   povGlanceYawCur  = 0.0f;
    float                   povGlancePitCur  = 0.0f;
    float                   wallDistSmooth   = 100.0f;

    uint32_t                lastFcSerial     = 0;
    bool                    fcStateInit      = false;
    bool                    fcCurOrbit       = true;
    cine_math::Vec3         fcPos{};
    float                   fcYawRad         = 0.0f;
    float                   fcPitchRad       = 0.0f;
    float                   fcRollRad        = 0.0f;
    float                   fcFovCur         = 55.0f;
    float                   fcOrbAz          = 0.0f;
    float                   fcOrbAzTgt       = 0.0f;
    float                   fcOrbElev        = 0.14f;
    float                   fcOrbElevTgt     = 0.14f;
    float                   fcOrbRad         = 2.35f;
    float                   fcOrbRadTgt      = 2.35f;
};

inline CamHookState g_camHook{};

inline hooks::job_hook::Slot g_camSlot = {
    "__OSTIMGTA_CAMUPD_STUB_V1",
    0x314450554D41434FULL,  // "OCAMUPD1"
    kCamUpdateRva,
    kCamUpdateLen,
    kCamUpdateOrig,
    nullptr,
    nullptr
};

// Custom 0-arg PRE-hook stub builder for camManager::Update():
//   sub rsp, 0x28
//   lock inc [inFlight]
//   mov rax, [activeHook]; test rax, rax; jz +2; call rax
//   lock dec [inFlight]
//   add rsp, 0x28
//   jmp [tramp]
inline void buildCamPreStub(hooks::job_hook::JobStubPage* h,
                            uint64_t magic,
                            uintptr_t target,
                            size_t patchLen,
                            uint64_t chainTarget) {
    using namespace hooks::pose_hook;
    std::memset(h, 0, sizeof(*h));
    h->magic  = magic;
    h->target = target;
    std::memcpy(h->saved, reinterpret_cast<const void*>(target), patchLen);

    uint8_t* t = h->trampCode;
    if (chainTarget != 0) {
        emitBytes(t, {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00});
        std::memcpy(t, &chainTarget, 8);
    } else {
        std::memcpy(t, h->saved, patchLen);
        t += patchLen;
        emitBytes(t, {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00});
        const uint64_t resumeAddr = target + patchLen;
        std::memcpy(t, &resumeAddr, 8);
    }
    h->tramp = reinterpret_cast<uint64_t>(h->trampCode);

    uint8_t* p = h->stub;
    emitBytes(p, {0x48, 0x83, 0xEC, 0x28});                     // sub rsp, 0x28
    emitBytes(p, {0xF0, 0xFF, 0x05}); emitRel32(p, &h->inFlight);
    emitBytes(p, {0x48, 0x8B, 0x05}); emitRel32(p, &h->activeHook);
    emitBytes(p, {0x48, 0x85, 0xC0, 0x74, 0x02, 0xFF, 0xD0});   // test rax,rax; jz +2; call rax
    emitBytes(p, {0xF0, 0xFF, 0x0D}); emitRel32(p, &h->inFlight);
    emitBytes(p, {0x48, 0x83, 0xC4, 0x28});                     // add rsp, 0x28
    emitBytes(p, {0xFF, 0x25});       emitRel32(p, &h->tramp);  // jmp [tramp]

    const uint8_t uw[8] = {0x01, 0x04, 0x01, 0x00, 0x04, 0x42, 0x00, 0x00};
    std::memcpy(h->unwind, uw, sizeof(uw));

    const uintptr_t base = reinterpret_cast<uintptr_t>(h);
    h->rf.BeginAddress = static_cast<DWORD>(reinterpret_cast<uintptr_t>(h->stub) - base);
    h->rf.EndAddress   = static_cast<DWORD>(reinterpret_cast<uintptr_t>(p) - base);
    h->rf.UnwindData   = static_cast<DWORD>(reinterpret_cast<uintptr_t>(h->unwind) - base);
}

inline bool keyDownFast(int vk) {
    using NtKeyFn = SHORT(WINAPI*)(int);
    static NtKeyFn s_ntKey = []() -> NtKeyFn {
        HMODULE w32u = GetModuleHandleW(L"win32u.dll");
        if (!w32u) w32u = LoadLibraryW(L"win32u.dll");
        return w32u ? reinterpret_cast<NtKeyFn>(GetProcAddress(w32u, "NtUserGetAsyncKeyState")) : nullptr;
    }();
    const SHORT state = s_ntKey ? s_ntKey(vk) : GetAsyncKeyState(vk);
    return (state & 0x8000) != 0;
}

// Guarded direct write of an orthonormal 3D basis (+X right, +Y forward, +Z up) into camScriptedCamera.
inline bool guardedWriteCamBasis(uintptr_t gameBase,
                                 int camHandle,
                                 const cine_math::Vec3& pos,
                                 const cine_math::Vec3& right,
                                 const cine_math::Vec3& fwd,
                                 const cine_math::Vec3& up,
                                 float fovDeg) {
    if (!gameBase || camHandle < 0) return false;
    if (!std::isfinite(pos.x + pos.y + pos.z + right.x + right.y + right.z +
                       fwd.x + fwd.y + fwd.z + up.x + up.y + up.z + fovDeg)) return false;

    // GTA VI 32m sector-grid packed world position (matches SetCamCoord_impl @ 0x05DAD4E8)
    const float sx = std::trunc(pos.x / 32.0f);
    const float sy_sec = std::trunc(pos.y / 32.0f);
    float packedPos[4];
    packedPos[0] = pos.x - sx * 32.0f;
    packedPos[1] = pos.y - sy_sec * 32.0f;
    packedPos[2] = pos.z;
    const int16_t sec16[2] = {
        static_cast<int16_t>(std::clamp(sx, -32767.0f, 32767.0f)),
        static_cast<int16_t>(std::clamp(sy_sec, -32767.0f, 32767.0f))
    };
    std::memcpy(&packedPos[3], sec16, 4);

    const float clampedFov = std::clamp(fovDeg, 15.0f, 120.0f);

    __try {
        using ResolveFn = uintptr_t(__fastcall*)(int);
        const uintptr_t camObj = reinterpret_cast<ResolveFn>(gameBase + kResolveCamHandleRva)(camHandle);
        if (camObj < 0x10000) return false;

        auto* col0 = reinterpret_cast<float*>(camObj + 0x20);
        auto* col1 = reinterpret_cast<float*>(camObj + 0x30);
        auto* col2 = reinterpret_cast<float*>(camObj + 0x40);
        auto* pDst = reinterpret_cast<float*>(camObj + 0x50);
        auto* fDst = reinterpret_cast<float*>(camObj + 0x70);

        col0[0] = right.x; col0[1] = right.y; col0[2] = right.z;
        col1[0] = fwd.x;   col1[1] = fwd.y;   col1[2] = fwd.z;
        col2[0] = up.x;    col2[1] = up.y;    col2[2] = up.z;
        pDst[0] = packedPos[0]; pDst[1] = packedPos[1]; pDst[2] = packedPos[2]; pDst[3] = packedPos[3];
        *fDst   = clampedFov;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_camHook.faults.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
}

// Guarded direct write into camScriptedCamera's camFrame (+0x20 mat3x3, +0x50 packed world pos, +0x70 fov).
inline bool guardedWriteCamFrame(uintptr_t gameBase,
                                 int camHandle,
                                 const cine_math::Vec3& pos,
                                 float pitchRad,
                                 float rollRad,
                                 float yawRad,
                                 float fovDeg) {
    if (!gameBase || camHandle < 0) return false;
    if (!std::isfinite(pos.x + pos.y + pos.z + pitchRad + rollRad + yawRad + fovDeg)) return false;

    const float cp = std::cos(pitchRad);
    const float sp = std::sin(pitchRad);
    const float cy = std::cos(yawRad);
    const float sy = std::sin(yawRad);
    const float cr = std::cos(rollRad);
    const float sr = std::sin(rollRad);

    // RAGE camera basis (rotation order 2 = ZXY: +X right, +Y forward, +Z up)
    const cine_math::Vec3 fwd{-sy * cp, cy * cp, sp};
    const cine_math::Vec3 right0{cy, sy, 0.0f};
    const cine_math::Vec3 up0{sy * sp, -cy * sp, cp};
    const cine_math::Vec3 right = right0 * cr - up0 * sr;
    const cine_math::Vec3 up    = up0 * cr + right0 * sr;
    return guardedWriteCamBasis(gameBase, camHandle, pos, right, fwd, up, fovDeg);
}

// Lock-free read of live 80-FPS face/hip pose from skel::g_actorContactCache
inline bool readLiveActorPose(int skelSlotIdx, double nowSec, cine_math::ActorPoseBrief& ioBrief) {
    if (skelSlotIdx < 0 || skelSlotIdx >= skel::kMaxActors) return ioBrief.valid;
    const skel::ActorContactCache& cc = skel::g_actorContactCache[skelSlotIdx];
    for (int att = 0; att < 3; ++att) {
        const uint32_t s0 = cc.seq.load(std::memory_order_acquire);
        if ((s0 & 1u) != 0u) continue;
        if (!cc.hasEyePose && !cc.hasMouth) return ioBrief.valid;
        float e[3], m[3], f[3], u[3], h[3], nk[3], tf[3], tu[3];
        const uint8_t hasEye = cc.hasEyePose;
        const uint8_t hasF   = hasEye ? 1 : cc.hasFaceFwd;
        const uint8_t hasU   = hasEye ? 1 : cc.hasLipUp;
        const uint8_t hasH   = cc.hasHips;
        const uint8_t hasNk  = cc.hasNeck;
        const uint8_t hasTr  = cc.hasTorso;
        if (hasEye) {
            std::memcpy(e, cc.eyePos,  12);
            std::memcpy(f, cc.eyeFwdW, 12);
            std::memcpy(u, cc.eyeUpW,  12);
        } else {
            std::memcpy(m, cc.mouthPos, 12);
            std::memcpy(f, cc.headFwdW, 12);
            std::memcpy(u, cc.lipUpW,   12);
        }
        std::memcpy(h,  cc.hipMidPos, 12);
        std::memcpy(nk, cc.neckPos,   12);
        std::memcpy(tf, cc.torsoFwdW, 12);
        std::memcpy(tu, cc.torsoUpW,  12);
        const double  ts   = cc.updatedSec;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (cc.seq.load(std::memory_order_acquire) != s0) continue;
        if ((nowSec - ts) > 0.45) return ioBrief.valid;

        if (!hasF || !skel::math::vnorm(f)) { f[0] = 0.0f; f[1] = 1.0f; f[2] = 0.0f; }
        if (!hasU || !skel::math::vnorm(u)) { u[0] = 0.0f; u[1] = 0.0f; u[2] = 1.0f; }
        const float ex = hasEye ? e[0] : (m[0] + u[0] * 0.062f);
        const float ey = hasEye ? e[1] : (m[1] + u[1] * 0.062f);
        const float ez = hasEye ? e[2] : (m[2] + u[2] * 0.062f);
        if (!std::isfinite(ex + ey + ez)) return ioBrief.valid;
        ioBrief.valid    = true;
        ioBrief.eyePos   = {ex, ey, ez};
        ioBrief.faceFwd  = {f[0], f[1], f[2]};
        ioBrief.faceUp   = {u[0], u[1], u[2]};
        ioBrief.hasNeck  = (hasNk != 0) && std::isfinite(nk[0] + nk[1] + nk[2]);
        if (ioBrief.hasNeck) ioBrief.neckPos = {nk[0], nk[1], nk[2]};
        ioBrief.hasTorso = (hasTr != 0) && skel::math::vnorm(tf) && skel::math::vnorm(tu);
        if (ioBrief.hasTorso) {
            ioBrief.torsoFwd = {tf[0], tf[1], tf[2]};
            ioBrief.torsoUp  = {tu[0], tu[1], tu[2]};
        }
        ioBrief.hipPos   = hasH ? cine_math::Vec3{h[0], h[1], h[2]}
                                : cine_math::Vec3{ex, ey, ez - 0.65f};
        return true;
    }
    return ioBrief.valid;
}

// Reads a consistent snapshot from g_camHook.snap (returns false if writer is busy).
inline bool readSnapshot(CamHookSnapshot& outCopy) {
    const auto& src = g_camHook.snap;
    for (int att = 0; att < 3; ++att) {
        const uint32_t s0 = src.seq.load(std::memory_order_acquire);
        if ((s0 & 1u) != 0u) continue;
        outCopy.mode             = src.mode;
        outCopy.camHandle        = src.camHandle;
        outCopy.currentShot      = src.currentShot;
        outCopy.shotStartQpcSec  = src.shotStartQpcSec;
        outCopy.shotSerial       = src.shotSerial;
        outCopy.shotHardCut      = src.shotHardCut;
        outCopy.povActorIdx      = src.povActorIdx;
        outCopy.povFovDeg        = src.povFovDeg;
        outCopy.fovOffsetDeg     = src.fovOffsetDeg;
        outCopy.distMult         = src.distMult;
        outCopy.handheldStrength = src.handheldStrength;
        outCopy.wallMaxDist      = src.wallMaxDist;
        outCopy.cineAllowLook    = src.cineAllowLook;
        outCopy.sceneCenter      = src.sceneCenter;
        outCopy.sceneHeadingRad  = src.sceneHeadingRad;
        outCopy.actorCount       = src.actorCount;
        outCopy.isOral           = src.isOral;
        outCopy.isKiss           = src.isKiss;
        outCopy.anyClimax        = src.anyClimax;
        outCopy.anyAfterglow     = src.anyAfterglow;
        outCopy.climaxActorIdx   = src.climaxActorIdx;
        outCopy.climaxProgress01 = src.climaxProgress01;
        outCopy.normSpeed01      = src.normSpeed01;
        std::memcpy(outCopy.actors, src.actors, sizeof(outCopy.actors));

        outCopy.fcInitSerial     = src.fcInitSerial;
        outCopy.fcOrbit          = src.fcOrbit;
        outCopy.fcSpeed          = src.fcSpeed;
        outCopy.fcFov            = src.fcFov;
        outCopy.fcSceneCenter    = src.fcSceneCenter;
        outCopy.fcAllowLook      = src.fcAllowLook;
        outCopy.fcAllowMove      = src.fcAllowMove;
        outCopy.fcAllowArrow     = src.fcAllowArrow;
        outCopy.fcAllowQE        = src.fcAllowQE;
        outCopy.fcInitPos        = src.fcInitPos;
        outCopy.fcInitYawRad     = src.fcInitYawRad;
        outCopy.fcInitPitchRad   = src.fcInitPitchRad;
        outCopy.fcInitOrbAz      = src.fcInitOrbAz;
        outCopy.fcInitOrbElev    = src.fcInitOrbElev;
        outCopy.fcInitOrbRad     = src.fcInitOrbRad;
        outCopy.fcOrbitPivotZ    = src.fcOrbitPivotZ;

        std::atomic_thread_fence(std::memory_order_acquire);
        if (src.seq.load(std::memory_order_acquire) == s0) return true;
    }
    return false;
}

// Per-render-frame callback invoked right at the start of camManager::Update() (80+ FPS!).
#ifdef OSTIM_PENGVIN
inline void onCamPreUpdate(uintptr_t /*unused*/) {
#else
inline void __fastcall onCamPreUpdate(uintptr_t /*unused*/) {
#endif
    g_camHook.calls.fetch_add(1u, std::memory_order_relaxed);

    CamHookSnapshot s;
    if (!readSnapshot(s)) return;
    if (s.mode == HookCamMode::Off || s.camHandle < 0) {
        g_camHook.lastMode     = HookCamMode::Off;
        g_camHook.cinePoseInit = false;
        g_camHook.povHeadInit  = false;
        g_camHook.fcStateInit  = false;
        g_camHook.fcOutValid.store(false, std::memory_order_relaxed);
        g_camHook.fbLookYawMicro.store(0, std::memory_order_relaxed);
        g_camHook.fbLookPitchMicro.store(0, std::memory_order_relaxed);
        return;
    }

    const double nowSec = skel::math::qpcSeconds();
    float dt = (g_camHook.lastQpcSec > 0.0)
                   ? static_cast<float>(nowSec - g_camHook.lastQpcSec)
                   : 0.016f;
    g_camHook.lastQpcSec = nowSec;
    dt = std::clamp(dt, 0.0005f, 0.05f);
    g_camHook.totalTimeSec += dt;

    if (s.mode == HookCamMode::CinematicDirector || s.mode == HookCamMode::CinematicPOV) {
        cine_math::ShotContext ctx{};
        ctx.sceneCenter      = s.sceneCenter;
        ctx.sceneHeadingRad  = s.sceneHeadingRad;
        ctx.actorCount       = std::clamp(s.actorCount, 0, 8);
        ctx.isOral           = s.isOral;
        ctx.isKiss           = s.isKiss;
        ctx.anyClimax        = s.anyClimax;
        ctx.anyAfterglow     = s.anyAfterglow;
        ctx.climaxActorIdx   = s.climaxActorIdx;
        ctx.climaxProgress01 = s.climaxProgress01;
        ctx.normSpeed01      = s.normSpeed01;
        for (int i = 0; i < ctx.actorCount; ++i) {
            ctx.actors[i] = s.actors[i].fallback;
            readLiveActorPose(s.actors[i].skelSlotIdx, nowSec, ctx.actors[i]);
        }

        const bool modeChanged = (g_camHook.lastMode != s.mode);
        const bool shotChanged = (s.shotSerial != g_camHook.lastShotSerial);
        const bool povChanged  = (s.mode == HookCamMode::CinematicPOV && s.povActorIdx != g_camHook.lastPovActorIdx);
        g_camHook.lastMode        = s.mode;
        g_camHook.lastShotSerial  = s.shotSerial;
        g_camHook.lastPovActorIdx = (s.mode == HookCamMode::CinematicPOV) ? s.povActorIdx : -1;

        if ((modeChanged || povChanged) && s.mode == HookCamMode::CinematicPOV) {
            g_camHook.povHeadInit     = false;
            g_camHook.povGlanceYaw    = 0.0f;
            g_camHook.povGlancePitch  = 0.0f;
            g_camHook.povGlanceYawCur = 0.0f;
            g_camHook.povGlancePitCur = 0.0f;
            int dummyX = 0, dummyY = 0;
            hooks::kb_filter::consumeRawMouse(dummyX, dummyY);
            g_camHook.fbLookYawMicro.exchange(0, std::memory_order_relaxed);
            g_camHook.fbLookPitchMicro.exchange(0, std::memory_order_relaxed);
        }

        cine_math::CameraPose tgt{};
        if (s.mode == HookCamMode::CinematicDirector) {
            const float elapsed = std::max(0.0f, static_cast<float>(nowSec - s.shotStartQpcSec));
            tgt = cine_math::evaluateShotPose(
                ctx, s.currentShot, elapsed, s.distMult, s.fovOffsetDeg,
                s.handheldStrength, static_cast<float>(g_camHook.totalTimeSec));

            // Smoothly apply wall-avoidance max distance from scriptMain's LOS probe
            const cine_math::Vec3 delta = tgt.pos - tgt.focusPos;
            const float wantDist = cine_math::length(delta);
            const float capDist  = std::min(wantDist, std::max(0.32f, s.wallMaxDist));
            if (modeChanged || shotChanged || !g_camHook.cinePoseInit) {
                g_camHook.wallDistSmooth = capDist;
            } else {
                const float rate = (capDist < g_camHook.wallDistSmooth) ? 16.0f : 6.0f;
                g_camHook.wallDistSmooth += (capDist - g_camHook.wallDistSmooth) * cine_math::expAlpha(dt, rate);
            }
            if (wantDist > 1e-4f && g_camHook.wallDistSmooth < wantDist - 0.002f) {
                tgt.pos = tgt.focusPos + delta * (g_camHook.wallDistSmooth / wantDist);
                cine_math::dirToPitchYaw(tgt.focusPos - tgt.pos, tgt.pitchRad, tgt.yawRad);
            }
        } else {
            if (ctx.actorCount <= 0) return;
            const int pIdx = std::clamp(s.povActorIdx, 0, ctx.actorCount - 1);
            const cine_math::ActorPoseBrief& rawAct = ctx.actors[pIdx];

            // Smooth ONLY the actor's animated head/body frame (eliminates high-frequency neck jitter)
            // while keeping user mouse-look glance 100% decoupled and lag-free!
            if (!g_camHook.povHeadInit || modeChanged || povChanged || !g_camHook.povSmoothActor.valid) {
                g_camHook.povSmoothActor = rawAct;
                g_camHook.povHeadInit    = rawAct.valid;
            } else if (rawAct.valid) {
                const float headPosA = cine_math::expAlpha(dt, 18.0f);
                const float headRotA = cine_math::expAlpha(dt, 14.0f);
                auto& sa = g_camHook.povSmoothActor;
                sa.isFemale    = rawAct.isFemale;
                sa.isClimaxing = rawAct.isClimaxing;
                sa.isAfterglow = rawAct.isAfterglow;
                sa.eyePos      = cine_math::lerp(sa.eyePos, rawAct.eyePos, headPosA);
                sa.hipPos      = cine_math::lerp(sa.hipPos, rawAct.hipPos, headPosA);
                sa.faceFwd     = cine_math::normalize(cine_math::lerp(sa.faceFwd, rawAct.faceFwd, headRotA), rawAct.faceFwd);
                sa.faceUp      = cine_math::normalize(cine_math::lerp(sa.faceUp,  rawAct.faceUp,  headRotA), rawAct.faceUp);
                if (rawAct.hasNeck) {
                    sa.neckPos = sa.hasNeck ? cine_math::lerp(sa.neckPos, rawAct.neckPos, headPosA) : rawAct.neckPos;
                    sa.hasNeck = true;
                } else {
                    sa.hasNeck = false;
                }
                if (rawAct.hasTorso) {
                    sa.torsoFwd = sa.hasTorso
                                      ? cine_math::normalize(cine_math::lerp(sa.torsoFwd, rawAct.torsoFwd, headRotA), rawAct.torsoFwd)
                                      : rawAct.torsoFwd;
                    sa.torsoUp  = sa.hasTorso
                                      ? cine_math::normalize(cine_math::lerp(sa.torsoUp,  rawAct.torsoUp,  headRotA), rawAct.torsoUp)
                                      : rawAct.torsoUp;
                    sa.hasTorso = true;
                } else {
                    sa.hasTorso = false;
                }
            }

            int rawDx = 0, rawDy = 0;
            hooks::kb_filter::consumeRawMouse(rawDx, rawDy);
            const int32_t fbYawMicro   = g_camHook.fbLookYawMicro.exchange(0, std::memory_order_relaxed);
            const int32_t fbPitchMicro = g_camHook.fbLookPitchMicro.exchange(0, std::memory_order_relaxed);
            bool usedRawThisFrame = false;
            if (s.cineAllowLook) {
                const bool forceFb = hooks::kb_filter::g_forceInputFallback.load(std::memory_order_relaxed);
                const ULONGLONG rawAt = hooks::kb_filter::g_lastRawMoveMs.load(std::memory_order_relaxed);
                const bool rawLive = !forceFb && rawAt != 0 && (GetTickCount64() - rawAt < 250ULL);
                if (rawLive) {
                    usedRawThisFrame = true;
                    constexpr float kScale = 0.0028f;
                    if (std::abs(rawDx) < 2000) g_camHook.povGlanceYaw   -= static_cast<float>(rawDx) * kScale;
                    if (std::abs(rawDy) < 2000) g_camHook.povGlancePitch -= static_cast<float>(rawDy) * kScale;
                } else if (fbYawMicro != 0 || fbPitchMicro != 0) {
                    g_camHook.povGlanceYaw   += static_cast<float>(fbYawMicro) * 1e-6f;
                    g_camHook.povGlancePitch += static_cast<float>(fbPitchMicro) * 1e-6f;
                    g_camHook.fbLookUses.fetch_add(1u, std::memory_order_relaxed);
                }
                g_camHook.povGlanceYaw   = cine_math::wrapPi(g_camHook.povGlanceYaw);
                g_camHook.povGlancePitch = std::clamp(g_camHook.povGlancePitch, -2.10f, 1.80f);
            }

            // Primary 80+ FPS Raw Input: apply glance 1:1 with ZERO smoothing lag!
            // 15 Hz gameplay-cam fallback: lightly bridge ticks at 35 Hz so motion stays smooth without sluggishness.
            if (usedRawThisFrame) {
                g_camHook.povGlanceYawCur = g_camHook.povGlanceYaw;
                g_camHook.povGlancePitCur = g_camHook.povGlancePitch;
            } else {
                const float fbA = cine_math::expAlpha(dt, 35.0f);
                g_camHook.povGlanceYawCur = cine_math::lerpAngle(g_camHook.povGlanceYawCur, g_camHook.povGlanceYaw, fbA);
                g_camHook.povGlancePitCur += (g_camHook.povGlancePitch - g_camHook.povGlancePitCur) * fbA;
            }

            tgt = cine_math::evaluateFirstPersonPOV(
                g_camHook.povSmoothActor, g_camHook.povGlanceYawCur, g_camHook.povGlancePitCur,
                s.povFovDeg, s.handheldStrength, static_cast<float>(g_camHook.totalTimeSec),
                &ctx, pIdx);
            // Snap accumulated glance back to torso/neck boundary in head-relative frame (zero zenith gimbal error)
            if (tgt.glanceClamped) {
                g_camHook.povGlanceYaw    = tgt.clampedGlanceYaw;
                g_camHook.povGlancePitch  = tgt.clampedGlancePit;
                g_camHook.povGlanceYawCur = tgt.clampedGlanceYaw;
                g_camHook.povGlancePitCur = tgt.clampedGlancePit;
            }
        }

        if (!g_camHook.cinePoseInit || modeChanged || povChanged || (shotChanged && s.shotHardCut)) {
            g_camHook.cineCurPose  = tgt;
            g_camHook.cinePoseInit = true;
        } else if (s.mode == HookCamMode::CinematicPOV) {
            // Head frame is already damped in povSmoothActor; apply POV orientation 1:1 for zero mouse-look lag!
            const float posA = cine_math::expAlpha(dt, 24.0f);
            g_camHook.cineCurPose.pos      = cine_math::lerp(g_camHook.cineCurPose.pos, tgt.pos, posA);
            g_camHook.cineCurPose.focusPos = tgt.focusPos;
            g_camHook.cineCurPose.hasBasis = tgt.hasBasis;
            g_camHook.cineCurPose.camRight = tgt.camRight;
            g_camHook.cineCurPose.camFwd   = tgt.camFwd;
            g_camHook.cineCurPose.camUp    = tgt.camUp;
            g_camHook.cineCurPose.pitchRad = tgt.pitchRad;
            g_camHook.cineCurPose.yawRad   = tgt.yawRad;
            g_camHook.cineCurPose.rollRad  = tgt.rollRad;
            g_camHook.cineCurPose.fovDeg  += (tgt.fovDeg - g_camHook.cineCurPose.fovDeg) * cine_math::expAlpha(dt, 20.0f);
        } else {
            const float posA = cine_math::expAlpha(dt, 7.5f);
            const float rotA = cine_math::expAlpha(dt, 8.5f);
            g_camHook.cineCurPose.pos      = cine_math::lerp(g_camHook.cineCurPose.pos, tgt.pos, posA);
            g_camHook.cineCurPose.focusPos = cine_math::lerp(g_camHook.cineCurPose.focusPos, tgt.focusPos, posA);
            g_camHook.cineCurPose.hasBasis = false;
            g_camHook.cineCurPose.pitchRad += (tgt.pitchRad - g_camHook.cineCurPose.pitchRad) * rotA;
            g_camHook.cineCurPose.yawRad    = cine_math::lerpAngle(g_camHook.cineCurPose.yawRad, tgt.yawRad, rotA);
            g_camHook.cineCurPose.rollRad  += (tgt.rollRad - g_camHook.cineCurPose.rollRad) * rotA;
            g_camHook.cineCurPose.fovDeg   += (tgt.fovDeg - g_camHook.cineCurPose.fovDeg) * cine_math::expAlpha(dt, 6.0f);
        }

        const bool wrote = g_camHook.cineCurPose.hasBasis
            ? guardedWriteCamBasis(g_camHook.gameBase, s.camHandle,
                                   g_camHook.cineCurPose.pos,
                                   g_camHook.cineCurPose.camRight,
                                   g_camHook.cineCurPose.camFwd,
                                   g_camHook.cineCurPose.camUp,
                                   g_camHook.cineCurPose.fovDeg)
            : guardedWriteCamFrame(g_camHook.gameBase, s.camHandle,
                                   g_camHook.cineCurPose.pos,
                                   g_camHook.cineCurPose.pitchRad,
                                   g_camHook.cineCurPose.rollRad,
                                   g_camHook.cineCurPose.yawRad,
                                   g_camHook.cineCurPose.fovDeg);
        if (wrote) {
            g_camHook.writes.fetch_add(1u, std::memory_order_relaxed);
        }
        return;
    }

    if (s.mode == HookCamMode::FreeCam) {
        const bool reinit = (!g_camHook.fcStateInit ||
                             g_camHook.lastMode != HookCamMode::FreeCam ||
                             s.fcInitSerial != g_camHook.lastFcSerial);
        g_camHook.lastMode = HookCamMode::FreeCam;
        if (reinit) {
            g_camHook.lastFcSerial = s.fcInitSerial;
            g_camHook.fcStateInit  = true;
            g_camHook.fcCurOrbit   = s.fcOrbit;
            g_camHook.fcPos        = s.fcInitPos;
            g_camHook.fcYawRad     = s.fcInitYawRad;
            g_camHook.fcPitchRad   = s.fcInitPitchRad;
            g_camHook.fcRollRad    = std::clamp(s.fcInitRollRad, -45.0f * cine_math::kDeg2Rad, 45.0f * cine_math::kDeg2Rad);
            g_camHook.fcFovCur     = s.fcFov;
            g_camHook.fcOrbAz      = s.fcInitOrbAz;
            g_camHook.fcOrbAzTgt   = s.fcInitOrbAz;
            g_camHook.fcOrbElev    = s.fcInitOrbElev;
            g_camHook.fcOrbElevTgt = s.fcInitOrbElev;
            g_camHook.fcOrbRad     = s.fcInitOrbRad;
            g_camHook.fcOrbRadTgt  = s.fcInitOrbRad;
            int dummyX = 0, dummyY = 0;
            hooks::kb_filter::consumeRawMouse(dummyX, dummyY);
            g_camHook.fbLookYawMicro.exchange(0, std::memory_order_relaxed);
            g_camHook.fbLookPitchMicro.exchange(0, std::memory_order_relaxed);
        }

        // Consume pending wheel, FOV & Roll impulses from scriptMain
        const int wDelta = g_camHook.fcWheelDelta.exchange(0, std::memory_order_relaxed);
        if (wDelta != 0) {
            const float notches = std::clamp(static_cast<float>(wDelta) / 120.0f, -6.0f, 6.0f);
            if (g_camHook.fcCurOrbit) {
                g_camHook.fcOrbRadTgt = std::clamp(g_camHook.fcOrbRadTgt * std::pow(0.86f, notches), 0.65f, 12.0f);
            } else {
                const cine_math::Vec3 fwd = cine_math::pitchYawToDir(g_camHook.fcPitchRad, g_camHook.fcYawRad);
                const float step = notches * 0.28f;
                g_camHook.fcPos = g_camHook.fcPos + fwd * step;
            }
        }
        const int fovCenti = g_camHook.fcFovDeltaCenti.exchange(0, std::memory_order_relaxed);
        if (fovCenti != 0) {
            g_camHook.fcFovCur = std::clamp(g_camHook.fcFovCur + static_cast<float>(fovCenti) * 0.01f, 20.0f, 100.0f);
        }
        if (g_camHook.fcRollReset.exchange(false, std::memory_order_relaxed)) {
            g_camHook.fcRollRad = 0.0f;
        }
        const int rollCenti = g_camHook.fcRollDeltaCenti.exchange(0, std::memory_order_relaxed);
        if (rollCenti != 0) {
            constexpr float kMaxRollRad = 45.0f * cine_math::kDeg2Rad;
            g_camHook.fcRollRad = std::clamp(
                g_camHook.fcRollRad + static_cast<float>(rollCenti) * 0.01f * cine_math::kDeg2Rad,
                -kMaxRollRad, kMaxRollRad);
        }

        // Per-frame 80-FPS raw mouse look (with automatic gameplay-cam delta fallback)
        float dYaw = 0.0f, dPitch = 0.0f;
        int rawDx = 0, rawDy = 0;
        hooks::kb_filter::consumeRawMouse(rawDx, rawDy);
        const int32_t fbYawMicro   = g_camHook.fbLookYawMicro.exchange(0, std::memory_order_relaxed);
        const int32_t fbPitchMicro = g_camHook.fbLookPitchMicro.exchange(0, std::memory_order_relaxed);
        if (s.fcAllowLook) {
            const bool forceFb = hooks::kb_filter::g_forceInputFallback.load(std::memory_order_relaxed);
            const ULONGLONG rawAt = hooks::kb_filter::g_lastRawMoveMs.load(std::memory_order_relaxed);
            const bool rawLive = !forceFb && rawAt != 0 && (GetTickCount64() - rawAt < 250ULL);
            if (rawLive) {
                constexpr float kRawRadPerCount = 0.0032f;
                if (std::abs(rawDx) < 2000) dYaw   -= static_cast<float>(rawDx) * kRawRadPerCount;
                if (std::abs(rawDy) < 2000) dPitch -= static_cast<float>(rawDy) * kRawRadPerCount;
            } else if (fbYawMicro != 0 || fbPitchMicro != 0) {
                dYaw   += static_cast<float>(fbYawMicro) * 1e-6f;
                dPitch += static_cast<float>(fbPitchMicro) * 1e-6f;
                g_camHook.fbLookUses.fetch_add(1u, std::memory_order_relaxed);
            }
        }

        // Per-frame 80-FPS keyboard movement
        float fwdIn = 0.0f, sideIn = 0.0f, upIn = 0.0f, spdMult = 1.0f;
        if (s.fcAllowMove) {
            if (keyDownFast('W')) fwdIn  += 1.0f;
            if (keyDownFast('S')) fwdIn  -= 1.0f;
            if (keyDownFast('D')) sideIn += 1.0f;
            if (keyDownFast('A')) sideIn -= 1.0f;
            if ((s.fcAllowQE && keyDownFast('E')) || (s.fcAllowArrow && keyDownFast(VK_SPACE))) upIn += 1.0f;
            if ((s.fcAllowQE && keyDownFast('Q')) || keyDownFast(VK_CONTROL))                   upIn -= 1.0f;
            if (s.fcAllowArrow) {
                const float arrowTurn = 1.55f * dt;
                if (keyDownFast(VK_LEFT))  dYaw   += arrowTurn;
                if (keyDownFast(VK_RIGHT)) dYaw   -= arrowTurn;
                if (keyDownFast(VK_UP))    dPitch += arrowTurn;
                if (keyDownFast(VK_DOWN))  dPitch -= arrowTurn;
            }
            if (keyDownFast('Z')) g_camHook.fcFovCur = std::clamp(g_camHook.fcFovCur - 35.0f * dt, 20.0f, 100.0f);
            if (keyDownFast('X')) g_camHook.fcFovCur = std::clamp(g_camHook.fcFovCur + 35.0f * dt, 20.0f, 100.0f);
            if (keyDownFast(VK_SHIFT)) spdMult *= 3.0f;
            if (keyDownFast(VK_MENU))  spdMult *= 0.25f;
        }

        if (g_camHook.fcCurOrbit) {
            constexpr float kMaxOrbElev = 89.8f * cine_math::kDeg2Rad;
            const float angSpeed = (0.65f + 0.14f * s.fcSpeed) * spdMult;
            const float radSpeed = s.fcSpeed * 0.65f * spdMult;
            g_camHook.fcOrbAzTgt   = cine_math::wrapPi(g_camHook.fcOrbAzTgt - sideIn * angSpeed * dt + dYaw);
            g_camHook.fcOrbElevTgt = std::clamp(g_camHook.fcOrbElevTgt + upIn * angSpeed * 0.75f * dt - dPitch,
                                                -kMaxOrbElev, kMaxOrbElev);
            g_camHook.fcOrbRadTgt  = std::clamp(g_camHook.fcOrbRadTgt - fwdIn * radSpeed * dt, 0.65f, 12.0f);

            const float sm = cine_math::expAlpha(dt, 14.0f);
            g_camHook.fcOrbAz   = cine_math::lerpAngle(g_camHook.fcOrbAz, g_camHook.fcOrbAzTgt, sm);
            g_camHook.fcOrbElev += (g_camHook.fcOrbElevTgt - g_camHook.fcOrbElev) * sm;
            g_camHook.fcOrbRad  += (g_camHook.fcOrbRadTgt - g_camHook.fcOrbRad) * sm;

            const cine_math::Vec3 pivot{s.fcSceneCenter.x, s.fcSceneCenter.y, s.fcSceneCenter.z + s.fcOrbitPivotZ};
            const float ce = std::cos(g_camHook.fcOrbElev);
            const float se = std::sin(g_camHook.fcOrbElev);
            const float sa = std::sin(g_camHook.fcOrbAz);
            const float ca = std::cos(g_camHook.fcOrbAz);
            g_camHook.fcPos = {
                pivot.x - sa * ce * g_camHook.fcOrbRad,
                pivot.y + ca * ce * g_camHook.fcOrbRad,
                pivot.z + se * g_camHook.fcOrbRad
            };
            g_camHook.fcYawRad   = cine_math::wrapPi(g_camHook.fcOrbAz + cine_math::kPi);
            g_camHook.fcPitchRad = -g_camHook.fcOrbElev;
        } else {
            g_camHook.fcYawRad   = cine_math::wrapPi(g_camHook.fcYawRad + dYaw);
            g_camHook.fcPitchRad = std::clamp(g_camHook.fcPitchRad + dPitch,
                                              -89.5f * cine_math::kDeg2Rad, 89.5f * cine_math::kDeg2Rad);
            const float step = s.fcSpeed * spdMult * dt;
            const cine_math::Vec3 fwd = cine_math::pitchYawToDir(g_camHook.fcPitchRad, g_camHook.fcYawRad);
            const cine_math::Vec3 right{std::cos(g_camHook.fcYawRad), std::sin(g_camHook.fcYawRad), 0.0f};
            g_camHook.fcPos.x += (fwd.x * fwdIn + right.x * sideIn) * step;
            g_camHook.fcPos.y += (fwd.y * fwdIn + right.y * sideIn) * step;
            g_camHook.fcPos.z += (fwd.z * fwdIn + upIn) * step;
        }

        if (guardedWriteCamFrame(g_camHook.gameBase, s.camHandle,
                                 g_camHook.fcPos, g_camHook.fcPitchRad, g_camHook.fcRollRad,
                                 g_camHook.fcYawRad, g_camHook.fcFovCur)) {
            g_camHook.writes.fetch_add(1u, std::memory_order_relaxed);
            g_camHook.fcOutPosX.store(g_camHook.fcPos.x, std::memory_order_relaxed);
            g_camHook.fcOutPosY.store(g_camHook.fcPos.y, std::memory_order_relaxed);
            g_camHook.fcOutPosZ.store(g_camHook.fcPos.z, std::memory_order_relaxed);
            g_camHook.fcOutYaw.store(g_camHook.fcYawRad, std::memory_order_relaxed);
            g_camHook.fcOutPitch.store(g_camHook.fcPitchRad, std::memory_order_relaxed);
            g_camHook.fcOutRoll.store(g_camHook.fcRollRad, std::memory_order_relaxed);
            g_camHook.fcOutFov.store(g_camHook.fcFovCur, std::memory_order_relaxed);
            g_camHook.fcOutSerial.store(g_camHook.lastFcSerial, std::memory_order_release);
            g_camHook.fcOutValid.store(true, std::memory_order_release);
        }
    }
}

inline bool install(uintptr_t gameBase) {
    if (!gameBase) return false;
    g_camHook.gameBase = gameBase;
    g_camSlot.build = &buildCamPreStub;
    const bool ok = hooks::job_hook::installSlot(g_camSlot, gameBase, &onCamPreUpdate);
    g_camHook.installed.store(ok, std::memory_order_release);
    return ok;
}

inline void shutdown(uintptr_t gameBase, bool processTerminating) {
    // Clear active mode first so no more writes occur
    auto& dst = g_camHook.snap;
    const uint32_t s = dst.seq.load(std::memory_order_relaxed);
    dst.seq.store((s + 1u) | 1u, std::memory_order_release);
    dst.mode      = HookCamMode::Off;
    dst.camHandle = -1;
    dst.seq.store((s + 2u) & ~1u, std::memory_order_release);

    hooks::job_hook::detachSlot(g_camSlot, gameBase, !processTerminating);
    g_camHook.installed.store(false, std::memory_order_release);
}

inline bool isInstalled() {
    return g_camHook.installed.load(std::memory_order_acquire);
}

inline void publishOff() {
    auto& dst = g_camHook.snap;
    if (dst.mode == HookCamMode::Off && dst.camHandle < 0) return;
    const uint32_t s = dst.seq.load(std::memory_order_relaxed);
    dst.seq.store((s + 1u) | 1u, std::memory_order_release);
    dst.mode      = HookCamMode::Off;
    dst.camHandle = -1;
    dst.seq.store((s + 2u) & ~1u, std::memory_order_release);
}

inline void publishCinematic(int camHandle,
                             CineMode cineMode,
                             const cine_math::ShotSpec& shot,
                             double shotStartQpcSec,
                             uint32_t shotSerial,
                             bool shotHardCut,
                             int povActorIdx,
                             float povFovDeg,
                             float fovOffsetDeg,
                             float distMult,
                             float handheldStrength,
                             float wallMaxDist,
                             bool allowLookInput,
                             const cine_math::ShotContext& ctx,
                             const int8_t skelSlots[8]) {
    auto& dst = g_camHook.snap;
    const uint32_t s = dst.seq.load(std::memory_order_relaxed);
    dst.seq.store((s + 1u) | 1u, std::memory_order_release);
    dst.mode             = (cineMode == CineMode::FirstPersonPOV) ? HookCamMode::CinematicPOV : HookCamMode::CinematicDirector;
    dst.camHandle        = camHandle;
    dst.currentShot      = shot;
    dst.shotStartQpcSec  = shotStartQpcSec;
    dst.shotSerial       = shotSerial;
    dst.shotHardCut      = shotHardCut;
    dst.povActorIdx      = povActorIdx;
    dst.povFovDeg        = povFovDeg;
    dst.fovOffsetDeg     = fovOffsetDeg;
    dst.distMult         = distMult;
    dst.handheldStrength = handheldStrength;
    dst.wallMaxDist      = wallMaxDist;
    dst.cineAllowLook    = allowLookInput;
    dst.sceneCenter      = ctx.sceneCenter;
    dst.sceneHeadingRad  = ctx.sceneHeadingRad;
    dst.actorCount       = std::clamp(ctx.actorCount, 0, 8);
    dst.isOral           = ctx.isOral;
    dst.isKiss           = ctx.isKiss;
    dst.anyClimax        = ctx.anyClimax;
    dst.anyAfterglow     = ctx.anyAfterglow;
    dst.climaxActorIdx   = ctx.climaxActorIdx;
    dst.climaxProgress01 = ctx.climaxProgress01;
    dst.normSpeed01      = ctx.normSpeed01;
    for (int i = 0; i < 8; ++i) {
        dst.actors[i].skelSlotIdx = skelSlots ? skelSlots[i] : static_cast<int8_t>(-1);
        dst.actors[i].fallback    = ctx.actors[i];
    }
    dst.seq.store((s + 2u) & ~1u, std::memory_order_release);
}

inline void publishFreeCam(int camHandle,
                           uint32_t initSerial,
                           bool orbit,
                           float speed,
                           float fov,
                           const cine_math::Vec3& sceneCenter,
                           bool allowLook,
                           bool allowMove,
                           bool allowArrow,
                           bool allowQE,
                           const cine_math::Vec3& initPos,
                           float initYawRad,
                           float initPitchRad,
                           float initOrbAz,
                           float initOrbElev,
                           float initOrbRad,
                           float orbitPivotZ,
                           float initRollRad = 0.0f) {
    auto& dst = g_camHook.snap;
    const uint32_t s = dst.seq.load(std::memory_order_relaxed);
    dst.seq.store((s + 1u) | 1u, std::memory_order_release);
    dst.mode          = HookCamMode::FreeCam;
    dst.camHandle     = camHandle;
    dst.fcInitSerial  = initSerial;
    dst.fcOrbit       = orbit;
    dst.fcSpeed       = speed;
    dst.fcFov         = fov;
    dst.fcSceneCenter = sceneCenter;
    dst.fcAllowLook   = allowLook;
    dst.fcAllowMove   = allowMove;
    dst.fcAllowArrow  = allowArrow;
    dst.fcAllowQE     = allowQE;
    dst.fcInitPos     = initPos;
    dst.fcInitYawRad  = initYawRad;
    dst.fcInitPitchRad = initPitchRad;
    dst.fcInitRollRad  = initRollRad;
    dst.fcInitOrbAz   = initOrbAz;
    dst.fcInitOrbElev = initOrbElev;
    dst.fcInitOrbRad  = initOrbRad;
    dst.fcOrbitPivotZ = orbitPivotZ;
    dst.seq.store((s + 2u) & ~1u, std::memory_order_release);
}

}  // namespace ostim::cam_hook
