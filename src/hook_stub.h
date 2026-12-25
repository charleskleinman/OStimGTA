// src/hook_stub.h — Process-persistent, reload-safe, chainable x64 detour & IAT filter stubs.
//
// Coexistence & Reload Guarantees:
//   - Both stubs live on VirtualAlloc(PAGE_EXECUTE_READWRITE) pages that stay mapped for the
//     lifetime of the game process and are rediscovered across ViceHook Insert reloads via
//     process environment variables (__OSTIMGTA_POSE_STUB_V1, __OSTIMGTA_KB_STUB_V1).
//   - Both register valid x64 RUNTIME_FUNCTION + UNWIND_INFO via RtlAddFunctionTable.
//   - On DLL unload, activeHook is atomically nulled and we spin-wait until inFlight == 0;
//     the persistent stub immediately falls through to the original/chained routine so
//     unloading OStimGTA.asi NEVER crashes even if Kerosene.asi or BodyDetails.asi chained on top.
//   - PoseHookStub detects existing FF 25 00 00 00 00 <addr> or E9 <rel32> detours at 0x04DA5740
//     and chains cleanly to them instead of failing or clobbering them.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

namespace ostim::hooks {

// ============================================================================
//  Pure-C SEH Memory Helpers (NO C++ destructors in __try functions!)
// ============================================================================
inline bool guardedPeek(uintptr_t addr, void* out, size_t n) {
    if (addr < 0x10000 || !out || n == 0) return false;
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(addr), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool isReadable(uintptr_t addr, size_t n) {
    if (addr < 0x10000 || n == 0 || addr + n < addr) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) ||
        mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
        return false;
    }
    return addr + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

inline bool isExecutable(uintptr_t addr, size_t n = 1) {
    if (addr < 0x10000 || n == 0 || addr + n < addr) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) ||
        mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
        return false;
    }
    constexpr DWORD kExecMask =
        PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if ((mbi.Protect & kExecMask) == 0) return false;
    return addr + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

#ifndef OSTIM_PENGVIN

enum class PatchKind : uint8_t {
    None        = 0,  // Already installed / rebound to our existing persistent stub
    WriteCode   = 1,  // Requires SuspendThread + RIP check + memcpy of `len` bytes at `patchAddr`
    AtomicPtr64 = 2,  // Atomic 8-byte InterlockedExchange64 at `patchAddr` (relay+6 or target+6)
};

struct PreparedPatch {
    PatchKind kind      = PatchKind::None;
    uintptr_t patchAddr = 0;
    size_t    len       = 0;
    size_t    guardLen  = 0;
    uint8_t   bytes[24] = {};
    uint64_t  ptrVal    = 0;
};

template <class StubPageT>
inline StubPageT* matchOurStubFromCodePtr(uintptr_t codePtr, uint64_t magic, uintptr_t target) {
    constexpr size_t kStubOff = offsetof(StubPageT, stub);
    if (codePtr < 0x10000u + kStubOff) return nullptr;
    const uintptr_t pageAddr = codePtr - kStubOff;
    if ((pageAddr & 0xFFFu) != 0) return nullptr;
    StubPageT probe{};
    if (!isReadable(pageAddr, sizeof(StubPageT)) || !guardedPeek(pageAddr, &probe, sizeof(probe))) {
        return nullptr;
    }
    if (probe.magic != magic || probe.target != target) return nullptr;
    return reinterpret_cast<StubPageT*>(pageAddr);
}

inline bool applyAtomicPtr64(uintptr_t addr, uint64_t newVal) {
    if (addr < 0x10000u) return false;
    DWORD oldProt = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(addr), sizeof(uint64_t), PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    InterlockedExchange64(reinterpret_cast<volatile LONG64*>(addr), static_cast<LONG64>(newVal));
    DWORD dummy = 0;
    VirtualProtect(reinterpret_cast<void*>(addr), sizeof(uint64_t), oldProt, &dummy);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<const void*>(addr), sizeof(uint64_t));
    return true;
}

inline void* allocNearExecutablePage(uintptr_t target) {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    const uintptr_t gran   = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000u;
    const uintptr_t minApp = reinterpret_cast<uintptr_t>(si.lpMinimumApplicationAddress);
    const uintptr_t maxApp = reinterpret_cast<uintptr_t>(si.lpMaximumApplicationAddress);

    constexpr uintptr_t kMaxDist = 0x78000000ULL;
    const uintptr_t loBound = (target > minApp + kMaxDist) ? (target - kMaxDist) : minApp;
    const uintptr_t hiBound = (maxApp > target + kMaxDist) ? (target + kMaxDist) : maxApp;

    auto tryRange = [&](uintptr_t start, uintptr_t end, bool forward) -> void* {
        if (forward) {
            uintptr_t cur = (start + gran - 1) & ~(gran - 1);
            while (cur < end) {
                MEMORY_BASIC_INFORMATION mbi{};
                if (!VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi))) break;
                const uintptr_t regEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
                if (mbi.State == MEM_FREE) {
                    const uintptr_t cand = (cur + gran - 1) & ~(gran - 1);
                    if (cand + 0x1000u <= regEnd && cand < end) {
                        void* p = VirtualAlloc(reinterpret_cast<void*>(cand), 0x1000,
                                               MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
                        if (p) return p;
                    }
                }
                if (regEnd <= cur) break;
                cur = (regEnd + gran - 1) & ~(gran - 1);
            }
        } else {
            uintptr_t cur = start & ~(gran - 1);
            while (cur > end) {
                MEMORY_BASIC_INFORMATION mbi{};
                if (!VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi))) break;
                const uintptr_t regBase = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
                const uintptr_t regEnd  = regBase + mbi.RegionSize;
                if (mbi.State == MEM_FREE) {
                    const uintptr_t cand = cur & ~(gran - 1);
                    if (cand >= regBase && cand >= end && cand + 0x1000u <= regEnd) {
                        void* p = VirtualAlloc(reinterpret_cast<void*>(cand), 0x1000,
                                               MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
                        if (p) return p;
                    }
                }
                if (regBase < gran || regBase <= end) break;
                cur = (regBase - gran) & ~(gran - 1);
            }
        }
        return nullptr;
    };

    if (void* p = tryRange(target, hiBound, true)) return p;
    return tryRange(target, loBound, false);
}

enum class TargetDetourMode : uint8_t {
    Invalid          = 0,
    AlreadyOurs      = 1,
    CleanPrologue    = 2,
    PatchTargetPtr64 = 3,  // target is FF 25 00 00 00 00 <foreign> -> atomically swap target+6
    PatchRelayPtr64  = 4,  // target is E9 -> relay is FF 25 00 00 00 00 <foreign> -> atomically swap relay+6
    PatchNearE9      = 5,  // target is E9 -> arbitrary code -> allocate near-relay + patch ONLY 5B E9 at target
};

template <class StubPageT>
inline TargetDetourMode inspectTargetDetour(uintptr_t target,
                                            const uint8_t* origBytes,
                                            size_t patchLen,
                                            uint64_t magic,
                                            uint64_t* outChainTarget,
                                            uintptr_t* outPtrPatchAddr,
                                            StubPageT** outExistingStub) {
    if (outChainTarget) *outChainTarget = 0;
    if (outPtrPatchAddr) *outPtrPatchAddr = 0;
    if (outExistingStub) *outExistingStub = nullptr;

    uint8_t curBytes[24] = {};
    if (!guardedPeek(target, curBytes, patchLen)) return TargetDetourMode::Invalid;

    if (std::memcmp(curBytes, origBytes, patchLen) == 0) {
        return TargetDetourMode::CleanPrologue;
    }

    // Case 1: 14-byte FF 25 00 00 00 00 <abs64> (Kerosene / BodyDetails / previous OStimGTA)
    if (curBytes[0] == 0xFF && curBytes[1] == 0x25 &&
        curBytes[2] == 0x00 && curBytes[3] == 0x00 &&
        curBytes[4] == 0x00 && curBytes[5] == 0x00) {
        uint64_t existingDest = 0;
        std::memcpy(&existingDest, curBytes + 6, 8);
        if (!isExecutable(static_cast<uintptr_t>(existingDest), 1)) {
            return TargetDetourMode::Invalid;
        }
        if (auto* ours = matchOurStubFromCodePtr<StubPageT>(static_cast<uintptr_t>(existingDest), magic, target)) {
            if (outExistingStub) *outExistingStub = ours;
            return TargetDetourMode::AlreadyOurs;
        }
        if (outChainTarget) *outChainTarget = existingDest;
        if (outPtrPatchAddr) *outPtrPatchAddr = target + 6;
        return TargetDetourMode::PatchTargetPtr64;
    }

    // Case 2: 5-byte E9 <rel32> (VISF bbc_mods.dll / larp_loader::detour / MinHook / etc.)
    if (curBytes[0] == 0xE9) {
        int32_t rel = 0;
        std::memcpy(&rel, curBytes + 1, 4);
        const uintptr_t relay = static_cast<uintptr_t>(
            static_cast<intptr_t>(target + 5) + static_cast<intptr_t>(rel));
        if (!isExecutable(relay, 1)) {
            return TargetDetourMode::Invalid;
        }
        uint8_t relayBytes[14] = {};
        if (isExecutable(relay, 14) && guardedPeek(relay, relayBytes, 14) &&
            relayBytes[0] == 0xFF && relayBytes[1] == 0x25 &&
            relayBytes[2] == 0x00 && relayBytes[3] == 0x00 &&
            relayBytes[4] == 0x00 && relayBytes[5] == 0x00) {
            // Case 2A: relay is FF 25 00 00 00 00 <u64> (larp_loader::detour or our Case 2B near-relay)
            uint64_t existingDest = 0;
            std::memcpy(&existingDest, relayBytes + 6, 8);
            if (!isExecutable(static_cast<uintptr_t>(existingDest), 1)) {
                return TargetDetourMode::Invalid;
            }
            if (auto* ours = matchOurStubFromCodePtr<StubPageT>(static_cast<uintptr_t>(existingDest), magic, target)) {
                if (outExistingStub) *outExistingStub = ours;
                return TargetDetourMode::AlreadyOurs;
            }
            if (outChainTarget) *outChainTarget = existingDest;
            if (outPtrPatchAddr) *outPtrPatchAddr = relay + 6;
            return TargetDetourMode::PatchRelayPtr64;
        }
        // Case 2B: relay is arbitrary executable code within ±2GB
        if (auto* ours = matchOurStubFromCodePtr<StubPageT>(relay, magic, target)) {
            if (outExistingStub) *outExistingStub = ours;
            return TargetDetourMode::AlreadyOurs;
        }
        if (outChainTarget) *outChainTarget = static_cast<uint64_t>(relay);
        return TargetDetourMode::PatchNearE9;
    }

    return TargetDetourMode::Invalid;
}

inline void finalizePatchPlan(TargetDetourMode mode,
                              uintptr_t target,
                              size_t patchLen,
                              uintptr_t ptrPatchAddr,
                              uint8_t* nearRelay,
                              uint64_t stubAddr,
                              PreparedPatch& outPlan) {
    outPlan = PreparedPatch{};
    if (mode == TargetDetourMode::CleanPrologue) {
        outPlan.kind      = PatchKind::WriteCode;
        outPlan.patchAddr = target;
        outPlan.len       = patchLen;
        outPlan.guardLen  = patchLen;
        std::memset(outPlan.bytes, 0x90, sizeof(outPlan.bytes));
        outPlan.bytes[0] = 0xFF;
        outPlan.bytes[1] = 0x25;
        outPlan.bytes[2] = outPlan.bytes[3] = outPlan.bytes[4] = outPlan.bytes[5] = 0x00;
        std::memcpy(outPlan.bytes + 6, &stubAddr, 8);
    } else if (mode == TargetDetourMode::PatchTargetPtr64 || mode == TargetDetourMode::PatchRelayPtr64) {
        outPlan.kind      = PatchKind::AtomicPtr64;
        outPlan.patchAddr = ptrPatchAddr;
        outPlan.len       = sizeof(uint64_t);
        outPlan.ptrVal    = stubAddr;
    } else if (mode == TargetDetourMode::PatchNearE9 && nearRelay) {
        nearRelay[0] = 0xFF;
        nearRelay[1] = 0x25;
        nearRelay[2] = nearRelay[3] = nearRelay[4] = nearRelay[5] = 0x00;
        std::memcpy(nearRelay + 6, &stubAddr, 8);
        FlushInstructionCache(GetCurrentProcess(), nearRelay, 16);

        const int32_t newRel = static_cast<int32_t>(
            reinterpret_cast<intptr_t>(nearRelay) - static_cast<intptr_t>(target + 5));
        outPlan.kind      = PatchKind::WriteCode;
        outPlan.patchAddr = target;
        outPlan.len       = 5;
        outPlan.guardLen  = 5;
        outPlan.bytes[0]  = 0xE9;
        std::memcpy(outPlan.bytes + 1, &newRel, 4);
    }
}

// ============================================================================
//  1. PoseHookStub — Chainable Persistent Detour on SkeletonPose (0x04DA5740)
// ============================================================================
namespace pose_hook {

using PoseCallback = void (*)(uintptr_t skel, uintptr_t frame, uintptr_t map);

inline uint32_t           kSkelPoseRva = 0x04DA5740u;  // replaced only by skel::applyResolvedAddresses()
static constexpr size_t   kPatchSize   = 19;
static constexpr uint8_t  kOrigProlog[kPatchSize] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x56, 0x57, 0x55, 0x53,
    0x48, 0x81, 0xEC, 0x28, 0x01, 0x00, 0x00,
};

static constexpr uint64_t    kMagic  = 0x32534F504D54534FULL;  // "OSTMPOS2"
static constexpr const char* kEnvVar = "__OSTIMGTA_POSE_STUB_V2";

struct alignas(16) PoseStubPage {
    uint64_t         magic;
    uint64_t         target;
    void* volatile   activeHook;
    volatile LONG    inFlight;
    uint32_t         installed;
    uint8_t          saved[24];
    uint64_t         tramp;
    RUNTIME_FUNCTION rf;
    uint8_t          unwind[16];
    uint8_t          stub[0x68];
    uint8_t          trampCode[0x40];
};
static_assert(offsetof(PoseStubPage, unwind) % 4 == 0, "UNWIND_INFO must be 4-byte aligned");
static_assert(sizeof(PoseStubPage) <= 0x1000, "PoseStubPage must fit in one 4KB page");

inline PoseStubPage* g_stub = nullptr;

inline void emitBytes(uint8_t*& p, std::initializer_list<uint8_t> bytes) {
    for (uint8_t b : bytes) *p++ = b;
}

inline void emitRel32(uint8_t*& p, const volatile void* dest) {
    const int32_t rel = static_cast<int32_t>(
        reinterpret_cast<intptr_t>(const_cast<void*>(dest)) - reinterpret_cast<intptr_t>(p + 4));
    std::memcpy(p, &rel, 4);
    p += 4;
}

inline void buildStubPage(PoseStubPage* h, uintptr_t target, uint64_t chainTarget) {
    std::memset(h, 0, sizeof(*h));
    h->magic  = kMagic;
    h->target = target;
    std::memcpy(h->saved, reinterpret_cast<const void*>(target), kPatchSize);

    // Build trampoline: either chains to existing detour or runs original 19-byte prologue + jumps back.
    uint8_t* t = h->trampCode;
    if (chainTarget != 0) {
        emitBytes(t, {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00});
        std::memcpy(t, &chainTarget, 8);
    } else {
        std::memcpy(t, h->saved, kPatchSize);
        t += kPatchSize;
        emitBytes(t, {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00});
        const uint64_t resumeAddr = target + kPatchSize;
        std::memcpy(t, &resumeAddr, 8);
    }
    h->tramp = reinterpret_cast<uint64_t>(h->trampCode);

    // Verified x64 post-hook wrapper (SkeletonPose takes 3 register args: RCX=crSkeleton*, RDX=crFrame*, R8=boneFrameMap*):
    //   00: 53                    push rbx
    //   01: 56                    push rsi
    //   02: 57                    push rdi
    //   03: 41 54                 push r12
    //   05: 48 83 EC 28           sub  rsp, 0x28          ; 16-byte stack alignment + 32B shadow
    //   09: 48 89 CB              mov  rbx, rcx           ; save crSkeleton*
    //   0C: 48 89 D7              mov  rdi, rdx           ; save crFrame*
    //   0F: 4D 89 C4              mov  r12, r8            ; save boneFrameMap*
    //   12: FF 15 [tramp]         call qword ptr [tramp]  ; invoke original / chained SkeletonPose(rcx, rdx, r8)
    //   18: 48 89 C6              mov  rsi, rax           ; preserve return value
    //   1B: F0 FF 05 [inFlight]   lock inc dword ptr [inFlight]
    //   22: 48 8B 05 [activeHook] mov  rax, qword ptr [activeHook]
    //   29: 48 85 C0              test rax, rax
    //   2C: 74 0B                 jz   +11
    //   2E: 48 89 D9              mov  rcx, rbx           ; arg1 = crSkeleton*
    //   31: 48 89 FA              mov  rdx, rdi           ; arg2 = crFrame*
    //   34: 4D 89 E0              mov  r8, r12            ; arg3 = boneFrameMap*
    //   37: FF D0                 call rax                ; invoke activeHook(skel, frame, map)
    //   39: F0 FF 0D [inFlight]   lock dec dword ptr [inFlight]
    //   40: 48 89 F0              mov  rax, rsi
    //   43: 48 83 C4 28           add  rsp, 0x28
    //   47: 41 5C                 pop  r12
    //   49: 5F                    pop  rdi
    //   4A: 5E                    pop  rsi
    //   4B: 5B                    pop  rbx
    //   4C: C3                    ret
    uint8_t* p = h->stub;
    emitBytes(p, {0x53, 0x56, 0x57, 0x41, 0x54, 0x48, 0x83, 0xEC, 0x28,
                  0x48, 0x89, 0xCB, 0x48, 0x89, 0xD7, 0x4D, 0x89, 0xC4});
    emitBytes(p, {0xFF, 0x15}); emitRel32(p, &h->tramp);
    emitBytes(p, {0x48, 0x89, 0xC6, 0xF0, 0xFF, 0x05}); emitRel32(p, &h->inFlight);
    emitBytes(p, {0x48, 0x8B, 0x05}); emitRel32(p, &h->activeHook);
    emitBytes(p, {0x48, 0x85, 0xC0, 0x74, 0x0B,
                  0x48, 0x89, 0xD9, 0x48, 0x89, 0xFA, 0x4D, 0x89, 0xE0, 0xFF, 0xD0});
    emitBytes(p, {0xF0, 0xFF, 0x0D}); emitRel32(p, &h->inFlight);
    emitBytes(p, {0x48, 0x89, 0xF0, 0x48, 0x83, 0xC4, 0x28, 0x41, 0x5C, 0x5F, 0x5E, 0x5B, 0xC3});

    // UNWIND_INFO: Version=1, Flags=0, PrologSize=9, Codes=5:
    //   ALLOC_SMALL 0x28 @9, PUSH R12 @5, PUSH RDI @3, PUSH RSI @2, PUSH RBX @1
    const uint8_t uw[16] = {
        0x01, 0x09, 0x05, 0x00,
        0x09, 0x42,
        0x05, 0xC0,
        0x03, 0x70,
        0x02, 0x60,
        0x01, 0x30,
        0x00, 0x00,
    };
    std::memcpy(h->unwind, uw, sizeof(uw));

    const uintptr_t base = reinterpret_cast<uintptr_t>(h);
    h->rf.BeginAddress = static_cast<DWORD>(reinterpret_cast<uintptr_t>(h->stub) - base);
    h->rf.EndAddress   = static_cast<DWORD>(reinterpret_cast<uintptr_t>(p) - base);
    h->rf.UnwindData   = static_cast<DWORD>(reinterpret_cast<uintptr_t>(h->unwind) - base);
}

struct CodePatch {
    uintptr_t      target   = 0;
    const uint8_t* bytes    = nullptr;
    size_t         len      = 0;
    size_t         guardLen = 0;
};

// Suspends all other threads in the process ONCE to atomically check RIP safety
// and apply up to N code patches (eliminates N-1 redundant SuspendThread stalls).
// Returns: >=0 (number of threads seen) on success, -1 snapshot error, -2 RIP collision (retry), -3 VirtualProtect error.
inline int patchCodeBatchSuspended(const CodePatch* patches, int patchCount, bool* outApplied = nullptr) {
    if (!patches || patchCount <= 0) return 0;
    if (outApplied) {
        for (int p = 0; p < patchCount; ++p) outApplied[p] = false;
    }

    HANDLE threads[1024] = {};
    char   held[1024]    = {};
    int    count         = 0;
    const DWORD pid = GetCurrentProcessId();
    const DWORD me  = GetCurrentThreadId();

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID == pid && te.th32ThreadID != me && count < 1024) {
                HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
                if (th) threads[count++] = th;
            }
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);

    int result = 0;
    for (int i = 0; i < count; ++i) {
        held[i] = (SuspendThread(threads[i]) != static_cast<DWORD>(-1)) ? 1 : 0;
    }
    for (int i = 0; i < count && result == 0; ++i) {
        if (!held[i]) continue;
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(threads[i], &ctx)) {
            for (int p = 0; p < patchCount; ++p) {
                const uintptr_t t = patches[p].target;
                if (t && ctx.Rip >= t && ctx.Rip < t + patches[p].guardLen) {
                    result = -2;  // Retry: a thread's RIP is inside one of the patched prologues
                    break;
                }
            }
        }
    }
    if (result == 0) {
        bool anyFailed = false;
        const HANDLE proc = GetCurrentProcess();
        for (int p = 0; p < patchCount; ++p) {
            const CodePatch& cp = patches[p];
            if (!cp.target || !cp.bytes || cp.len == 0) continue;
            DWORD oldProt = 0;
            if (VirtualProtect(reinterpret_cast<void*>(cp.target), cp.len, PAGE_EXECUTE_READWRITE, &oldProt)) {
                std::memcpy(reinterpret_cast<void*>(cp.target), cp.bytes, cp.len);
                VirtualProtect(reinterpret_cast<void*>(cp.target), cp.len, oldProt, &oldProt);
                FlushInstructionCache(proc, reinterpret_cast<void*>(cp.target), cp.len);
                if (outApplied) outApplied[p] = true;
            } else {
                anyFailed = true;
            }
        }
        result = anyFailed ? -3 : 1;
    }
    for (int i = 0; i < count; ++i) {
        if (held[i]) ResumeThread(threads[i]);
        CloseHandle(threads[i]);
    }
    return (result == 1) ? count : result;
}

inline int patchCodeSuspended(uintptr_t target, const uint8_t* bytes, size_t n, size_t guardLen) {
    const CodePatch cp{target, bytes, n, guardLen};
    return patchCodeBatchSuspended(&cp, 1);
}

inline PoseStubPage* findExistingStub(uintptr_t target) {
    char envBuf[48] = {};
    const DWORD n = GetEnvironmentVariableA(kEnvVar, envBuf, static_cast<DWORD>(sizeof(envBuf)));
    if (n == 0 || n >= sizeof(envBuf)) return nullptr;
    const uintptr_t addr = static_cast<uintptr_t>(_strtoui64(envBuf, nullptr, 16));
    PoseStubPage probe{};
    if (addr < 0x10000 || !isReadable(addr, sizeof(PoseStubPage)) ||
        !guardedPeek(addr, &probe, sizeof(probe))) {
        return nullptr;
    }
    if (probe.magic != kMagic || probe.target != target) return nullptr;
    return reinterpret_cast<PoseStubPage*>(addr);
}

// Prepares the persistent stub page & patch plan without suspending threads.
// Sets outPlan.kind=PatchKind::None if already installed from this or a previous reload.
inline bool prepareInstall(uintptr_t gameBase, PreparedPatch& outPlan, bool* outChained = nullptr) {
    outPlan = PreparedPatch{};
    if (outChained) *outChained = false;
    if (!gameBase || kSkelPoseRva == 0) return false;
    const uintptr_t target = gameBase + kSkelPoseRva;

    if (!g_stub) g_stub = findExistingStub(target);
    if (g_stub && g_stub->installed) {
        return true;
    }

    uint64_t chainTarget = 0;
    uintptr_t ptrPatchAddr = 0;
    PoseStubPage* matchedOurs = nullptr;
    const TargetDetourMode mode = inspectTargetDetour<PoseStubPage>(
        target, kOrigProlog, kPatchSize, kMagic, &chainTarget, &ptrPatchAddr, &matchedOurs);
    if (mode == TargetDetourMode::Invalid) return false;
    if (mode == TargetDetourMode::AlreadyOurs && matchedOurs) {
        g_stub = matchedOurs;
        g_stub->installed = 1;
        char envBuf[48] = {};
        std::snprintf(envBuf, sizeof(envBuf), "%llX",
                      static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g_stub)));
        SetEnvironmentVariableA(kEnvVar, envBuf);
        return true;
    }
    if (mode != TargetDetourMode::CleanPrologue && outChained) {
        *outChained = true;
    }

    uint8_t* nearRelay = nullptr;
    if (mode == TargetDetourMode::PatchNearE9) {
        nearRelay = static_cast<uint8_t*>(allocNearExecutablePage(target));
        if (!nearRelay) return false;
        const int64_t delta = reinterpret_cast<intptr_t>(nearRelay) - static_cast<intptr_t>(target + 5);
        if (delta < INT32_MIN || delta > INT32_MAX) {
            VirtualFree(nearRelay, 0, MEM_RELEASE);
            return false;
        }
    }

    if (!g_stub) {
        auto* h = static_cast<PoseStubPage*>(
            VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (!h) {
            if (nearRelay) VirtualFree(nearRelay, 0, MEM_RELEASE);
            return false;
        }
        buildStubPage(h, target, chainTarget);
        FlushInstructionCache(GetCurrentProcess(), h, 0x1000);
        RtlAddFunctionTable(&h->rf, 1, reinterpret_cast<DWORD64>(h));
        char envBuf[48] = {};
        std::snprintf(envBuf, sizeof(envBuf), "%llX",
                      static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(h)));
        SetEnvironmentVariableA(kEnvVar, envBuf);
        g_stub = h;
    }

    finalizePatchPlan(mode, target, kPatchSize, ptrPatchAddr, nearRelay,
                      reinterpret_cast<uint64_t>(g_stub->stub), outPlan);
    return outPlan.kind != PatchKind::None;
}

// Lazily installs (or reattaches across reload) the persistent detour on SkeletonPose (0x04DA5740).
// Returns true if ready to accept callbacks.
inline bool install(uintptr_t gameBase, bool* outChained = nullptr) {
    PreparedPatch plan{};
    if (!prepareInstall(gameBase, plan, outChained)) return false;
    if (plan.kind == PatchKind::None) return true;

    if (plan.kind == PatchKind::AtomicPtr64) {
        if (!applyAtomicPtr64(plan.patchAddr, plan.ptrVal)) return false;
        g_stub->installed = 1;
        return true;
    }

    int res = -2;
    for (int attempt = 0; attempt < 24 && res == -2; ++attempt) {
        res = patchCodeSuspended(plan.patchAddr, plan.bytes, plan.len, plan.guardLen);
        if (res == -2) SwitchToThread();
    }
    if (res < 0) return false;
    g_stub->installed = 1;
    return true;
}

inline void setCallback(PoseCallback cb) {
    if (g_stub && g_stub->installed) {
        InterlockedExchangePointer(&g_stub->activeHook, reinterpret_cast<void*>(cb));
    }
}

inline void detach(uintptr_t gameBase, bool waitForDrain) {
    if (!g_stub && gameBase) {
        g_stub = findExistingStub(gameBase + kSkelPoseRva);
    }
    if (!g_stub) return;
    InterlockedExchangePointer(&g_stub->activeHook, nullptr);
    if (!waitForDrain) return;
    const ULONGLONG t0 = GetTickCount64();
    uint32_t spins = 0;
    while (InterlockedCompareExchange(&g_stub->inFlight, 0, 0) > 0 &&
           (GetTickCount64() - t0) < 1000ULL) {
        if (spins < 256u) {
            ++spins;
            SwitchToThread();
        } else {
            Sleep(1);
        }
    }
}

inline bool isInstalled() { return g_stub != nullptr && g_stub->installed != 0; }

}  // namespace pose_hook

// ============================================================================
//  1b. JobHook — Persistent Chainable Post-Hooks on PoseJob (0x048AB3F0),
//      CopyJob (0x048ADB00), and CollectHairColliders (0x0518B610)!
// ============================================================================
namespace job_hook {

using JobCallback = void (*)(uintptr_t job);

static constexpr uint32_t kPoseJobRva = 0x048AB3F0u;
static constexpr size_t   kPoseJobLen = 15;
static constexpr uint8_t  kPoseJobOrig[kPoseJobLen] = {
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53,
    0x48, 0x83, 0xEC, 0x30,
    0x48, 0x8B, 0x41, 0x40,
};

static constexpr uint32_t kCopyJobRva = 0x048ADB00u;
static constexpr size_t   kCopyJobLen = 16;
static constexpr uint8_t  kCopyJobOrig[kCopyJobLen] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x56, 0x57, 0x55, 0x53,
    0x48, 0x83, 0xEC, 0x38,
};

// CollectHairColliders (RVA 0x0518B610):
//   push rsi; push rdi; sub rsp, 0x128; mov dword ptr [rcx+0xC4], 0  (19 bytes, zero RIP-rel)
static constexpr uint32_t kHairCollectRva = 0x0518B610u;
static constexpr size_t   kHairCollectLen = 19;
static constexpr uint8_t  kHairCollectOrig[kHairCollectLen] = {
    0x56, 0x57,
    0x48, 0x81, 0xEC, 0x28, 0x01, 0x00, 0x00,
    0xC7, 0x81, 0xC4, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

struct alignas(16) JobStubPage {
    uint64_t         magic;
    uint64_t         target;
    void* volatile   activeHook;
    volatile LONG    inFlight;
    uint32_t         installed;
    uint8_t          saved[24];
    uint64_t         tramp;
    RUNTIME_FUNCTION rf;
    uint8_t          unwind[12];
    uint8_t          stub[0x68];
    uint8_t          trampCode[0x40];
};
static_assert(offsetof(JobStubPage, unwind) % 4 == 0, "UNWIND_INFO must be 4-byte aligned");
static_assert(sizeof(JobStubPage) <= 0x1000, "JobStubPage must fit in one 4KB page");

struct Slot {
    const char*    envVar;
    uint64_t       magic;
    uint32_t       rva;
    size_t         patchLen;
    const uint8_t* origBytes;
    JobStubPage*   stub;
    // Custom stub builder; nullptr = buildJobStub (1-arg post-hook)
    void (*build)(JobStubPage*, uint64_t magic, uintptr_t target, size_t patchLen, uint64_t chainTarget) = nullptr;
};

inline Slot g_poseJob = {
    "__OSTIMGTA_PJOB_STUB_V1", 0x31424F4A504D544FULL, kPoseJobRva, kPoseJobLen, kPoseJobOrig, nullptr
};
inline Slot g_copyJob = {
    "__OSTIMGTA_CJOB_STUB_V1", 0x31424F4A434D544FULL, kCopyJobRva, kCopyJobLen, kCopyJobOrig, nullptr
};
inline Slot g_hairCollectJob = {
    "__OSTIMGTA_HAIRCOL_STUB_V1", 0x314C4F4352494148ULL, kHairCollectRva, kHairCollectLen, kHairCollectOrig, nullptr
};

inline void buildJobStub(JobStubPage* h, uint64_t magic, uintptr_t target, size_t patchLen, uint64_t chainTarget) {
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

    // Verified 1-arg x64 post-hook (preserves RCX=job, RAX=return value):
    //   push rbx; push rsi; sub rsp, 0x28; mov rbx, rcx
    //   call [tramp]; mov rsi, rax
    //   lock inc [inFlight]; mov rax, [activeHook]; test rax, rax; jz +5; mov rcx, rbx; call rax
    //   lock dec [inFlight]; mov rax, rsi; add rsp, 0x28; pop rsi; pop rbx; ret
    uint8_t* p = h->stub;
    pose_hook::emitBytes(p, {0x53, 0x56, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xCB});
    pose_hook::emitBytes(p, {0xFF, 0x15}); pose_hook::emitRel32(p, &h->tramp);
    pose_hook::emitBytes(p, {0x48, 0x89, 0xC6, 0xF0, 0xFF, 0x05}); pose_hook::emitRel32(p, &h->inFlight);
    pose_hook::emitBytes(p, {0x48, 0x8B, 0x05}); pose_hook::emitRel32(p, &h->activeHook);
    pose_hook::emitBytes(p, {0x48, 0x85, 0xC0, 0x74, 0x05, 0x48, 0x89, 0xD9, 0xFF, 0xD0});
    pose_hook::emitBytes(p, {0xF0, 0xFF, 0x0D}); pose_hook::emitRel32(p, &h->inFlight);
    pose_hook::emitBytes(p, {0x48, 0x89, 0xF0, 0x48, 0x83, 0xC4, 0x28, 0x5E, 0x5B, 0xC3});

    const uint8_t uw[12] = {0x01, 0x06, 0x03, 0x00, 0x06, 0x42, 0x02, 0x60, 0x01, 0x30, 0x00, 0x00};
    std::memcpy(h->unwind, uw, sizeof(uw));

    const uintptr_t base = reinterpret_cast<uintptr_t>(h);
    h->rf.BeginAddress = static_cast<DWORD>(reinterpret_cast<uintptr_t>(h->stub) - base);
    h->rf.EndAddress   = static_cast<DWORD>(reinterpret_cast<uintptr_t>(p) - base);
    h->rf.UnwindData   = static_cast<DWORD>(reinterpret_cast<uintptr_t>(h->unwind) - base);
}

inline JobStubPage* findExisting(const Slot& s, uintptr_t target) {
    char envBuf[48] = {};
    const DWORD n = GetEnvironmentVariableA(s.envVar, envBuf, static_cast<DWORD>(sizeof(envBuf)));
    if (n == 0 || n >= sizeof(envBuf)) return nullptr;
    const uintptr_t addr = static_cast<uintptr_t>(_strtoui64(envBuf, nullptr, 16));
    JobStubPage probe{};
    if (addr < 0x10000 || !isReadable(addr, sizeof(JobStubPage)) || !guardedPeek(addr, &probe, sizeof(probe))) {
        return nullptr;
    }
    if (probe.magic != s.magic || probe.target != target) return nullptr;
    return reinterpret_cast<JobStubPage*>(addr);
}

inline bool prepareSlot(Slot& s, uintptr_t gameBase, PreparedPatch& outPlan) {
    outPlan = PreparedPatch{};
    if (!gameBase || s.rva == 0 || s.patchLen < 14 || s.patchLen > sizeof(JobStubPage::saved)) return false;
    const uintptr_t target = gameBase + s.rva;
    if (!s.stub) s.stub = findExisting(s, target);
    if (s.stub && s.stub->installed) {
        return true;
    }

    uint64_t chainTarget = 0;
    uintptr_t ptrPatchAddr = 0;
    JobStubPage* matchedOurs = nullptr;
    const TargetDetourMode mode = inspectTargetDetour<JobStubPage>(
        target, s.origBytes, s.patchLen, s.magic, &chainTarget, &ptrPatchAddr, &matchedOurs);
    if (mode == TargetDetourMode::Invalid) return false;
    if (mode == TargetDetourMode::AlreadyOurs && matchedOurs) {
        s.stub = matchedOurs;
        s.stub->installed = 1;
        char envBuf[48] = {};
        std::snprintf(envBuf, sizeof(envBuf), "%llX",
                      static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(s.stub)));
        SetEnvironmentVariableA(s.envVar, envBuf);
        return true;
    }

    uint8_t* nearRelay = nullptr;
    if (mode == TargetDetourMode::PatchNearE9) {
        nearRelay = static_cast<uint8_t*>(allocNearExecutablePage(target));
        if (!nearRelay) return false;
        const int64_t delta = reinterpret_cast<intptr_t>(nearRelay) - static_cast<intptr_t>(target + 5);
        if (delta < INT32_MIN || delta > INT32_MAX) {
            VirtualFree(nearRelay, 0, MEM_RELEASE);
            return false;
        }
    }

    if (!s.stub) {
        auto* h = static_cast<JobStubPage*>(
            VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (!h) {
            if (nearRelay) VirtualFree(nearRelay, 0, MEM_RELEASE);
            return false;
        }
        (s.build ? s.build : &buildJobStub)(h, s.magic, target, s.patchLen, chainTarget);
        FlushInstructionCache(GetCurrentProcess(), h, 0x1000);
        RtlAddFunctionTable(&h->rf, 1, reinterpret_cast<DWORD64>(h));
        char envBuf[48] = {};
        std::snprintf(envBuf, sizeof(envBuf), "%llX",
                      static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(h)));
        SetEnvironmentVariableA(s.envVar, envBuf);
        s.stub = h;
    }

    finalizePatchPlan(mode, target, s.patchLen, ptrPatchAddr, nearRelay,
                      reinterpret_cast<uint64_t>(s.stub->stub), outPlan);
    return outPlan.kind != PatchKind::None;
}

inline bool installSlot(Slot& s, uintptr_t gameBase, JobCallback cb) {
    PreparedPatch plan{};
    if (!prepareSlot(s, gameBase, plan)) return false;
    if (plan.kind == PatchKind::AtomicPtr64) {
        if (!applyAtomicPtr64(plan.patchAddr, plan.ptrVal)) return false;
        s.stub->installed = 1;
    } else if (plan.kind == PatchKind::WriteCode) {
        int res = -2;
        for (int attempt = 0; attempt < 24 && res == -2; ++attempt) {
            res = pose_hook::patchCodeSuspended(plan.patchAddr, plan.bytes, plan.len, plan.guardLen);
            if (res == -2) SwitchToThread();
        }
        if (res < 0) return false;
        s.stub->installed = 1;
    }
    InterlockedExchangePointer(&s.stub->activeHook, reinterpret_cast<void*>(cb));
    return true;
}

inline void detachSlot(Slot& s, uintptr_t gameBase, bool waitForDrain) {
    if (!s.stub && gameBase) s.stub = findExisting(s, gameBase + s.rva);
    if (!s.stub) return;
    InterlockedExchangePointer(&s.stub->activeHook, nullptr);
    if (!waitForDrain) return;
    const ULONGLONG t0 = GetTickCount64();
    uint32_t spins = 0;
    while (InterlockedCompareExchange(&s.stub->inFlight, 0, 0) > 0 &&
           (GetTickCount64() - t0) < 1000ULL) {
        if (spins < 256u) {
            ++spins;
            SwitchToThread();
        } else {
            Sleep(1);
        }
    }
}

}  // namespace job_hook

// ============================================================================
//  1c. ExprHook — Persistent Chainable Pre-Hook on crExpressions::ProcessAll (0x0011B580)
//      Runs BEFORE Rockstar's FaceEngine evaluates facial expressions, preserving ALL
//      register (RCX..R9, XMM0..XMM3) and stack arguments ([RSP+0x28]+) via tail-JMP.
// ============================================================================
namespace expr_hook {

using ExprCallback = void (*)(uintptr_t frameProxy);

// Verified GTA VI 1.0.2.1 (stamp=1794606036, SizeOfImage=0x0B06D000) prologue at RVA 0x0011B580:
//   push rbp; push r15..r12; push rsi; push rdi; push rbx; sub rsp, 0x78  (16 bytes, zero RIP-rel)
inline uint32_t           kExprProcessAllRva = 0x0011B580u;  // replaced only by skel::applyResolvedAddresses()
static constexpr size_t   kPatchSize         = 16;
static constexpr uint8_t  kOrigProlog[kPatchSize] = {
    0x55,
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x56, 0x57, 0x53,
    0x48, 0x83, 0xEC, 0x78,
};

static constexpr uint64_t    kMagic  = 0x315250584D54534FULL;  // "OSTMXPR1"
static constexpr const char* kEnvVar = "__OSTIMGTA_EXPR_HOOK_V1";

struct alignas(16) ExprStubPage {
    uint64_t         magic;
    uint64_t         target;
    void* volatile   activeHook;
    volatile LONG    inFlight;
    uint32_t         installed;
    uint8_t          saved[24];
    uint64_t         tramp;
    RUNTIME_FUNCTION rf;
    uint8_t          unwind[16];
    uint8_t          stub[0x80];
    uint8_t          trampCode[0x40];
};
static_assert(offsetof(ExprStubPage, unwind) % 4 == 0, "UNWIND_INFO must be 4-byte aligned");
static_assert(sizeof(ExprStubPage) <= 0x1000, "ExprStubPage must fit in one 4KB page");

inline ExprStubPage* g_stub = nullptr;

inline void buildExprStub(ExprStubPage* h, uintptr_t target, uint64_t chainTarget) {
    std::memset(h, 0, sizeof(*h));
    h->magic  = kMagic;
    h->target = target;
    std::memcpy(h->saved, reinterpret_cast<const void*>(target), kPatchSize);

    uint8_t* t = h->trampCode;
    if (chainTarget != 0) {
        pose_hook::emitBytes(t, {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00});
        std::memcpy(t, &chainTarget, 8);
    } else {
        std::memcpy(t, h->saved, kPatchSize);
        t += kPatchSize;
        pose_hook::emitBytes(t, {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00});
        const uint64_t resumeAddr = target + kPatchSize;
        std::memcpy(t, &resumeAddr, 8);
    }
    h->tramp = reinterpret_cast<uint64_t>(h->trampCode);

    // Verified x64 pre-hook wrapper (crExpressions::ProcessAll takes RCX=this, RDX=frame_proxy,
    // R8, R9, and stack arg5+ at [orig_rsp+0x28]):
    //   00: 51                    push rcx
    //   01: 52                    push rdx
    //   02: 41 50                 push r8
    //   04: 41 51                 push r9
    //   06: 48 83 EC 68           sub  rsp, 0x68          ; 16-byte stack align + 32B shadow + 64B XMM0..3
    //   0A: F0 FF 05 [inFlight]   lock inc dword ptr [inFlight]
    //   11: 48 8B 05 [activeHook] mov  rax, qword ptr [activeHook]
    //   18: 48 85 C0              test rax, rax
    //   1B: 74 2D                 jz   +0x2D (skip XMM save + callback + XMM restore)
    //   1D: 0F 29 44 24 20        movaps [rsp+0x20], xmm0
    //   22: 0F 29 4C 24 30        movaps [rsp+0x30], xmm1
    //   27: 0F 29 54 24 40        movaps [rsp+0x40], xmm2
    //   2C: 0F 29 5C 24 50        movaps [rsp+0x50], xmm3
    //   31: 48 89 D1              mov  rcx, rdx           ; arg1 = frame_proxy
    //   34: FF D0                 call rax
    //   36: 0F 28 44 24 20        movaps xmm0, [rsp+0x20]
    //   3B: 0F 28 4C 24 30        movaps xmm1, [rsp+0x30]
    //   40: 0F 28 54 24 40        movaps xmm2, [rsp+0x40]
    //   45: 0F 28 5C 24 50        movaps xmm3, [rsp+0x50]
    //   4A: F0 FF 0D [inFlight]   lock dec dword ptr [inFlight]
    //   51: 48 83 C4 68           add  rsp, 0x68
    //   55: 41 59                 pop  r9
    //   57: 41 58                 pop  r8
    //   59: 5A                    pop  rdx
    //   5A: 59                    pop  rcx
    //   5B: FF 25 [tramp]         jmp  qword ptr [tramp]  ; tail-call original/chained ProcessAll
    uint8_t* p = h->stub;
    pose_hook::emitBytes(p, {0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x48, 0x83, 0xEC, 0x68});
    pose_hook::emitBytes(p, {0xF0, 0xFF, 0x05}); pose_hook::emitRel32(p, &h->inFlight);
    pose_hook::emitBytes(p, {0x48, 0x8B, 0x05}); pose_hook::emitRel32(p, &h->activeHook);
    pose_hook::emitBytes(p, {0x48, 0x85, 0xC0, 0x74, 0x2D,
                             0x0F, 0x29, 0x44, 0x24, 0x20,
                             0x0F, 0x29, 0x4C, 0x24, 0x30,
                             0x0F, 0x29, 0x54, 0x24, 0x40,
                             0x0F, 0x29, 0x5C, 0x24, 0x50,
                             0x48, 0x89, 0xD1, 0xFF, 0xD0,
                             0x0F, 0x28, 0x44, 0x24, 0x20,
                             0x0F, 0x28, 0x4C, 0x24, 0x30,
                             0x0F, 0x28, 0x54, 0x24, 0x40,
                             0x0F, 0x28, 0x5C, 0x24, 0x50});
    pose_hook::emitBytes(p, {0xF0, 0xFF, 0x0D}); pose_hook::emitRel32(p, &h->inFlight);
    pose_hook::emitBytes(p, {0x48, 0x83, 0xC4, 0x68, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59});
    pose_hook::emitBytes(p, {0xFF, 0x25}); pose_hook::emitRel32(p, &h->tramp);

    // UNWIND_INFO: Version=1, PrologSize=10 (0x0A), Codes=5:
    //   ALLOC_SMALL 0x68 @0x0A, PUSH R9 @0x06, PUSH R8 @0x04, PUSH RDX @0x02, PUSH RCX @0x01
    const uint8_t uw[16] = {
        0x01, 0x0A, 0x05, 0x00,
        0x0A, 0xC2,
        0x06, 0x90,
        0x04, 0x80,
        0x02, 0x20,
        0x01, 0x10,
        0x00, 0x00,
    };
    std::memcpy(h->unwind, uw, sizeof(uw));

    const uintptr_t base = reinterpret_cast<uintptr_t>(h);
    h->rf.BeginAddress = static_cast<DWORD>(reinterpret_cast<uintptr_t>(h->stub) - base);
    h->rf.EndAddress   = static_cast<DWORD>(reinterpret_cast<uintptr_t>(p) - base);
    h->rf.UnwindData   = static_cast<DWORD>(reinterpret_cast<uintptr_t>(h->unwind) - base);
}

inline ExprStubPage* findExistingStub(uintptr_t target) {
    char envBuf[48] = {};
    const DWORD n = GetEnvironmentVariableA(kEnvVar, envBuf, static_cast<DWORD>(sizeof(envBuf)));
    if (n == 0 || n >= sizeof(envBuf)) return nullptr;
    const uintptr_t addr = static_cast<uintptr_t>(_strtoui64(envBuf, nullptr, 16));
    ExprStubPage probe{};
    if (addr < 0x10000 || !isReadable(addr, sizeof(ExprStubPage)) ||
        !guardedPeek(addr, &probe, sizeof(probe))) {
        return nullptr;
    }
    if (probe.magic != kMagic || probe.target != target) return nullptr;
    return reinterpret_cast<ExprStubPage*>(addr);
}

inline bool prepareInstall(uintptr_t gameBase, PreparedPatch& outPlan, bool* outChained = nullptr) {
    outPlan = PreparedPatch{};
    if (outChained) *outChained = false;
    if (!gameBase || kExprProcessAllRva == 0) return false;
    const uintptr_t target = gameBase + kExprProcessAllRva;

    if (!g_stub) g_stub = findExistingStub(target);
    if (g_stub && g_stub->installed) {
        return true;
    }

    uint64_t chainTarget = 0;
    uintptr_t ptrPatchAddr = 0;
    ExprStubPage* matchedOurs = nullptr;
    const TargetDetourMode mode = inspectTargetDetour<ExprStubPage>(
        target, kOrigProlog, kPatchSize, kMagic, &chainTarget, &ptrPatchAddr, &matchedOurs);
    if (mode == TargetDetourMode::Invalid) return false;
    if (mode == TargetDetourMode::AlreadyOurs && matchedOurs) {
        g_stub = matchedOurs;
        g_stub->installed = 1;
        char envBuf[48] = {};
        std::snprintf(envBuf, sizeof(envBuf), "%llX",
                      static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g_stub)));
        SetEnvironmentVariableA(kEnvVar, envBuf);
        return true;
    }
    if (mode != TargetDetourMode::CleanPrologue && outChained) {
        *outChained = true;
    }

    uint8_t* nearRelay = nullptr;
    if (mode == TargetDetourMode::PatchNearE9) {
        nearRelay = static_cast<uint8_t*>(allocNearExecutablePage(target));
        if (!nearRelay) return false;
        const int64_t delta = reinterpret_cast<intptr_t>(nearRelay) - static_cast<intptr_t>(target + 5);
        if (delta < INT32_MIN || delta > INT32_MAX) {
            VirtualFree(nearRelay, 0, MEM_RELEASE);
            return false;
        }
    }

    if (!g_stub) {
        auto* h = static_cast<ExprStubPage*>(
            VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (!h) {
            if (nearRelay) VirtualFree(nearRelay, 0, MEM_RELEASE);
            return false;
        }
        buildExprStub(h, target, chainTarget);
        FlushInstructionCache(GetCurrentProcess(), h, 0x1000);
        RtlAddFunctionTable(&h->rf, 1, reinterpret_cast<DWORD64>(h));
        char envBuf[48] = {};
        std::snprintf(envBuf, sizeof(envBuf), "%llX",
                      static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(h)));
        SetEnvironmentVariableA(kEnvVar, envBuf);
        g_stub = h;
    }

    finalizePatchPlan(mode, target, kPatchSize, ptrPatchAddr, nearRelay,
                      reinterpret_cast<uint64_t>(g_stub->stub), outPlan);
    return outPlan.kind != PatchKind::None;
}

inline void setCallback(ExprCallback cb) {
    if (g_stub && g_stub->installed) {
        InterlockedExchangePointer(&g_stub->activeHook, reinterpret_cast<void*>(cb));
    }
}

inline void detach(uintptr_t gameBase, bool waitForDrain) {
    if (!g_stub && gameBase) {
        g_stub = findExistingStub(gameBase + kExprProcessAllRva);
    }
    if (!g_stub) return;
    InterlockedExchangePointer(&g_stub->activeHook, nullptr);
    if (!waitForDrain) return;
    const ULONGLONG t0 = GetTickCount64();
    uint32_t spins = 0;
    while (InterlockedCompareExchange(&g_stub->inFlight, 0, 0) > 0 &&
           (GetTickCount64() - t0) < 1000ULL) {
        if (spins < 256u) {
            ++spins;
            SwitchToThread();
        } else {
            Sleep(1);
        }
    }
}

inline bool isInstalled() { return g_stub != nullptr && g_stub->installed != 0; }

}  // namespace expr_hook

// Atomically installs SkeletonPose + PoseJob + CopyJob + CollectHairColliders + ExprProcessAll in ONE
// SuspendThread pass (cutting multi-hook DX12/Streamline stalls down to a single pass).
inline bool installAllHooksBatch(uintptr_t gameBase,
                                 pose_hook::PoseCallback poseCb,
                                 job_hook::JobCallback poseJobCb,
                                 job_hook::JobCallback copyJobCb,
                                 job_hook::JobCallback hairColCb,
                                 bool* outChained = nullptr,
                                 bool* outHairColOk = nullptr,
                                 expr_hook::ExprCallback exprCb = nullptr,
                                 bool* outExprOk = nullptr,
                                 bool* outExprChained = nullptr) {
    if (outChained) *outChained = false;
    if (outHairColOk) *outHairColOk = false;
    if (outExprOk) *outExprOk = false;
    if (outExprChained) *outExprChained = false;
    if (!gameBase) return false;

    PreparedPatch plans[5] = {};
    bool ok[5] = {};

    ok[0] = pose_hook::prepareInstall(gameBase, plans[0], outChained);
    if (!ok[0]) return false;

    job_hook::Slot* slots[3] = {
        &job_hook::g_poseJob,
        &job_hook::g_copyJob,
        &job_hook::g_hairCollectJob,
    };
    job_hook::JobCallback cbs[3] = {poseJobCb, copyJobCb, hairColCb};
    for (int j = 0; j < 3; ++j) {
        ok[j + 1] = job_hook::prepareSlot(*slots[j], gameBase, plans[j + 1]);
    }
    if (exprCb != nullptr) {
        ok[4] = expr_hook::prepareInstall(gameBase, plans[4], outExprChained);
    }

    auto markInstalled = [&](int owner) {
        if (owner == 0) {
            if (pose_hook::g_stub) pose_hook::g_stub->installed = 1;
        } else if (owner == 4) {
            if (expr_hook::g_stub) expr_hook::g_stub->installed = 1;
        } else {
            job_hook::Slot* s = slots[owner - 1];
            if (s->stub) s->stub->installed = 1;
        }
    };

    pose_hook::CodePatch patches[5] = {};
    int patchOwner[5] = {};
    int patchCount = 0;

    for (int owner = 0; owner < 5; ++owner) {
        if (!ok[owner]) continue;
        const PreparedPatch& pl = plans[owner];
        if (pl.kind == PatchKind::AtomicPtr64) {
            if (applyAtomicPtr64(pl.patchAddr, pl.ptrVal)) {
                markInstalled(owner);
            } else if (owner == 0) {
                return false;
            }
        } else if (pl.kind == PatchKind::WriteCode) {
            patches[patchCount] = {
                pl.patchAddr, pl.bytes, pl.len, pl.guardLen
            };
            patchOwner[patchCount++] = owner;
        }
    }

    if (patchCount > 0) {
        bool applied[5] = {};
        int res = -2;
        for (int attempt = 0; attempt < 24 && res == -2; ++attempt) {
            res = pose_hook::patchCodeBatchSuspended(patches, patchCount, applied);
            if (res == -2) SwitchToThread();
        }
        if (res < 0 && plans[0].kind == PatchKind::WriteCode && !applied[0]) {
            return false;
        }
        for (int p = 0; p < patchCount; ++p) {
            if (applied[p]) {
                markInstalled(patchOwner[p]);
            }
        }
    }

    if (!pose_hook::isInstalled()) return false;
    pose_hook::setCallback(poseCb);

    for (int j = 0; j < 3; ++j) {
        if (slots[j]->stub && slots[j]->stub->installed) {
            InterlockedExchangePointer(&slots[j]->stub->activeHook, reinterpret_cast<void*>(cbs[j]));
        }
    }
    if (exprCb != nullptr && expr_hook::isInstalled()) {
        expr_hook::setCallback(exprCb);
    }
    if (outHairColOk) {
        *outHairColOk = (job_hook::g_hairCollectJob.stub && job_hook::g_hairCollectJob.stub->installed != 0);
    }
    if (outExprOk) {
        *outExprOk = expr_hook::isInstalled();
    }
    return true;
}

// ============================================================================
//  2. KbFilterStub — Persistent IAT Input Filter (vodka.exe + SDL3.dll)
// ============================================================================
namespace kb_filter {

enum class FilterMode : uint32_t {
    None           = 0u,
    MenuKeys       = 1u << 0,  // Swallow menu navigation keys (arrows/Enter/Backspace/Esc/custom)
    FreeCamKeys    = 1u << 1,  // Swallow movement keys (WASD/QE/Space/Ctrl/Shift/Alt/arrows) during FreeCam
    MenuAndFreeCam = (1u << 0) | (1u << 1),
    AllKeys        = 1u << 2,  // Swallow all keyboard keys (except mouse buttons)
    SceneActive    = 1u << 3,  // Scene is running: enable custom predicate (weapon wheel/slots + Cine/POV keys)
};

inline constexpr FilterMode operator|(FilterMode a, FilterMode b) {
    return static_cast<FilterMode>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

inline constexpr FilterMode operator&(FilterMode a, FilterMode b) {
    return static_cast<FilterMode>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}

inline constexpr bool hasMode(FilterMode m, FilterMode flag) {
    return (static_cast<uint32_t>(m) & static_cast<uint32_t>(flag)) != 0u;
}

using CustomKeyPredicate = bool (*)(int vk);

inline std::atomic<uint32_t>           g_mode{static_cast<uint32_t>(FilterMode::None)};
inline std::atomic<DWORD>              g_toggleVk{0};
inline std::atomic<CustomKeyPredicate> g_customPred{nullptr};

inline void setMode(FilterMode m) { g_mode.store(static_cast<uint32_t>(m), std::memory_order_relaxed); }
inline FilterMode getMode()       { return static_cast<FilterMode>(g_mode.load(std::memory_order_relaxed)); }
inline void setToggleVk(DWORD vk) { g_toggleVk.store(vk, std::memory_order_relaxed); }
inline void setCustomPredicate(CustomKeyPredicate fn) { g_customPred.store(fn, std::memory_order_relaxed); }

inline bool shouldBlockKey(int vk) {
    const FilterMode mode = getMode();
    if (mode == FilterMode::None) return false;
    if (vk <= 0 || vk >= 256) return false;
    // Never block mouse buttons here
    if (vk >= VK_LBUTTON && vk <= VK_XBUTTON2) return false;

    const CustomKeyPredicate pred = g_customPred.load(std::memory_order_relaxed);
    if (pred && pred(vk)) return true;

    const DWORD tVk = g_toggleVk.load(std::memory_order_relaxed);
    if (tVk && static_cast<DWORD>(vk) == tVk) return true;

    if (hasMode(mode, FilterMode::AllKeys)) return true;

    if (hasMode(mode, FilterMode::MenuKeys)) {
        switch (vk) {
        case VK_UP:
        case VK_DOWN:
        case VK_LEFT:
        case VK_RIGHT:
        case VK_RETURN:
        case VK_SPACE:
        case VK_BACK:
        case VK_ESCAPE:
        case VK_OEM_COMMA:
        case VK_OEM_PERIOD:
        case VK_END:
            return true;
        default:
            break;
        }
    }

    if (hasMode(mode, FilterMode::FreeCamKeys)) {
        switch (vk) {
        case 'W': case 'A': case 'S': case 'D':
        case 'Q': case 'E': case 'R': case 'F':
        case 'C': case 'Z': case 'X':
        case VK_SPACE:
        case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT:
        case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
        case VK_MENU: case VK_LMENU: case VK_RMENU:
        case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT:
            return true;
        default:
            break;
        }
    }
    return false;
}

using AsyncKeyFn = SHORT(WINAPI*)(int);
using KeyStateFn = SHORT(WINAPI*)(int);
using KbdStateFn = BOOL(WINAPI*)(PBYTE);
using RawInputFn = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using PeekMsgWFn = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT, UINT);

// Mouse wheel capture for Normal-Mode Scene Zoom (zero-alloc, reload-safe)
inline std::atomic<bool>      g_captureWheel{false};
inline std::atomic<int>       g_wheelDelta{0};
inline std::atomic<ULONGLONG> g_lastRawWheelMs{0};
inline std::atomic<ULONGLONG> g_lastPeekWheelMs{0};
inline std::atomic<ULONGLONG> g_lastLlWheelMs{0};
inline std::atomic<uint32_t>  g_llWheelCount{0};

// Diagnostic / test switch: when true, primary IAT raw-mouse and wheel hooks are
// bypassed so the independent fallback path (WH_MOUSE_LL wheel + gameplay-cam look)
// is exercised exclusively (simulating another mod like vi-emotes-pose overwriting IAT).
inline std::atomic<bool>      g_forceInputFallback{false};

inline void setWheelCapture(bool enable) {
    g_captureWheel.store(enable, std::memory_order_relaxed);
}
inline int consumeWheelDelta() {
    return g_wheelDelta.exchange(0, std::memory_order_relaxed);
}
// Relative mouse motion straight from Raw Input (the game keeps the cursor centred, and its gameplay camera stops at
// its own pitch limit, so neither can drive our scene cameras past that limit).
inline std::atomic<int> g_rawMouseDx{0};
inline std::atomic<int> g_rawMouseDy{0};
inline std::atomic<ULONGLONG> g_lastRawMoveMs{0};
inline void consumeRawMouse(int& dx, int& dy) {
    dx = g_rawMouseDx.exchange(0, std::memory_order_relaxed);
    dy = g_rawMouseDy.exchange(0, std::memory_order_relaxed);
}

// Independent low-level mouse hook (WH_MOUSE_LL) on a dedicated message thread.
// Captures WM_MOUSEWHEEL cleanly even if another mod (e.g. vi-emotes-pose universal input gate)
// overwrites/bypasses game.exe & SDL3.dll IAT entries for GetRawInputData / PeekMessageW.
// Always forwards via CallNextHookEx so it never blocks other mods or desktop apps.
inline std::atomic<bool>  g_llMouseRunning{false};
inline std::atomic<bool>  g_llMouseInstalled{false};
inline HANDLE             g_llMouseThread = nullptr;
inline DWORD              g_llMouseTid    = 0;

struct LlMouseInitCtx {
    HANDLE readyEvt = nullptr;
};

inline LRESULT CALLBACK lowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && g_llMouseRunning.load(std::memory_order_relaxed) &&
        wParam == WM_MOUSEWHEEL && lParam != 0 &&
        g_captureWheel.load(std::memory_order_relaxed)) {
        const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
        const SHORT delta = static_cast<SHORT>(HIWORD(ms->mouseData));
        if (delta != 0) {
            const bool forceFb = g_forceInputFallback.load(std::memory_order_relaxed);
            const ULONGLONG nowMs  = GetTickCount64();
            const ULONGLONG rawMs  = g_lastRawWheelMs.load(std::memory_order_relaxed);
            const ULONGLONG peekMs = g_lastPeekWheelMs.load(std::memory_order_relaxed);
            const bool primaryRecent = !forceFb &&
                                       ((rawMs != 0 && nowMs >= rawMs && (nowMs - rawMs) <= 60ULL) ||
                                        (peekMs != 0 && nowMs >= peekMs && (nowMs - peekMs) <= 60ULL));
            if (!primaryRecent) {
                g_wheelDelta.fetch_add(static_cast<int>(delta), std::memory_order_relaxed);
                g_lastLlWheelMs.store(nowMs, std::memory_order_relaxed);
                g_llWheelCount.fetch_add(1u, std::memory_order_relaxed);
            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

inline DWORD WINAPI llMouseThreadProc(LPVOID param) {
    auto* ctx = reinterpret_cast<LlMouseInitCtx*>(param);
    MSG msg{};
    // Force message queue creation before signaling ready
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);

    HHOOK hhk = SetWindowsHookExW(WH_MOUSE_LL, &lowLevelMouseProc, GetModuleHandleW(nullptr), 0);
    g_llMouseInstalled.store(hhk != nullptr, std::memory_order_release);
    if (ctx && ctx->readyEvt) {
        SetEvent(ctx->readyEvt);
    }
    if (!hhk) {
        g_llMouseRunning.store(false, std::memory_order_release);
        return 0;
    }

    while (g_llMouseRunning.load(std::memory_order_acquire)) {
        const BOOL r = GetMessageW(&msg, nullptr, 0, 0);
        if (r <= 0) break;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    UnhookWindowsHookEx(hhk);
    g_llMouseInstalled.store(false, std::memory_order_release);
    return 0;
}

inline bool startLlMouseHook() {
    if (g_llMouseThread) return g_llMouseInstalled.load(std::memory_order_acquire);
    HANDLE evt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    LlMouseInitCtx ctx{evt};
    g_llMouseRunning.store(true, std::memory_order_release);
    DWORD tid = 0;
    HANDLE th = CreateThread(nullptr, 0, &llMouseThreadProc, &ctx, 0, &tid);
    if (!th) {
        g_llMouseRunning.store(false, std::memory_order_release);
        if (evt) CloseHandle(evt);
        return false;
    }
    g_llMouseThread = th;
    g_llMouseTid    = tid;
    if (evt) {
        WaitForSingleObject(evt, 400);
        CloseHandle(evt);
    }
    return g_llMouseInstalled.load(std::memory_order_acquire);
}

inline void stopLlMouseHook(bool waitForDrain) {
    g_llMouseRunning.store(false, std::memory_order_release);
    HANDLE th  = g_llMouseThread;
    DWORD  tid = g_llMouseTid;
    g_llMouseThread = nullptr;
    g_llMouseTid    = 0;
    if (!th) return;
    if (tid != 0) {
        PostThreadMessageW(tid, WM_QUIT, 0, 0);
    }
    if (waitForDrain) {
        WaitForSingleObject(th, 500);
    }
    CloseHandle(th);
}

inline bool isLlMouseInstalled() {
    return g_llMouseInstalled.load(std::memory_order_acquire);
}

struct alignas(16) StubSlot {
    uint8_t       code[96];    // 0x00..0x5F
    void*         activeHook;  // 0x60
    void*         origFn;      // 0x68
    volatile LONG inFlight;    // 0x70
    uint32_t      tag;         // 0x74
    void**        iatSlot;     // 0x78
};
static_assert(sizeof(StubSlot) == 128, "StubSlot must be 128 bytes");
static_assert(offsetof(StubSlot, activeHook) == 0x60, "activeHook offset");
static_assert(offsetof(StubSlot, origFn)     == 0x68, "origFn offset");
static_assert(offsetof(StubSlot, inFlight)   == 0x70, "inFlight offset");

struct alignas(64) StubPage {
    uint64_t         magic;
    uint32_t         count;
    uint32_t         rfRegistered;
    uint8_t          unwind[8];    // Shared UNWIND_INFO for sub rsp, 0x38
    uint8_t          reserved[40];
    StubSlot         slots[16];    // 2048 bytes
    RUNTIME_FUNCTION rf[16];       // 192 bytes
};
static_assert(offsetof(StubPage, unwind) % 4 == 0, "StubPage::unwind must be 4-byte aligned");
static_assert(sizeof(StubPage) <= 4096, "StubPage must fit in one 4KB page");

static constexpr uint64_t    kMagic  = 0x3146424B4D54534FULL;  // "OSTMKBF1"
static constexpr const char* kEnvVar = "__OSTIMGTA_KB_STUB_V1";

inline StubPage*          g_page        = nullptr;
inline int                g_hookedCount = 0;
inline std::atomic<void*> g_origAsync[2] = {};
inline std::atomic<void*> g_origKey[2]   = {};
inline std::atomic<void*> g_origKbd[2]   = {};
inline std::atomic<void*> g_origRaw[2]   = {};
inline std::atomic<void*> g_origPeekW[2] = {};

template <int M>
inline SHORT WINAPI hkGetAsyncKeyState(int vk) {
    if (shouldBlockKey(vk)) return 0;
    const auto fn = reinterpret_cast<AsyncKeyFn>(g_origAsync[M].load(std::memory_order_acquire));
    return fn ? fn(vk) : 0;
}

template <int M>
inline SHORT WINAPI hkGetKeyState(int vk) {
    if (shouldBlockKey(vk)) return 0;
    const auto fn = reinterpret_cast<KeyStateFn>(g_origKey[M].load(std::memory_order_acquire));
    return fn ? fn(vk) : 0;
}

template <int M>
inline BOOL WINAPI hkGetKeyboardState(PBYTE state) {
    const auto fn = reinterpret_cast<KbdStateFn>(g_origKbd[M].load(std::memory_order_acquire));
    const BOOL ok = fn ? fn(state) : FALSE;
    if (ok && state && getMode() != FilterMode::None) {
        for (int vk = 7; vk < 256; ++vk) {
            if (shouldBlockKey(vk)) state[vk] = 0;
        }
    }
    return ok;
}

template <int M>
inline UINT WINAPI hkGetRawInputData(HRAWINPUT hRaw, UINT cmd, LPVOID pData, PUINT pcbSize, UINT cbHdr) {
    const auto fn = reinterpret_cast<RawInputFn>(g_origRaw[M].load(std::memory_order_acquire));
    const UINT r = fn ? fn(hRaw, cmd, pData, pcbSize, cbHdr) : static_cast<UINT>(-1);
    if (cmd == RID_INPUT && pData && r != static_cast<UINT>(-1)) {
        auto* ri = reinterpret_cast<RAWINPUT*>(pData);
        if (ri->header.dwType == RIM_TYPEKEYBOARD &&
            getMode() != FilterMode::None &&
            r >= sizeof(RAWINPUTHEADER) + sizeof(RAWKEYBOARD)) {
            const bool isBreak = (ri->data.keyboard.Flags & RI_KEY_BREAK) != 0;
            if (!isBreak && shouldBlockKey(ri->data.keyboard.VKey)) {
                ri->data.keyboard.VKey     = 0;
                ri->data.keyboard.MakeCode = 0;
                ri->data.keyboard.Message  = 0;
                ri->data.keyboard.Flags   |= RI_KEY_BREAK;
            }
        } else if (ri->header.dwType == RIM_TYPEMOUSE &&
                   !g_forceInputFallback.load(std::memory_order_relaxed) &&
                   g_captureWheel.load(std::memory_order_relaxed) &&
                   r >= sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE)) {
            if ((ri->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0 &&
                (ri->data.mouse.lLastX != 0 || ri->data.mouse.lLastY != 0)) {
                g_rawMouseDx.fetch_add(static_cast<int>(ri->data.mouse.lLastX), std::memory_order_relaxed);
                g_rawMouseDy.fetch_add(static_cast<int>(ri->data.mouse.lLastY), std::memory_order_relaxed);
                g_lastRawMoveMs.store(GetTickCount64(), std::memory_order_relaxed);
            }
            if ((ri->data.mouse.usButtonFlags & RI_MOUSE_WHEEL) != 0) {
                const SHORT delta = static_cast<SHORT>(ri->data.mouse.usButtonData);
                if (delta != 0) {
                    g_wheelDelta.fetch_add(static_cast<int>(delta), std::memory_order_relaxed);
                    g_lastRawWheelMs.store(GetTickCount64(), std::memory_order_relaxed);
                }
                // Suppress GTA weapon-wheel switching on scroll while zooming an active scene
                ri->data.mouse.usButtonFlags &= ~static_cast<USHORT>(RI_MOUSE_WHEEL);
                ri->data.mouse.usButtonData   = 0;
            }
        }
    }
    return r;
}

template <int M>
inline BOOL WINAPI hkPeekMessageW(LPMSG lpMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax, UINT wRemoveMsg) {
    const auto fn = reinterpret_cast<PeekMsgWFn>(g_origPeekW[M].load(std::memory_order_acquire));
    const BOOL ok = fn ? fn(lpMsg, hWnd, wMsgFilterMin, wMsgFilterMax, wRemoveMsg) : FALSE;
    if (ok && lpMsg && lpMsg->message == WM_MOUSEWHEEL &&
        (wRemoveMsg & PM_REMOVE) != 0 &&
        !g_forceInputFallback.load(std::memory_order_relaxed) &&
        g_captureWheel.load(std::memory_order_relaxed)) {
        const SHORT delta = static_cast<SHORT>(HIWORD(lpMsg->wParam));
        const ULONGLONG nowMs = GetTickCount64();
        const ULONGLONG rawMs = g_lastRawWheelMs.load(std::memory_order_relaxed);
        // Only accumulate from WM_MOUSEWHEEL if Raw Input did not already report this wheel event
        if (delta != 0 && (nowMs < rawMs || (nowMs - rawMs) > 50ULL)) {
            g_wheelDelta.fetch_add(static_cast<int>(delta), std::memory_order_relaxed);
            g_lastPeekWheelMs.store(nowMs, std::memory_order_relaxed);
        }
        // Neutralize WM_MOUSEWHEEL so the game does not switch weapons while zooming
        lpMsg->message = WM_NULL;
    }
    return ok;
}

inline void emitSlotStub(StubSlot* s) {
    // Verified x64 reload-safe IAT trampoline (handles up to 5 args including GetRawInputData):
    //   00: mov rax, [rip+0x59]          ; activeHook (0x60)
    //   07: test rax, rax
    //   0A: jz +0x3B                     ; -> 0x47 (jmp [origFn])
    //   0C: lock inc dword ptr [rip+0x5D]; inFlight (0x70)
    //   13: mov rax, [rip+0x46]          ; re-read activeHook (0x60)
    //   1A: test rax, rax
    //   1D: jz +0x21                     ; -> 0x40 (dec inFlight + jmp [origFn])
    //   1F: sub rsp, 0x38                ; shadow + 5th arg + 16-byte alignment
    //   23: mov r10, [rsp+0x60]          ; forward caller's 5th argument
    //   28: mov [rsp+0x20], r10
    //   2D: call rax
    //   2F: add rsp, 0x38
    //   33: lock dec dword ptr [rip+0x36]; inFlight (0x70)
    //   3A: ret
    //   3B..3F: int3 padding
    //   40: lock dec dword ptr [rip+0x29]; inFlight (0x70)
    //   47: jmp qword ptr [rip+0x1B]     ; origFn (0x68)
    static const uint8_t kCode[0x4D] = {
        0x48, 0x8B, 0x05, 0x59, 0x00, 0x00, 0x00,
        0x48, 0x85, 0xC0,
        0x74, 0x3B,
        0xF0, 0xFF, 0x05, 0x5D, 0x00, 0x00, 0x00,
        0x48, 0x8B, 0x05, 0x46, 0x00, 0x00, 0x00,
        0x48, 0x85, 0xC0,
        0x74, 0x21,
        0x48, 0x83, 0xEC, 0x38,
        0x4C, 0x8B, 0x54, 0x24, 0x60,
        0x4C, 0x89, 0x54, 0x24, 0x20,
        0xFF, 0xD0,
        0x48, 0x83, 0xC4, 0x38,
        0xF0, 0xFF, 0x0D, 0x36, 0x00, 0x00, 0x00,
        0xC3,
        0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
        0xF0, 0xFF, 0x0D, 0x29, 0x00, 0x00, 0x00,
        0xFF, 0x25, 0x1B, 0x00, 0x00, 0x00,
    };
    std::memset(s->code, 0xCC, sizeof(s->code));
    std::memcpy(s->code, kCode, sizeof(kCode));
    FlushInstructionCache(GetCurrentProcess(), s->code, sizeof(s->code));
}

inline StubPage* findExistingStubPage() {
    if (g_page) return g_page;
    char buf[64] = {};
    const DWORD n = GetEnvironmentVariableA(kEnvVar, buf, static_cast<DWORD>(sizeof(buf)));
    if (n > 0 && n < sizeof(buf)) {
        const uint64_t addr = std::strtoull(buf, nullptr, 16);
        if (addr >= 0x10000ULL) {
            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi)) &&
                mbi.State == MEM_COMMIT && (mbi.Protect & PAGE_EXECUTE_READWRITE) != 0) {
                auto* p = reinterpret_cast<StubPage*>(addr);
                if (p->magic == kMagic && p->count <= 16) {
                    g_page = p;
                    return g_page;
                }
            }
        }
    }
    return nullptr;
}

inline StubPage* findOrCreateStubPage() {
    if (StubPage* existing = findExistingStubPage()) return existing;

    void* mem = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!mem) return nullptr;
    std::memset(mem, 0, 4096);
    auto* p = reinterpret_cast<StubPage*>(mem);
    p->magic = kMagic;
    p->count = 0;

    // Shared UNWIND_INFO for [slot.code+0x1F .. slot.code+0x33): prolog = sub rsp, 0x38 (4 bytes)
    const uint8_t uw[8] = {0x01, 0x04, 0x01, 0x00, 0x04, 0x62, 0x00, 0x00};
    std::memcpy(p->unwind, uw, sizeof(uw));

    const uintptr_t base = reinterpret_cast<uintptr_t>(p);
    for (int i = 0; i < 16; ++i) {
        const uintptr_t codeBase = reinterpret_cast<uintptr_t>(p->slots[i].code);
        p->rf[i].BeginAddress = static_cast<DWORD>((codeBase + 0x1F) - base);
        p->rf[i].EndAddress   = static_cast<DWORD>((codeBase + 0x33) - base);
        p->rf[i].UnwindData   = static_cast<DWORD>(reinterpret_cast<uintptr_t>(p->unwind) - base);
    }
    RtlAddFunctionTable(p->rf, 16, reinterpret_cast<DWORD64>(p));
    p->rfRegistered = 1;

    char buf[64] = {};
    std::snprintf(buf, sizeof(buf), "%llX", static_cast<unsigned long long>(base));
    SetEnvironmentVariableA(kEnvVar, buf);
    g_page = p;
    return g_page;
}

inline bool patchIatSlot(StubPage* page, void** iatSlot, void* newHk, uint32_t tag, std::atomic<void*>* outOrigSlot) {
    if (!page || !iatSlot || !newHk) return false;
    for (uint32_t i = 0; i < page->count && i < 16; ++i) {
        StubSlot& s = page->slots[i];
        if (s.iatSlot == iatSlot && s.tag == tag && s.origFn) {
            // Publish original function pointer BEFORE publishing activeHook (prevents reload race!)
            if (outOrigSlot) outOrigSlot->store(s.origFn, std::memory_order_release);
            InterlockedExchangePointer(&s.activeHook, newHk);
            if (*iatSlot == s.origFn) {
                DWORD oldProt = 0;
                if (VirtualProtect(iatSlot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
                    InterlockedExchangePointer(iatSlot, s.code);
                    VirtualProtect(iatSlot, sizeof(void*), oldProt, &oldProt);
                }
            }
            return true;
        }
    }

    if (page->count >= 16) return false;
    StubSlot& s = page->slots[page->count];
    void* prev = *iatSlot;
    if (!prev || prev == s.code) return false;

    s.origFn     = prev;
    s.activeHook = nullptr;
    s.inFlight   = 0;
    s.tag        = tag;
    s.iatSlot    = iatSlot;
    emitSlotStub(&s);

    // Publish original function pointer BEFORE publishing activeHook
    if (outOrigSlot) outOrigSlot->store(prev, std::memory_order_release);
    InterlockedExchangePointer(&s.activeHook, newHk);

    DWORD oldProt = 0;
    if (!VirtualProtect(iatSlot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
        InterlockedExchangePointer(&s.activeHook, nullptr);
        return false;
    }
    InterlockedExchangePointer(iatSlot, s.code);
    VirtualProtect(iatSlot, sizeof(void*), oldProt, &oldProt);
    ++page->count;
    return true;
}

inline int hookModuleIat(StubPage* page, HMODULE mod, int mIdx) {
    if (!page || !mod) return 0;
    auto* base = reinterpret_cast<uint8_t*>(mod);
    auto* dos  = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return 0;

    int hooked = 0;
    auto* imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
    for (; imp->Name; ++imp) {
        const char* dll = reinterpret_cast<const char*>(base + imp->Name);
        if (_stricmp(dll, "user32.dll") != 0) continue;
        auto* origThunk  = reinterpret_cast<IMAGE_THUNK_DATA*>(
            base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        auto* firstThunk = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk);
        for (; origThunk->u1.AddressOfData; ++origThunk, ++firstThunk) {
            if (IMAGE_SNAP_BY_ORDINAL(origThunk->u1.Ordinal)) continue;
            auto* byName = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + origThunk->u1.AddressOfData);
            const char* fn = reinterpret_cast<const char*>(byName->Name);
            void** slot = reinterpret_cast<void**>(&firstThunk->u1.Function);
            const uint32_t mTag = static_cast<uint32_t>(mIdx) << 8;

            if (std::strcmp(fn, "GetAsyncKeyState") == 0) {
                void* hk = (mIdx == 0) ? reinterpret_cast<void*>(&hkGetAsyncKeyState<0>)
                                       : reinterpret_cast<void*>(&hkGetAsyncKeyState<1>);
                if (patchIatSlot(page, slot, hk, mTag | 0u, &g_origAsync[mIdx])) {
                    ++hooked;
                }
            } else if (std::strcmp(fn, "GetKeyState") == 0) {
                void* hk = (mIdx == 0) ? reinterpret_cast<void*>(&hkGetKeyState<0>)
                                       : reinterpret_cast<void*>(&hkGetKeyState<1>);
                if (patchIatSlot(page, slot, hk, mTag | 1u, &g_origKey[mIdx])) {
                    ++hooked;
                }
            } else if (std::strcmp(fn, "GetKeyboardState") == 0) {
                void* hk = (mIdx == 0) ? reinterpret_cast<void*>(&hkGetKeyboardState<0>)
                                       : reinterpret_cast<void*>(&hkGetKeyboardState<1>);
                if (patchIatSlot(page, slot, hk, mTag | 2u, &g_origKbd[mIdx])) {
                    ++hooked;
                }
            } else if (std::strcmp(fn, "GetRawInputData") == 0) {
                void* hk = (mIdx == 0) ? reinterpret_cast<void*>(&hkGetRawInputData<0>)
                                       : reinterpret_cast<void*>(&hkGetRawInputData<1>);
                if (patchIatSlot(page, slot, hk, mTag | 3u, &g_origRaw[mIdx])) {
                    ++hooked;
                }
            } else if (std::strcmp(fn, "PeekMessageW") == 0) {
                void* hk = (mIdx == 0) ? reinterpret_cast<void*>(&hkPeekMessageW<0>)
                                       : reinterpret_cast<void*>(&hkPeekMessageW<1>);
                if (patchIatSlot(page, slot, hk, mTag | 4u, &g_origPeekW[mIdx])) {
                    ++hooked;
                }
            }
        }
    }
    return hooked;
}

inline int guardedInstallImpl() {
    __try {
        StubPage* page = findOrCreateStubPage();
        if (!page) return 0;
        int n = 0;
        n += hookModuleIat(page, GetModuleHandleW(nullptr), 0);
        n += hookModuleIat(page, GetModuleHandleW(L"SDL3.dll"), 1);
        return n;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

inline void guardedUninstallImpl(bool waitForDrain) {
    __try {
        if (!g_page) g_page = findExistingStubPage();
        if (!g_page) return;
        const uint32_t n = (g_page->count < 16u) ? g_page->count : 16u;
        for (uint32_t i = 0; i < n; ++i) {
            InterlockedExchangePointer(&g_page->slots[i].activeHook, nullptr);
        }
        if (!waitForDrain) return;
        const ULONGLONG t0 = GetTickCount64();
        uint32_t spins = 0;
        for (;;) {
            bool busy = false;
            for (uint32_t i = 0; i < n; ++i) {
                if (InterlockedCompareExchange(&g_page->slots[i].inFlight, 0, 0) > 0) {
                    busy = true;
                    break;
                }
            }
            if (!busy || (GetTickCount64() - t0) >= 1000ULL) break;
            if (spins < 256u) {
                ++spins;
                SwitchToThread();
            } else {
                Sleep(1);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

inline int install(DWORD toggleVk = 0) {
    setToggleVk(toggleVk);
    startLlMouseHook();
    if (g_hookedCount > 0) return g_hookedCount;
    g_hookedCount = guardedInstallImpl();
    return g_hookedCount;
}

inline void uninstall(bool waitForDrain = true) {
    setMode(FilterMode::None);
    setWheelCapture(false);
    consumeWheelDelta();
    setCustomPredicate(nullptr);
    stopLlMouseHook(waitForDrain);
    guardedUninstallImpl(waitForDrain);
    g_hookedCount = 0;
}

inline bool isActive() { return g_hookedCount > 0; }

}  // namespace kb_filter

#else  // defined(OSTIM_PENGVIN)

// ============================================================================
//  PengVIn Native Linux Implementation (ABI v1.2–v1.6 Detours & Input Filter)
// ============================================================================
namespace pose_hook {

using PoseCallback = void (*)(uintptr_t skel, uintptr_t frame, uintptr_t map);

inline uint32_t           kSkelPoseRva = 0x04DA5740u;
static constexpr size_t   kPatchSize   = 19;
static constexpr uint8_t  kOrigProlog[kPatchSize] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x56, 0x57, 0x55, 0x53,
    0x48, 0x81, 0xEC, 0x28, 0x01, 0x00, 0x00,
};

// Kept for source compatibility with Windows stub builders in cloth_pose_hook.h / smh_hooks.h.
inline void emitBytes(uint8_t*& p, std::initializer_list<uint8_t> bytes) {
    for (uint8_t b : bytes) *p++ = b;
}
inline void emitRel32(uint8_t*& p, const volatile void* dest) {
    const int64_t rel = reinterpret_cast<intptr_t>(dest) - (reinterpret_cast<intptr_t>(p) + 4);
    const int32_t d   = static_cast<int32_t>(rel);
    std::memcpy(p, &d, 4);
    p += 4;
}

inline std::atomic<PoseCallback> g_cb{nullptr};
inline std::atomic<int>          g_inFlight{0};
inline uintptr_t                 g_origFn = 0;
inline uint64_t                  g_handle = 0;
inline uintptr_t                 g_target = 0;

using OrigPoseFn = uint64_t(__fastcall*)(uintptr_t, uintptr_t, uintptr_t);

inline uint64_t __fastcall detourPose(uintptr_t skel, uintptr_t frame, uintptr_t map) {
    const auto orig = reinterpret_cast<OrigPoseFn>(g_origFn);
    const uint64_t ret = orig ? orig(skel, frame, map) : 0;
    g_inFlight.fetch_add(1, std::memory_order_acq_rel);
    PoseCallback cb = g_cb.load(std::memory_order_acquire);
    if (cb) cb(skel, frame, map);
    g_inFlight.fetch_sub(1, std::memory_order_release);
    return ret;
}

inline bool install(uintptr_t gameBase, bool* outChained = nullptr) {
    if (outChained) *outChained = false;
    if (!gameBase) return false;
    if (g_handle != 0) return true;
    const uintptr_t target = gameBase + kSkelPoseRva;
    g_target = target;
    g_handle = pv_detour_install(target, kOrigProlog, kPatchSize,
                                 reinterpret_cast<uintptr_t>(&detourPose), &g_origFn);
    return g_handle != 0;
}

inline void setCallback(PoseCallback cb) {
    g_cb.store(cb, std::memory_order_release);
}

inline void detach(uintptr_t, bool waitForDrain) {
    g_cb.store(nullptr, std::memory_order_release);
    if (g_handle != 0) {
        pv_detour_remove(g_handle, g_target);
        g_handle = 0;
    }
    if (waitForDrain) {
        const ULONGLONG t0 = GetTickCount64();
        while (g_inFlight.load(std::memory_order_acquire) > 0 && (GetTickCount64() - t0) < 1000ULL) {
            YieldProcessor();
        }
    }
}

inline bool isInstalled() { return g_handle != 0; }

}  // namespace pose_hook

namespace job_hook {

using JobCallback     = void (*)(uintptr_t job);
using Job3ArgCallback = void (*)(uintptr_t a1, uintptr_t a2, uintptr_t a3);
using JobWrapOrigFn   = uint64_t(__fastcall*)(uintptr_t job);
using JobWrapCallback = uint64_t (*)(uintptr_t job, JobWrapOrigFn orig);

static constexpr uint32_t kPoseJobRva = 0x048AB3F0u;
static constexpr size_t   kPoseJobLen = 15;
static constexpr uint8_t  kPoseJobOrig[kPoseJobLen] = {
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53,
    0x48, 0x83, 0xEC, 0x30,
    0x48, 0x8B, 0x41, 0x40,
};

static constexpr uint32_t kCopyJobRva = 0x048ADB00u;
static constexpr size_t   kCopyJobLen = 16;
static constexpr uint8_t  kCopyJobOrig[kCopyJobLen] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x56, 0x57, 0x55, 0x53,
    0x48, 0x83, 0xEC, 0x38,
};

static constexpr uint32_t kHairCollectRva = 0x0518B610u;
static constexpr size_t   kHairCollectLen = 19;
static constexpr uint8_t  kHairCollectOrig[kHairCollectLen] = {
    0x56, 0x57,
    0x48, 0x81, 0xEC, 0x28, 0x01, 0x00, 0x00,
    0xC7, 0x81, 0xC4, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

struct alignas(16) JobStubPage {
    uint64_t         magic;
    uint64_t         target;
    void* volatile   activeHook;
    volatile LONG    inFlight;
    uint32_t         installed;
    uint8_t          saved[24];
    uint64_t         tramp;
    RUNTIME_FUNCTION rf;
    uint8_t          unwind[12];
    uint8_t          stub[0x68];
    uint8_t          trampCode[0x40];
};

struct Slot {
    const char*    envVar;
    uint64_t       magic;
    uint32_t       rva;
    size_t         patchLen;
    const uint8_t* origBytes;
    JobStubPage*   stub;
    void (*build)(JobStubPage*, uint64_t magic, uintptr_t target, size_t patchLen, uint64_t chainTarget) = nullptr;
};

inline Slot g_poseJob = {
    "__OSTIMGTA_PJOB_STUB_V1", 0x31424F4A504D544FULL, kPoseJobRva, kPoseJobLen, kPoseJobOrig, nullptr
};
inline Slot g_copyJob = {
    "__OSTIMGTA_CJOB_STUB_V1", 0x31424F4A434D544FULL, kCopyJobRva, kCopyJobLen, kCopyJobOrig, nullptr
};
inline Slot g_hairCollectJob = {
    "__OSTIMGTA_HAIRCOL_STUB_V1", 0x314C4F4352494148ULL, kHairCollectRva, kHairCollectLen, kHairCollectOrig, nullptr
};

// Kept for source compatibility with cloth_pose_hook.h::buildWrapStub (unused on PengVIn).
inline void buildJobStub(JobStubPage*, uint64_t, uintptr_t, size_t, uint64_t) {}

namespace detail {

enum class PvSlotKind : uint8_t { Post1Arg = 0, Post3Arg5Pass = 1, Wrap1Arg = 2, Pre1Arg = 3 };

struct PvSlotState {
    uint64_t                 magic    = 0;
    uint64_t                 handle   = 0;
    uintptr_t                target   = 0;
    uintptr_t                origFn   = 0;
    PvSlotKind               kind     = PvSlotKind::Post1Arg;
    std::atomic<void*>       cb{nullptr};
    std::atomic<int>         inFlight{0};
    JobStubPage              compatPage{};
};

static constexpr int kMaxPvJobSlots = 8;
inline PvSlotState g_pvSlots[kMaxPvJobSlots];

template <int N>
inline uint64_t __fastcall trampPost1(uintptr_t a1) {
    auto& st = g_pvSlots[N];
    const auto orig = reinterpret_cast<uint64_t(__fastcall*)(uintptr_t)>(st.origFn);
    const uint64_t ret = orig ? orig(a1) : 0;
    st.inFlight.fetch_add(1, std::memory_order_acq_rel);
    auto cb = reinterpret_cast<JobCallback>(st.cb.load(std::memory_order_acquire));
    if (cb) cb(a1);
    st.inFlight.fetch_sub(1, std::memory_order_release);
    return ret;
}

template <int N>
inline uint64_t __fastcall trampPost3(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5) {
    auto& st = g_pvSlots[N];
    const auto orig = reinterpret_cast<uint64_t(__fastcall*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t)>(st.origFn);
    const uint64_t ret = orig ? orig(a1, a2, a3, a4, a5) : 0;
    st.inFlight.fetch_add(1, std::memory_order_acq_rel);
    auto cb = reinterpret_cast<Job3ArgCallback>(st.cb.load(std::memory_order_acquire));
    if (cb) cb(a1, a2, a3);
    st.inFlight.fetch_sub(1, std::memory_order_release);
    return ret;
}

template <int N>
inline uint64_t __fastcall trampWrap1(uintptr_t a1) {
    auto& st = g_pvSlots[N];
    const auto orig = reinterpret_cast<JobWrapOrigFn>(st.origFn);
    st.inFlight.fetch_add(1, std::memory_order_acq_rel);
    auto cb = reinterpret_cast<JobWrapCallback>(st.cb.load(std::memory_order_acquire));
    const uint64_t ret = cb ? cb(a1, orig) : (orig ? orig(a1) : 0);
    st.inFlight.fetch_sub(1, std::memory_order_release);
    return ret;
}

template <int N>
inline uint64_t __fastcall trampPre1(uintptr_t a1) {
    auto& st = g_pvSlots[N];
    st.inFlight.fetch_add(1, std::memory_order_acq_rel);
    auto cb = reinterpret_cast<JobCallback>(st.cb.load(std::memory_order_acquire));
    if (cb) cb(a1);
    st.inFlight.fetch_sub(1, std::memory_order_release);
    const auto orig = reinterpret_cast<uint64_t(__fastcall*)(uintptr_t)>(st.origFn);
    return orig ? orig(a1) : 0;
}

inline uintptr_t detourFnFor(int idx, PvSlotKind kind) {
    static const uintptr_t kPost1[kMaxPvJobSlots] = {
        reinterpret_cast<uintptr_t>(&trampPost1<0>), reinterpret_cast<uintptr_t>(&trampPost1<1>),
        reinterpret_cast<uintptr_t>(&trampPost1<2>), reinterpret_cast<uintptr_t>(&trampPost1<3>),
        reinterpret_cast<uintptr_t>(&trampPost1<4>), reinterpret_cast<uintptr_t>(&trampPost1<5>),
        reinterpret_cast<uintptr_t>(&trampPost1<6>), reinterpret_cast<uintptr_t>(&trampPost1<7>),
    };
    static const uintptr_t kPost3[kMaxPvJobSlots] = {
        reinterpret_cast<uintptr_t>(&trampPost3<0>), reinterpret_cast<uintptr_t>(&trampPost3<1>),
        reinterpret_cast<uintptr_t>(&trampPost3<2>), reinterpret_cast<uintptr_t>(&trampPost3<3>),
        reinterpret_cast<uintptr_t>(&trampPost3<4>), reinterpret_cast<uintptr_t>(&trampPost3<5>),
        reinterpret_cast<uintptr_t>(&trampPost3<6>), reinterpret_cast<uintptr_t>(&trampPost3<7>),
    };
    static const uintptr_t kWrap1[kMaxPvJobSlots] = {
        reinterpret_cast<uintptr_t>(&trampWrap1<0>), reinterpret_cast<uintptr_t>(&trampWrap1<1>),
        reinterpret_cast<uintptr_t>(&trampWrap1<2>), reinterpret_cast<uintptr_t>(&trampWrap1<3>),
        reinterpret_cast<uintptr_t>(&trampWrap1<4>), reinterpret_cast<uintptr_t>(&trampWrap1<5>),
        reinterpret_cast<uintptr_t>(&trampWrap1<6>), reinterpret_cast<uintptr_t>(&trampWrap1<7>),
    };
    static const uintptr_t kPre1[kMaxPvJobSlots] = {
        reinterpret_cast<uintptr_t>(&trampPre1<0>), reinterpret_cast<uintptr_t>(&trampPre1<1>),
        reinterpret_cast<uintptr_t>(&trampPre1<2>), reinterpret_cast<uintptr_t>(&trampPre1<3>),
        reinterpret_cast<uintptr_t>(&trampPre1<4>), reinterpret_cast<uintptr_t>(&trampPre1<5>),
        reinterpret_cast<uintptr_t>(&trampPre1<6>), reinterpret_cast<uintptr_t>(&trampPre1<7>),
    };
    if (idx < 0 || idx >= kMaxPvJobSlots) return 0;
    if (kind == PvSlotKind::Pre1Arg) return kPre1[idx];
    if (kind == PvSlotKind::Wrap1Arg) return kWrap1[idx];
    if (kind == PvSlotKind::Post3Arg5Pass) return kPost3[idx];
    return kPost1[idx];
}

inline PvSlotKind classifySlot(const Slot& s) {
    if (s.magic == 0x314450554D41434FULL) return PvSlotKind::Pre1Arg;        // cam_hook::g_camSlot
    if (s.magic == 0x31424F4A48544C43ULL) return PvSlotKind::Wrap1Arg;       // cloth::g_clothJob
    if (s.magic == 0x31584F4242484D53ULL ||                                  // smh::g_bboxSlot
        s.magic == 0x31204D4953484D53ULL ||                                  // smh::g_simSlot
        s.magic == 0x31584242484D534FULL) {                                  // hair_fix::g_bboxSlot
        return PvSlotKind::Post3Arg5Pass;
    }
    return PvSlotKind::Post1Arg;
}

inline int findOrAllocSlot(uint64_t magic) {
    for (int i = 0; i < kMaxPvJobSlots; ++i) {
        if (g_pvSlots[i].magic == magic) return i;
    }
    for (int i = 0; i < kMaxPvJobSlots; ++i) {
        if (g_pvSlots[i].magic == 0) {
            g_pvSlots[i].magic = magic;
            return i;
        }
    }
    return -1;
}

}  // namespace detail

inline bool installSlot(Slot& s, uintptr_t gameBase, JobCallback cb) {
    if (!gameBase || !s.rva) return false;
    const int idx = detail::findOrAllocSlot(s.magic);
    if (idx < 0) return false;
    auto& st = detail::g_pvSlots[idx];
    st.cb.store(reinterpret_cast<void*>(cb), std::memory_order_release);
    if (st.handle == 0) {
        st.kind   = detail::classifySlot(s);
        st.target = gameBase + s.rva;
        const uintptr_t det = detail::detourFnFor(idx, st.kind);
        st.handle = pv_detour_install(st.target, s.origBytes, s.patchLen, det, &st.origFn);
        if (st.handle == 0) {
            st.cb.store(nullptr, std::memory_order_release);
            return false;
        }
    }
    st.compatPage.magic      = s.magic;
    st.compatPage.target     = st.target;
    st.compatPage.activeHook = reinterpret_cast<void*>(cb);
    st.compatPage.installed  = 1;
    s.stub                   = &st.compatPage;
    return true;
}

inline void detachSlot(Slot& s, uintptr_t, bool waitForDrain) {
    const int idx = detail::findOrAllocSlot(s.magic);
    if (idx < 0) return;
    auto& st = detail::g_pvSlots[idx];
    st.cb.store(nullptr, std::memory_order_release);
    st.compatPage.activeHook = nullptr;
    if (st.handle != 0) {
        pv_detour_remove(st.handle, st.target);
        st.handle = 0;
        st.compatPage.installed = 0;
    }
    if (waitForDrain) {
        const ULONGLONG t0 = GetTickCount64();
        while (st.inFlight.load(std::memory_order_acquire) > 0 && (GetTickCount64() - t0) < 1000ULL) {
            YieldProcessor();
        }
    }
}

}  // namespace job_hook

namespace expr_hook {

using ExprCallback = void (*)(uintptr_t frameProxy);

inline uint32_t           kExprProcessAllRva = 0x0011B580u;
static constexpr size_t   kPatchSize         = 16;
static constexpr uint8_t  kOrigProlog[kPatchSize] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x56, 0x57, 0x55, 0x53,
    0x48, 0x83, 0xEC, 0x78,
};

inline std::atomic<ExprCallback> g_cb{nullptr};
inline std::atomic<int>          g_inFlight{0};
inline uintptr_t                 g_origFn = 0;
inline uint64_t                  g_handle = 0;
inline uintptr_t                 g_target = 0;

using OrigExprFn = uint64_t(__fastcall*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t,
                                         uintptr_t, uintptr_t, uintptr_t, uintptr_t);

inline uint64_t __fastcall detourExpr(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4,
                                      uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8) {
    g_inFlight.fetch_add(1, std::memory_order_acq_rel);
    ExprCallback cb = g_cb.load(std::memory_order_acquire);
    if (cb) cb(a2);
    g_inFlight.fetch_sub(1, std::memory_order_release);
    const auto orig = reinterpret_cast<OrigExprFn>(g_origFn);
    return orig ? orig(a1, a2, a3, a4, a5, a6, a7, a8) : 0;
}

inline bool install(uintptr_t gameBase, bool* outChained = nullptr) {
    if (outChained) *outChained = false;
    if (!gameBase) return false;
    if (g_handle != 0) return true;
    g_target = gameBase + kExprProcessAllRva;
    g_handle = pv_detour_install(g_target, kOrigProlog, kPatchSize,
                                 reinterpret_cast<uintptr_t>(&detourExpr), &g_origFn);
    return g_handle != 0;
}

inline void setCallback(ExprCallback cb) {
    g_cb.store(cb, std::memory_order_release);
}

inline void detach(uintptr_t, bool waitForDrain) {
    g_cb.store(nullptr, std::memory_order_release);
    if (g_handle != 0) {
        pv_detour_remove(g_handle, g_target);
        g_handle = 0;
    }
    if (waitForDrain) {
        const ULONGLONG t0 = GetTickCount64();
        while (g_inFlight.load(std::memory_order_acquire) > 0 && (GetTickCount64() - t0) < 1000ULL) {
            YieldProcessor();
        }
    }
}

inline bool isInstalled() { return g_handle != 0; }

}  // namespace expr_hook

inline bool installAllHooksBatch(uintptr_t gameBase,
                                 pose_hook::PoseCallback poseCb,
                                 job_hook::JobCallback poseJobCb,
                                 job_hook::JobCallback copyJobCb,
                                 job_hook::JobCallback hairColCb,
                                 bool* outChained = nullptr,
                                 bool* outHairColOk = nullptr,
                                 expr_hook::ExprCallback exprCb = nullptr,
                                 bool* outExprOk = nullptr,
                                 bool* outExprChained = nullptr) {
    if (outChained)     *outChained     = false;
    if (outHairColOk)   *outHairColOk   = false;
    if (outExprOk)      *outExprOk      = false;
    if (outExprChained) *outExprChained = false;
    if (!gameBase) return false;

    if (!pose_hook::install(gameBase, outChained)) return false;
    pose_hook::setCallback(poseCb);

    job_hook::installSlot(job_hook::g_poseJob, gameBase, poseJobCb);
    job_hook::installSlot(job_hook::g_copyJob, gameBase, copyJobCb);
    const bool hairOk = job_hook::installSlot(job_hook::g_hairCollectJob, gameBase, hairColCb);
    if (outHairColOk) *outHairColOk = hairOk;

    if (exprCb != nullptr) {
        const bool exprOk = expr_hook::install(gameBase, outExprChained);
        if (exprOk) expr_hook::setCallback(exprCb);
        if (outExprOk) *outExprOk = exprOk;
    }
    return true;
}

namespace kb_filter {

enum class FilterMode : uint32_t {
    None           = 0u,
    MenuKeys       = 1u << 0,
    FreeCamKeys    = 1u << 1,
    MenuAndFreeCam = (1u << 0) | (1u << 1),
    AllKeys        = 1u << 2,
    SceneActive    = 1u << 3,
};

inline constexpr FilterMode operator|(FilterMode a, FilterMode b) {
    return static_cast<FilterMode>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}
inline constexpr FilterMode operator&(FilterMode a, FilterMode b) {
    return static_cast<FilterMode>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}
inline constexpr bool hasMode(FilterMode m, FilterMode flag) {
    return (static_cast<uint32_t>(m) & static_cast<uint32_t>(flag)) != 0u;
}

using CustomKeyPredicate = bool (*)(int vk);

inline std::atomic<uint32_t>           g_mode{static_cast<uint32_t>(FilterMode::None)};
inline std::atomic<DWORD>              g_toggleVk{0};
inline std::atomic<CustomKeyPredicate> g_customPred{nullptr};
inline std::atomic<bool>               g_captureWheel{false};
inline std::atomic<ULONGLONG>          g_lastRawMoveMs{0};
inline std::atomic<bool>               g_installed{false};
inline std::atomic<bool>               g_forceInputFallback{false};
inline std::atomic<uint32_t>           g_llWheelCount{0};
inline bool isLlMouseInstalled() { return false; }

inline void setMode(FilterMode m) {
    g_mode.store(static_cast<uint32_t>(m), std::memory_order_relaxed);
    uint32_t pvMask = 0;
    if (hasMode(m, FilterMode::AllKeys)) {
        pvMask |= 1u;  // PENGVIN_BLOCK_KEYBOARD
    }
    if (hasMode(m, FilterMode::MenuKeys)) {
        pvMask |= 2u;  // PENGVIN_BLOCK_PAD_NAV
    }
    if (hasMode(m, FilterMode::FreeCamKeys)) {
        pvMask |= 8u;  // PENGVIN_BLOCK_MOUSE
    }
    pv_kb_set_block_mask(pvMask);
    pv_kb_set_want_text(hasMode(m, FilterMode::AllKeys));
}

inline FilterMode getMode()       { return static_cast<FilterMode>(g_mode.load(std::memory_order_relaxed)); }
inline void setToggleVk(DWORD vk) { g_toggleVk.store(vk, std::memory_order_relaxed); }
inline void setCustomPredicate(CustomKeyPredicate fn) { g_customPred.store(fn, std::memory_order_relaxed); }

inline bool shouldBlockKey(int vk) {
    const FilterMode mode = getMode();
    if (mode == FilterMode::None) return false;
    if (vk <= 0 || vk >= 256) return false;
    if (vk >= VK_LBUTTON && vk <= VK_XBUTTON2) return false;

    const CustomKeyPredicate pred = g_customPred.load(std::memory_order_relaxed);
    if (pred && pred(vk)) return true;

    const DWORD tVk = g_toggleVk.load(std::memory_order_relaxed);
    if (tVk && static_cast<DWORD>(vk) == tVk) return true;

    if (hasMode(mode, FilterMode::AllKeys)) return true;

    if (hasMode(mode, FilterMode::MenuKeys)) {
        switch (vk) {
        case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT:
        case VK_RETURN: case VK_SPACE: case VK_BACK: case VK_ESCAPE:
        case VK_OEM_COMMA: case VK_OEM_PERIOD: case VK_END:
            return true;
        default: break;
        }
    }

    if (hasMode(mode, FilterMode::FreeCamKeys)) {
        switch (vk) {
        case 'W': case 'A': case 'S': case 'D':
        case 'Q': case 'E': case 'R': case 'F':
        case 'C': case 'Z': case 'X':
        case VK_SPACE:
        case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT:
        case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
        case VK_MENU: case VK_LMENU: case VK_RMENU:
        case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT:
            return true;
        default: break;
        }
    }
    return false;
}

inline bool pvBlockKeyAdapter(uint8_t vk) {
    return shouldBlockKey(static_cast<int>(vk));
}

inline void setWheelCapture(bool enable) {
    g_captureWheel.store(enable, std::memory_order_relaxed);
    if (!enable) (void)pv_kb_consume_wheel_delta();
}

inline int consumeWheelDelta() {
    const int d = static_cast<int>(pv_kb_consume_wheel_delta());
    return g_captureWheel.load(std::memory_order_relaxed) ? d : 0;
}

inline void consumeRawMouse(int& dx, int& dy) {
    int32_t rdx = 0, rdy = 0;
    uint64_t lastMs = 0;
    pv_kb_consume_raw_mouse(&rdx, &rdy, &lastMs);
    dx = static_cast<int>(rdx);
    dy = static_cast<int>(rdy);
    g_lastRawMoveMs.store(static_cast<ULONGLONG>(lastMs), std::memory_order_relaxed);
}

inline int install(DWORD toggleVk = 0) {
    setToggleVk(toggleVk);
    pv_kb_set_blocker(&pvBlockKeyAdapter);
    g_installed.store(true, std::memory_order_release);
    return 1;
}

inline void uninstall(bool /*waitForDrain*/ = true) {
    setMode(FilterMode::None);
    setWheelCapture(false);
    setCustomPredicate(nullptr);
    pv_kb_set_blocker(nullptr);
    g_installed.store(false, std::memory_order_release);
}

inline bool isActive() { return g_installed.load(std::memory_order_relaxed); }

}  // namespace kb_filter

#endif  // OSTIM_PENGVIN

}  // namespace ostim::hooks
