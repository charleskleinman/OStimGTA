// src/skeleton_engine.h — GTA VI (1.0.2.1) crSkeleton inspector, JSON dumper, auto-calibrating
// character basis retargeter, and lock-free triple-buffered multi-actor pose playback engine.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <new>
#include <string>
#include <type_traits>
#include <vector>

#include "addr_resolver.h"
#include "contact_tracks.h"
#include "hair_floor_collider.h"
#include "hook_stub.h"
#include "diag_switch.h"
#include "natives.h"
#include "oanim.h"

namespace ostim::skel {

// ============================================================================
//  Verified GTA VI 1.0.2.1 (VODKA) Engine RVAs & Build Fingerprint
// ============================================================================
static constexpr uint32_t kBuildStamp       = 1794606036u;
static constexpr uint32_t kImageSize        = 0x0B06D000u;

// Known-build values; replaced only by applyResolvedAddresses() on an opted-in unknown build.
inline uint32_t           kResolvePedRva    = 0x0526E340u;
inline uint32_t           kBoneIndexRva     = 0x000746E0u;
static constexpr uint32_t kSkelPoseRva      = 0x04DA5740u;
inline uint32_t           kSkelUpdateRva    = 0x04DA4DB0u;
inline uint32_t           kWorldPosRva      = 0x04FB4F10u;
inline uint32_t           kWorldRotRva      = 0x05129280u;

static constexpr int      kMaxActors        = 8;
static constexpr int      kMaxMappedBones   = 96;
static constexpr int      kMaxSkelParts     = 48;
static constexpr int      kMaxSkelBones     = 4096;

struct SigSpec {
    uint32_t rva;
    uint8_t  len;
    uint8_t  bytes[20];
};

inline SigSpec kResolvePedSig = {
    kResolvePedRva, 6, {0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8}
};
inline SigSpec kBoneIndexSig = {
    kBoneIndexRva, 16, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
                        0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x38}
};
inline SigSpec kSkelUpdateSig = {
    kSkelUpdateRva, 16, {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x8B, 0x81,
                         0xD4, 0x01, 0x00, 0x00, 0x85, 0xC0, 0x7E, 0x4A}
};
inline SigSpec kWorldPosSig = {
    kWorldPosRva, 16, {0x56, 0x57, 0x48, 0x83, 0xEC, 0x68, 0xC5, 0xF8,
                       0x29, 0x74, 0x24, 0x50, 0x41, 0x83, 0xF8, 0xFF}
};
inline SigSpec kWorldRotSig = {
    kWorldRotRva, 16, {0x56, 0x57, 0x48, 0x81, 0xEC, 0x98, 0x00, 0x00,
                       0x00, 0xC5, 0x78, 0x29, 0x8C, 0x24, 0x80, 0x00}
};

// ============================================================================
//  Pure-C SEH Wrappers (NO C++ objects with destructors inside __try!)
// ============================================================================
inline uintptr_t         g_base          = 0;
inline int               g_initState     = 0;  // 0=uninitialized, 1=ok, -1=failed
inline std::atomic<int>  g_poseFaults{0};
inline std::atomic<bool> g_enablePenetrationAim{true};
inline std::atomic<bool> g_enableContactIK{true};
inline std::atomic<bool> g_useContactTracks{true};

inline uint32_t          g_imageSize     = kImageSize;

inline bool inImage(uintptr_t a) {
    return g_base != 0 && a >= g_base && a < g_base + g_imageSize;
}

template <class T>
inline bool rd(uintptr_t addr, T& out) {
    return hooks::guardedPeek(addr, &out, sizeof(T));
}

inline void skelLog(const char* msg) {
    if (!msg) return;
    logLine(msg);
    OutputDebugStringA(msg);
    OutputDebugStringA("\n");
}

inline bool sigMatchesOrDetoured(const uint8_t* p, const uint8_t* sig, size_t len, bool* outDetoured = nullptr) {
    if (outDetoured) *outDetoured = false;
    if (!p || !sig || len == 0 || len > 20) return false;
    const uintptr_t addr = reinterpret_cast<uintptr_t>(p);
    uint8_t cur[20] = {};
    if (!hooks::guardedPeek(addr, cur, len)) return false;
    if (std::memcmp(cur, sig, len) == 0) return true;

    // 5-byte near jump detour: E9 <rel32> (VISF / larp_loader::detour / MinHook / etc.)
    if (cur[0] == 0xE9) {
        uint8_t j5[5] = {};
        if (len >= 5) {
            std::memcpy(j5, cur, 5);
        } else if (!hooks::guardedPeek(addr, j5, 5)) {
            return false;
        }
        int32_t rel = 0;
        std::memcpy(&rel, j5 + 1, 4);
        const uintptr_t dest = static_cast<uintptr_t>(
            static_cast<intptr_t>(addr + 5) + static_cast<intptr_t>(rel));
        if (hooks::isExecutable(dest, 1)) {
            if (outDetoured) *outDetoured = true;
            return true;
        }
        return false;
    }

    // 14-byte absolute jump detour: FF 25 00 00 00 00 <abs64>
    if (len >= 6 && cur[0] == 0xFF && cur[1] == 0x25 &&
        cur[2] == 0x00 && cur[3] == 0x00 && cur[4] == 0x00 && cur[5] == 0x00) {
        uint8_t j14[14] = {};
        if (len >= 14) {
            std::memcpy(j14, cur, 14);
        } else if (!hooks::guardedPeek(addr, j14, 14)) {
            return false;
        }
        uint64_t dest = 0;
        std::memcpy(&dest, j14 + 6, 8);
        if (hooks::isExecutable(static_cast<uintptr_t>(dest), 1)) {
            if (outDetoured) *outDetoured = true;
            return true;
        }
        return false;
    }

    return false;
}

inline bool sigMatches(const SigSpec& s, bool* outDetoured = nullptr) {
    if (outDetoured) *outDetoured = false;
    if (g_base == 0) return false;
    return sigMatchesOrDetoured(
        reinterpret_cast<const uint8_t*>(g_base + s.rva), s.bytes, s.len, outDetoured);
}

inline bool guardedReadCString(uintptr_t ptr, char* out, size_t maxLen) {
    if (!out || maxLen == 0) return false;
    out[0] = '\0';
    if (ptr < 0x10000) return false;
    __try {
        const char* src = reinterpret_cast<const char*>(ptr);
        size_t i = 0;
        for (; i + 1 < maxLen; ++i) {
            const char c = src[i];
            out[i] = c;
            if (c == '\0') return true;
            if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7E) {
                out[0] = '\0';
                return false;
            }
        }
        out[maxLen - 1] = '\0';
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = '\0';
        return false;
    }
}

inline bool guardedWriteFloat(uintptr_t addr, float val) {
    if (addr < 0x10000 || (addr & 3u) != 0) return false;
    __try {
        *reinterpret_cast<float*>(addr) = val;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline uintptr_t guardedResolvePed(const Entity* ent) {
    if (!g_base || !ent) return 0;
    __try {
        return reinterpret_cast<uintptr_t(__fastcall*)(const void*)>(g_base + kResolvePedRva)(ent);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

inline uintptr_t guardedVtableGetSkel(uintptr_t fn, uintptr_t cped) {
    if (!fn || !cped) return 0;
    __try {
        return reinterpret_cast<uintptr_t(__fastcall*)(uintptr_t)>(fn)(cped);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

inline int guardedBoneIndex(uintptr_t skelObj, uint32_t hash) {
    if (!g_base || skelObj < 0x10000) return -1;
    int idx = -1;
    __try {
        if (!reinterpret_cast<bool(__fastcall*)(uintptr_t, uint32_t, int*)>(
                g_base + kBoneIndexRva)(skelObj, hash, &idx)) {
            idx = -1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        idx = -1;
    }
    return idx;
}

inline void guardedSkelUpdate(uintptr_t skelObj) {
    if (!g_base || skelObj < 0x10000) return;
    __try {
        reinterpret_cast<void(__fastcall*)(uintptr_t)>(g_base + kSkelUpdateRva)(skelObj);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_poseFaults.fetch_add(1, std::memory_order_relaxed);
    }
}

struct alignas(16) Vec4Aligned { float x = 0, y = 0, z = 0, w = 0; };

inline bool guardedWorldPos(uintptr_t skelObj, int boneIdx, float out[3]) {
    if (!g_base || skelObj < 0x10000 || boneIdx < 0) return false;
    Vec4Aligned v{};
    __try {
        reinterpret_cast<void(__fastcall*)(uintptr_t, Vec4Aligned*, int)>(
            g_base + kWorldPosRva)(skelObj, &v, boneIdx);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    if (!std::isfinite(v.x + v.y + v.z)) return false;
    out[0] = v.x; out[1] = v.y; out[2] = v.z;
    return true;
}

inline bool guardedWorldRot(uintptr_t skelObj, int boneIdx, float out[4]) {
    if (!g_base || skelObj < 0x10000 || boneIdx < 0) return false;
    Vec4Aligned v{};
    __try {
        reinterpret_cast<void(__fastcall*)(uintptr_t, Vec4Aligned*, int)>(
            g_base + kWorldRotRva)(skelObj, &v, boneIdx);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    if (!std::isfinite(v.x + v.y + v.z + v.w)) return false;
    out[0] = v.x; out[1] = v.y; out[2] = v.z; out[3] = v.w;
    return true;
}

inline bool guardedWriteFrameBone(uintptr_t frame,
                                  uintptr_t map,
                                  int boneIdx,
                                  int maxBones,
                                  size_t frameLimitBytes,
                                  const float* localQ,
                                  const float* localT,
                                  int* outWroteQ = nullptr,
                                  int* outWroteT = nullptr,
                                  uint16_t* outSrcWordQ = nullptr,
                                  uint16_t* outSrcWordT = nullptr) {
    if (frame < 0x10000 || map < 0x10000 || (frame & 15u) != 0) return false;
    if (boneIdx < 0 || boneIdx >= maxBones) return false;
    __try {
        const uint16_t* m = reinterpret_cast<const uint16_t*>(map + static_cast<size_t>(boneIdx) * 12);
        const uint16_t tOff = m[0];
        const uint16_t rOff = m[1];
        // NEVER overwrite 0xFFFFFFFF sentinel slots (shared across all unauthored bones in crFrame!)
        if (localT && tOff != 0xFFFFu) {
            const uint16_t ti = static_cast<uint16_t>(tOff & 0x7FFFu);
            const size_t byteOff = static_cast<size_t>(ti) * 4;
            if (byteOff < 0x10000u && (frameLimitBytes == 0 || byteOff + 16 <= frameLimitBytes)) {
                uint32_t* ft = reinterpret_cast<uint32_t*>(frame + byteOff);
                if (ft[0] != 0xFFFFFFFFu) {
                    std::memcpy(ft, localT, 12);
                    if (outWroteT) *outWroteT = 1;
                    if (outSrcWordT) *outSrcWordT = ti;
                }
            }
        }
        if (localQ && rOff != 0xFFFFu) {
            const uint16_t ri = static_cast<uint16_t>(rOff & 0x7FFFu);
            const size_t byteOff = static_cast<size_t>(ri) * 4;
            if (byteOff < 0x10000u && (frameLimitBytes == 0 || byteOff + 16 <= frameLimitBytes)) {
                uint32_t* fq = reinterpret_cast<uint32_t*>(frame + byteOff);
                if (fq[0] != 0xFFFFFFFFu) {
                    std::memcpy(fq, localQ, 16);
                    if (outWroteQ) *outWroteQ = 1;
                    if (outSrcWordQ) *outSrcWordQ = ri;
                }
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Pure-C SEH helper to patch a mapped subset CopyJob destination frame (plain == 0, e.g. M:1584
// hair/lashes/cloth frame) using the exact pair table format verified in 0x04F180ED..0x04F1815D:
//   uint16_t vec4Groups; followed by vec4Groups * 4 pairs of { uint16_t srcWordIdx, uint16_t dstWordIdx }.
struct FrameOverrideEntry {
    uint16_t srcWordIdx;
    uint8_t  isQuat;  // 1 = 16B quat, 0 = 12B trans
    uint8_t  pad;
    float    val[4];
};

struct MappedCopyDiag {
    uint16_t v4Groups = 0;
    uint16_t scGroups = 0;
    uint16_t pSrc[3]  = {};
    uint16_t pDst[3]  = {};
};

inline int guardedPatchMappedCopyFrame(uintptr_t toFrame,
                                       size_t toLimBytes,
                                       uintptr_t pairMapPtr,
                                       const FrameOverrideEntry* ov,
                                       int ovCount,
                                       const uint16_t* ovLookup,
                                       int lookupWords,
                                       MappedCopyDiag* outDiag = nullptr) {
    if (toFrame < 0x10000 || pairMapPtr < 0x10000 || (toFrame & 15u) != 0 || toLimBytes < 16) return 0;
    if (!ov || ovCount <= 0) return 0;
    int hits = 0;
    __try {
        const uint16_t* p = reinterpret_cast<const uint16_t*>(pairMapPtr);
        const uint16_t vec4Groups = *p++;
        if (outDiag) outDiag->v4Groups = vec4Groups;
        if (vec4Groups > 512) return 0;
        const int totalPairs = static_cast<int>(vec4Groups) * 4;
        for (int idx = 0; idx < totalPairs; ++idx) {
            const uint16_t srcIdx = p[0];
            const uint16_t dstIdx = p[1];
            p += 2;
            if (outDiag && idx < 3) {
                outDiag->pSrc[idx] = srcIdx;
                outDiag->pDst[idx] = dstIdx;
            }
            const size_t dstOff = static_cast<size_t>(dstIdx) * 4;
            if (dstOff + 16 > toLimBytes) continue;
            if (srcIdx >= lookupWords) continue;
            const int k = static_cast<int>(ovLookup[srcIdx]) - 1;
            if (k >= 0 && k < ovCount && ov[k].srcWordIdx == srcIdx) {
                uint32_t* dst = reinterpret_cast<uint32_t*>(toFrame + dstOff);
                if (dst[0] != 0xFFFFFFFFu) {
                    std::memcpy(dst, ov[k].val, ov[k].isQuat ? 16 : 12);
                    ++hits;
                }
            }
        }
        if (outDiag) outDiag->scGroups = *p;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return hits;
    }
    return hits;
}

// ============================================================================
//  Vector & Quaternion Math Helpers
// ============================================================================
namespace math {

inline void qconj(const float q[4], float out[4]) {
    out[0] = -q[0]; out[1] = -q[1]; out[2] = -q[2]; out[3] = q[3];
}

inline void qmul(const float a[4], const float b[4], float out[4]) {
    const float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    const float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    const float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    const float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    out[0] = x; out[1] = y; out[2] = z; out[3] = w;
}

inline void qrot(const float q[4], const float v[3], float out[3]) {
    const float tx = 2.0f * (q[1] * v[2] - q[2] * v[1]);
    const float ty = 2.0f * (q[2] * v[0] - q[0] * v[2]);
    const float tz = 2.0f * (q[0] * v[1] - q[1] * v[0]);
    out[0] = v[0] + q[3] * tx + (q[1] * tz - q[2] * ty);
    out[1] = v[1] + q[3] * ty + (q[2] * tx - q[0] * tz);
    out[2] = v[2] + q[3] * tz + (q[0] * ty - q[1] * tx);
}

inline float vdot(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline void vcross(const float a[3], const float b[3], float out[3]) {
    const float x = a[1] * b[2] - a[2] * b[1];
    const float y = a[2] * b[0] - a[0] * b[2];
    const float z = a[0] * b[1] - a[1] * b[0];
    out[0] = x; out[1] = y; out[2] = z;
}

inline float vlen(const float v[3]) {
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

inline bool vnorm(float v[3]) {
    const float l = vlen(v);
    if (l < 1e-6f || !std::isfinite(l)) return false;
    const float inv = 1.0f / l;
    v[0] *= inv; v[1] *= inv; v[2] *= inv;
    return true;
}

// Shortest-arc unit quaternion rotating direction `fromDir` onto `toDir`.
inline void shortestArcQuat(const float fromDir[3], const float toDir[3], float outQ[4]) {
    float a[3] = {fromDir[0], fromDir[1], fromDir[2]};
    float b[3] = {toDir[0], toDir[1], toDir[2]};
    if (!vnorm(a) || !vnorm(b)) {
        outQ[0] = 0.0f; outQ[1] = 0.0f; outQ[2] = 0.0f; outQ[3] = 1.0f;
        return;
    }
    const float d = vdot(a, b);
    if (d > 0.999999f) {
        outQ[0] = 0.0f; outQ[1] = 0.0f; outQ[2] = 0.0f; outQ[3] = 1.0f;
        return;
    }
    if (d < -0.999999f) {
        float ortho[3] = {1.0f, 0.0f, 0.0f};
        if (std::fabs(a[0]) > 0.9f) { ortho[0] = 0.0f; ortho[1] = 1.0f; ortho[2] = 0.0f; }
        float ax[3];
        vcross(a, ortho, ax);
        vnorm(ax);
        outQ[0] = ax[0]; outQ[1] = ax[1]; outQ[2] = ax[2]; outQ[3] = 0.0f;
        return;
    }
    float c[3];
    vcross(a, b, c);
    outQ[0] = c[0];
    outQ[1] = c[1];
    outQ[2] = c[2];
    outQ[3] = 1.0f + d;
    qmath::normalize(outQ);
}

// Converts an orthonormal 3x3 basis with columns [R, F, U] into unit quaternion xyzw.
inline void basisColsToQuat(const float R[3], const float F[3], const float U[3], float q[4]) {
    const float m00 = R[0], m01 = F[0], m02 = U[0];
    const float m10 = R[1], m11 = F[1], m12 = U[1];
    const float m20 = R[2], m21 = F[2], m22 = U[2];
    const float trace = m00 + m11 + m22;
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q[3] = 0.25f * s;
        q[0] = (m21 - m12) / s;
        q[1] = (m02 - m20) / s;
        q[2] = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q[3] = (m21 - m12) / s;
        q[0] = 0.25f * s;
        q[1] = (m01 + m10) / s;
        q[2] = (m02 + m20) / s;
    } else if (m11 > m22) {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q[3] = (m02 - m20) / s;
        q[0] = (m01 + m10) / s;
        q[1] = 0.25f * s;
        q[2] = (m12 + m21) / s;
    } else {
        const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        q[3] = (m10 - m01) / s;
        q[0] = (m02 + m20) / s;
        q[1] = (m12 + m21) / s;
        q[2] = 0.25f * s;
    }
    qmath::normalize(q);
}

// Computes unit quaternion rotating orthonormal basis (srcFwd, srcSide) onto (dstFwd, dstSide)
// via R = D * S^T -> basisColsToQuat, falling back to shortestArcQuat if degenerate.
inline void twoVecAlignQuat(const float srcFwd[3], const float srcSide[3],
                            const float dstFwd[3], const float dstSide[3],
                            float outQ[4]) {
    float sx[3] = {srcFwd[0], srcFwd[1], srcFwd[2]};
    float dx[3] = {dstFwd[0], dstFwd[1], dstFwd[2]};
    if (!vnorm(sx) || !vnorm(dx)) {
        shortestArcQuat(srcFwd, dstFwd, outQ);
        return;
    }
    const float sDot = vdot(srcSide, sx);
    float sy[3] = {
        srcSide[0] - sDot * sx[0],
        srcSide[1] - sDot * sx[1],
        srcSide[2] - sDot * sx[2],
    };
    const float dDot = vdot(dstSide, dx);
    float dy[3] = {
        dstSide[0] - dDot * dx[0],
        dstSide[1] - dDot * dx[1],
        dstSide[2] - dDot * dx[2],
    };
    if (!vnorm(sy) || !vnorm(dy)) {
        shortestArcQuat(srcFwd, dstFwd, outQ);
        return;
    }
    float sz[3], dz[3];
    vcross(sx, sy, sz);
    vcross(dx, dy, dz);
    if (!vnorm(sz) || !vnorm(dz)) {
        shortestArcQuat(srcFwd, dstFwd, outQ);
        return;
    }
    // Columns of R = D * S^T: R_col_j[i] = dx[i]*sx[j] + dy[i]*sy[j] + dz[i]*sz[j]
    float R0[3], R1[3], R2[3];
    for (int i = 0; i < 3; ++i) {
        R0[i] = dx[i] * sx[0] + dy[i] * sy[0] + dz[i] * sz[0];
        R1[i] = dx[i] * sx[1] + dy[i] * sy[1] + dz[i] * sz[1];
        R2[i] = dx[i] * sx[2] + dy[i] * sy[2] + dz[i] * sz[2];
    }
    basisColsToQuat(R0, R1, R2, outQ);
}

inline float smoothstep(float e0, float e1, float x) {
    const float denom = e1 - e0;
    const float t = (std::fabs(denom) > 1e-8f) ? std::clamp((x - e0) / denom, 0.0f, 1.0f) : 0.0f;
    return t * t * (3.0f - 2.0f * t);
}

inline void closestPointOnSegment(const float p[3],
                                  const float a[3],
                                  const float b[3],
                                  float outCp[3],
                                  float& outT) {
    const float ab[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const float l2 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
    if (l2 < 1e-10f) {
        outCp[0] = a[0]; outCp[1] = a[1]; outCp[2] = a[2];
        outT = 0.0f;
        return;
    }
    const float ap[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]};
    const float t = std::clamp((ap[0] * ab[0] + ap[1] * ab[1] + ap[2] * ab[2]) / l2, 0.0f, 1.0f);
    outT = t;
    outCp[0] = a[0] + t * ab[0];
    outCp[1] = a[1] + t * ab[1];
    outCp[2] = a[2] + t * ab[2];
}

// Exact minimum distance & closest points between segments [p1,q1] and [p2,q2] (Ericson RTCD).
inline float segSegClosest(const float p1[3], const float q1[3],
                           const float p2[3], const float q2[3],
                           float& outS, float& outT,
                           float outC1[3], float outC2[3]) {
    const float d1[3] = {q1[0] - p1[0], q1[1] - p1[1], q1[2] - p1[2]};
    const float d2[3] = {q2[0] - p2[0], q2[1] - p2[1], q2[2] - p2[2]};
    const float r[3]  = {p1[0] - p2[0], p1[1] - p2[1], p1[2] - p2[2]};
    const float a = vdot(d1, d1);
    const float e = vdot(d2, d2);
    const float f = vdot(d2, r);
    constexpr float kEps = 1e-10f;

    float s = 0.0f;
    float t = 0.0f;
    if (a <= kEps && e <= kEps) {
        s = 0.0f;
        t = 0.0f;
    } else if (a <= kEps) {
        s = 0.0f;
        t = std::clamp(f / e, 0.0f, 1.0f);
    } else {
        const float c = vdot(d1, r);
        if (e <= kEps) {
            t = 0.0f;
            s = std::clamp(-c / a, 0.0f, 1.0f);
        } else {
            const float b = vdot(d1, d2);
            const float denom = a * e - b * b;
            if (denom > 1e-12f) {
                s = std::clamp((b * f - c * e) / denom, 0.0f, 1.0f);
            } else {
                s = 0.0f;
            }
            t = (b * s + f) / e;
            if (t < 0.0f) {
                t = 0.0f;
                s = std::clamp(-c / a, 0.0f, 1.0f);
            } else if (t > 1.0f) {
                t = 1.0f;
                s = std::clamp((b - c) / a, 0.0f, 1.0f);
            }
        }
    }
    outS = s;
    outT = t;
    outC1[0] = p1[0] + s * d1[0];
    outC1[1] = p1[1] + s * d1[1];
    outC1[2] = p1[2] + s * d1[2];
    outC2[0] = p2[0] + t * d2[0];
    outC2[1] = p2[1] + t * d2[1];
    outC2[2] = p2[2] + t * d2[2];
    const float diff[3] = {outC1[0] - outC2[0], outC1[1] - outC2[1], outC1[2] - outC2[2]};
    return vlen(diff);
}

inline double qpcSeconds() {
    static double invFreq = 0.0;
    if (invFreq == 0.0) {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        invFreq = (f.QuadPart > 0) ? (1.0 / static_cast<double>(f.QuadPart)) : 0.0;
    }
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart) * invFreq;
}

}  // namespace math

}  // namespace ostim::skel

#include "self_touch.h"    // fingertips of the own hand on the own skin
#include "body_surface.h"  // per-NPC GTA body surface from GM_* bones + R_GTA - R_src contact adaptation

namespace ostim::skel {

// ============================================================================
//  crSkeleton & crSkeletonData Inspector
// ============================================================================
struct SkelView {
    uintptr_t obj        = 0;
    uintptr_t buf        = 0;
    uint32_t  partCount  = 0;
    uint32_t  n0         = 0;
    uint32_t  totalBones = 0;
    int32_t   n          = 0;  // posed slots

    uintptr_t slotTab() const { return buf + static_cast<size_t>(2 * n + 1) * 48; }
};

struct RawBoneData {
    float    defRot[4];      // +0x00
    float    defTrans[3];    // +0x10
    uint32_t boneId;         // +0x1C
    float    defScale[3];    // +0x20
    uint32_t pad2C;          // +0x2C
    uintptr_t namePtr;       // +0x30
    uint64_t pad38;          // +0x38
    uint32_t dofs;           // +0x40
    uint16_t pad44;          // +0x44
    int16_t  parentIndex;    // +0x46
    uint16_t index;          // +0x48
    uint8_t  pad4A[6];       // +0x4A..0x4F
};
static_assert(sizeof(RawBoneData) == 0x50, "crBoneData stride must be 0x50 (80 bytes)");

struct BoneInfo {
    int         globalIndex = -1;
    int         partIndex   = 0;
    int         slotIndex   = -1;
    int         parentIndex = -1;
    uint32_t    boneId      = 0;
    uint32_t    nameJoaat   = 0;
    uint32_t    dofs        = 0;
    std::string name;
    float       defRot[4]   = {0.0f, 0.0f, 0.0f, 1.0f};
    float       defTrans[3] = {0.0f, 0.0f, 0.0f};
    float       defScale[3] = {1.0f, 1.0f, 1.0f};
    float       bindObjRot[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float       bindObjPos[3] = {0.0f, 0.0f, 0.0f};
};

struct CalibratedBasis {
    float right[3]         = {1.0f, 0.0f, 0.0f};
    float forward[3]       = {0.0f, 1.0f, 0.0f};
    float up[3]            = {0.0f, 0.0f, 1.0f};
    float qBasis[4]        = {0.0f, 0.0f, 0.0f, 1.0f};
    float qBasisInv[4]     = {0.0f, 0.0f, 0.0f, 1.0f};
    float gtaPelvisHeight  = 0.95f;
    float hipToPelvChar[3] = {0.0f, 0.0f, 0.0f};
    float hipToSole        = 0.96f;
    float bindHeadHeight   = 1.6487f;
    float bindMouthHeight  = 1.6340f;
    float sceneScale       = 0.96f;
    float alignScale       = 1.0f;
    float toeForwardDot    = 0.0f;
    bool  calibrated       = false;
};

// Points every engine address at its signature-resolved value (0 = feature off). Unknown builds only.
inline void applyResolvedAddresses(const addr::Resolution& r) {
    g_imageSize    = r.imageSize;
    kResolvePedRva = kResolvePedSig.rva = r.rva[addr::ResolvePed];
    kBoneIndexRva  = kBoneIndexSig.rva  = r.rva[addr::BoneIndex];
    kSkelUpdateRva = kSkelUpdateSig.rva = r.rva[addr::SkelUpdate];
    kWorldPosRva   = kWorldPosSig.rva   = r.rva[addr::WorldPos];
    kWorldRotRva   = kWorldRotSig.rva   = r.rva[addr::WorldRot];
    hooks::pose_hook::kSkelPoseRva       = r.rva[addr::SkelPose];
    hooks::job_hook::g_poseJob.rva       = r.forFeature(addr::kFrameSync, addr::PoseJob);
    hooks::job_hook::g_copyJob.rva       = r.forFeature(addr::kFrameSync, addr::CopyJob);
    hooks::job_hook::g_hairCollectJob.rva = r.rva[addr::HairCollect];
    hooks::expr_hook::kExprProcessAllRva = r.rva[addr::ExprProcessAll];
}

inline bool init(uintptr_t gameBase, bool allowSignatureResolve = false) {
    if (g_initState != 0) return g_initState > 0;
    g_initState = -1;
    g_base      = gameBase;
    uint32_t pe = 0, stamp = 0, imgSize = 0;
    if (!g_base || !rd(g_base + 0x3C, pe) || pe < 0x40 || pe > 0x1000 ||
        !rd(g_base + pe + 8, stamp) || !rd(g_base + pe + 0x18 + 0x38, imgSize)) {
        skelLog("[OStimGTA] skel::init FAILED: invalid gameBase or PE header");
        return false;
    }
    if (stamp != kBuildStamp || imgSize != kImageSize) {
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "[OStimGTA] skel::init FAILED: build mismatch (stamp=%u imgSize=0x%08X, expected %u / 0x%08X)",
                      stamp, imgSize, kBuildStamp, kImageSize);
        skelLog(buf);
        if (addr::resolve(g_base, allowSignatureResolve, &skelLog) != addr::Decision::SignatureResolved) return false;
        applyResolvedAddresses(addr::g_resolution);
        if (!sigMatchesOrDetoured(reinterpret_cast<const uint8_t*>(g_base + hooks::pose_hook::kSkelPoseRva),
                                  hooks::pose_hook::kOrigProlog, hooks::pose_hook::kPatchSize)) {
            skelLog("[OStimGTA] skel::init FAILED: SkelPose prologue mismatch at the resolved address");
            return false;
        }
    }

    if (addr::g_resolution.decision == addr::Decision::Undecided) {
        addr::resolve(g_base, allowSignatureResolve, &skelLog);  // known build: fills the address table (cloth hook needs it)
    }

    struct NamedSig {
        const char*    name;
        const SigSpec* spec;
    };
    const NamedSig kChecks[5] = {
        {"ResolvePed", &kResolvePedSig},
        {"BoneIndex",  &kBoneIndexSig},
        {"SkelUpdate", &kSkelUpdateSig},
        {"WorldPos",   &kWorldPosSig},
        {"WorldRot",   &kWorldRotSig},
    };
    for (const auto& c : kChecks) {
        bool detoured = false;
        if (!sigMatches(*c.spec, &detoured)) {
            uint8_t b[8] = {};
            hooks::guardedPeek(g_base + c.spec->rva, b, sizeof(b));
            char buf[224];
            std::snprintf(buf, sizeof(buf),
                          "[OStimGTA] skel::init FAILED: %s (RVA 0x%08X) prologue mismatch (%02X %02X %02X %02X %02X %02X %02X %02X)",
                          c.name, c.spec->rva, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
            skelLog(buf);
            return false;
        }
        if (detoured) {
            uint8_t b[6] = {};
            hooks::guardedPeek(g_base + c.spec->rva, b, sizeof(b));
            char buf[192];
            std::snprintf(buf, sizeof(buf),
                          "[OStimGTA] skel::init: %s (RVA 0x%08X) detoured by another mod (%02X %02X %02X %02X %02X %02X), accepting",
                          c.name, c.spec->rva, b[0], b[1], b[2], b[3], b[4], b[5]);
            skelLog(buf);
        }
    }
    g_initState = 1;
    return true;
}

inline bool isReady() { return g_initState > 0; }

inline uintptr_t resolvePed(Ped ped) {
    if (!isReady() || !ped.valid()) return 0;
    return guardedResolvePed(&ped);
}

// ============================================================================
//  GTA VI Uniform Entity Body Size (CPed + 0x40 & 3 Owned Matrices)
// ============================================================================
inline float readPedBodySize(uintptr_t cped) {
    if (cped < 0x10000) return 0.0f;
    float m[16] = {};
    if (!hooks::guardedPeek(cped + 0x40, m, sizeof(m))) return 0.0f;
    const float w1 = m[7];
    const float w2 = m[11];
    if (!std::isfinite(w1) || !std::isfinite(w2) ||
        std::fabs(w1) > 0.30f || std::fabs(w2) > 0.30f ||
        std::fabs(w1 - w2) > 1e-4f) {
        return 0.0f;
    }
    return 1.0f + w1;
}

inline bool writePedBodySize(uintptr_t cped, float targetScale) {
    if (cped < 0x10000 || !std::isfinite(targetScale)) return false;
    const float clamped = std::clamp(targetScale, 0.80f, 1.25f);
    const float want    = clamped - 1.0f;

    float pm[16] = {};
    if (!hooks::guardedPeek(cped + 0x40, pm, sizeof(pm))) return false;
    const float pw1 = pm[7];
    const float pw2 = pm[11];
    if (!std::isfinite(pw1) || !std::isfinite(pw2) ||
        std::fabs(pw1) > 0.30f || std::fabs(pw2) > 0.30f ||
        std::fabs(pw1 - pw2) > 1e-4f) {
        return false;
    }

    uintptr_t oa = 0, ob = 0;
    rd(cped + 0x28, oa);
    rd(cped + 0x38, ob);
    const uintptr_t mats[4] = {
        cped + 0x40,
        (oa > 0x10000) ? (oa + 0x160) : 0,
        (oa > 0x10000) ? (oa + 0x1E0) : 0,
        (ob > 0x10000) ? (ob + 0x50)  : 0,
    };

    for (int k = 0; k < 4; ++k) {
        const uintptr_t addr = mats[k];
        if (addr <= 0x10000) continue;
        float m[16] = {};
        if (k == 0) {
            std::memcpy(m, pm, sizeof(m));
        } else {
            // guardedPeek is already SEH-protected (__try/__except); avoid VirtualQuery syscalls on hot tick!
            if (!hooks::guardedPeek(addr, m, sizeof(m))) continue;
            const float w1 = m[7];
            const float w2 = m[11];
            if (!std::isfinite(w1) || !std::isfinite(w2) ||
                std::fabs(w1) > 0.30f || std::fabs(w2) > 0.30f ||
                std::fabs(w1 - w2) > 1e-4f) {
                continue;
            }
            if (std::fabs(m[12] - pm[12]) > 1.0f ||
                std::fabs(m[13] - pm[13]) > 1.0f ||
                std::fabs(m[14] - pm[14]) > 1.0f) {
                continue;
            }
        }
        if (std::fabs(m[7] - want) >= 1e-5f || std::fabs(m[11] - want) >= 1e-5f) {
            guardedWriteFloat(addr + 0x1C, want);
            guardedWriteFloat(addr + 0x2C, want);
        }
    }
    return true;
}

// Reload-safe pure-SEH backup of original body sizes for active scene peds (restored on DLL reload)
struct BodySizeBackupSlot {
    std::atomic<uintptr_t> cped{0};
    std::atomic<float>     origSize{1.0f};
    std::atomic<float>     appliedScale{1.0f};
};
inline BodySizeBackupSlot g_bodySizeBackup[kMaxActors];

inline void clearAllOrigBodySizeForReload() {
    for (int i = 0; i < kMaxActors; ++i) {
        g_bodySizeBackup[i].cped.store(0, std::memory_order_release);
    }
}

inline void restoreAllOrigBodySizesOnUnload() {
    for (int i = 0; i < kMaxActors; ++i) {
        const uintptr_t cped = g_bodySizeBackup[i].cped.exchange(0, std::memory_order_acq_rel);
        if (cped > 0x10000) {
            const float orig    = g_bodySizeBackup[i].origSize.load(std::memory_order_relaxed);
            const float applied = g_bodySizeBackup[i].appliedScale.load(std::memory_order_relaxed);
            if (std::isfinite(orig) && orig >= 0.70f && orig <= 1.30f &&
                std::isfinite(applied) && applied >= 0.70f && applied <= 1.30f) {
                // Verify cped memory still holds our scaled ped (guards against freed/reused heap)
                const float curScale = readPedBodySize(cped);
                if (curScale > 0.0f && std::fabs(curScale - applied) < 0.005f) {
                    writePedBodySize(cped, orig);
                }
            }
        }
    }
}

inline float readPedBodySizeByHandle(Ped ped) {
    const uintptr_t cped = resolvePed(ped);
    return (cped != 0) ? readPedBodySize(cped) : 0.0f;
}

inline bool writePedBodySizeByHandle(Ped ped, float targetScale) {
    const uintptr_t cped = resolvePed(ped);
    if (cped <= 0x10000 || !std::isfinite(targetScale)) return false;

    const float clamped = std::clamp(targetScale, 0.80f, 1.25f);
    int foundIdx = -1;
    int freeIdx  = -1;
    for (int i = 0; i < kMaxActors; ++i) {
        const uintptr_t cur = g_bodySizeBackup[i].cped.load(std::memory_order_relaxed);
        if (cur == cped) {
            foundIdx = i;
            break;
        }
        if (cur == 0 && freeIdx < 0) freeIdx = i;
    }

    float capturedOrig = 0.0f;
    if (foundIdx < 0 && freeIdx >= 0) {
        const float curSize = readPedBodySize(cped);
        if (curSize >= 0.70f && curSize <= 1.30f && std::fabs(clamped - curSize) > 1e-4f) {
            capturedOrig = curSize;
        }
    }

    const bool ok = writePedBodySize(cped, clamped);
    if (ok) {
        if (foundIdx >= 0) {
            const float orig = g_bodySizeBackup[foundIdx].origSize.load(std::memory_order_relaxed);
            if (std::fabs(clamped - orig) <= 1e-4f) {
                g_bodySizeBackup[foundIdx].cped.store(0, std::memory_order_release);
            } else {
                g_bodySizeBackup[foundIdx].appliedScale.store(clamped, std::memory_order_release);
            }
        } else if (freeIdx >= 0 && capturedOrig > 0.0f) {
            g_bodySizeBackup[freeIdx].origSize.store(capturedOrig, std::memory_order_relaxed);
            g_bodySizeBackup[freeIdx].appliedScale.store(clamped, std::memory_order_relaxed);
            g_bodySizeBackup[freeIdx].cped.store(cped, std::memory_order_release);
        }
    }
    return ok;
}

inline bool openSkeletonFromCPed(uintptr_t cped, SkelView& s) {
    s = {};
    if (!isReady() || cped < 0x10000) return false;
    uintptr_t vt = 0, fn = 0;
    if (!rd(cped, vt) || !inImage(vt) || !rd(vt + 0xA8, fn) || !inImage(fn)) return false;
    const uintptr_t obj = guardedVtableGetSkel(fn, cped);
    if (obj < 0x10000) return false;

    if (!rd(obj + 0x00, s.buf) || !rd(obj + 0x14, s.partCount) ||
        !rd(obj + 0x1D0, s.n0) || !rd(obj + 0x1D4, s.totalBones) || !rd(obj + 0x1D8, s.n)) {
        return false;
    }
    if (s.n <= 0 || s.n > 2048 || s.totalBones == 0 || s.totalBones > kMaxSkelBones ||
        s.partCount == 0 || s.partCount > kMaxSkelParts || s.n0 > s.totalBones) {
        return false;
    }
    const size_t minBufBytes = static_cast<size_t>(2 * s.n + 1) * 48 + static_cast<size_t>(s.totalBones) * 2;
    if (!hooks::isReadable(s.buf, minBufBytes)) return false;
    s.obj = obj;
    return true;
}

inline bool openSkeleton(Ped ped, SkelView& s) {
    const uintptr_t cped = resolvePed(ped);
    return cped != 0 && openSkeletonFromCPed(cped, s);
}

inline int boneIndexByName(uintptr_t skelObj, const char* name) {
    if (!isReady() || !name || !*name) return -1;
    return guardedBoneIndex(skelObj, joaat(name));
}

inline int slotOfBone(const SkelView& s, int boneIdx) {
    if (boneIdx < 0 || boneIdx >= static_cast<int>(s.totalBones)) return -1;
    int16_t slot = -1;
    if (!rd(s.slotTab() + static_cast<size_t>(boneIdx) * 2, slot)) return -1;
    if (slot < 0 || slot >= s.n) return -1;
    return static_cast<int>(slot);
}

inline int parentOfBone(const SkelView& s, int boneIdx) {
    if (boneIdx < 0 || boneIdx >= static_cast<int>(s.totalBones)) return -1;
    int16_t par = -1;
    if (boneIdx < static_cast<int>(s.n0)) {
        uintptr_t sd = 0, parTab = 0;
        if (rd(s.obj + 0x18, sd) && sd > 0x10000 && rd(sd + 0x40, parTab) && parTab > 0x10000) {
            rd(parTab + static_cast<size_t>(boneIdx) * 2, par);
        }
    } else {
        uintptr_t extraPar = 0;
        if (rd(s.obj + 0x198, extraPar) && extraPar > 0x10000) {
            rd(extraPar + static_cast<size_t>(boneIdx - static_cast<int>(s.n0)) * 2, par);
        }
    }
    return static_cast<int>(par);
}

// Reads all bones across all crSkeletonData parts and computes object-space bind pose transforms.
inline bool readFullBindPose(const SkelView& s, std::vector<BoneInfo>& outBones) {
    outBones.clear();
    outBones.resize(s.totalBones);

    uint32_t cursor = 0;
    for (uint32_t part = 0; part < s.partCount && cursor < s.totalBones; ++part) {
        uintptr_t sd = 0;
        if (!rd(s.obj + 0x18 + static_cast<size_t>(part) * 8, sd) || sd < 0x10000) continue;
        uintptr_t bonesPtr = 0;
        uint16_t  numBones = 0;
        if (!rd(sd + 0x28, bonesPtr) || bonesPtr < 0x10000 || !rd(sd + 0x6C, numBones)) continue;
        if (numBones == 0 || numBones > kMaxSkelBones) continue;

        for (uint16_t bi = 0; bi < numBones && cursor < s.totalBones; ++bi, ++cursor) {
            RawBoneData raw{};
            if (!rd(bonesPtr + static_cast<size_t>(bi) * sizeof(RawBoneData), raw)) continue;

            BoneInfo& b = outBones[cursor];
            b.globalIndex = static_cast<int>(cursor);
            b.partIndex   = static_cast<int>(part);
            b.slotIndex   = slotOfBone(s, static_cast<int>(cursor));
            b.parentIndex = parentOfBone(s, static_cast<int>(cursor));
            b.boneId      = raw.boneId;
            b.dofs        = raw.dofs;

            char nameBuf[128] = {};
            if (guardedReadCString(raw.namePtr, nameBuf, sizeof(nameBuf)) && nameBuf[0] != '\0') {
                b.name      = nameBuf;
                b.nameJoaat = joaat(nameBuf);
            }

            for (int k = 0; k < 4; ++k) b.defRot[k]   = std::isfinite(raw.defRot[k]) ? raw.defRot[k] : (k == 3 ? 1.0f : 0.0f);
            for (int k = 0; k < 3; ++k) b.defTrans[k] = std::isfinite(raw.defTrans[k]) ? raw.defTrans[k] : 0.0f;
            for (int k = 0; k < 3; ++k) b.defScale[k] = std::isfinite(raw.defScale[k]) ? raw.defScale[k] : 1.0f;
            qmath::normalize(b.defRot);
        }
    }

    if (cursor == 0) return false;

    // Memoized DFS to compute object-space bind rotations & positions cleanly regardless of parent order.
    std::vector<uint8_t> state(s.totalBones, 0);  // 0=unvisited, 1=visiting, 2=done
    auto computeObj = [&](auto&& self, int idx, int depth) -> void {
        if (idx < 0 || idx >= static_cast<int>(s.totalBones)) return;
        if (state[idx] == 2 || state[idx] == 1 || depth > 64) return;
        state[idx] = 1;
        BoneInfo& b = outBones[idx];
        const int p = b.parentIndex;
        if (p < 0 || p >= static_cast<int>(s.totalBones) || p == idx) {
            std::memcpy(b.bindObjRot, b.defRot, 16);
            std::memcpy(b.bindObjPos, b.defTrans, 12);
        } else {
            self(self, p, depth + 1);
            const BoneInfo& par = outBones[p];
            math::qmul(par.bindObjRot, b.defRot, b.bindObjRot);
            qmath::normalize(b.bindObjRot);
            float rotatedT[3];
            math::qrot(par.bindObjRot, b.defTrans, rotatedT);
            b.bindObjPos[0] = par.bindObjPos[0] + rotatedT[0];
            b.bindObjPos[1] = par.bindObjPos[1] + rotatedT[1];
            b.bindObjPos[2] = par.bindObjPos[2] + rotatedT[2];
        }
        state[idx] = 2;
    };

    for (uint32_t i = 0; i < s.totalBones; ++i) {
        computeObj(computeObj, static_cast<int>(i), 0);
    }
    return true;
}

// Auto-calibrates GTA VI character basis C ([Right, Forward, Up]) & measures pelvisHeight from live bind pose.
inline CalibratedBasis calibrateCharacterBasis(const SkelView& s, const std::vector<BoneInfo>& bones) {
    CalibratedBasis cb{};

    auto findBone = [&](const char* name) -> int {
        const int ix = boneIndexByName(s.obj, name);
        if (ix >= 0 && ix < static_cast<int>(bones.size())) return ix;
        const uint32_t h = joaat(name);
        for (const BoneInfo& b : bones) {
            if (b.nameJoaat == h) return b.globalIndex;
        }
        return -1;
    };

    const int iPelvis = findBone("skel_pelvis");
    const int iHead   = findBone("skel_head");
    const int iLThigh = findBone("skel_l_thigh");
    const int iRThigh = findBone("skel_r_thigh");
    const int iLArm   = findBone("skel_l_upperarm");
    const int iRArm   = findBone("skel_r_upperarm");
    const int iLFoot  = findBone("skel_l_foot");
    const int iRFoot  = findBone("skel_r_foot");
    int iLToe = findBone("skel_l_toe0");
    if (iLToe < 0) iLToe = findBone("skel_l_toe");
    int iRToe = findBone("skel_r_toe0");
    if (iRToe < 0) iRToe = findBone("skel_r_toe");

    // 1. Up vector: snap to exact cardinal vertical (0,0,±1) to eliminate spine-lean pitch tilt
    float U[3] = {0.0f, 0.0f, 1.0f};
    if (iPelvis >= 0 && iHead >= 0) {
        const float dz = bones[iHead].bindObjPos[2] - bones[iPelvis].bindObjPos[2];
        if (dz < -0.05f) U[2] = -1.0f;
    }

    // 2. Right vector: L_thigh -> R_thigh (fallback: L_upperarm -> R_upperarm), projected horizontal
    float R[3] = {1.0f, 0.0f, 0.0f};
    if (iLThigh >= 0 && iRThigh >= 0) {
        for (int k = 0; k < 3; ++k) R[k] = bones[iRThigh].bindObjPos[k] - bones[iLThigh].bindObjPos[k];
    } else if (iLArm >= 0 && iRArm >= 0) {
        for (int k = 0; k < 3; ++k) R[k] = bones[iRArm].bindObjPos[k] - bones[iLArm].bindObjPos[k];
    }
    const float rProj = math::vdot(R, U);
    for (int k = 0; k < 3; ++k) R[k] -= U[k] * rProj;
    if (!math::vnorm(R)) {
        R[0] = 1.0f; R[1] = 0.0f; R[2] = 0.0f;
    }

    // 3. Forward = Up x Right (right-handed: X=Right, Y=Forward, Z=Up => Z x X = Y)
    float F[3] = {0.0f, 1.0f, 0.0f};
    math::vcross(U, R, F);
    if (!math::vnorm(F)) {
        F[0] = 0.0f; F[1] = 1.0f; F[2] = 0.0f;
    }

    // Cross-check Forward against foot -> toe vector
    float toeDir[3] = {0.0f, 0.0f, 0.0f};
    int toeCount = 0;
    if (iLFoot >= 0 && iLToe >= 0) {
        for (int k = 0; k < 3; ++k) toeDir[k] += bones[iLToe].bindObjPos[k] - bones[iLFoot].bindObjPos[k];
        ++toeCount;
    }
    if (iRFoot >= 0 && iRToe >= 0) {
        for (int k = 0; k < 3; ++k) toeDir[k] += bones[iRToe].bindObjPos[k] - bones[iRFoot].bindObjPos[k];
        ++toeCount;
    }
    if (toeCount > 0 && math::vnorm(toeDir)) {
        cb.toeForwardDot = math::vdot(F, toeDir);
        if (cb.toeForwardDot < -0.15f) {
            // Flip F and R together to maintain right-handed determinant +1
            for (int k = 0; k < 3; ++k) { F[k] = -F[k]; R[k] = -R[k]; }
            cb.toeForwardDot = -cb.toeForwardDot;
        }
    }

    // Final re-orthogonalization: R = F x U
    math::vcross(F, U, R);
    math::vnorm(R);

    std::memcpy(cb.right, R, 12);
    std::memcpy(cb.forward, F, 12);
    std::memcpy(cb.up, U, 12);
    math::basisColsToQuat(R, F, U, cb.qBasis);
    math::qconj(cb.qBasis, cb.qBasisInv);

    // Measure GTA VI pelvis height & hip-mid pivot above true ground plane (sole):
    // Prefer IK_L/R_Foot (sits directly on ground z=-1.00m), else Toe0 - 0.036m, else Foot - 0.098m.
    const int iLIkFoot = findBone("ik_l_foot");
    const int iRIkFoot = findBone("ik_r_foot");
    if (iPelvis >= 0) {
        const float pU = math::vdot(bones[iPelvis].bindObjPos, U);
        float hipMid[3] = {
            bones[iPelvis].bindObjPos[0],
            bones[iPelvis].bindObjPos[1],
            bones[iPelvis].bindObjPos[2],
        };
        if (iLThigh >= 0 && iRThigh >= 0) {
            for (int k = 0; k < 3; ++k) {
                hipMid[k] = 0.5f * (bones[iLThigh].bindObjPos[k] + bones[iRThigh].bindObjPos[k]);
            }
        }
        const float hipToPelvObj[3] = {
            bones[iPelvis].bindObjPos[0] - hipMid[0],
            bones[iPelvis].bindObjPos[1] - hipMid[1],
            bones[iPelvis].bindObjPos[2] - hipMid[2],
        };
        math::qrot(cb.qBasisInv, hipToPelvObj, cb.hipToPelvChar);

        float groundU  = pU - 1.00f;
        bool  hasGnd   = false;
        if (iLIkFoot >= 0 && iRIkFoot >= 0) {
            groundU = std::min(math::vdot(bones[iLIkFoot].bindObjPos, U),
                               math::vdot(bones[iRIkFoot].bindObjPos, U));
            hasGnd = true;
        } else if (iLIkFoot >= 0) {
            groundU = math::vdot(bones[iLIkFoot].bindObjPos, U);
            hasGnd = true;
        } else if (iRIkFoot >= 0) {
            groundU = math::vdot(bones[iRIkFoot].bindObjPos, U);
            hasGnd = true;
        } else if (iLToe >= 0 || iRToe >= 0) {
            float tu = (iLToe >= 0 && iRToe >= 0)
                           ? std::min(math::vdot(bones[iLToe].bindObjPos, U),
                                      math::vdot(bones[iRToe].bindObjPos, U))
                           : math::vdot(bones[(iLToe >= 0) ? iLToe : iRToe].bindObjPos, U);
            groundU = tu - 0.036f;
            hasGnd = true;
        } else if (iLFoot >= 0 || iRFoot >= 0) {
            float fu = (iLFoot >= 0 && iRFoot >= 0)
                           ? std::min(math::vdot(bones[iLFoot].bindObjPos, U),
                                      math::vdot(bones[iRFoot].bindObjPos, U))
                           : math::vdot(bones[(iLFoot >= 0) ? iLFoot : iRFoot].bindObjPos, U);
            groundU = fu - 0.098f;
            hasGnd = true;
        }
        if (hasGnd) {
            const float h = pU - groundU;
            if (std::isfinite(h) && h > 0.40f && h < 1.65f) {
                cb.gtaPelvisHeight = h;
            }
            const float hs = math::vdot(hipMid, U) - groundU;
            if (std::isfinite(hs) && hs >= 0.40f && hs <= 1.60f) {
                cb.hipToSole = hs;
            } else {
                cb.hipToSole = cb.gtaPelvisHeight;
            }
        } else {
            cb.hipToSole = cb.gtaPelvisHeight;
        }

        // Measure unscaled bind head & mouth heights above sole for Skyrim height normalization
        if (iHead >= 0) {
            const float hh = math::vdot(bones[iHead].bindObjPos, U) - groundU;
            if (std::isfinite(hh) && hh >= 1.10f && hh <= 2.20f) {
                cb.bindHeadHeight = hh;
            }
        }
        int iLipUp = findBone("fb_retargeting_c_lipupper");
        if (iLipUp < 0) iLipUp = findBone("fb_c_lipupper");
        int iLipLo = findBone("fb_retargeting_c_liplower");
        if (iLipLo < 0) iLipLo = findBone("fb_c_liplower");
        if (iLipUp >= 0 && iLipLo >= 0) {
            const float mh = 0.5f * (math::vdot(bones[iLipUp].bindObjPos, U) +
                                     math::vdot(bones[iLipLo].bindObjPos, U)) - groundU;
            if (std::isfinite(mh) && mh >= 1.05f && mh <= 2.15f) {
                cb.bindMouthHeight = mh;
            } else {
                cb.bindMouthHeight = cb.bindHeadHeight - 0.015f;
            }
        } else {
            cb.bindMouthHeight = cb.bindHeadHeight - 0.015f;
        }
    }
    cb.calibrated = (iPelvis >= 0 && iHead >= 0);
    return cb;
}

// ============================================================================
//  Runtime Skeleton JSON Dumper
// ============================================================================
inline std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (static_cast<unsigned char>(c) >= 0x20) out.push_back(c);
    }
    return out;
}

inline bool dumpSkeletonToJson(Ped ped, const std::string& outPath, int* outBoneCount = nullptr) {
    if (outBoneCount) *outBoneCount = 0;
    SkelView sv{};
    if (!openSkeleton(ped, sv)) return false;

    std::vector<BoneInfo> bones;
    if (!readFullBindPose(sv, bones)) return false;

    const CalibratedBasis basis = calibrateCharacterBasis(sv, bones);
    const uint64_t modelKey     = nat::getEntityModel(ped);
    const bool isMale           = nat::isPedMale(ped);

    std::ofstream f(outPath, std::ios::binary | std::ios::trunc);
    if (!f.is_open()) return false;

    char line[512];
    f << "{\n";
    std::snprintf(line, sizeof(line),
                  "  \"modelKey\": \"0x%016llX\",\n"
                  "  \"isMale\": %s,\n"
                  "  \"partCount\": %u,\n"
                  "  \"n0\": %u,\n"
                  "  \"totalBones\": %u,\n"
                  "  \"posedSlots\": %d,\n",
                  static_cast<unsigned long long>(modelKey),
                  isMale ? "true" : "false",
                  sv.partCount, sv.n0, sv.totalBones, sv.n);
    f << line;

    std::snprintf(line, sizeof(line),
                  "  \"basis\": {\n"
                  "    \"calibrated\": %s,\n"
                  "    \"gtaPelvisHeight\": %.6f,\n"
                  "    \"toeForwardDot\": %.6f,\n"
                  "    \"right\": [%.6f, %.6f, %.6f],\n"
                  "    \"forward\": [%.6f, %.6f, %.6f],\n"
                  "    \"up\": [%.6f, %.6f, %.6f],\n"
                  "    \"qBasis\": [%.6f, %.6f, %.6f, %.6f]\n"
                  "  },\n",
                  basis.calibrated ? "true" : "false",
                  basis.gtaPelvisHeight, basis.toeForwardDot,
                  basis.right[0], basis.right[1], basis.right[2],
                  basis.forward[0], basis.forward[1], basis.forward[2],
                  basis.up[0], basis.up[1], basis.up[2],
                  basis.qBasis[0], basis.qBasis[1], basis.qBasis[2], basis.qBasis[3]);
    f << line;

    f << "  \"bones\": [\n";
    for (size_t i = 0; i < bones.size(); ++i) {
        const BoneInfo& b = bones[i];
        std::snprintf(line, sizeof(line),
                      "    {\"index\": %d, \"part\": %d, \"slot\": %d, \"parent\": %d, "
                      "\"name\": \"%s\", \"joaat\": \"0x%08X\", \"boneId\": %u, \"dofs\": %u, "
                      "\"defQ\": [%.6f, %.6f, %.6f, %.6f], "
                      "\"defT\": [%.6f, %.6f, %.6f], "
                      "\"defS\": [%.6f, %.6f, %.6f], "
                      "\"bindObjQ\": [%.6f, %.6f, %.6f, %.6f], "
                      "\"bindObjP\": [%.6f, %.6f, %.6f]}%s\n",
                      b.globalIndex, b.partIndex, b.slotIndex, b.parentIndex,
                      jsonEscape(b.name).c_str(), b.nameJoaat, b.boneId, b.dofs,
                      b.defRot[0], b.defRot[1], b.defRot[2], b.defRot[3],
                      b.defTrans[0], b.defTrans[1], b.defTrans[2],
                      b.defScale[0], b.defScale[1], b.defScale[2],
                      b.bindObjRot[0], b.bindObjRot[1], b.bindObjRot[2], b.bindObjRot[3],
                      b.bindObjPos[0], b.bindObjPos[1], b.bindObjPos[2],
                      (i + 1 < bones.size()) ? "," : "");
        f << line;
    }
    f << "  ]\n}\n";
    f.flush();

    if (outBoneCount) *outBoneCount = static_cast<int>(bones.size());
    return f.good();
}

// ============================================================================
//  Lock-Free Triple-Buffered Multi-Actor Pose Playback Engine (up to 8 Actors)
// ============================================================================
struct MappedBoneEntry {
    int16_t boneIdx                  = -1;
    int16_t slotIdx                  = -1;
    int16_t parentBoneIdx            = -1;
    int16_t parentSlotIdx            = -1;
    int16_t mappedAncestorEntry      = -1;  // nearest mapped ancestor in ActorPoseSlot::bones[], or -1
    int16_t depth                    = 0;
    uint8_t oanimSlotA               = 0;
    uint8_t oanimSlotB               = 0;
    float   blendT                   = 0.0f;
    float   qBindObj[4]              = {0.0f, 0.0f, 0.0f, 1.0f};  // effective bind obj rot (incl. arm rest-align)
    float   qParentBindObj[4]        = {0.0f, 0.0f, 0.0f, 1.0f};
    float   qRelFromAncestorBind[4]  = {0.0f, 0.0f, 0.0f, 1.0f};  // inv(ancestor.bindObjRot) * parent.bindObjRot
};

enum class PenisTargetMode : uint8_t {
    None    = 0,  // no explicit sexual action (strict close-range <0.16m oral fallback only)
    Oral    = 1,  // blowjob / deepthroat / facefuck / 69 -> aim at closest oral giver mouth
    Handjob = 2,  // handjob / masturbation -> aim at closest gripping palm (NEVER mouth!)
    Other   = 3,  // boobjob / footjob / thighjob / etc. -> pure sosBend (NEVER mouth!)
    Vaginal = 4,  // vaginalsex -> aim at the target actor's pelvis opening, on top of sosBend (NEVER mouth!)
    Anal    = 5,  // analsex    -> same, second opening
};

struct FacialControlState {
    float           jawOpen         = 0.0f;  // 0..1
    float           oralJawExtra    = 0.0f;  // 0..1 additive FB_Jaw + synchronous lip parting for oral giver
    float           eyeYaw          = 0.0f;  // -1..1 (radians scaled inside pose callback)
    float           eyePitch        = 0.0f;  // -1..1
    float           blink           = 0.0f;  // 0..1
    float           brow            = 0.0f;  // -1..1
    float           tongueOut       = 0.0f;  // 0..1 (protruded only when moodDrivesJaw == true)
    float           mouthActionFrom = 0.0f;  // timed 0..1 fade of "scene action uses this mouth" (kiss/oral), see body_ik.h
    float           mouthActionTo   = 0.0f;
    double          mouthActionSec  = 0.0;
    bool            moodDrivesJaw   = false;
    bool            isGivingOral    = false;
    bool            isReceivingOral = false;
    PenisTargetMode penisTargetMode = PenisTargetMode::None;
    int8_t          penisTargetIdx  = -1;   // Vaginal/Anal: receiver's index in ActivePoseState::actors (set by publishAll)
};

// Erect shaft shape shared by the apply pass and the penetration aim solver
static constexpr float kErectShaftLenMult = 1.50f;                  // child translations k=1..5 (Skyrim SOS scale, constant length)
static constexpr float kErectGirthScale[3] = {1.12f, 1.15f, 1.15f}; // bone scale on k=1 (cascades to k=2..5)
static constexpr float kErectBendFrac[4]  = {0.85f, 0.07f, 0.05f, 0.03f};

// ============================================================================
//  Penetration aim tuning (Vaginal / Anal): the only place with these numbers
// ============================================================================
struct PenetrationSite {
    float point[3];  // opening, meters from the hip-joint midpoint: right, forward, up
    float dir[3];    // unit direction into the body
};
// Positions are given for a body whose hip joints are kRefHipSpan apart and scale with the receiver's own hip span.
static constexpr float kRefHipSpan = 0.18586f;
// GTA female: crotch bottom GM_L01_C_Pelvis_CM = (0, +0.016, -0.070) from the hip midpoint, the opening ~1 cm in front
// of it. The old point (0, -0.012, -0.060) was Skyrim anatomy (3BA Pussy02) and lands on the GTA perineum, 3.8 cm too far
// back: the shaft went in next to the anus in missionary / reverse cowgirl scenes.
static constexpr PenetrationSite kVaginalSite = {{0.0f, 0.022f, -0.066f}, {0.0f, 0.0697565f, 0.9975641f}};
static constexpr PenetrationSite kAnalSite    = {{0.0f, -0.085f, -0.020f}, {0.0f, 0.5299193f, 0.8480481f}};
static constexpr float kPenInnerFrac      = 0.50f;  // part of the inserted length used as the lever along dir
static constexpr float kPenRangeFull      = 0.05f;  // opening beyond the tip: full aim up to here (m) ...
static constexpr float kPenRangeZero      = 0.15f;  // ... none from here on
static constexpr float kPenFacingZero     = 0.0f;   // cos(angle between shaft target line and dir): none below ...
static constexpr float kPenFacingFull     = 0.35f;  // ... full above
static constexpr float kPenMaxPitchDeg    = 70.0f;  // correction limits on top of sosBend (reverse cowgirl needs -30..-60)
static constexpr float kPenMaxYawDeg      = 20.0f;
static constexpr float kPenFadeDeg        = 35.0f;  // wanted correction this far past a limit = target not plausible

struct PenisRig {
    static constexpr int kBoneCount = 6;
    int16_t parentBoneIdx         = -1;  // exact parent of MH_C_PenisBase (e.g. SKEL_Pelvis)
    int16_t boneIdx[kBoneCount]   = {-1, -1, -1, -1, -1, -1};
    int16_t slotIdx[kBoneCount]   = {-1, -1, -1, -1, -1, -1};
    float   defAngleZ[kBoneCount] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    float   defRot[kBoneCount][4] = {
        {0.0f, 0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, 0.0f, 1.0f},
    };
    float   defTrans[kBoneCount][3] = {};
    int16_t scrotumBoneIdx  = -1;
    int16_t scrotumSlot     = -1;
    float   scrotumDefQ[4]  = {0.0f, 0.0f, 0.0f, 1.0f};
    float   scrotumDefT[3]  = {0.0f, 0.0f, 0.0f};
    float   shaftLen        = 0.0f;  // erect base -> tip chord, meters at entityScale 1
    float   chordOffsetDeg  = 0.0f;  // erect chord pitch = chordOffsetDeg + chordSlope * commanded pitch
    float   chordSlope      = 1.0f;
    bool    hasPenis = false;
    int     sosBend  = 0;      // -10 = flaccid, -9..+9 = erect (pitch = sosBend * 8 + 5 deg)
    bool    isMale   = false;
};

static constexpr int kContactNodeCount  = 30;
static constexpr int kContactJointCount = 25;

enum ContactJoint : uint8_t {
    CJOINT_L_PALM   = 22,
    CJOINT_R_PALM   = 23,
    CJOINT_HEAD_TOP = 24,
};

struct ContactNode {
    int8_t  parNode        = -1;
    uint8_t slotA          = 0;
    uint8_t slotB          = 0;
    bool    isSpineRoot    = false;
    bool    isPelvis       = false;
    bool    validBone      = false;
    float   blendT         = 0.0f;
    float   defT[3]        = {0.0f, 0.0f, 0.0f};
    float   qEffBindObj[4] = {0.0f, 0.0f, 0.0f, 1.0f};
};

struct ContactSpineLerp {
    int8_t nodeA = -1;  // -1 = HipMid (0.5*(nodeP[22]+nodeP[26])), else ContactNode index [3..12]
    int8_t nodeB = -1;
    float  alpha = 0.0f;
};

struct ContactRigCache {
    ContactNode      nodes[kContactNodeCount];
    ContactSpineLerp spineMap[4] = {
        { 3,  3, 0.0f},  // SLOT_SPINE0
        { 6,  6, 0.0f},  // SLOT_SPINE1
        { 9,  9, 0.0f},  // SLOT_SPINE2
        {12, 12, 0.0f},  // SLOT_NECK
    };
    float       lPalmDefT[3]    = {0.0f, 0.0f, 0.0f};
    float       rPalmDefT[3]    = {0.0f, 0.0f, 0.0f};
    float       armLenL[2]      = {0.0f, 0.0f};
    float       armLenR[2]      = {0.0f, 0.0f};
    float       headCrownOffset = 0.14f;
    selftouch::Rig touch;
    bodysurf::Rig  surface;
    float       mouthRelHead[3] = {0.0f, 0.115f, -0.015f};  // lips from SKEL_Head at bind, char space (unscaled)
    bool        valid           = false;
};

// Script-thread-only cache of part-0 BM_*/SEC_* bone scales + GM_* bind positions for live mid-animation body morph
// tracking (saved characters, Body Studio / Kerosene sliders). Never stored on ActorPoseSlot (0 bytes on pose thread).
struct LiveSurfCache {
    static constexpr int kMaxProbes      = 144;
    static constexpr int kMorphBoneCount = 30;
    struct Probe {
        const char* name             = nullptr;
        float       staticCharP[3]   = {};
    };
    Probe                 probes[kMaxProbes];
    int                   probeCount          = 0;
    int16_t               morphSlot[kMorphBoneCount]       = {};
    float                 morphDefScale[kMorphBoneCount][3] = {};
    float                 morphLastScale[kMorphBoneCount][3] = {};
    bool                  isMale              = false;
    bodysurf::MorphScales lastMorph{};
    float                 spineChar[6][3]     = {};
    float                 qAlignArmsChar[4][4] = {{0,0,0,1},{0,0,0,1},{0,0,0,1},{0,0,0,1}};
    float                 gtaPelvisHeight     = 0.95f;
    uintptr_t             skelObj             = 0;
    double                lastProbeSec        = 0.0;
    double                lastLogSec          = 0.0;
    bool                  valid               = false;
};

static constexpr const char* kMorphBoneNames[LiveSurfCache::kMorphBoneCount] = {
    "bm_l_butt",            "bm_r_butt",
    "bm_l_thigh",           "bm_r_thigh",
    "bm_l_quadriceps",      "bm_r_quadriceps",
    "bm_l_calf",            "bm_r_calf",
    "bm_l_bicep",           "bm_r_bicep",
    "bm_l_tricep",          "bm_r_tricep",
    "bm_l_upperarmlo",      "bm_r_upperarmlo",
    "bm_l_brachioradialis", "bm_r_brachioradialis",
    "bm_l_breast",          "bm_r_breast",
    "sec_l_mid_breast",     "sec_r_mid_breast",
    "bm_l_pectoralis",      "bm_r_pectoralis",
    "bm_l_deltoidback",     "bm_r_deltoidback",
    "bm_l_spine4",          "bm_r_spine4",
    "bm_stomach",           "bm_stomachupper",
    "bm_l_spine0",          "bm_r_spine0",
};

inline bodysurf::MorphScales computeMorphScalesFromTable(const float scales[LiveSurfCache::kMorphBoneCount][3],
                                                         bool isMale) {
    auto sAvg = [&](int i) -> float {
        return std::clamp((scales[i][0] + scales[i][1] + scales[i][2]) / 3.0f, 0.55f, 1.85f);
    };
    auto sYZ = [&](int i) -> float {
        return std::clamp(0.5f * (scales[i][1] + scales[i][2]), 0.55f, 1.85f);
    };
    auto sZ = [&](int i) -> float {
        return std::clamp(scales[i][2], 0.55f, 1.85f);
    };
    bodysurf::MorphScales m{};
    m.butt   = 0.5f * (sAvg(0) + sAvg(1));
    m.thighL = sYZ(2);
    m.thighR = sYZ(3);
    m.quadL  = sZ(4);
    m.quadR  = sZ(5);
    m.calfL  = sYZ(6);
    m.calfR  = sYZ(7);
    m.uArmL  = 0.5f * (sYZ(8)  + sYZ(10));
    m.uArmR  = 0.5f * (sYZ(9)  + sYZ(11));
    m.fArmL  = 0.5f * (sYZ(12) + sYZ(14));
    m.fArmR  = 0.5f * (sYZ(13) + sYZ(15));
    if (!isMale) {
        const float bA = 0.5f * (sAvg(16) + sAvg(17));
        const float bM = 0.5f * (sAvg(18) + sAvg(19));
        m.chestFront = 0.5f * (bA + bM);
    } else {
        m.chestFront = 0.5f * (sAvg(20) + sAvg(21));
    }
    const float dbAvg = 0.5f * (sYZ(22) + sYZ(23));
    const float s4Avg = 0.5f * (sYZ(24) + sYZ(25));
    m.backUpper = std::clamp(0.5f * (dbAvg + s4Avg), 0.62f, 1.55f);
    m.stomach   = std::clamp(0.5f * (sYZ(26) + sYZ(27)), 0.62f, 1.55f);
    m.waist     = std::clamp(0.5f * (sYZ(28) + sYZ(29)), 0.62f, 1.50f);
    return m;
}

// Canonical Skyrim spine height fractions along [HipMid -> Neck] (0.0 -> 0.6296m):
// Spine0 = 8.55%, Spine1 = 27.94%, Spine2 = 50.24%, Neck = 100.0%
static constexpr float kSkySpineFracs[4]   = {0.0855f, 0.2794f, 0.5024f, 1.0000f};
// Canonical Skyrim shoulder positions relative to HipMid (meters at Skyrim scale 1.0)
static constexpr float kSkyLShldrRelHip[3] = {-0.1858f, -0.1118f, +0.5342f};
static constexpr float kSkyRShldrRelHip[3] = {+0.1858f, -0.1118f, +0.5342f};
static constexpr float kClavTargetBlendW   = 0.85f;

// Fix #2 helper: height-proportional spine blend weights for SKEL_Spine0..6
inline void computeSpineHeightBlend(float boneCharZ,
                                    float hipCharZ,
                                    float neckCharZ,
                                    size_t spineIdx,
                                    size_t spineCount,
                                    uint8_t& outSlotA,
                                    uint8_t& outSlotB,
                                    float& outBlendT) {
    const float torsoH = neckCharZ - hipCharZ;
    if (std::isfinite(torsoH) && torsoH > 0.05f) {
        const float hf = (boneCharZ - hipCharZ) / torsoH;
        if (hf <= kSkySpineFracs[0]) {
            outSlotA  = static_cast<uint8_t>(SLOT_SPINE0);
            outSlotB  = static_cast<uint8_t>(SLOT_SPINE0);
            outBlendT = 0.0f;
        } else if (hf <= kSkySpineFracs[1]) {
            outSlotA  = static_cast<uint8_t>(SLOT_SPINE0);
            outSlotB  = static_cast<uint8_t>(SLOT_SPINE1);
            outBlendT = (hf - kSkySpineFracs[0]) / (kSkySpineFracs[1] - kSkySpineFracs[0]);
        } else if (hf <= kSkySpineFracs[2]) {
            outSlotA  = static_cast<uint8_t>(SLOT_SPINE1);
            outSlotB  = static_cast<uint8_t>(SLOT_SPINE2);
            outBlendT = (hf - kSkySpineFracs[1]) / (kSkySpineFracs[2] - kSkySpineFracs[1]);
        } else {
            outSlotA  = static_cast<uint8_t>(SLOT_SPINE2);
            outSlotB  = static_cast<uint8_t>(SLOT_SPINE2);
            outBlendT = 0.0f;
        }
        return;
    }
    const float u = (spineCount > 1) ? (static_cast<float>(spineIdx) / static_cast<float>(spineCount - 1)) : 0.0f;
    if (u <= 0.5f) {
        outSlotA  = static_cast<uint8_t>(SLOT_SPINE0);
        outSlotB  = static_cast<uint8_t>(SLOT_SPINE1);
        outBlendT = u * 2.0f;
    } else {
        outSlotA  = static_cast<uint8_t>(SLOT_SPINE1);
        outSlotB  = static_cast<uint8_t>(SLOT_SPINE2);
        outBlendT = (u - 0.5f) * 2.0f;
    }
}

// Fix #3 helper: target-shoulder clavicle rest alignment (post-spine align, scale-invariant)
inline bool computeTargetClavicleAlignGta(const float qBasis[4],
                                         const float qBasisInv[4],
                                         const float qAlignSpineGta[4],
                                         const float spinePivotObj[3],
                                         const float hipMidObj[3],
                                         const float clavBindObj[3],
                                         const float uarmBindObj[3],
                                         const float skyShldrRelHip[3],
                                         float normH,
                                         float blendW,
                                         float outQ[4]) {
    outQ[0] = 0.0f; outQ[1] = 0.0f; outQ[2] = 0.0f; outQ[3] = 1.0f;
    if (!std::isfinite(normH) || normH < 0.25f) return false;

    float vRawObj[3] = {
        uarmBindObj[0] - clavBindObj[0],
        uarmBindObj[1] - clavBindObj[1],
        uarmBindObj[2] - clavBindObj[2],
    };
    if (!math::vnorm(vRawObj)) return false;
    float vRawChar[3];
    math::qrot(qBasisInv, vRawObj, vRawChar);

    // Clavicle root position after qAlignSpineGta pivots SKEL_Spine0..6 around spinePivotObj
    const float dClavObj[3] = {
        clavBindObj[0] - spinePivotObj[0],
        clavBindObj[1] - spinePivotObj[1],
        clavBindObj[2] - spinePivotObj[2],
    };
    float rotDClavObj[3];
    math::qrot(qAlignSpineGta, dClavObj, rotDClavObj);
    const float clavRelObj[3] = {
        (spinePivotObj[0] + rotDClavObj[0]) - hipMidObj[0],
        (spinePivotObj[1] + rotDClavObj[1]) - hipMidObj[1],
        (spinePivotObj[2] + rotDClavObj[2]) - hipMidObj[2],
    };
    float clavRelChar[3];
    math::qrot(qBasisInv, clavRelObj, clavRelChar);

    float vTgtChar[3] = {
        skyShldrRelHip[0] * normH - clavRelChar[0],
        skyShldrRelHip[1] * normH - clavRelChar[1],
        skyShldrRelHip[2] * normH - clavRelChar[2],
    };
    if (!math::vnorm(vTgtChar)) return false;

    const float idQ[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float qFull[4], qBl[4], tmp[4];
    math::shortestArcQuat(vRawChar, vTgtChar, qFull);
    qmath::slerp(idQ, qFull, std::clamp(blendW, 0.0f, 1.0f), qBl);
    math::qmul(qBasis, qBl, tmp);
    math::qmul(tmp, qBasisInv, outQ);
    qmath::normalize(outQ);
    return true;
}

// Fix #1 helper: build 0-bias height-matched spine lerp table for ContactRigCache
inline void buildContactSpineMap(const int8_t* chainNodes,
                                 const float* chainFracs,
                                 int chainCount,
                                 ContactSpineLerp outMap[4]) {
    if (!chainNodes || !chainFracs || chainCount < 2) {
        outMap[0] = { 3,  3, 0.0f};
        outMap[1] = { 6,  6, 0.0f};
        outMap[2] = { 9,  9, 0.0f};
        outMap[3] = {12, 12, 0.0f};
        return;
    }
    for (int si = 0; si < 4; ++si) {
        const float targetFrac = kSkySpineFracs[si];
        bool placed = false;
        for (int idx = 0; idx < chainCount - 1; ++idx) {
            const float z0 = chainFracs[idx];
            const float z1 = chainFracs[idx + 1];
            if (z1 >= targetFrac - 1e-6f) {
                const float denom = z1 - z0;
                const float alpha = (denom > 1e-6f)
                                        ? std::clamp((targetFrac - z0) / denom, 0.0f, 1.0f)
                                        : 0.0f;
                outMap[si] = {chainNodes[idx], chainNodes[idx + 1], alpha};
                placed = true;
                break;
            }
        }
        if (!placed) {
            outMap[si] = {chainNodes[chainCount - 1], chainNodes[chainCount - 1], 0.0f};
        }
    }
}

// Helper-bone expressions learned from the game's own poses (see _pose_rec/gen_rules.py).
namespace helper_rules {
#include "helper_rules.inc"
}

struct ActorPoseSlot {
    bool      active           = false;
    uintptr_t skelObj          = 0;
    int       posedSlots       = 0;
    int       totalBones       = 0;

    // Calibrated character basis, hip pivot & height scale
    float     qBasis[4]        = {0.0f, 0.0f, 0.0f, 1.0f};
    float     qBasisInv[4]     = {0.0f, 0.0f, 0.0f, 1.0f};
    float     gtaPelvisHeight  = 1.02f;
    float     hipToPelvChar[3] = {0.0f, 0.0f, 0.0f};
    float     hipToSole        = 0.96f;
    float     bindHeadHeight   = 1.6487f;
    float     bindMouthHeight  = 1.6340f;
    float     entityScale      = 1.0f;   // active GTA VI Body Size S_ent applied to CPed
    float     actorScale       = 1.0f;   // Skyrim SceneActorDef::scale (e.g. 1.03 M, 1.00 F)
    float     sceneScale       = 0.96f;  // shared isotropic scene scale
    float     alignScale       = 1.0f;

    // Root hierarchy (SKEL_Pelvis and SKEL_Spine_Root are siblings under SKEL_ROOT in GTA VI!)
    int16_t   rootBoneIdx        = -1;
    int16_t   rootSlot           = -1;
    float     rootBindT[3]       = {0.0f, 0.0f, 0.0f};
    float     rootBindRot[4]     = {0.0f, 0.0f, 0.0f, 1.0f};

    int16_t   spineRootBoneIdx       = -1;
    int16_t   spineRootSlot          = -1;
    float     spineRootBindT[3]      = {0.0f, 0.0f, 0.0f};
    float     spineRootBindRot[4]    = {0.0f, 0.0f, 0.0f, 1.0f};
    float     spineRootBindObjQ[4]   = {0.0f, 0.0f, 0.0f, 1.0f};
    float     spineRootParBindObjQ[4]= {0.0f, 0.0f, 0.0f, 1.0f};

    int16_t   pelvisBoneIdx      = -1;
    int16_t   pelvisSlot         = -1;
    float     pelvisBindT[3]     = {0.0f, 0.0f, 0.0f};

    // Watch_Root [534] is a direct child of SKEL_ROOT driven by pre-pose expressions;
    // re-attach it to left wrist after SkeletonUpdate so watches stay on the wrist!
    int16_t   watchRootBoneIdx   = -1;
    int16_t   watchRootSlot      = -1;
    int16_t   lWristSlot         = -1;

    // Forearm twist rig per side (0 = L, 1 = R): the pronation the retarget puts into SKEL_*_Forearm is moved to the
    // hand and spread over RB_*_Wrist01..03 / MH_*_Wrist, so the elbow (a hinge in GTA) no longer wrings like a sweet
    // wrapper. Positions of hand and fingers are unchanged: the twist axis runs through the hand joint.
    static constexpr int kMaxTwistRolls = 4;
    struct TwistRig {
        int16_t fArmSlot  = -1;
        int16_t handSlot  = -1;
        float   fArmDefQ[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        float   handDefQ[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        float   axis[3]     = {1.0f, 0.0f, 0.0f};  // forearm -> hand, forearm local
        int     rollCount   = 0;
        int16_t rollSlot[kMaxTwistRolls] = {};
        float   rollFrac[kMaxTwistRolls] = {};
        float   rollDefQ[kMaxTwistRolls][4] = {};
        float   rollDefT[kMaxTwistRolls][3] = {};
    };
    TwistRig  twist[2];

    // Mapped bone chain (sorted topologically parent-before-child)
    int             boneCount  = 0;
    MappedBoneEntry bones[kMaxMappedBones];

    // Facial bone slots & indices for additive expressions (+ crFrame writeback)
    int16_t   retargetJawBoneIdx   = -1;
    int16_t   retargetJawSlot      = -1;
    int16_t   jawBoneIdx           = -1;  // FB_Jaw (LOD0 jaw, additive oral opening boost on top of FaceEngine)
    int16_t   jawSlot              = -1;
    float     jawOpenAxisLocal[3]  = {1.0f, 0.0f, 0.0f};
    int16_t   lipUpperBoneIdx      = -1;  // FB_C_LipUpper (for oral penis-to-mouth aim)
    int16_t   lipLowerBoneIdx      = -1;  // FB_C_LipLower
    int16_t   headBoneIdx          = -1;  // SKEL_Head
    int16_t   lHandBoneIdx         = -1;  // SKEL_L_Hand (fallback for palm aim)
    int16_t   rHandBoneIdx         = -1;  // SKEL_R_Hand
    int16_t   lThumbBoneIdx        = -1;  // SKEL_L_Finger02 (thumb tip -> finger ring center)
    int16_t   rThumbBoneIdx        = -1;  // SKEL_R_Finger02
    int16_t   lIndexBoneIdx        = -1;  // SKEL_L_Finger12 (index mid phalanx)
    int16_t   rIndexBoneIdx        = -1;  // SKEL_R_Finger12
    int16_t   lMidFingerBoneIdx    = -1;  // SKEL_L_Finger22 (middle mid phalanx)
    int16_t   rMidFingerBoneIdx    = -1;  // SKEL_R_Finger22
    // Key body bones + skin radii for Auto Ground-Floor Lift (prevents bed/chair scenes from sinking into asphalt)
    static constexpr int kMaxFloorBones = 16;
    int16_t   floorBoneCount                 = 0;
    int16_t   floorBoneIdx[kMaxFloorBones]   = {};
    float     floorBoneRad[kMaxFloorBones]   = {};
    // Synchronous non-FB_Jaw lip bones (upper/lower/corners) for genuine wide oral lip parting
    static constexpr int kMaxOralLipBones = 24;
    int16_t   oralLipCount                        = 0;
    int16_t   oralLipBoneIdx[kMaxOralLipBones]    = {};
    int16_t   oralLipSlot[kMaxOralLipBones]       = {};
    float     oralLipDeltaT[kMaxOralLipBones][3]  = {};  // parent-local translation delta at oralJawExtra=1.0
    int16_t   lEyeBoneIdx          = -1;
    int16_t   lEyeSlot           = -1;
    int16_t   rEyeBoneIdx        = -1;
    int16_t   rEyeSlot           = -1;
    int16_t   lLidBoneIdx        = -1;
    int16_t   lLidUpperSlot      = -1;
    int16_t   rLidBoneIdx        = -1;
    int16_t   rLidUpperSlot      = -1;
    bool      lidIsRetarget      = false;  // FB_Retargeting_* uses local +Y up; fb_l_lid_upper uses +Z
    float     lLidBindT[3]       = {0.0f, 0.0f, 0.0f};
    float     rLidBindT[3]       = {0.0f, 0.0f, 0.0f};
    int16_t   lBrowBoneIdx       = -1;
    int16_t   lBrowSlot          = -1;
    int16_t   rBrowBoneIdx       = -1;
    int16_t   rBrowSlot          = -1;
    float     lBrowBindT[3]      = {0.0f, 0.0f, 0.0f};
    float     rBrowBindT[3]      = {0.0f, 0.0f, 0.0f};
    int16_t   tongueBoneIdx[3]   = {-1, -1, -1};
    int16_t   tongueSlot[3]      = {-1, -1, -1};
    float     tongueDefT[3][3]   = {
        {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f},
    };
    float     tongueDefQ[3][4]   = {
        {0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f},
    };

    // Active clip & crossfade source (raw pointers kept alive by ActivePoseState::keepAlive[])
    const OAnimClip* clip      = nullptr;
    const OAnimClip* prevClip  = nullptr;

    // Continuous playback clock (anchor-based so pose thread evaluates at full render FPS)
    double    anchorQpcSec     = 0.0;
    float     anchorClipTime   = 0.0f;
    float     prevClipTime     = 0.0f;
    double    fadeStartQpcSec  = 0.0;
    float     fadeDurationSec  = 0.0f;
    float     speed            = 1.0f;
    bool      looping          = true;
    bool      playing          = true;

    // Per-actor alignment offsets & entity-anchored root tracking (shared 1:1 world space across all actors)
    float     offsetX            = 0.0f;
    float     offsetY            = 0.0f;
    float     heightOffset       = 0.0f;
    bool      useEntityRootPos   = false;
    float     entityRootChar[3]  = {0.0f, 0.0f, 0.98f};  // static mean target pelvis in canonical char space (scaled + hip-pivot)

    // Scene-local offset & yaw relative to sceneOrigin/sceneRad (actor.offset + live Alignment Editor)
    float     sceneLocalOff[3]   = {0.0f, 0.0f, 0.0f};
    float     sceneLocalYawRad   = 0.0f;

    // Baked contacts of the active scene/speed (immortal data, see contact_tracks.h) and this actor's slot in it;
    // prev* belong to prevClip and fade out with it
    const contacts::Track* contactTrack     = nullptr;
    const contacts::Track* prevContactTrack = nullptr;
    int8_t                 sceneSlot        = -1;
    int8_t                 prevSceneSlot    = -1;

    FacialControlState facial{};
    PenisRig           penis{};
    ContactRigCache    contactRig{};
    // Hip frame used as the receiver side of the penetration aim
    int16_t   aimHipBoneIdx[2]    = {-1, -1};                  // SKEL_L_Thigh, SKEL_R_Thigh
    float     aimPelvBindToChar[4] = {0.0f, 0.0f, 0.0f, 1.0f}; // SKEL_Pelvis world rot * this = character axes in world

    // Soft-tissue & garment-morph bones (SEC_*, BM_*, MH_*, RB_*, GM_* — excluding penis/scrotum):
    //   - SEC_*/BM_*/MH_*/RB_* (isGarment=0): lock rot+trans to bind pose + EMA damp scale (tau=0.40s)
    //   - GM_* (isGarment=1): EMA damp runtime rot+trans+scale (tau=0.40s) to preserve sleeve/fit offsets!
    static constexpr int kMaxSoftBones = 600;
    int16_t   softBoneCount                    = 0;
    int16_t   softBoneSlot[kMaxSoftBones]      = {};
    int16_t   softBoneRule[kMaxSoftBones]      = {};
    int16_t   softBoneIdx[kMaxSoftBones]       = {};  // global bone index (frame map)  // index into helper_rules::kHelperRules, -1 = pin to bind
    int16_t   helperDrvSlot[helper_rules::kHelperDriverCount] = {};
    float     helperDrvDefQ[helper_rules::kHelperDriverCount][4] = {};
    uint8_t   softBoneIsGarment[kMaxSoftBones] = {};
    float     softBoneDefQ[kMaxSoftBones][4]   = {};
    float     softBoneDefT[kMaxSoftBones][3]   = {};
};
static_assert(std::is_trivially_destructible_v<ActorPoseSlot>,
              "ActorPoseSlot must be trivially destructible for in-place reset");

inline void computeTargetPelvChar(const ActorPoseSlot& a,
                                  const float rootPos[3],
                                  const float rootRotDelta[4],
                                  float out[3]) {
    const float S       = (a.entityScale > 0.25f) ? a.entityScale : 1.0f;
    const float worldSc = a.sceneScale * a.actorScale * a.alignScale;
    const float scaledHtp[3] = {
        a.hipToPelvChar[0] * S,
        a.hipToPelvChar[1] * S,
        a.hipToPelvChar[2] * S,
    };
    float pivChar[3];
    math::qrot(rootRotDelta, scaledHtp, pivChar);
    out[0] = rootPos[0] * worldSc + pivChar[0];
    out[1] = rootPos[1] * worldSc + pivChar[1];
    out[2] = rootPos[2] * worldSc + pivChar[2];
}

struct ActivePoseState {
    uint32_t      publishGen = 0;
    int           actorCount = 0;
    ActorPoseSlot actors[kMaxActors];
    // Retains ownership of all referenced OAnimClip objects for this buffer's lifetime
    std::shared_ptr<const OAnimClip> keepAlive[kMaxActors * 2];
};

inline ActivePoseState*              g_ring[3]    = {nullptr, nullptr, nullptr};
inline std::atomic<ActivePoseState*> g_liveState{nullptr};
inline std::atomic<uint32_t>         g_publishGen{0};
inline int                           g_nextRing   = 0;

inline ActivePoseState* acquireWriteBuffer() {
    if (!g_ring[0]) {
        for (int i = 0; i < 3; ++i) g_ring[i] = new ActivePoseState();
    }
    ActivePoseState* buf = g_ring[g_nextRing];
    g_nextRing = (g_nextRing + 1) % 3;
    return buf;
}

inline void publishState(ActivePoseState* buf) {
    buf->publishGen = g_publishGen.fetch_add(1u, std::memory_order_relaxed) + 1u;
    g_liveState.store(buf, std::memory_order_release);
}

inline void clearAllActors() {
    ActivePoseState* buf = acquireWriteBuffer();
    buf->actorCount = 0;
    for (int i = 0; i < kMaxActors; ++i) {
        buf->actors[i].active = false;
        buf->actors[i].skelObj = 0;
        buf->actors[i].clip = nullptr;
        buf->actors[i].prevClip = nullptr;
    }
    for (auto& sp : buf->keepAlive) sp.reset();
    publishState(buf);
}

// Evaluates current playback time of an ActorPoseSlot at QPC timestamp `nowSec`.
inline float evalActorClipTime(const ActorPoseSlot& a, double nowSec) {
    if (!a.clip) return 0.0f;
    const float dur = a.clip->duration();
    float t = a.anchorClipTime;
    if (a.playing) {
        t += static_cast<float>(nowSec - a.anchorQpcSec) * a.speed;
    }
    if (a.looping && dur > 1e-4f) {
        t = std::fmod(t, dur);
        if (t < 0.0f) t += dur;
    } else {
        t = std::clamp(t, 0.0f, dur);
    }
    return t;
}

// ============================================================================
//  Bone Mapping Builder (binds a Ped's live crSkeleton to an ActorPoseSlot)
// ============================================================================
struct DirectSlotMap {
    OAnimSlot   slot;
    const char* primary;
    const char* fallback;
};

static constexpr DirectSlotMap kDirectBoneMap[] = {
    {SLOT_PELVIS,     "skel_pelvis",     nullptr},
    {SLOT_HEAD,       "skel_head",       nullptr},

    {SLOT_L_CLAVICLE, "skel_l_clavicle", nullptr},
    {SLOT_L_UPPERARM, "skel_l_upperarm", nullptr},
    {SLOT_L_FOREARM,  "skel_l_forearm",  nullptr},
    {SLOT_L_HAND,     "skel_l_hand",     nullptr},

    {SLOT_R_CLAVICLE, "skel_r_clavicle", nullptr},
    {SLOT_R_UPPERARM, "skel_r_upperarm", nullptr},
    {SLOT_R_FOREARM,  "skel_r_forearm",  nullptr},
    {SLOT_R_HAND,     "skel_r_hand",     nullptr},

    {SLOT_L_THIGH,    "skel_l_thigh",    nullptr},
    {SLOT_L_CALF,     "skel_l_calf",     nullptr},
    {SLOT_L_FOOT,     "skel_l_foot",     nullptr},
    {SLOT_L_TOE0,     "skel_l_toe0",     "skel_l_toe"},

    {SLOT_R_THIGH,    "skel_r_thigh",    nullptr},
    {SLOT_R_CALF,     "skel_r_calf",     nullptr},
    {SLOT_R_FOOT,     "skel_r_foot",     nullptr},
    {SLOT_R_TOE0,     "skel_r_toe0",     "skel_r_toe"},

    // Left fingers (RAGE naming: finger00..02=thumb; finger10/20/30/40 are palm metacarpals —
    // leave them unmapped so they inherit SKEL_L_Hand rigidly, and map phalanges to *1..*3!)
    {SLOT_L_THUMB0,   "skel_l_finger00", "skel_l_thumb0"},
    {SLOT_L_THUMB1,   "skel_l_finger01", "skel_l_thumb1"},
    {SLOT_L_THUMB2,   "skel_l_finger02", "skel_l_thumb2"},
    {SLOT_L_INDEX0,   "skel_l_finger11", "skel_l_index0"},
    {SLOT_L_INDEX1,   "skel_l_finger12", "skel_l_index1"},
    {SLOT_L_INDEX2,   "skel_l_finger13", "skel_l_index2"},
    {SLOT_L_MIDDLE0,  "skel_l_finger21", "skel_l_middle0"},
    {SLOT_L_MIDDLE1,  "skel_l_finger22", "skel_l_middle1"},
    {SLOT_L_MIDDLE2,  "skel_l_finger23", "skel_l_middle2"},
    {SLOT_L_RING0,    "skel_l_finger31", "skel_l_ring0"},
    {SLOT_L_RING1,    "skel_l_finger32", "skel_l_ring1"},
    {SLOT_L_RING2,    "skel_l_finger33", "skel_l_ring2"},
    {SLOT_L_PINKY0,   "skel_l_finger41", "skel_l_pinky0"},
    {SLOT_L_PINKY1,   "skel_l_finger42", "skel_l_pinky1"},
    {SLOT_L_PINKY2,   "skel_l_finger43", "skel_l_pinky2"},

    // Right fingers
    {SLOT_R_THUMB0,   "skel_r_finger00", "skel_r_thumb0"},
    {SLOT_R_THUMB1,   "skel_r_finger01", "skel_r_thumb1"},
    {SLOT_R_THUMB2,   "skel_r_finger02", "skel_r_thumb2"},
    {SLOT_R_INDEX0,   "skel_r_finger11", "skel_r_index0"},
    {SLOT_R_INDEX1,   "skel_r_finger12", "skel_r_index1"},
    {SLOT_R_INDEX2,   "skel_r_finger13", "skel_r_index2"},
    {SLOT_R_MIDDLE0,  "skel_r_finger21", "skel_r_middle0"},
    {SLOT_R_MIDDLE1,  "skel_r_finger22", "skel_r_middle1"},
    {SLOT_R_MIDDLE2,  "skel_r_finger23", "skel_r_middle2"},
    {SLOT_R_RING0,    "skel_r_finger31", "skel_r_ring0"},
    {SLOT_R_RING1,    "skel_r_finger32", "skel_r_ring1"},
    {SLOT_R_RING2,    "skel_r_finger33", "skel_r_ring2"},
    {SLOT_R_PINKY0,   "skel_r_finger41", "skel_r_pinky0"},
    {SLOT_R_PINKY1,   "skel_r_finger42", "skel_r_pinky1"},
    {SLOT_R_PINKY2,   "skel_r_finger43", "skel_r_pinky2"},
};

// Tip chord of the erect shaft for this rig: the bones sit slightly off-axis, so the chord is not the commanded pitch.
inline void measureErectShaft(PenisRig& p) {
    if (!p.hasPenis) return;
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    auto chord = [&](float pitchDeg, float& outDeg, float& outLen) {
        float x = 0.0f, y = 0.0f, sx = 1.0f, sy = 1.0f;
        float ang = (90.0f + kErectBendFrac[0] * pitchDeg) * kDegToRad;
        for (int k = 1; k < PenisRig::kBoneCount; ++k) {
            if (p.slotIdx[k] < 0) continue;
            const float tx = p.defTrans[k][0] * kErectShaftLenMult * sx;
            const float ty = p.defTrans[k][1] * kErectShaftLenMult * sy;
            x += std::cos(ang) * tx - std::sin(ang) * ty;
            y += std::sin(ang) * tx + std::cos(ang) * ty;
            if (k < 4) ang += kErectBendFrac[k] * pitchDeg * kDegToRad;
            if (k == 1) { sx = kErectGirthScale[0]; sy = kErectGirthScale[1]; }
        }
        outDeg = std::atan2(y, x) / kDegToRad - 90.0f;
        outLen = std::sqrt(x * x + y * y);
    };
    float d0 = 0.0f, d1 = 0.0f, len = 0.0f;
    chord(-45.0f, d0, len);
    chord(+45.0f, d1, len);
    const float slope = (d1 - d0) / 90.0f;
    if (!std::isfinite(d0 + d1 + len) || len < 0.05f || slope < 0.5f || slope > 1.5f) return;  // shaftLen 0 = no aim
    p.shaftLen       = len;
    p.chordSlope     = slope;
    p.chordOffsetDeg = 0.5f * (d0 + d1);
}

inline bool bindActorSkeletonFromBones(const SkelView& sv,
                                       const std::vector<BoneInfo>& allBones,
                                       bool isMale,
                                       ActorPoseSlot& outSlot,
                                       CalibratedBasis* outBasis = nullptr,
                                       LiveSurfCache* outLiveSurf = nullptr,
                                       const bodysurf::MorphScales* initMorphOverride = nullptr) {
    new (&outSlot) ActorPoseSlot();  // In-place reset avoids 8.5 KB temporary on script fiber stack
    if (outLiveSurf) *outLiveSurf = LiveSurfCache{};
    if (allBones.empty()) return false;

    const CalibratedBasis basis = calibrateCharacterBasis(sv, allBones);
    if (outBasis) *outBasis = basis;

    outSlot.skelObj         = sv.obj;
    outSlot.posedSlots      = sv.n;
    outSlot.totalBones      = static_cast<int>(sv.totalBones);
    outSlot.gtaPelvisHeight = basis.gtaPelvisHeight;
    outSlot.hipToSole       = basis.hipToSole;
    outSlot.bindHeadHeight  = basis.bindHeadHeight;
    outSlot.bindMouthHeight = basis.bindMouthHeight;
    outSlot.sceneScale      = basis.sceneScale;
    outSlot.alignScale      = basis.alignScale;
    std::memcpy(outSlot.hipToPelvChar, basis.hipToPelvChar, 12);
    std::memcpy(outSlot.qBasis, basis.qBasis, 16);
    std::memcpy(outSlot.qBasisInv, basis.qBasisInv, 16);

    auto findBone = [&](const char* primary, const char* fallback = nullptr) -> int {
        auto lookup = [&](const char* nm) -> int {
            if (!nm) return -1;
            if (sv.obj != 0) {
                const int ix = boneIndexByName(sv.obj, nm);
                if (ix >= 0 && ix < static_cast<int>(allBones.size())) return ix;
            }
            const uint32_t h = joaat(nm);
            for (const BoneInfo& b : allBones) {
                if (b.nameJoaat == h) return b.globalIndex;
            }
            return -1;
        };
        int ix = lookup(primary);
        if (ix >= 0) return ix;
        return lookup(fallback);
    };

    // Capture SKEL_ROOT & SKEL_Spine_Root (siblings of SKEL_Pelvis under SKEL_ROOT)
    if (const int iRoot = findBone("skel_root"); iRoot >= 0) {
        outSlot.rootBoneIdx = static_cast<int16_t>(iRoot);
        outSlot.rootSlot    = static_cast<int16_t>(allBones[iRoot].slotIndex);
        std::memcpy(outSlot.rootBindT, allBones[iRoot].defTrans, 12);
        std::memcpy(outSlot.rootBindRot, allBones[iRoot].defRot, 16);
    }
    if (const int iSpRoot = findBone("skel_spine_root"); iSpRoot >= 0) {
        outSlot.spineRootBoneIdx = static_cast<int16_t>(iSpRoot);
        outSlot.spineRootSlot    = static_cast<int16_t>(allBones[iSpRoot].slotIndex);
        std::memcpy(outSlot.spineRootBindT, allBones[iSpRoot].defTrans, 12);
        std::memcpy(outSlot.spineRootBindRot, allBones[iSpRoot].defRot, 16);
        std::memcpy(outSlot.spineRootBindObjQ, allBones[iSpRoot].bindObjRot, 16);
        const int spPar = allBones[iSpRoot].parentIndex;
        if (spPar >= 0 && spPar < static_cast<int>(allBones.size())) {
            std::memcpy(outSlot.spineRootParBindObjQ, allBones[spPar].bindObjRot, 16);
        }
    }

    // Compute per-limb rest-pose alignment quaternions in GTA object space so GTA VI's wide 49° A-pose
    // arms match Skyrim's natural ~12° hanging-arm canonical bind pose (eliminates ~40° arm/shoulder offset).
    auto computeLimbAlignGta = [&](const char* parentName, const char* childName,
                                   float skyX, float skyY, float skyZ, float outQ[4]) {
        outQ[0] = 0.0f; outQ[1] = 0.0f; outQ[2] = 0.0f; outQ[3] = 1.0f;
        const int ip = findBone(parentName);
        const int ic = findBone(childName);
        if (ip < 0 || ic < 0) return;
        float vGta[3] = {
            allBones[ic].bindObjPos[0] - allBones[ip].bindObjPos[0],
            allBones[ic].bindObjPos[1] - allBones[ip].bindObjPos[1],
            allBones[ic].bindObjPos[2] - allBones[ip].bindObjPos[2],
        };
        if (!math::vnorm(vGta)) return;
        float vCan[3];
        math::qrot(basis.qBasisInv, vGta, vCan);
        const float vSky[3] = {skyX, skyY, skyZ};
        float qAlignChar[4], tmp[4];
        math::shortestArcQuat(vCan, vSky, qAlignChar);
        math::qmul(basis.qBasis, qAlignChar, tmp);
        math::qmul(tmp, basis.qBasisInv, outQ);
        qmath::normalize(outQ);
    };

    // 2-vector basis alignment for UpperArm, Forearm, and Hand (eliminates elbow/palm roll & wrist bend error)
    const float idQ[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    auto computeTwoVecAlignGta = [&](const char* fwdFrom, const char* fwdTo,
                                     const char* sideFrom, const char* sideTo,
                                     const float skyFwd[3], const float skySide[3],
                                     float outQ[4]) -> bool {
        outQ[0] = 0.0f; outQ[1] = 0.0f; outQ[2] = 0.0f; outQ[3] = 1.0f;
        const int iFF = findBone(fwdFrom);
        const int iFT = findBone(fwdTo);
        if (iFF < 0 || iFT < 0) return false;
        float vFwdGta[3] = {
            allBones[iFT].bindObjPos[0] - allBones[iFF].bindObjPos[0],
            allBones[iFT].bindObjPos[1] - allBones[iFF].bindObjPos[1],
            allBones[iFT].bindObjPos[2] - allBones[iFF].bindObjPos[2],
        };
        if (!math::vnorm(vFwdGta)) return false;
        float vFwdCan[3];
        math::qrot(basis.qBasisInv, vFwdGta, vFwdCan);

        float qAlignChar[4];
        bool usedTwoVec = false;
        const int iSF = findBone(sideFrom);
        const int iST = findBone(sideTo);
        if (iSF >= 0 && iST >= 0) {
            float vSideGta[3] = {
                allBones[iST].bindObjPos[0] - allBones[iSF].bindObjPos[0],
                allBones[iST].bindObjPos[1] - allBones[iSF].bindObjPos[1],
                allBones[iST].bindObjPos[2] - allBones[iSF].bindObjPos[2],
            };
            if (math::vnorm(vSideGta)) {
                float vSideCan[3];
                math::qrot(basis.qBasisInv, vSideGta, vSideCan);
                math::twoVecAlignQuat(vFwdCan, vSideCan, skyFwd, skySide, qAlignChar);
                usedTwoVec = true;
            }
        }
        if (!usedTwoVec) {
            math::shortestArcQuat(vFwdCan, skyFwd, qAlignChar);
        }
        float tmp[4];
        math::qmul(basis.qBasis, qAlignChar, tmp);
        math::qmul(tmp, basis.qBasisInv, outQ);
        qmath::normalize(outQ);
        return true;
    };

    // Canonical Skyrim bind directions (OStim1PStandingM_0.hkx frame 0)
    const float skyLUArm[3]  = {-0.205190f, -0.117731f, -0.971615f};
    const float skyRUArm[3]  = {+0.205190f, -0.117731f, -0.971615f};
    const float skyLFArm[3]  = {-0.226125f, +0.455965f, -0.860792f};
    const float skyRFArm[3]  = {+0.226125f, +0.455965f, -0.860792f};
    const float skyLHand[3]  = {-0.131281f, +0.258857f, -0.956953f};
    const float skyRHand[3]  = {+0.131281f, +0.258857f, -0.956953f};
    const float skyLPalmS[3] = {+0.233422f, +0.972265f, +0.014668f};  // L_F40 -> L_F10
    const float skyRPalmS[3] = {-0.233422f, +0.972265f, +0.014668f};  // R_F40 -> R_F10

    float qAlignLUArm[4], qAlignRUArm[4], qAlignLFArm[4], qAlignRFArm[4];
    computeTwoVecAlignGta("skel_l_upperarm", "skel_l_forearm", "skel_l_forearm",  "skel_l_hand",     skyLUArm, skyLFArm,  qAlignLUArm);
    computeTwoVecAlignGta("skel_r_upperarm", "skel_r_forearm", "skel_r_forearm",  "skel_r_hand",     skyRUArm, skyRFArm,  qAlignRUArm);
    computeTwoVecAlignGta("skel_l_forearm",  "skel_l_hand",    "skel_l_finger41", "skel_l_finger11", skyLFArm, skyLPalmS, qAlignLFArm);
    computeTwoVecAlignGta("skel_r_forearm",  "skel_r_hand",    "skel_r_finger41", "skel_r_finger11", skyRFArm, skyRPalmS, qAlignRFArm);

    float qAlignLHand[4], qAlignRHand[4];
    if (!computeTwoVecAlignGta("skel_l_hand", "skel_l_finger21", "skel_l_finger41", "skel_l_finger11", skyLHand, skyLPalmS, qAlignLHand)) {
        std::memcpy(qAlignLHand, qAlignLFArm, 16);
    }
    if (!computeTwoVecAlignGta("skel_r_hand", "skel_r_finger21", "skel_r_finger41", "skel_r_finger11", skyRHand, skyRPalmS, qAlignRHand)) {
        std::memcpy(qAlignRHand, qAlignRFArm, 16);
    }

    // 0.50x spine bind-posture alignment (applied ONLY to SKEL_Spine0..6 so Pelvis stays 0.00cm exact
    // while upper torso/head match Skyrim's natural backward thoracic curvature)
    float qAlignSpineGta[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    int iSpNeck = findBone("skel_neck2");
    if (iSpNeck < 0) iSpNeck = findBone("skel_neck1");
    if (iSpNeck < 0) iSpNeck = findBone("skel_neck0");
    if (iSpNeck < 0) iSpNeck = findBone("skel_head");
    const int iSpLThigh = findBone("skel_l_thigh");
    const int iSpRThigh = findBone("skel_r_thigh");
    float hipMidObj[3]  = {0.0f, 0.0f, 0.0f};
    float hipMidChar[3] = {0.0f, 0.0f, 0.0f};
    float neckCharZ     = 0.0f;
    bool  hasHipMid     = false;
    bool  hasHipNeck    = false;
    if (iSpLThigh >= 0 && iSpRThigh >= 0) {
        hipMidObj[0] = 0.5f * (allBones[iSpLThigh].bindObjPos[0] + allBones[iSpRThigh].bindObjPos[0]);
        hipMidObj[1] = 0.5f * (allBones[iSpLThigh].bindObjPos[1] + allBones[iSpRThigh].bindObjPos[1]);
        hipMidObj[2] = 0.5f * (allBones[iSpLThigh].bindObjPos[2] + allBones[iSpRThigh].bindObjPos[2]);
        math::qrot(basis.qBasisInv, hipMidObj, hipMidChar);
        hasHipMid = true;
    } else if (const int iSpPelv = findBone("skel_pelvis"); iSpPelv >= 0) {
        std::memcpy(hipMidObj, allBones[iSpPelv].bindObjPos, 12);
        math::qrot(basis.qBasisInv, hipMidObj, hipMidChar);
        hasHipMid = true;
    }
    if (iSpNeck >= 0 && hasHipMid) {
        float neckChar[3];
        math::qrot(basis.qBasisInv, allBones[iSpNeck].bindObjPos, neckChar);
        neckCharZ  = neckChar[2];
        hasHipNeck = true;

        float gtaHipToNeckObj[3] = {
            allBones[iSpNeck].bindObjPos[0] - hipMidObj[0],
            allBones[iSpNeck].bindObjPos[1] - hipMidObj[1],
            allBones[iSpNeck].bindObjPos[2] - hipMidObj[2],
        };
        if (math::vnorm(gtaHipToNeckObj)) {
            float gtaHipToNeckChar[3];
            math::qrot(basis.qBasisInv, gtaHipToNeckObj, gtaHipToNeckChar);
            const float skyHipToNeckChar[3] = {-0.001029f, -0.131032f, +0.991378f};
            float qSpineRaw[4], qSpineHalf[4], tmp[4];
            math::shortestArcQuat(gtaHipToNeckChar, skyHipToNeckChar, qSpineRaw);
            qmath::slerp(idQ, qSpineRaw, 0.50f, qSpineHalf);
            math::qmul(basis.qBasis, qSpineHalf, tmp);
            math::qmul(tmp, basis.qBasisInv, qAlignSpineGta);
            qmath::normalize(qAlignSpineGta);
        }
    }

    // Collect GTA VI spine bones early so Fix #3 can pivot around SKEL_Spine0 bind pos
    static const char* const kSpineNames[7] = {
        "skel_spine0", "skel_spine1", "skel_spine2", "skel_spine3",
        "skel_spine4", "skel_spine5", "skel_spine6",
    };
    std::vector<int> spineBones;
    for (const char* nm : kSpineNames) {
        const int bi = findBone(nm);
        if (bi >= 0) spineBones.push_back(bi);
    }

    // Fix #3: Target-shoulder clavicle alignment (post-spine, scale-invariant for both M & F peds!)
    float qAlignLClav[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float qAlignRClav[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    {
        constexpr float kSkyHipH   = 0.981864f;
        constexpr float kSkyMouthH = 1.6641f;
        const float normH = std::clamp(
            0.5f * (basis.hipToSole / kSkyHipH + basis.bindMouthHeight / kSkyMouthH),
            0.75f, 1.25f);
        const float* spinePivotObj = (!spineBones.empty()) ? allBones[spineBones[0]].bindObjPos : hipMidObj;
        const int iLClav = findBone("skel_l_clavicle");
        const int iLUArm = findBone("skel_l_upperarm");
        const int iRClav = findBone("skel_r_clavicle");
        const int iRUArm = findBone("skel_r_upperarm");

        bool okL = false, okR = false;
        if (hasHipMid && iLClav >= 0 && iLUArm >= 0) {
            okL = computeTargetClavicleAlignGta(basis.qBasis, basis.qBasisInv, qAlignSpineGta,
                                                spinePivotObj, hipMidObj,
                                                allBones[iLClav].bindObjPos, allBones[iLUArm].bindObjPos,
                                                kSkyLShldrRelHip, normH, kClavTargetBlendW, qAlignLClav);
        }
        if (hasHipMid && iRClav >= 0 && iRUArm >= 0) {
            okR = computeTargetClavicleAlignGta(basis.qBasis, basis.qBasisInv, qAlignSpineGta,
                                                spinePivotObj, hipMidObj,
                                                allBones[iRClav].bindObjPos, allBones[iRUArm].bindObjPos,
                                                kSkyRShldrRelHip, normH, kClavTargetBlendW, qAlignRClav);
        }
        if (!okL) computeLimbAlignGta("skel_l_clavicle", "skel_l_upperarm", -0.803f, -0.540f, -0.252f, qAlignLClav);
        if (!okR) computeLimbAlignGta("skel_r_clavicle", "skel_r_upperarm",  0.803f, -0.540f, -0.252f, qAlignRClav);
    }

    auto depthOf = [&](int boneIdx) -> int16_t {
        int d = 0;
        int cur = boneIdx;
        while (cur >= 0 && cur < static_cast<int>(allBones.size()) && d < 64) {
            const int p = allBones[cur].parentIndex;
            if (p < 0 || p == cur) break;
            cur = p;
            ++d;
        }
        return static_cast<int16_t>(d);
    };

    std::vector<MappedBoneEntry> mapped;
    mapped.reserve(kMaxMappedBones);

    auto addMapped = [&](int boneIdx, uint8_t slotA, uint8_t slotB, float blendT, bool isSpineBone = false) {
        if (boneIdx < 0 || boneIdx >= static_cast<int>(allBones.size())) return;
        const BoneInfo& b = allBones[boneIdx];
        if (b.slotIndex < 0 || b.slotIndex >= sv.n) return;
        for (const auto& existing : mapped) {
            if (existing.boneIdx == boneIdx) return;
        }
        MappedBoneEntry e{};
        e.boneIdx       = static_cast<int16_t>(boneIdx);
        e.slotIdx       = static_cast<int16_t>(b.slotIndex);
        e.parentBoneIdx = static_cast<int16_t>(b.parentIndex);
        e.parentSlotIdx = (b.parentIndex >= 0 && b.parentIndex < static_cast<int>(allBones.size()))
                              ? static_cast<int16_t>(allBones[b.parentIndex].slotIndex)
                              : static_cast<int16_t>(-1);
        e.depth         = depthOf(boneIdx);
        e.oanimSlotA    = slotA;
        e.oanimSlotB    = slotB;
        e.blendT        = blendT;

        // Apply rest-pose clavicle/arm/hand/spine alignment into effective qBindObj
        const float* qRestAlign = nullptr;
        if (isSpineBone) {
            qRestAlign = qAlignSpineGta;
        } else if (slotA == slotB) {
            if (slotA == SLOT_L_CLAVICLE) {
                qRestAlign = qAlignLClav;
            } else if (slotA == SLOT_R_CLAVICLE) {
                qRestAlign = qAlignRClav;
            } else if (slotA == SLOT_L_UPPERARM) {
                qRestAlign = qAlignLUArm;
            } else if (slotA == SLOT_R_UPPERARM) {
                qRestAlign = qAlignRUArm;
            } else if (slotA == SLOT_L_FOREARM) {
                qRestAlign = qAlignLFArm;
            } else if (slotA == SLOT_R_FOREARM) {
                qRestAlign = qAlignRFArm;
            } else if (slotA == SLOT_L_HAND || (slotA >= SLOT_L_THUMB0 && slotA <= SLOT_L_PINKY2)) {
                qRestAlign = qAlignLHand;
            } else if (slotA == SLOT_R_HAND || (slotA >= SLOT_R_THUMB0 && slotA <= SLOT_R_PINKY2)) {
                qRestAlign = qAlignRHand;
            }
        }
        if (qRestAlign) {
            math::qmul(qRestAlign, b.bindObjRot, e.qBindObj);
            qmath::normalize(e.qBindObj);
        } else {
            std::memcpy(e.qBindObj, b.bindObjRot, 16);
        }

        if (b.parentIndex >= 0 && b.parentIndex < static_cast<int>(allBones.size())) {
            std::memcpy(e.qParentBindObj, allBones[b.parentIndex].bindObjRot, 16);
        }
        mapped.push_back(e);
    };

    // 1. Direct 1:1 bone mappings
    for (const DirectSlotMap& m : kDirectBoneMap) {
        const int bi = findBone(m.primary, m.fallback);
        if (bi >= 0) {
            addMapped(bi, static_cast<uint8_t>(m.slot), static_cast<uint8_t>(m.slot), 0.0f);
            if (m.slot == SLOT_PELVIS) {
                outSlot.pelvisBoneIdx = static_cast<int16_t>(bi);
                outSlot.pelvisSlot    = static_cast<int16_t>(allBones[bi].slotIndex);
                std::memcpy(outSlot.pelvisBindT, allBones[bi].defTrans, 12);
            }
        }
    }

    // 2. Fix #2: Height-proportional spine distribution across GTA VI skel_spine0..skel_spine6
    const size_t nSpine = spineBones.size();
    for (size_t i = 0; i < nSpine; ++i) {
        const int bi = spineBones[i];
        float boneChar[3] = {0.0f, 0.0f, 0.0f};
        math::qrot(basis.qBasisInv, allBones[bi].bindObjPos, boneChar);
        uint8_t sA = static_cast<uint8_t>(SLOT_SPINE0);
        uint8_t sB = static_cast<uint8_t>(SLOT_SPINE0);
        float   bt = 0.0f;
        const float useNeckZ = hasHipNeck ? neckCharZ : hipMidChar[2];  // triggers index-blend fallback if !hasHipNeck
        computeSpineHeightBlend(boneChar[2], hipMidChar[2], useNeckZ, i, nSpine, sA, sB, bt);
        addMapped(bi, sA, sB, bt, true);
    }

    // 3. Smooth neck distribution across GTA VI skel_neck0..skel_neck2
    static const char* const kNeckNames[3] = {"skel_neck0", "skel_neck1", "skel_neck2"};
    std::vector<int> neckBones;
    for (const char* nm : kNeckNames) {
        const int bi = findBone(nm);
        if (bi >= 0) neckBones.push_back(bi);
    }
    const size_t nNeck = neckBones.size();
    for (size_t i = 0; i < nNeck; ++i) {
        const float v = static_cast<float>(i + 1) / static_cast<float>(nNeck);
        addMapped(neckBones[i], SLOT_SPINE2, SLOT_NECK, v);
    }

    // Sort topologically (parent before child) by hierarchy depth, then bone index
    std::sort(mapped.begin(), mapped.end(), [](const MappedBoneEntry& a, const MappedBoneEntry& b) {
        if (a.depth != b.depth) return a.depth < b.depth;
        return a.boneIdx < b.boneIdx;
    });

    const int capped = std::min<int>(static_cast<int>(mapped.size()), kMaxMappedBones);
    outSlot.boneCount = capped;
    for (int i = 0; i < capped; ++i) {
        outSlot.bones[i] = mapped[i];
        outSlot.bones[i].mappedAncestorEntry = -1;
        outSlot.bones[i].qRelFromAncestorBind[0] = 0.0f;
        outSlot.bones[i].qRelFromAncestorBind[1] = 0.0f;
        outSlot.bones[i].qRelFromAncestorBind[2] = 0.0f;
        outSlot.bones[i].qRelFromAncestorBind[3] = 1.0f;

        // Walk up hierarchy to find NEAREST mapped ancestor (handles unmapped intermediates
        // like BM_pelvis -> BM_L/R_Butt and BM_Spine4 -> MH_RibMid -> BM_L_Breast -> SEC_L_Full_Breast).
        int cur = outSlot.bones[i].parentBoneIdx;
        int steps = 0;
        while (cur >= 0 && cur < static_cast<int>(allBones.size()) && steps < 32) {
            int foundEntry = -1;
            for (int j = 0; j < i; ++j) {
                if (outSlot.bones[j].boneIdx == cur) {
                    foundEntry = j;
                    break;
                }
            }
            if (foundEntry >= 0) {
                outSlot.bones[i].mappedAncestorEntry = static_cast<int16_t>(foundEntry);
                const int parIdx = outSlot.bones[i].parentBoneIdx;
                if (parIdx != cur && parIdx >= 0 && parIdx < static_cast<int>(allBones.size())) {
                    // qRelFromAncestorBind = inv(ancestor.bindObjRot) * parent.bindObjRot
                    float qAncInv[4];
                    math::qconj(allBones[cur].bindObjRot, qAncInv);
                    math::qmul(qAncInv, allBones[parIdx].bindObjRot, outSlot.bones[i].qRelFromAncestorBind);
                    qmath::normalize(outSlot.bones[i].qRelFromAncestorBind);
                }
                break;
            }
            const int next = allBones[cur].parentIndex;
            if (next < 0 || next == cur) break;
            cur = next;
            ++steps;
        }
    }

    // 3b. Populate fixed 30-node topological ContactRigCache for zero-heap 2-Actor Contact IK
    {
        struct ContactNodeSpec {
            const char* primary;
            const char* fallback;
            bool        isSpineRoot;
            bool        isPelvis;
        };
        static constexpr ContactNodeSpec kContactSpecs[kContactNodeCount] = {
            {"skel_root",       nullptr,      false, false}, // 0
            {"skel_spine_root", nullptr,      true,  false}, // 1
            {"skel_pelvis",     nullptr,      false, true }, // 2
            {"skel_spine0",     nullptr,      false, false}, // 3
            {"skel_spine1",     nullptr,      false, false}, // 4
            {"skel_spine2",     nullptr,      false, false}, // 5
            {"skel_spine3",     nullptr,      false, false}, // 6
            {"skel_spine4",     nullptr,      false, false}, // 7
            {"skel_spine5",     nullptr,      false, false}, // 8
            {"skel_spine6",     nullptr,      false, false}, // 9
            {"skel_neck0",      nullptr,      false, false}, // 10
            {"skel_neck1",      nullptr,      false, false}, // 11
            {"skel_neck2",      nullptr,      false, false}, // 12
            {"skel_head",       nullptr,      false, false}, // 13
            {"skel_l_clavicle", nullptr,      false, false}, // 14
            {"skel_l_upperarm", nullptr,      false, false}, // 15
            {"skel_l_forearm",  nullptr,      false, false}, // 16
            {"skel_l_hand",     nullptr,      false, false}, // 17
            {"skel_r_clavicle", nullptr,      false, false}, // 18
            {"skel_r_upperarm", nullptr,      false, false}, // 19
            {"skel_r_forearm",  nullptr,      false, false}, // 20
            {"skel_r_hand",     nullptr,      false, false}, // 21
            {"skel_l_thigh",    nullptr,      false, false}, // 22
            {"skel_l_calf",     nullptr,      false, false}, // 23
            {"skel_l_foot",     nullptr,      false, false}, // 24
            {"skel_l_toe0",     "skel_l_toe", false, false}, // 25
            {"skel_r_thigh",    nullptr,      false, false}, // 26
            {"skel_r_calf",     nullptr,      false, false}, // 27
            {"skel_r_foot",     nullptr,      false, false}, // 28
            {"skel_r_toe0",     "skel_r_toe", false, false}, // 29
        };
        static constexpr int8_t kDefaultPar[kContactNodeCount] = {
            -1,  0,  0,  1,  3,  4,  5,  6,  7,  8,
             9, 10, 11, 12,  9, 14, 15, 16,  9, 18,
            19, 20,  2, 22, 23, 24,  2, 26, 27, 28,
        };

        ContactRigCache& rig = outSlot.contactRig;
        rig = ContactRigCache{};
        int nodeBoneIdx[kContactNodeCount];
        for (int k = 0; k < kContactNodeCount; ++k) nodeBoneIdx[k] = -1;

        for (int k = 0; k < kContactNodeCount; ++k) {
            ContactNode& cn = rig.nodes[k];
            cn.parNode     = kDefaultPar[k];
            cn.isSpineRoot = kContactSpecs[k].isSpineRoot;
            cn.isPelvis    = kContactSpecs[k].isPelvis;

            const int bi = findBone(kContactSpecs[k].primary, kContactSpecs[k].fallback);
            nodeBoneIdx[k] = bi;
            if (bi < 0 || bi >= static_cast<int>(allBones.size())) continue;

            cn.validBone = true;
            const BoneInfo& b = allBones[bi];

            if (k > 0) {
                int resolvedPar = -1;
                int cur = b.parentIndex;
                int steps = 0;
                while (cur >= 0 && cur < static_cast<int>(allBones.size()) && steps < 32) {
                    for (int j = k - 1; j >= 0; --j) {
                        if (nodeBoneIdx[j] == cur) {
                            resolvedPar = j;
                            break;
                        }
                    }
                    if (resolvedPar >= 0) break;
                    const int nxt = allBones[cur].parentIndex;
                    if (nxt < 0 || nxt == cur) break;
                    cur = nxt;
                    ++steps;
                }
                if (resolvedPar >= 0) {
                    cn.parNode = static_cast<int8_t>(resolvedPar);
                    const int pbi = nodeBoneIdx[resolvedPar];
                    if (pbi == b.parentIndex) {
                        std::memcpy(cn.defT, b.defTrans, 12);
                    } else {
                        const float dObj[3] = {
                            b.bindObjPos[0] - allBones[pbi].bindObjPos[0],
                            b.bindObjPos[1] - allBones[pbi].bindObjPos[1],
                            b.bindObjPos[2] - allBones[pbi].bindObjPos[2],
                        };
                        float qParInv[4];
                        math::qconj(allBones[pbi].bindObjRot, qParInv);
                        math::qrot(qParInv, dObj, cn.defT);
                    }
                } else {
                    std::memcpy(cn.defT, b.defTrans, 12);
                }
            } else {
                std::memcpy(cn.defT, b.defTrans, 12);
            }

            bool foundMapped = false;
            for (int m = 0; m < outSlot.boneCount; ++m) {
                if (outSlot.bones[m].boneIdx == bi) {
                    cn.slotA  = outSlot.bones[m].oanimSlotA;
                    cn.slotB  = outSlot.bones[m].oanimSlotB;
                    cn.blendT = outSlot.bones[m].blendT;
                    std::memcpy(cn.qEffBindObj, outSlot.bones[m].qBindObj, 16);
                    foundMapped = true;
                    break;
                }
            }
            if (!foundMapped) {
                std::memcpy(cn.qEffBindObj, b.bindObjRot, 16);
                cn.slotA  = cn.isSpineRoot ? static_cast<uint8_t>(SLOT_PELVIS) : static_cast<uint8_t>(0);
                cn.slotB  = cn.slotA;
                cn.blendT = 0.0f;
            }
        }

        // Palm center offset in SKEL_L/R_Hand bind local space (average of finger11..41 across rigid metacarpals)
        auto computePalmDefT = [&](int handBi, const char* const fNames[4], float outDefT[3]) {
            outDefT[0] = 0.0f; outDefT[1] = 0.0f; outDefT[2] = 0.0f;
            if (handBi < 0 || handBi >= static_cast<int>(allBones.size())) return;
            float sumObj[3] = {0.0f, 0.0f, 0.0f};
            int cnt = 0;
            for (int fi = 0; fi < 4; ++fi) {
                const int fbi = findBone(fNames[fi]);
                if (fbi >= 0 && fbi < static_cast<int>(allBones.size())) {
                    sumObj[0] += allBones[fbi].bindObjPos[0] - allBones[handBi].bindObjPos[0];
                    sumObj[1] += allBones[fbi].bindObjPos[1] - allBones[handBi].bindObjPos[1];
                    sumObj[2] += allBones[fbi].bindObjPos[2] - allBones[handBi].bindObjPos[2];
                    ++cnt;
                }
            }
            if (cnt > 0) {
                const float inv = 1.0f / static_cast<float>(cnt);
                const float avgObj[3] = {sumObj[0] * inv, sumObj[1] * inv, sumObj[2] * inv};
                float qHandInv[4];
                math::qconj(allBones[handBi].bindObjRot, qHandInv);
                math::qrot(qHandInv, avgObj, outDefT);
            }
        };
        static const char* const kLFingers[4] = {
            "skel_l_finger11", "skel_l_finger21", "skel_l_finger31", "skel_l_finger41",
        };
        static const char* const kRFingers[4] = {
            "skel_r_finger11", "skel_r_finger21", "skel_r_finger31", "skel_r_finger41",
        };
        computePalmDefT(nodeBoneIdx[17], kLFingers, rig.lPalmDefT);
        computePalmDefT(nodeBoneIdx[21], kRFingers, rig.rPalmDefT);

        selftouch::buildRig(
            [&](const char* name, float out[3]) {
                const int bi = findBone(name);
                if (bi < 0 || bi >= static_cast<int>(allBones.size())) return false;
                math::qrot(basis.qBasisInv, allBones[bi].bindObjPos, out);
                return true;
            },
            [&](int side, const float v[3], float out[3]) {  // char -> object, hand rest alignment, back to char
                float o[3], al[3];
                math::qrot(basis.qBasis, v, o);
                math::qrot(side == 0 ? qAlignLHand : qAlignRHand, o, al);
                math::qrot(basis.qBasisInv, al, out);
            },
            rig.touch);

        auto boneDist = [&](int biA, int biB) -> float {
            if (biA < 0 || biB < 0 ||
                biA >= static_cast<int>(allBones.size()) || biB >= static_cast<int>(allBones.size())) {
                return 0.0f;
            }
            const float d[3] = {
                allBones[biB].bindObjPos[0] - allBones[biA].bindObjPos[0],
                allBones[biB].bindObjPos[1] - allBones[biA].bindObjPos[1],
                allBones[biB].bindObjPos[2] - allBones[biA].bindObjPos[2],
            };
            return math::vlen(d);
        };
        rig.armLenL[0]      = boneDist(nodeBoneIdx[15], nodeBoneIdx[16]);
        rig.armLenL[1]      = boneDist(nodeBoneIdx[16], nodeBoneIdx[17]);
        rig.armLenR[0]      = boneDist(nodeBoneIdx[19], nodeBoneIdx[20]);
        rig.armLenR[1]      = boneDist(nodeBoneIdx[20], nodeBoneIdx[21]);
        rig.headCrownOffset = 0.14f * (basis.gtaPelvisHeight / 1.056f);

        // Fix #1: Precompute 0-bias height-matched spine lerp table along [HipMid(-1), Spine0(3)..Neck2(12)]
        {
            const float torsoH = hasHipNeck ? (neckCharZ - hipMidChar[2]) : 0.0f;
            if (hasHipNeck && std::isfinite(torsoH) && torsoH > 0.05f) {
                int8_t chainNodes[12];
                float  chainFracs[12];
                int    chainCount = 0;
                chainNodes[chainCount] = -1;
                chainFracs[chainCount] = 0.0f;
                ++chainCount;
                for (int cnIdx = 3; cnIdx <= 12; ++cnIdx) {
                    const int bi = nodeBoneIdx[cnIdx];
                    if (!rig.nodes[cnIdx].validBone || bi < 0 || bi >= static_cast<int>(allBones.size())) continue;
                    float pC[3];
                    math::qrot(basis.qBasisInv, allBones[bi].bindObjPos, pC);
                    chainNodes[chainCount] = static_cast<int8_t>(cnIdx);
                    chainFracs[chainCount] = (pC[2] - hipMidChar[2]) / torsoH;
                    ++chainCount;
                }
                buildContactSpineMap(chainNodes, chainFracs, chainCount, rig.spineMap);
            } else {
                const int8_t neckFallback = rig.nodes[12].validBone ? 12
                                          : (rig.nodes[11].validBone ? 11 : (rig.nodes[10].validBone ? 10 : 13));
                rig.spineMap[0] = {3, 3, 0.0f};
                rig.spineMap[1] = rig.nodes[6].validBone ? ContactSpineLerp{6, 6, 0.0f} : ContactSpineLerp{3, 9, 0.5f};
                rig.spineMap[2] = {9, 9, 0.0f};
                rig.spineMap[3] = {neckFallback, neckFallback, 0.0f};
            }
        }

        // Per-NPC GTA body surface rig from live bind-pose GM_*/MH_*/BM_* bones (thighs, calves, torso, pelvis, neck, arms)
        {
            auto getBindChar = [&](const char* name, float out[3]) -> bool {
                const int bi = findBone(name);
                if (bi < 0 || bi >= static_cast<int>(allBones.size())) return false;
                math::qrot(basis.qBasisInv, allBones[bi].bindObjPos, out);
                return true;
            };
            float spineChar[6][3] = {};
            std::memcpy(spineChar[0], hipMidChar, 12);
            auto nodeBindChar = [&](int8_t cnIdx, float out[3]) {
                if (cnIdx < 0 || cnIdx >= kContactNodeCount || !rig.nodes[cnIdx].validBone ||
                    nodeBoneIdx[cnIdx] < 0 || nodeBoneIdx[cnIdx] >= static_cast<int>(allBones.size())) {
                    std::memcpy(out, hipMidChar, 12);
                    return;
                }
                math::qrot(basis.qBasisInv, allBones[nodeBoneIdx[cnIdx]].bindObjPos, out);
            };
            for (int si = 0; si < 4; ++si) {
                float pA[3], pB[3];
                nodeBindChar(rig.spineMap[si].nodeA, pA);
                nodeBindChar(rig.spineMap[si].nodeB, pB);
                const float al = rig.spineMap[si].alpha;
                for (int d = 0; d < 3; ++d) spineChar[si + 1][d] = (1.0f - al) * pA[d] + al * pB[d];
            }
            nodeBindChar(13, spineChar[5]);

            auto gtaAlignToChar = [&](const float qGta[4], float outC[4]) {
                float tmp[4];
                math::qmul(basis.qBasisInv, qGta, tmp);
                math::qmul(tmp, basis.qBasis, outC);
                qmath::normalize(outC);
            };
            float qAlignArmsC[4][4];
            gtaAlignToChar(qAlignLUArm, qAlignArmsC[0]);
            gtaAlignToChar(qAlignRUArm, qAlignArmsC[1]);
            gtaAlignToChar(qAlignLFArm, qAlignArmsC[2]);
            gtaAlignToChar(qAlignRFArm, qAlignArmsC[3]);

            // Read live part-0 BM_*/SEC_* body-shape scales (from live crSkeleton buffer or caller override)
            float initScales[LiveSurfCache::kMorphBoneCount][3];
            int16_t morphSlots[LiveSurfCache::kMorphBoneCount];
            float morphDefs[LiveSurfCache::kMorphBoneCount][3];
            for (int mi = 0; mi < LiveSurfCache::kMorphBoneCount; ++mi) {
                initScales[mi][0] = initScales[mi][1] = initScales[mi][2] = 1.0f;
                morphDefs[mi][0]  = morphDefs[mi][1]  = morphDefs[mi][2]  = 1.0f;
                morphSlots[mi] = -1;
                const int bi = findBone(kMorphBoneNames[mi]);
                if (bi < 0 || bi >= static_cast<int>(allBones.size())) continue;
                const int sl = allBones[bi].slotIndex;
                morphSlots[mi] = static_cast<int16_t>(sl);
                std::memcpy(morphDefs[mi], allBones[bi].defScale, 12);
                if (sv.buf != 0 && sl >= 0 && sl < sv.n) {
                    float liveS[3] = {1.0f, 1.0f, 1.0f};
                    if (hooks::guardedPeek(sv.buf + static_cast<size_t>(sl) * 48 + 32, liveS, sizeof(liveS)) &&
                        std::isfinite(liveS[0] + liveS[1] + liveS[2])) {
                        for (int d = 0; d < 3; ++d) {
                            const float defD = (morphDefs[mi][d] > 0.1f) ? morphDefs[mi][d] : 1.0f;
                            initScales[mi][d] = std::clamp(liveS[d] / defD, 0.35f, 2.5f);
                        }
                    }
                }
            }
            const bodysurf::MorphScales morphInit = initMorphOverride
                                                        ? *initMorphOverride
                                                        : computeMorphScalesFromTable(initScales, isMale);

            bodysurf::buildRig(getBindChar, spineChar, basis.gtaPelvisHeight, qAlignArmsC,
                               rig.surface, isMale, morphInit);

            // Populate script-thread-only LiveSurfCache so mid-animation Body Studio / Kerosene morphs
            // automatically update ContactRigCache::surface at ~4 Hz using clean pose-invariant BM_*/SEC_* scales.
            if (outLiveSurf) {
                static const char* const kProbeNames[] = {
                    // Thighs & knees
                    "gm_l01_l_thighbutt_cb", "gm_l01_r_thighbutt_cb",
                    "gm_l01_l_thigh01_cf", "gm_l01_l_thigh01_o", "gm_l01_l_thigh01_cb", "gm_l01_l_thigh01_i",
                    "gm_l01_l_thigh02_cf", "gm_l01_l_thigh02_o", "gm_l01_l_thigh02_cb", "gm_l01_l_thigh02_i",
                    "gm_l01_l_knee_cf",    "gm_l01_l_knee_o",    "gm_l01_l_knee_cb",    "gm_l01_l_knee_i",
                    "gm_l01_r_thigh01_cf", "gm_l01_r_thigh01_o", "gm_l01_r_thigh01_cb", "gm_l01_r_thigh01_i",
                    "gm_l01_r_thigh02_cf", "gm_l01_r_thigh02_o", "gm_l01_r_thigh02_cb", "gm_l01_r_thigh02_i",
                    "gm_l01_r_knee_cf",    "gm_l01_r_knee_o",    "gm_l01_r_knee_cb",    "gm_l01_r_knee_i",
                    // Calves
                    "gm_l01_l_calf01_cf", "gm_l01_l_calf01_o", "gm_l01_l_calf01_cb", "gm_l01_l_calf01_i",
                    "mh_l_calf",          "gm_l01_l_calf02_o", "gm_l01_l_calf02_cb", "gm_l01_l_calf02_i",
                    "gm_l01_r_calf01_cf", "gm_l01_r_calf01_o", "gm_l01_r_calf01_cb", "gm_l01_r_calf01_i",
                    "mh_r_calf",          "gm_l01_r_calf02_o", "gm_l01_r_calf02_cb", "gm_l01_r_calf02_i",
                    // Upper arms
                    "gm_u01_l_delt_f", "gm_u01_l_delt_b", "gm_u01_l_delt_o", "bm_l_deltoiddefinition", "bm_l_tricep",
                    "mh_l_innerelbow", "mh_l_outerelbow", "mh_l_elbowupper", "mh_l_triceplower", "mh_l_forearmupper",
                    "gm_u01_r_delt_f", "gm_u01_r_delt_b", "gm_u01_r_delt_o", "bm_r_deltoiddefinition", "bm_r_tricep",
                    "mh_r_innerelbow", "mh_r_outerelbow", "mh_r_elbowupper", "mh_r_triceplower", "mh_r_forearmupper",
                    // Pelvis & spine rings + female breasts + neck
                    "gm_l01_c_pelvis_cf", "gm_l01_c_pelvis_lf", "gm_l01_c_pelvis_l", "gm_l01_c_pelvis_lb",
                    "gm_l01_c_pelvis_rb", "gm_l01_c_pelvis_r",  "gm_l01_c_pelvis_rf",
                    "gm_u01_c_pelvis_l",  "gm_u01_c_pelvis_r",
                    "gm_l01_c_spine0_cf", "gm_l01_c_spine0_lf", "gm_l01_c_spine0_l", "gm_l01_c_spine0_lb",
                    "gm_l01_c_spine0_cb", "gm_l01_c_spine0_rb", "gm_l01_c_spine0_r", "gm_l01_c_spine0_rf",
                    "gm_l01_c_spine1_cf", "gm_l01_c_spine1_lf", "gm_l01_c_spine1_l", "gm_l01_c_spine1_lb",
                    "gm_l01_c_spine1_cb", "gm_l01_c_spine1_rb", "gm_l01_c_spine1_r", "gm_l01_c_spine1_rf",
                    "gm_u01_c_spine3_cf", "gm_u01_c_spine3_lf", "gm_u01_c_spine3_l", "gm_u01_c_spine3_lb",
                    "gm_u01_c_spine3_cb", "gm_u01_c_spine3_rb", "gm_u01_c_spine3_r", "gm_u01_c_spine3_rf",
                    "gm_u01_c_spine4_cf", "gm_u01_c_spine4_lf", "gm_u01_c_spine4_lb", "gm_u01_c_spine4_cb", "gm_u01_c_spine4_rb", "gm_u01_c_spine4_rf",
                    "gm_u01_c_spine5_cf", "gm_u01_c_spine5_lf", "gm_u01_c_spine5_lb", "gm_u01_c_spine5_cb", "gm_u01_c_spine5_rb", "gm_u01_c_spine5_rf",
                    "gm_u01_l_armpit",    "gm_u01_r_armpit",
                    "gm_bra_l_breast02_c", "gm_bra_r_breast02_c", "gm_bra_l_breast02_o", "gm_bra_r_breast02_o",
                    "gm_bra_l_breast03_c", "gm_bra_r_breast03_c", "gm_bra_l_breast03_o", "gm_bra_r_breast03_o",
                    "gm_u01_c_neck1_cf", "gm_u01_c_neck1_lf", "gm_u01_c_neck1_lb",
                    "gm_u01_c_neck1_cb", "gm_u01_c_neck1_rb", "gm_u01_c_neck1_rf",
                    "skel_l_thigh", "skel_r_thigh", "skel_l_calf", "skel_r_calf",
                    "skel_l_foot",  "skel_r_foot",  "skel_l_upperarm", "skel_r_upperarm",
                    "skel_l_forearm", "skel_r_forearm", "skel_l_hand", "skel_r_hand", "skel_neck1",
                };
                std::memcpy(outLiveSurf->spineChar, spineChar, sizeof(spineChar));
                std::memcpy(outLiveSurf->qAlignArmsChar, qAlignArmsC, sizeof(qAlignArmsC));
                std::memcpy(outLiveSurf->morphSlot, morphSlots, sizeof(morphSlots));
                std::memcpy(outLiveSurf->morphDefScale, morphDefs, sizeof(morphDefs));
                std::memcpy(outLiveSurf->morphLastScale, initScales, sizeof(initScales));
                outLiveSurf->isMale          = isMale;
                outLiveSurf->lastMorph       = morphInit;
                outLiveSurf->gtaPelvisHeight = basis.gtaPelvisHeight;
                outLiveSurf->skelObj         = sv.obj;
                outLiveSurf->probeCount      = 0;

                for (const char* bName : kProbeNames) {
                    if (outLiveSurf->probeCount >= LiveSurfCache::kMaxProbes) break;
                    const int bi = findBone(bName);
                    if (bi < 0 || bi >= static_cast<int>(allBones.size())) continue;
                    LiveSurfCache::Probe& pb = outLiveSurf->probes[outLiveSurf->probeCount++];
                    pb.name = bName;
                    math::qrot(basis.qBasisInv, allBones[bi].bindObjPos, pb.staticCharP);
                }
                outLiveSurf->valid = (outLiveSurf->probeCount > 0);
            }
        }

        rig.valid = rig.nodes[0].validBone && rig.nodes[1].validBone && rig.nodes[2].validBone &&
                    rig.nodes[13].validBone &&
                    rig.nodes[14].validBone && rig.nodes[15].validBone && rig.nodes[16].validBone && rig.nodes[17].validBone &&
                    rig.nodes[18].validBone && rig.nodes[19].validBone && rig.nodes[20].validBone && rig.nodes[21].validBone &&
                    rig.armLenL[0] > 0.05f && rig.armLenL[1] > 0.05f &&
                    rig.armLenR[0] > 0.05f && rig.armLenR[1] > 0.05f;
    }

    // 4. Facial bone slots for additive expressions (mouth open, gaze, blink, brows)
    auto bindFacial = [&](const char* primary, const char* fallback, int16_t& outBone, int16_t& outSlotIdx,
                          float* outBindT = nullptr, bool* outUsedFallback = nullptr) {
        if (outUsedFallback) *outUsedFallback = false;
        int bi = findBone(primary);
        if (bi < 0 && fallback) {
            bi = findBone(fallback);
            if (bi >= 0 && outUsedFallback) *outUsedFallback = true;
        }
        if (bi >= 0) {
            outBone    = static_cast<int16_t>(bi);
            outSlotIdx = static_cast<int16_t>(allBones[bi].slotIndex);
            if (outBindT) std::memcpy(outBindT, allBones[bi].defTrans, 12);
        }
    };
    // Bind FB_Retargeting_Jaw (legacy fallback) + FB_Jaw (additive oral opening boost on top of FaceEngine)
    bindFacial("fb_retargeting_jaw", nullptr, outSlot.retargetJawBoneIdx, outSlot.retargetJawSlot);
    bindFacial("fb_jaw", nullptr, outSlot.jawBoneIdx, outSlot.jawSlot);
    if (outSlot.jawBoneIdx >= 0 && outSlot.jawBoneIdx < static_cast<int>(allBones.size())) {
        // Character-space Left (-1, 0, 0): right-hand positive rotation moves Forward (+Y) -> Down (-Z)
        const float charLeft[3] = {-1.0f, 0.0f, 0.0f};
        float objLeft[3], qJawInv[4], localAx[3];
        math::qrot(basis.qBasis, charLeft, objLeft);
        math::qconj(allBones[outSlot.jawBoneIdx].bindObjRot, qJawInv);
        math::qrot(qJawInv, objLeft, localAx);
        if (math::vnorm(localAx)) {
            std::memcpy(outSlot.jawOpenAxisLocal, localAx, 12);
        }
    }
    int16_t dummySlot = -1;
    bindFacial("fb_c_lipupper", "fb_retargeting_c_lipupper", outSlot.lipUpperBoneIdx, dummySlot);
    bindFacial("fb_c_liplower", "fb_retargeting_c_liplower", outSlot.lipLowerBoneIdx, dummySlot);
    bindFacial("skel_head", nullptr, outSlot.headBoneIdx, dummySlot);
    if (outSlot.headBoneIdx >= 0 && outSlot.lipUpperBoneIdx >= 0 && outSlot.lipLowerBoneIdx >= 0) {
        float mObj[3], mChar[3];
        for (int k = 0; k < 3; ++k) {
            mObj[k] = 0.5f * (allBones[outSlot.lipUpperBoneIdx].bindObjPos[k] + allBones[outSlot.lipLowerBoneIdx].bindObjPos[k]) -
                      allBones[outSlot.headBoneIdx].bindObjPos[k];
        }
        math::qrot(basis.qBasisInv, mObj, mChar);
        const float len = math::vlen(mChar);
        if (len > 0.04f && len < 0.25f) std::memcpy(outSlot.contactRig.mouthRelHead, mChar, 12);
    }
    bindFacial("skel_l_hand", nullptr, outSlot.lHandBoneIdx, dummySlot);
    bindFacial("skel_r_hand", nullptr, outSlot.rHandBoneIdx, dummySlot);
    bindFacial("skel_l_finger02", "skel_l_finger01", outSlot.lThumbBoneIdx, dummySlot);
    bindFacial("skel_r_finger02", "skel_r_finger01", outSlot.rThumbBoneIdx, dummySlot);
    bindFacial("skel_l_finger12", "skel_l_finger11", outSlot.lIndexBoneIdx, dummySlot);
    bindFacial("skel_r_finger12", "skel_r_finger11", outSlot.rIndexBoneIdx, dummySlot);
    bindFacial("skel_l_finger22", "skel_l_finger21", outSlot.lMidFingerBoneIdx, dummySlot);
    bindFacial("skel_r_finger22", "skel_r_finger21", outSlot.rMidFingerBoneIdx, dummySlot);

    // Bind key body bones + flesh radii for Auto Ground-Floor Lift
    outSlot.floorBoneCount = 0;
    auto addFloorBone = [&](const char* primary, const char* fallback, float radius) {
        if (outSlot.floorBoneCount >= ActorPoseSlot::kMaxFloorBones) return;
        int bi = findBone(primary);
        if (bi < 0 && fallback) bi = findBone(fallback);
        if (bi < 0) return;
        const int fi = outSlot.floorBoneCount++;
        outSlot.floorBoneIdx[fi] = static_cast<int16_t>(bi);
        outSlot.floorBoneRad[fi] = radius;
    };
    addFloorBone("skel_l_foot",    nullptr,       0.032f);
    addFloorBone("skel_r_foot",    nullptr,       0.032f);
    addFloorBone("skel_l_toe0",    "skel_l_toe",  0.032f);
    addFloorBone("skel_r_toe0",    "skel_r_toe",  0.032f);
    addFloorBone("skel_l_calf",    nullptr,       0.055f);
    addFloorBone("skel_r_calf",    nullptr,       0.055f);
    addFloorBone("skel_l_thigh",   nullptr,       0.085f);
    addFloorBone("skel_r_thigh",   nullptr,       0.085f);
    addFloorBone("skel_pelvis",    nullptr,       0.085f);
    addFloorBone("skel_spine0",    nullptr,       0.090f);
    addFloorBone("skel_spine2",    nullptr,       0.090f);
    addFloorBone("skel_head",      nullptr,       0.090f);
    addFloorBone("skel_l_hand",    nullptr,       0.035f);
    addFloorBone("skel_r_hand",    nullptr,       0.035f);
    addFloorBone("skel_l_forearm", nullptr,       0.035f);
    addFloorBone("skel_r_forearm", nullptr,       0.035f);

    // Collect non-FB_Jaw lip bones (upper, lower, L/R corners) so the actual lip aperture opens wide
    // synchronously with FB_Jaw instead of only dropping the chin underneath tight lips!
    outSlot.oralLipCount = 0;
    for (const BoneInfo& b : allBones) {
        if (outSlot.oralLipCount >= ActorPoseSlot::kMaxOralLipBones) break;
        if (b.slotIndex < 0 || b.slotIndex >= sv.n) continue;
        std::string lo = b.name;
        for (char& ch : lo) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 32);
        }
        if (lo.empty()) continue;
        if (lo.find("eyelid") != std::string::npos || lo.find("brow") != std::string::npos ||
            lo.find("ear") != std::string::npos || lo.find("hair") != std::string::npos ||
            lo.find("retargeting") != std::string::npos) {
            continue;
        }
        // Skip bones that already descend from FB_Jaw (they inherit FB_Jaw rotation automatically)
        bool underJaw = false;
        if (outSlot.jawBoneIdx >= 0) {
            int cur = b.globalIndex;
            for (int step = 0; step < 24 && cur >= 0 && cur < static_cast<int>(allBones.size()); ++step) {
                const int par = allBones[cur].parentIndex;
                if (par < 0 || par == cur) break;
                if (par == outSlot.jawBoneIdx) {
                    underJaw = true;
                    break;
                }
                cur = par;
            }
        }
        if (underJaw) continue;

        float charDelta[3] = {0.0f, 0.0f, 0.0f};
        bool matched = false;
        const bool isCorner = (lo.find("corner") != std::string::npos || lo.find("modiolus") != std::string::npos) &&
                              (lo.find("lip") != std::string::npos || lo.find("mouth") != std::string::npos ||
                               lo.find("facial") != std::string::npos);
        if (isCorner) {
            const bool isRight = (lo.find("_r_") != std::string::npos || lo.find("right") != std::string::npos ||
                                  (lo.size() >= 2 && lo[lo.size() - 2] == '_' && lo[lo.size() - 1] == 'r'));
            charDelta[0] = isRight ? +0.006f : -0.006f;  // widen mouth corners outward
            charDelta[2] = -0.003f;                      // slight downward drop
            matched = true;
        } else if (lo.find("liplower") != std::string::npos || lo.find("lowerlip") != std::string::npos ||
                   lo.find("lip_low") != std::string::npos || lo.find("lip_bot") != std::string::npos ||
                   lo.find("lowlip") != std::string::npos || lo.find("botlip") != std::string::npos) {
            charDelta[1] = -0.002f;                      // slight inward/back
            charDelta[2] = -0.011f;                      // pull lower lip clearly downward
            matched = true;
        } else if (lo.find("lipupper") != std::string::npos || lo.find("upperlip") != std::string::npos ||
                   lo.find("lip_up") != std::string::npos || lo.find("lip_top") != std::string::npos ||
                   lo.find("uplip") != std::string::npos || lo.find("toplip") != std::string::npos) {
            charDelta[1] = +0.002f;                      // slight forward flare
            charDelta[2] = +0.006f;                      // lift upper lip clearly upward
            matched = true;
        }
        if (!matched) continue;

        // Convert character-space delta -> GTA object-space -> parent bone local space!
        float objDelta[3], parLocalDelta[3];
        math::qrot(basis.qBasis, charDelta, objDelta);
        const int parIdx = b.parentIndex;
        if (parIdx >= 0 && parIdx < static_cast<int>(allBones.size())) {
            float qParInv[4];
            math::qconj(allBones[parIdx].bindObjRot, qParInv);
            math::qrot(qParInv, objDelta, parLocalDelta);
        } else {
            std::memcpy(parLocalDelta, objDelta, 12);
        }
        const int li = outSlot.oralLipCount++;
        outSlot.oralLipBoneIdx[li] = static_cast<int16_t>(b.globalIndex);
        outSlot.oralLipSlot[li]    = static_cast<int16_t>(b.slotIndex);
        std::memcpy(outSlot.oralLipDeltaT[li], parLocalDelta, 12);
    }
    bindFacial("fb_l_eyeball", nullptr, outSlot.lEyeBoneIdx, outSlot.lEyeSlot);
    bindFacial("fb_r_eyeball", nullptr, outSlot.rEyeBoneIdx, outSlot.rEyeSlot);
    bool lRetarget = false, rRetarget = false;
    bindFacial("fb_l_lid_upper", "fb_retargeting_l_eyelid",
               outSlot.lLidBoneIdx, outSlot.lLidUpperSlot, outSlot.lLidBindT, &lRetarget);
    bindFacial("fb_r_lid_upper", "fb_retargeting_r_eyelid",
               outSlot.rLidBoneIdx, outSlot.rLidUpperSlot, outSlot.rLidBindT, &rRetarget);
    outSlot.lidIsRetarget = (lRetarget || rRetarget);
    bindFacial("fb_retargeting_l_eyebrowinner", nullptr,
               outSlot.lBrowBoneIdx, outSlot.lBrowSlot, outSlot.lBrowBindT);
    bindFacial("fb_retargeting_r_eyebrowinner", nullptr,
               outSlot.rBrowBoneIdx, outSlot.rBrowSlot, outSlot.rBrowBindT);

    static const char* const kTongueBoneNames[3] = {"fb_tongue00", "fb_tongue01", "fb_tongue02"};
    for (int k = 0; k < 3; ++k) {
        const int bi = findBone(kTongueBoneNames[k]);
        if (bi >= 0) {
            outSlot.tongueBoneIdx[k] = static_cast<int16_t>(bi);
            outSlot.tongueSlot[k]    = static_cast<int16_t>(allBones[bi].slotIndex);
            std::memcpy(outSlot.tongueDefT[k], allBones[bi].defTrans, 12);
            std::memcpy(outSlot.tongueDefQ[k], allBones[bi].defRot, 16);
        }
    }

    // 5. Watch_Root -> left wrist attachment (Watch_Root is a child of SKEL_ROOT in GTA VI)
    if (const int iWatch = findBone("watch_root"); iWatch >= 0) {
        outSlot.watchRootBoneIdx = static_cast<int16_t>(iWatch);
        outSlot.watchRootSlot    = static_cast<int16_t>(allBones[iWatch].slotIndex);
    }
    if (const int iWrist = findBone("mh_l_wrist", "skel_l_hand"); iWrist >= 0) {
        outSlot.lWristSlot = static_cast<int16_t>(allBones[iWrist].slotIndex);
    }

    // 5b. Forearm twist rig (see ActorPoseSlot::TwistRig)
    for (int side = 0; side < 2; ++side) {
        ActorPoseSlot::TwistRig& tr = outSlot.twist[side];
        tr = ActorPoseSlot::TwistRig{};
        const char* s = side == 0 ? "l" : "r";
        const int iF = findBone((std::string("skel_") + s + "_forearm").c_str());
        const int iH = findBone((std::string("skel_") + s + "_hand").c_str());
        if (iF < 0 || iH < 0 || allBones[iH].parentIndex != iF) continue;
        const BoneInfo& bF = allBones[iF];
        const BoneInfo& bH = allBones[iH];
        if (bF.slotIndex < 0 || bF.slotIndex >= sv.n || bH.slotIndex < 0 || bH.slotIndex >= sv.n) continue;
        const float len = std::sqrt(bH.defTrans[0] * bH.defTrans[0] + bH.defTrans[1] * bH.defTrans[1] +
                                    bH.defTrans[2] * bH.defTrans[2]);
        if (!(len > 0.05f)) continue;
        tr.fArmSlot = static_cast<int16_t>(bF.slotIndex);
        tr.handSlot = static_cast<int16_t>(bH.slotIndex);
        std::memcpy(tr.fArmDefQ, bF.defRot, 16);
        std::memcpy(tr.handDefQ, bH.defRot, 16);
        for (int k = 0; k < 3; ++k) tr.axis[k] = bH.defTrans[k] / len;
        const std::string names[ActorPoseSlot::kMaxTwistRolls] = {
            std::string("rb_") + s + "_wrist03", std::string("rb_") + s + "_wrist02",
            std::string("rb_") + s + "_wrist01", std::string("mh_") + s + "_wrist"};
        for (const std::string& nm : names) {
            const int iR = findBone(nm.c_str());
            if (iR < 0 || allBones[iR].parentIndex != iF) continue;
            const BoneInfo& bR = allBones[iR];
            if (bR.slotIndex < 0 || bR.slotIndex >= sv.n) continue;
            const float along = (bR.defTrans[0] * tr.axis[0] + bR.defTrans[1] * tr.axis[1] +
                                 bR.defTrans[2] * tr.axis[2]) / len;
            const int k = tr.rollCount++;
            tr.rollSlot[k] = static_cast<int16_t>(bR.slotIndex);
            tr.rollFrac[k] = std::clamp(along, 0.0f, 1.0f);
            std::memcpy(tr.rollDefQ[k], bR.defRot, 16);
            std::memcpy(tr.rollDefT[k], bR.defTrans, 12);
        }
    }

    // 6. Male genital bone chain (MH_C_PenisBase .. MH_C_PenisTip + MH_C_Scrotum)
    static const char* const kPenisBoneNames[PenisRig::kBoneCount] = {
        "mh_c_penisbase", "mh_c_penis01", "mh_c_penis02",
        "mh_c_penis03", "mh_c_penishead", "mh_c_penistip",
    };
    for (int k = 0; k < PenisRig::kBoneCount; ++k) {
        const int bi = findBone(kPenisBoneNames[k]);
        if (bi >= 0) {
            if (k == 0) {
                outSlot.penis.parentBoneIdx = static_cast<int16_t>(allBones[bi].parentIndex);
            }
            outSlot.penis.boneIdx[k]   = static_cast<int16_t>(bi);
            outSlot.penis.slotIdx[k]   = static_cast<int16_t>(allBones[bi].slotIndex);
            std::memcpy(outSlot.penis.defRot[k], allBones[bi].defRot, 16);
            std::memcpy(outSlot.penis.defTrans[k], allBones[bi].defTrans, 12);
            outSlot.penis.defAngleZ[k] = 2.0f * std::atan2(allBones[bi].defRot[2], allBones[bi].defRot[3]);
        }
    }
    if (const int iScrotum = findBone("mh_c_scrotum"); iScrotum >= 0) {
        outSlot.penis.scrotumBoneIdx = static_cast<int16_t>(iScrotum);
        outSlot.penis.scrotumSlot    = static_cast<int16_t>(allBones[iScrotum].slotIndex);
        std::memcpy(outSlot.penis.scrotumDefQ, allBones[iScrotum].defRot, 16);
        std::memcpy(outSlot.penis.scrotumDefT, allBones[iScrotum].defTrans, 12);
    }
    outSlot.penis.hasPenis = (outSlot.penis.slotIdx[0] >= 0 && outSlot.penis.slotIdx[1] >= 0);
    outSlot.penis.isMale   = isMale;
    measureErectShaft(outSlot.penis);

    // 6b. Hip frame for the penetration aim (receiver side)
    if (const int iPelv = findBone("skel_pelvis"); iPelv >= 0) {
        outSlot.aimHipBoneIdx[0] = static_cast<int16_t>(findBone("skel_l_thigh"));
        outSlot.aimHipBoneIdx[1] = static_cast<int16_t>(findBone("skel_r_thigh"));
        float qBindInv[4];
        math::qconj(allBones[iPelv].bindObjRot, qBindInv);
        math::qmul(qBindInv, basis.qBasis, outSlot.aimPelvBindToChar);
        qmath::normalize(outSlot.aimPelvBindToChar);
    }

    // 6b. Driver bones of the learned helper rules
    for (int d = 0; d < helper_rules::kHelperDriverCount; ++d) {
        outSlot.helperDrvSlot[d] = -1;
        const int bi = findBone(helper_rules::kHelperDrivers[d]);
        if (bi < 0 || allBones[bi].slotIndex < 0 || allBones[bi].slotIndex >= sv.n) continue;
        outSlot.helperDrvSlot[d] = static_cast<int16_t>(allBones[bi].slotIndex);
        std::memcpy(outSlot.helperDrvDefQ[d], allBones[bi].defRot, 16);
    }

    // 7. Soft-tissue & garment-morph bones: ONLY SEC_*, BM_*, MH_*, RB_*, GM_* (excluding penis/scrotum).
    //    NEVER touch PH_*, OH_*, XH_*, CAPSULE, IK_*, TGT_*, SKEL_*, FB_*, FACIAL_*!
    outSlot.softBoneCount = 0;
    auto toLowerCopy = [](const std::string& s) -> std::string {
        std::string r = s;
        for (char& c : r) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        }
        return r;
    };
    auto startsWith = [](const std::string& s, const char* pfx) -> bool {
        const size_t n = std::strlen(pfx);
        return s.size() >= n && std::memcmp(s.data(), pfx, n) == 0;
    };
    for (const BoneInfo& b : allBones) {
        if (b.slotIndex < 0 || b.slotIndex >= sv.n) continue;
        if (outSlot.softBoneCount >= ActorPoseSlot::kMaxSoftBones) break;
        const std::string lo = toLowerCopy(b.name);
        if (lo.empty()) continue;
        const bool isGm   = startsWith(lo, "gm_");
        const bool isSoft = isGm || startsWith(lo, "sec_") || startsWith(lo, "bm_") ||
                            startsWith(lo, "mh_") || startsWith(lo, "rb_");
        if (!isSoft) continue;
        if (startsWith(lo, "mh_c_penis") || startsWith(lo, "mh_c_scrotum")) continue;
        // Preserve native GTA VI high-heel footwear arch/toe deformation (BM_L/R_Foot, BM_L/R_Toe,
        // MH_L/R_HeelFoot, MH_L/R_Foot, MH_L/R_Toe, MH_L/R_HiToe, MH_L/R_MidToe). Overwriting these
        // with barefoot helper_rules flattens the bare foot out of heeled shoes.
        if (lo.find("_foot") != std::string::npos || lo.find("_heelfoot") != std::string::npos ||
            lo.find("_toe") != std::string::npos || lo.find("_hitoe") != std::string::npos ||
            lo.find("_midtoe") != std::string::npos) {
            continue;
        }
        // Preserve FaceEngine-driven facial morph bones (BM_Chin, BM_Jaw, BM_Lip*, BM_Cheek*, etc.)
        if (startsWith(lo, "bm_") &&
            (lo.find("chin") != std::string::npos || lo.find("jaw") != std::string::npos ||
             lo.find("lip") != std::string::npos || lo.find("mouth") != std::string::npos ||
             lo.find("cheek") != std::string::npos || lo.find("face") != std::string::npos ||
             lo.find("nose") != std::string::npos || lo.find("brow") != std::string::npos ||
             lo.find("eye") != std::string::npos || lo.find("tongue") != std::string::npos)) {
            continue;
        }

        const int k = outSlot.softBoneCount++;
        outSlot.softBoneSlot[k]      = static_cast<int16_t>(b.slotIndex);
        outSlot.softBoneIdx[k]       = static_cast<int16_t>(b.globalIndex);
        outSlot.softBoneRule[k]      = -1;
        for (int r = 0; r < helper_rules::kHelperRuleCount; ++r) {
            if (lo == helper_rules::kHelperRules[r].bone) { outSlot.softBoneRule[k] = static_cast<int16_t>(r); break; }
        }
        outSlot.softBoneIsGarment[k] = isGm ? 1 : 0;
        std::memcpy(outSlot.softBoneDefQ[k], b.defRot, 16);
        std::memcpy(outSlot.softBoneDefT[k], b.defTrans, 12);
    }

    outSlot.active = (outSlot.boneCount > 0);
    return outSlot.active;
}

inline bool bindActorSkeleton(Ped ped, ActorPoseSlot& outSlot, CalibratedBasis* outBasis = nullptr,
                              LiveSurfCache* outLiveSurf = nullptr) {
    new (&outSlot) ActorPoseSlot();
    if (outLiveSurf) *outLiveSurf = LiveSurfCache{};
    SkelView sv{};
    if (!openSkeleton(ped, sv)) return false;

    std::vector<BoneInfo> allBones;
    if (!readFullBindPose(sv, allBones)) return false;

    return bindActorSkeletonFromBones(sv, allBones, nat::isPedMale(ped), outSlot, outBasis, outLiveSurf);
}

// ============================================================================
//  PoseJob / CopyJob Hair, Eyelash & Cloth Frame Sync (seqlock, lock-free)
// ============================================================================
struct ActorFrameSync {
    static constexpr int kMaxWorkFrames = 256;

    std::atomic<uintptr_t> skelObj{0};
    std::atomic<uintptr_t> owner{0};
    std::atomic<uintptr_t> map{0};
    std::atomic<uintptr_t> storedState{0};
    std::atomic<uint32_t>  workFrameNext{0};
    uintptr_t              workFrames[kMaxWorkFrames] = {};
    std::atomic<uint32_t>  seq{0};        // odd = writing, even = stable

    int     totalBones        = 0;
    int16_t rootBoneIdx       = -1;
    float   rootQ[4]          = {0.0f, 0.0f, 0.0f, 1.0f};
    float   rootT[3]          = {0.0f, 0.0f, 0.0f};
    int16_t spineRootBoneIdx  = -1;
    float   spineRootQ[4]     = {0.0f, 0.0f, 0.0f, 1.0f};
    float   spineRootT[3]     = {0.0f, 0.0f, 0.0f};
    int16_t pelvisBoneIdx     = -1;
    float   pelvisT[3]        = {0.0f, 0.0f, 0.0f};
    int     boneCount         = 0;
    int16_t boneIdx[kMaxMappedBones];
    float   boneQ[kMaxMappedBones][4];

    // Authored bones plus the soft-tissue helpers (rotation + translation each), so strand hair, lashes
    // and cloth read the same helper pose as the skin.
    static constexpr int kMaxOverrides = kMaxMappedBones + 8 + 1280;
    static constexpr int kLookupWords  = 16384;  // frame word index < 0x10000 bytes / 4
    int                ovCount = 0;
    FrameOverrideEntry ov[kMaxOverrides];
    uint16_t           ovLookup[kLookupWords] = {};  // srcWordIdx -> ov index + 1

    void clearOverrides() {
        for (int k = 0; k < ovCount; ++k) {
            if (ov[k].srcWordIdx < kLookupWords) ovLookup[ov[k].srcWordIdx] = 0;
        }
        ovCount = 0;
    }

    void pushOverride(uint16_t srcWordIdx, bool isQuat, const float* val) {
        if (!val || srcWordIdx >= kLookupWords) return;
        const uint16_t have = ovLookup[srcWordIdx];
        if (have != 0) {  // same word written again this frame: keep the latest value
            FrameOverrideEntry& e = ov[have - 1];
            e.isQuat = isQuat ? 1 : 0;
            e.val[0] = val[0]; e.val[1] = val[1]; e.val[2] = val[2]; e.val[3] = isQuat ? val[3] : 0.0f;
            return;
        }
        if (ovCount >= kMaxOverrides) return;
        ovLookup[srcWordIdx] = static_cast<uint16_t>(ovCount + 1);
        FrameOverrideEntry& e = ov[ovCount++];
        e.srcWordIdx = srcWordIdx;
        e.isQuat     = isQuat ? 1 : 0;
        e.pad        = 0;
        e.val[0]     = val[0];
        e.val[1]     = val[1];
        e.val[2]     = val[2];
        e.val[3]     = isQuat ? val[3] : 0.0f;
    }

    bool isWorkFrame(uintptr_t f) const {
        if (f < 0x10000) return false;
        const uint32_t n = std::min<uint32_t>(workFrameNext.load(std::memory_order_acquire), kMaxWorkFrames);
        for (uint32_t i = 0; i < n; ++i) {
            if (workFrames[i] == f) return true;
        }
        return false;
    }

    void noteWorkFrame(uintptr_t f) {
        if (f < 0x10000 || isWorkFrame(f)) return;
        const uint32_t idx = workFrameNext.fetch_add(1, std::memory_order_acq_rel);
        workFrames[idx % kMaxWorkFrames] = f;
    }
};

inline ActorFrameSync        g_frameSync[kMaxActors];

struct SoftScaleDamper {
    std::atomic<uintptr_t> skelObj{0};
    double                 lastSec = 0.0;
    bool                   init    = false;
    float                  qFilt[ActorPoseSlot::kMaxSoftBones][4] = {};
    float                  tFilt[ActorPoseSlot::kMaxSoftBones][3] = {};
    float                  sFilt[ActorPoseSlot::kMaxSoftBones][3] = {};
};
inline SoftScaleDamper       g_softScaleDamper[kMaxActors];

inline void resetSoftDamperAll() {
    for (int i = 0; i < kMaxActors; ++i) {
        g_softScaleDamper[i].skelObj.store(0, std::memory_order_release);
        g_softScaleDamper[i].init    = false;
        g_softScaleDamper[i].lastSec = 0.0;
    }
}

inline std::atomic<int> g_forearmTwistMaxDeg{0};   // largest twist moved off a forearm since the last log line
inline std::atomic<uint32_t> g_forearmTwistApplied{0};

// Twist part of a bone's rotation away from its bind, about `axis` (parent-of-bone frame if parentFrame, else the
// bone's own frame). Shortest arc (w >= 0). false = undefined (pure 180 deg swing) or negligible.
inline bool twistAbout(const float defQ[4], const float q[4], const float axis[3], bool parentFrame, float out[4]) {
    float inv[4], rel[4];
    math::qconj(defQ, inv);
    if (parentFrame) math::qmul(q, inv, rel); else math::qmul(inv, q, rel);
    const float p = rel[0] * axis[0] + rel[1] * axis[1] + rel[2] * axis[2];
    out[0] = p * axis[0]; out[1] = p * axis[1]; out[2] = p * axis[2]; out[3] = rel[3];
    const float l = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2] + out[3] * out[3]);
    if (!(l > 1e-4f)) return false;
    for (int k = 0; k < 4; ++k) out[k] /= (out[3] < 0.0f ? -l : l);
    return out[3] < 0.99999f;
}

// Moves the twist about the forearm axis out of SKEL_*_Forearm into SKEL_*_Hand and spreads it over the wrist roll
// bones. Runs on the local pose buffer after lockSoftTissueBones (which parks the roll bones at bind) and before the
// skeleton update. forearm = defQ * swing * twist  ->  forearm' = defQ * swing, hand' = twist * hand.
inline void distributeForearmTwist(const ActorPoseSlot& actor, uintptr_t buf, int n) {
    for (int side = 0; side < 2; ++side) {
        const ActorPoseSlot::TwistRig& tr = actor.twist[side];
        if (tr.fArmSlot < 0 || tr.handSlot < 0 || tr.fArmSlot >= n || tr.handSlot >= n) continue;
        float* f = reinterpret_cast<float*>(buf + static_cast<size_t>(tr.fArmSlot) * 48);
        float* h = reinterpret_cast<float*>(buf + static_cast<size_t>(tr.handSlot) * 48);
        if (!std::isfinite(f[0] + f[1] + f[2] + f[3] + h[0] + h[1] + h[2] + h[3])) continue;

        // 1. Take the twist out of the forearm and hand it to the hand (hand world rotation unchanged).
        float tw[4];
        if (twistAbout(tr.fArmDefQ, f, tr.axis, false, tw)) {
            float twInv[4], fNew[4], hNew[4];
            math::qconj(tw, twInv);
            math::qmul(f, twInv, fNew);
            math::qmul(tw, h, hNew);
            qmath::normalize(fNew);
            qmath::normalize(hNew);
            std::memcpy(f, fNew, 16);
            std::memcpy(h, hNew, 16);
        }
        const float* hNew = h;

        // 2. Whole twist of the hand against the forearm (its own plus what came from the forearm), measured in the
        //    forearm frame, spread along the wrist roll bones.
        float hTw[4];
        if (!twistAbout(tr.handDefQ, hNew, tr.axis, true, hTw)) continue;
        const float deg = 2.0f * std::acos(std::clamp(hTw[3], -1.0f, 1.0f)) * 57.29578f;
        const float id[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        for (int k = 0; k < tr.rollCount; ++k) {
            const int16_t slot = tr.rollSlot[k];
            if (slot < 0 || slot >= n) continue;
            float part[4], q[4], t[3];
            qmath::slerp(id, hTw, tr.rollFrac[k], part);
            math::qmul(part, tr.rollDefQ[k], q);
            qmath::normalize(q);
            math::qrot(part, tr.rollDefT[k], t);
            float* r = reinterpret_cast<float*>(buf + static_cast<size_t>(slot) * 48);
            std::memcpy(r, q, 16);
            std::memcpy(r + 4, t, 12);
        }

        g_forearmTwistApplied.fetch_add(1u, std::memory_order_relaxed);
        const int di = static_cast<int>(deg);
        int cur = g_forearmTwistMaxDeg.load(std::memory_order_relaxed);
        while (di > cur && !g_forearmTwistMaxDeg.compare_exchange_weak(cur, di)) {}
    }
}

inline std::atomic<uint32_t> g_helperRuleApplied{0}, g_helperRuleClamped{0}, g_helperFrameWrites{0};

// Rotation-from-bind log vector of a local rotation (own frame), as _pose_rec/fit_rules.py computes it.
inline bool relLog(const float defQ[4], const float q[4], float out[3]) {
    if (!std::isfinite(q[0] + q[1] + q[2] + q[3])) return false;
    float inv[4], r[4];
    math::qconj(defQ, inv);
    math::qmul(inv, q, r);
    if (r[3] < 0.0f) { r[0] = -r[0]; r[1] = -r[1]; r[2] = -r[2]; r[3] = -r[3]; }
    const float sn = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
    const float k  = sn > 1e-8f ? 2.0f * std::atan2(sn, r[3]) / sn : 2.0f;
    out[0] = r[0] * k; out[1] = r[1] * k; out[2] = r[2] * k;
    return true;
}

// Evaluates learned rule `ri` on the drivers' log vectors and writes the helper's local rotation + translation.
inline bool applyHelperRule(int ri, const float drvLog[][3], const bool drvOk[], const float defQ[4],
                            const float defT[3], float* dst) {
    const helper_rules::HelperRule& R = helper_rules::kHelperRules[ri];
    float x[6];
    int   m = 0;
    for (int j = 0; j < 2; ++j) {
        const int d = R.drv[j];
        if (d < 0) continue;
        if (d >= helper_rules::kHelperDriverCount || !drvOk[d]) return false;
        for (int c = 0; c < 3; ++c, ++m) {
            const float v = drvLog[d][c];
            const float cl = std::clamp(v, R.lo[m], R.hi[m]);
            if (cl != v) g_helperRuleClamped.fetch_add(1u, std::memory_order_relaxed);
            x[m] = cl;
        }
    }
    float f[28];
    int   nf = 0;
    f[nf++] = 1.0f;
    for (int i = 0; i < m; ++i) f[nf++] = x[i];
    for (int i = 0; i < m; ++i)
        for (int j = i; j < m; ++j) f[nf++] = x[i] * x[j];
    const float* W = helper_rules::kHelperCoefs + R.coefOff;
    float o[6];
    for (int j = 0; j < 6; ++j) {
        float acc = 0.0f;
        for (int i = 0; i < nf; ++i) acc += f[i] * W[j * nf + i];
        o[j] = acc;
    }
    // Bounded by what the game itself was seen doing (+20%).
    float ang = std::sqrt(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
    if (ang > R.maxRot && ang > 0.0f) { const float k = R.maxRot / ang; o[0] *= k; o[1] *= k; o[2] *= k; ang = R.maxRot; }
    const float tl = std::sqrt(o[3] * o[3] + o[4] * o[4] + o[5] * o[5]);
    if (tl > R.maxT && tl > 0.0f) { const float k = R.maxT / tl; o[3] *= k; o[4] *= k; o[5] *= k; }
    if (!std::isfinite(ang + o[3] + o[4] + o[5])) return false;
    float e[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    if (ang > 1e-7f) {
        const float sn = std::sin(0.5f * ang) / ang;
        e[0] = o[0] * sn; e[1] = o[1] * sn; e[2] = o[2] * sn; e[3] = std::cos(0.5f * ang);
    }
    float q[4];
    math::qmul(defQ, e, q);
    qmath::normalize(q);
    dst[0] = q[0]; dst[1] = q[1]; dst[2] = q[2]; dst[3] = q[3];
    dst[4] = defT[0] + o[3]; dst[5] = defT[1] + o[4]; dst[6] = defT[2] + o[5];
    return true;
}

// Stabilize soft-tissue & garment-morph bones without breaking Kerosene morphs or clothing fit:
//   - SEC_*/BM_*/MH_*/RB_*: lock rot+trans to bind pose + EMA damp scale (tau=0.40s)
//   - GM_* (garment fit): EMA damp runtime rot+trans+scale (tau=0.40s) preserving mean sleeve/fit offsets!
// Bone probe (debug): moves a chosen set of the player's bones 6 cm along their local Z after our pose,
// so the user can see which bones a mesh (pubic hair, head hair) is skinned to.
struct BoneProbe {
    std::atomic<uintptr_t> skelObj{0};
    std::atomic<int>       count{0};
    int16_t                slot[96] = {};
};
inline BoneProbe g_boneProbe;

inline void applyBoneProbe(uintptr_t skelObj, uintptr_t buf, int n) {
    if (g_boneProbe.skelObj.load(std::memory_order_acquire) != skelObj || skelObj == 0) return;
    const int c = std::min(g_boneProbe.count.load(std::memory_order_acquire), 96);
    for (int i = 0; i < c; ++i) {
        const int sl = g_boneProbe.slot[i];
        if (sl < 0 || sl >= n) continue;
        float* t = reinterpret_cast<float*>(buf + static_cast<size_t>(sl) * 48);
        t[6] += 0.06f;
    }
}

inline void lockSoftTissueBones(const ActorPoseSlot& actor,
                                int actorIdx,
                                uintptr_t skelObj,
                                uintptr_t buf,
                                int n,
                                double nowSec,
                                uintptr_t frame = 0,
                                uintptr_t map = 0,
                                bool syncFrame = false,
                                ActorFrameSync* fs = nullptr) {
    const int count = std::min<int>(actor.softBoneCount, ActorPoseSlot::kMaxSoftBones);
    if (count <= 0) return;

    SoftScaleDamper* dm = (actorIdx >= 0 && actorIdx < kMaxActors) ? &g_softScaleDamper[actorIdx] : nullptr;
    bool  fresh     = true;
    bool  sameFrame = false;
    float alpha     = 0.0f;
    if (dm) {
        const uintptr_t prevSkel = dm->skelObj.load(std::memory_order_acquire);
        const double dtRaw = (dm->init && dm->lastSec > 0.0) ? (nowSec - dm->lastSec) : 0.0;
        fresh     = (!dm->init || prevSkel != skelObj || dtRaw < 0.0 || dtRaw > 0.25);
        sameFrame = (!fresh && dtRaw < 0.002);
        const float dt = sameFrame ? 0.0f : static_cast<float>(std::min(dtRaw, 0.05));
        alpha     = sameFrame ? 0.0f : (1.0f - std::exp(-dt / 0.40f));
    }

    // Driver log vectors for the learned helper rules, from the final scene pose in the buffer.
    float drvLog[helper_rules::kHelperDriverCount][3];
    bool  drvOk[helper_rules::kHelperDriverCount];
    for (int d = 0; d < helper_rules::kHelperDriverCount; ++d) {
        const int16_t ds = actor.helperDrvSlot[d];
        drvOk[d] = ds >= 0 && ds < n &&
                   relLog(actor.helperDrvDefQ[d], reinterpret_cast<const float*>(buf + static_cast<size_t>(ds) * 48), drvLog[d]);
    }

    // Strand hair (pubic, head), lashes and cloth read a copied pose frame, not this buffer: write the
    // helper pose there too, or the hair keeps the game's helper pose while the skin takes ours.
    const bool toFrame = syncFrame && fs;
    uint32_t fsSeq = 0;
    if (toFrame) {
        fsSeq = fs->seq.load(std::memory_order_relaxed);
        fs->seq.store((fsSeq + 1u) | 1u, std::memory_order_release);
    }

    for (int k = 0; k < count; ++k) {
        const int16_t slot = actor.softBoneSlot[k];
        if (slot < 0 || slot >= n) continue;
        float* dst = reinterpret_cast<float*>(buf + static_cast<size_t>(slot) * 48);
        struct FrameOut {
            bool on; uintptr_t frame, map; int idx, total; ActorFrameSync* fs; const float* d;
            ~FrameOut() {
                if (!on || idx < 0 || !std::isfinite(d[0] + d[1] + d[2] + d[3] + d[4] + d[5] + d[6])) return;
                int wq = 0, wt = 0;
                uint16_t sq = 0, st = 0;
                guardedWriteFrameBone(frame, map, idx, total, 0, d, d + 4, &wq, &wt, &sq, &st);
                if (wq) fs->pushOverride(sq, true, d);
                if (wt) fs->pushOverride(st, false, d + 4);
                if (wq || wt) g_helperFrameWrites.fetch_add(1u, std::memory_order_relaxed);
            }
        } frameOut{toFrame, frame, map, actor.softBoneIdx[k], actor.totalBones, fs, dst};

        // Rules were learned on a female body (Lucia): on men the belly/pelvis offsets bulge (2026-12-18).
        const int rule = actor.penis.isMale ? -1 : actor.softBoneRule[k];
        if (rule >= 0 && rule < helper_rules::kHelperRuleCount &&
            applyHelperRule(rule, drvLog, drvOk, actor.softBoneDefQ[k], actor.softBoneDefT[k], dst)) {
            g_helperRuleApplied.fetch_add(1u, std::memory_order_relaxed);
        } else if (actor.softBoneIsGarment[k]) {
            if (dm && std::isfinite(dst[0] + dst[1] + dst[2] + dst[3] + dst[4] + dst[5] + dst[6])) {
                if (fresh) {
                    dm->qFilt[k][0] = dst[0]; dm->qFilt[k][1] = dst[1];
                    dm->qFilt[k][2] = dst[2]; dm->qFilt[k][3] = dst[3];
                    qmath::normalize(dm->qFilt[k]);
                    dm->tFilt[k][0] = dst[4]; dm->tFilt[k][1] = dst[5]; dm->tFilt[k][2] = dst[6];
                } else if (!sameFrame) {
                    float rq[4] = {dst[0], dst[1], dst[2], dst[3]};
                    const float dot = dm->qFilt[k][0] * rq[0] + dm->qFilt[k][1] * rq[1] +
                                      dm->qFilt[k][2] * rq[2] + dm->qFilt[k][3] * rq[3];
                    if (dot < 0.0f) {
                        rq[0] = -rq[0]; rq[1] = -rq[1]; rq[2] = -rq[2]; rq[3] = -rq[3];
                    }
                    dm->qFilt[k][0] += alpha * (rq[0] - dm->qFilt[k][0]);
                    dm->qFilt[k][1] += alpha * (rq[1] - dm->qFilt[k][1]);
                    dm->qFilt[k][2] += alpha * (rq[2] - dm->qFilt[k][2]);
                    dm->qFilt[k][3] += alpha * (rq[3] - dm->qFilt[k][3]);
                    qmath::normalize(dm->qFilt[k]);
                    dm->tFilt[k][0] += alpha * (dst[4] - dm->tFilt[k][0]);
                    dm->tFilt[k][1] += alpha * (dst[5] - dm->tFilt[k][1]);
                    dm->tFilt[k][2] += alpha * (dst[6] - dm->tFilt[k][2]);
                }
                dst[0] = dm->qFilt[k][0]; dst[1] = dm->qFilt[k][1];
                dst[2] = dm->qFilt[k][2]; dst[3] = dm->qFilt[k][3];
                dst[4] = dm->tFilt[k][0]; dst[5] = dm->tFilt[k][1]; dst[6] = dm->tFilt[k][2];
            }
        } else {
            dst[0] = actor.softBoneDefQ[k][0];
            dst[1] = actor.softBoneDefQ[k][1];
            dst[2] = actor.softBoneDefQ[k][2];
            dst[3] = actor.softBoneDefQ[k][3];
            dst[4] = actor.softBoneDefT[k][0];
            dst[5] = actor.softBoneDefT[k][1];
            dst[6] = actor.softBoneDefT[k][2];
        }

        if (dm && std::isfinite(dst[8] + dst[9] + dst[10])) {
            const float sx = std::clamp(dst[8],  0.25f, 3.0f);
            const float sy = std::clamp(dst[9],  0.25f, 3.0f);
            const float sz = std::clamp(dst[10], 0.25f, 3.0f);
            if (fresh) {
                dm->sFilt[k][0] = sx;
                dm->sFilt[k][1] = sy;
                dm->sFilt[k][2] = sz;
            } else if (!sameFrame) {
                dm->sFilt[k][0] += alpha * (sx - dm->sFilt[k][0]);
                dm->sFilt[k][1] += alpha * (sy - dm->sFilt[k][1]);
                dm->sFilt[k][2] += alpha * (sz - dm->sFilt[k][2]);
            }
            dst[8]  = dm->sFilt[k][0];
            dst[9]  = dm->sFilt[k][1];
            dst[10] = dm->sFilt[k][2];
        }
    }

    if (toFrame) fs->seq.store((fsSeq + 2u) & ~1u, std::memory_order_release);

    if (dm) {
        if (fresh) {
            dm->skelObj.store(skelObj, std::memory_order_release);
            dm->init = true;
        }
        if (!sameFrame) {
            dm->lastSec = nowSec;
        }
    }
}
inline std::atomic<uint32_t> g_copyJobTotal{0};
inline std::atomic<uint32_t> g_copyJobSynced{0};
inline std::atomic<uint32_t> g_copyJobSkippedIn{0};
inline std::atomic<uint32_t> g_copyJobMapped{0};
inline std::atomic<uint32_t> g_copyJobMappedHits{0};
inline std::atomic<uint32_t> g_otherSkelSameFrame{0};
inline std::atomic<uint32_t> g_frameAuthoredLast{0};
inline std::atomic<uint32_t> g_frameMappedLast{0};
inline std::atomic<uint32_t> g_jobFaults{0};

// One-shot bone authorship snapshot for Actor 1 (captured lock-free on pose thread, logged on script thread)
struct FrameAuthDiag {
    std::atomic<int> ready{0};   // 0=empty, 1=writing, 2=ready, 3=logged
    int rootTAuth = -1, rootQAuth = -1;
    int spRootTAuth = -1, spRootQAuth = -1;
    int pelvTAuth = -1, pelvQAuth = -1;
    int sp0QAuth = -1, sp1QAuth = -1, sp6QAuth = -1, headQAuth = -1;
    int unauthCount = 0;
    int16_t unauthBoneIdx[16] = {};
    uint8_t unauthSlot[16]    = {};
    // First 16 CopyJob events for Actor 1: tag ('I'=in, 'O'=out, 'S'=stored, 'M'=mapped, 'X'=other), lim
    std::atomic<int> evCount{0};
    char     evKind[16] = {};
    uint32_t evLim[16]  = {};
    // One-shot M:1584 pair table snapshot for Actor 1
    std::atomic<int> m1584Captured{0};
    int      m1584FromWf = 0;
    int      m1584ToWf   = 0;
    MappedCopyDiag m1584{};
};
inline FrameAuthDiag g_authDiag;

inline void clearFrameSyncAll() {
    for (int i = 0; i < kMaxActors; ++i) {
        const uint32_t s      = g_frameSync[i].seq.load(std::memory_order_relaxed);
        const uint32_t oddSeq = (s & 1u) ? s : (s + 1u);
        g_frameSync[i].seq.store(oddSeq, std::memory_order_release);
        g_frameSync[i].skelObj.store(0, std::memory_order_release);
        g_frameSync[i].owner.store(0, std::memory_order_release);
        g_frameSync[i].map.store(0, std::memory_order_release);
        g_frameSync[i].storedState.store(0, std::memory_order_release);
        g_frameSync[i].workFrameNext.store(0, std::memory_order_release);
        g_frameSync[i].boneCount = 0;
        g_frameSync[i].clearOverrides();
        g_frameSync[i].seq.store(oddSeq + 1u, std::memory_order_release);
    }
    g_authDiag.ready.store(0, std::memory_order_release);
    g_authDiag.evCount.store(0, std::memory_order_release);
    g_authDiag.m1584Captured.store(0, std::memory_order_release);
    resetSoftDamperAll();
}

// ============================================================================
//  Deterministic 2-Pass Softmax 2-Actor Contact IK (Zero-Heap, S_ent-Aware)
// ============================================================================
// Rotation-only Spine0-minus-Pelvis estimate in character space (Skyrim meters, unscaled): all a v1 clip has.
template <typename PoseT>
inline void guessSpine0Off(const PoseT& pose, float out[3]);

// Authored pelvis<->spine slide: stored (v2) Spine0 offset minus the rotation-only estimate (zero for v1 clips).
template <typename PoseT>
inline void calcSpine0Slide(const PoseT& pose, float out[3]) {
    out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f;
    if (!pose.hasSpine0Off) return;
    float guess[3];
    guessSpine0Off(pose, guess);
    for (int k = 0; k < 3; ++k) out[k] = pose.spine0Off[k] - guess[k];
}

// Visible-body slide limit (Skyrim meters). 8 cm is ~p99 of all source clips (mean 2 cm): real motion passes
// untouched while the ~1% of clips with 8..17 cm outliers cannot overstretch the GTA waist skin.
static constexpr float kMaxSpine0Slide = 0.08f;

// Translation of SKEL_Spine_Root for the GTA body: character space, world-scale meters (same scale as rootPos).
template <typename PoseT>
inline bool calcGtaSpineShift(const ActorPoseSlot& a, const PoseT& pose, float out[3]) {
    calcSpine0Slide(pose, out);
    const float len = math::vlen(out);
    if (!std::isfinite(len) || len < 1e-6f) return false;
    const float k = a.sceneScale * a.actorScale * a.alignScale * std::min(1.0f, kMaxSpine0Slide / len);
    out[0] *= k; out[1] *= k; out[2] *= k;
    return true;
}

template <typename PoseT>
__declspec(noinline) inline void blendPrevClipPose(const ActorPoseSlot& actor, float alpha, PoseT& pose) {
    PoseT prevPose{};
    actor.prevClip->sampleInto(actor.prevClipTime, prevPose, actor.prevClip->isLooping());

    // Blend the slide, not the raw offset: a lerp of offsets collapses the waist when the pelvis turns ~180 deg
    const bool blendSpine0 = pose.hasSpine0Off || prevPose.hasSpine0Off;
    float slideCur[3], slidePrev[3];
    if (blendSpine0) {
        calcSpine0Slide(pose, slideCur);
        calcSpine0Slide(prevPose, slidePrev);
    }

    for (int k = 0; k < 3; ++k) {
        pose.rootPos[k] = prevPose.rootPos[k] + alpha * (pose.rootPos[k] - prevPose.rootPos[k]);
    }
    qmath::slerp(prevPose.rootRotDelta, pose.rootRotDelta, alpha, pose.rootRotDelta);
    for (uint32_t s = 0; s < PoseT::kSlotCount; ++s) {
        if (pose.hasSlot[s] && prevPose.hasSlot[s]) {
            qmath::slerp(prevPose.qDelta[s], pose.qDelta[s], alpha, pose.qDelta[s]);
        } else if (prevPose.hasSlot[s] && !pose.hasSlot[s]) {
            const float idQ[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            qmath::slerp(prevPose.qDelta[s], idQ, alpha, pose.qDelta[s]);
            pose.hasSlot[s] = 1;
        }
    }
    if (blendSpine0) {
        guessSpine0Off(pose, pose.spine0Off);
        for (int k = 0; k < 3; ++k) pose.spine0Off[k] += slidePrev[k] + alpha * (slideCur[k] - slidePrev[k]);
        pose.hasSpine0Off = true;
    }
}

template <typename PoseT>
inline void sampleActorPoseInto(const ActorPoseSlot& actor, double nowSec, PoseT& pose) {
    if (!actor.clip) return;
    const float curTime = evalActorClipTime(actor, nowSec);
    actor.clip->sampleInto(curTime, pose, actor.looping);

    // Optional smooth SLERP crossfade from previous clip during scene transitions (noinline keeps hot stack tiny)
    if (actor.prevClip && actor.fadeDurationSec > 1e-4f) {
        const float elapsed = static_cast<float>(nowSec - actor.fadeStartQpcSec);
        if (elapsed >= 0.0f && elapsed < actor.fadeDurationSec) {
            const float alpha = std::clamp(elapsed / actor.fadeDurationSec, 0.0f, 1.0f);
            blendPrevClipPose(actor, alpha, pose);
        }
    }
}

inline void sampleActorPoseAt(const ActorPoseSlot& actor, double nowSec, SampledPose& pose) {
    sampleActorPoseInto(actor, nowSec, pose);
}

inline void sampleActorContactPoseAt(const ActorPoseSlot& actor, double nowSec, ContactPose& pose) {
    sampleActorPoseInto(actor, nowSec, pose);
}

// Canonical Skyrim rest bone offsets (meters) from OStim1PStandingM_0.hkx frame 0
static constexpr float kSkyRestOff[kContactJointCount][3] = {
    { 0.000000f,  0.000000f,  0.000000f}, // 0:  PELVIS (root)
    {-0.000045f, -0.074837f, +0.054192f}, // 1:  SPINE0 <- PELVIS (via qCom)
    {-0.000099f, -0.026777f, +0.122080f}, // 2:  SPINE1 <- SPINE0
    {-0.000146f, -0.012198f, +0.140387f}, // 3:  SPINE2 <- SPINE1
    {-0.000359f, +0.030540f, +0.313366f}, // 4:  NECK   <- SPINE2
    {-0.000199f, +0.026671f, +0.102187f}, // 5:  HEAD   <- NECK
    {-0.024400f, +0.110375f, +0.268554f}, // 6:  L_CLAVICLE <- SPINE2
    {-0.161111f, -0.108310f, -0.050631f}, // 7:  L_UPPERARM <- L_CLAVICLE
    {-0.066933f, -0.038404f, -0.316941f}, // 8:  L_FOREARM  <- L_UPPERARM
    {-0.051836f, +0.104524f, -0.197326f}, // 9:  L_HAND     <- L_FOREARM
    {+0.024979f, +0.110375f, +0.268554f}, // 10: R_CLAVICLE <- SPINE2
    {+0.161111f, -0.108310f, -0.050631f}, // 11: R_UPPERARM <- R_CLAVICLE
    {+0.066933f, -0.038404f, -0.316941f}, // 12: R_FOREARM  <- R_UPPERARM
    {+0.051836f, +0.104524f, -0.197326f}, // 13: R_HAND     <- R_FOREARM
    {-0.094500f, +0.000056f, +0.000392f}, // 14: L_THIGH    <- PELVIS
    {-0.024726f, +0.045234f, -0.505884f}, // 15: L_CALF     <- L_THIGH
    {-0.039613f, -0.076753f, -0.389828f}, // 16: L_FOOT     <- L_CALF
    {-0.009709f, +0.125146f, -0.086256f}, // 17: L_TOE0     <- L_FOOT
    {+0.094500f, +0.000056f, +0.000392f}, // 18: R_THIGH    <- PELVIS
    {+0.024726f, +0.045234f, -0.505884f}, // 19: R_CALF     <- R_THIGH
    {+0.039613f, -0.076753f, -0.389828f}, // 20: R_FOOT     <- R_CALF
    {+0.009709f, +0.125146f, -0.086256f}, // 21: R_TOE0     <- R_FOOT
    {-0.013988f, +0.017136f, -0.112784f}, // 22: L_PALM     <- L_HAND
    {+0.013988f, +0.017136f, -0.112784f}, // 23: R_PALM     <- R_HAND
    { 0.000000f,  0.000000f, +0.140000f}, // 24: HEAD_TOP   <- HEAD
};

static constexpr int8_t kSkyParent[kContactJointCount] = {
    -1,  0,  1,  2,  3,  4,
     3,  6,  7,  8,
     3, 10, 11, 12,
     0, 14, 15, 16,
     0, 18, 19, 20,
     9, 13,  5,
};

template <typename PoseT>
inline void guessSpine0Off(const PoseT& pose, float out[3]) {
    const float* qPelv = (pose.hasSlot[SLOT_PELVIS] != 0) ? pose.qDelta[SLOT_PELVIS] : pose.rootRotDelta;
    const float* qSp0  = (pose.hasSlot[SLOT_SPINE0] != 0) ? pose.qDelta[SLOT_SPINE0] : qPelv;
    float qCom[4];
    qmath::slerp(qPelv, qSp0, 0.5f, qCom);
    math::qrot(qCom, kSkyRestOff[1], out);
}

template <typename PoseT>
inline void reconstructSkyrimPose(const PoseT& pose,
                                  float actorScale,
                                  const float sceneOff[3],
                                  float sceneYawRad,
                                  float outSky[kContactJointCount][3],
                                  const float* yawPivotXY = nullptr) {
    const float sc = (actorScale > 0.25f) ? actorScale : 1.0f;
    outSky[0][0] = pose.rootPos[0] * sc;
    outSky[0][1] = pose.rootPos[1] * sc;
    outSky[0][2] = pose.rootPos[2] * sc;

    const float* qPelv = (pose.hasSlot[SLOT_PELVIS] != 0) ? pose.qDelta[SLOT_PELVIS] : pose.rootRotDelta;
    const float* qSp0  = (pose.hasSlot[SLOT_SPINE0] != 0) ? pose.qDelta[SLOT_SPINE0] : qPelv;
    float qCom[4];
    qmath::slerp(qPelv, qSp0, 0.5f, qCom);

    if (pose.hasSpine0Off) {
        for (int k = 0; k < 3; ++k) outSky[1][k] = outSky[0][k] + pose.spine0Off[k] * sc;
    } else {
        const float off[3] = {kSkyRestOff[1][0] * sc, kSkyRestOff[1][1] * sc, kSkyRestOff[1][2] * sc};
        float rotOff[3];
        math::qrot(qCom, off, rotOff);
        outSky[1][0] = outSky[0][0] + rotOff[0];
        outSky[1][1] = outSky[0][1] + rotOff[1];
        outSky[1][2] = outSky[0][2] + rotOff[2];
    }

    for (int s = 2; s < 22; ++s) {
        const int p = kSkyParent[s];
        const float* qP = (pose.hasSlot[p] != 0) ? pose.qDelta[p] : qPelv;
        const float off[3] = {kSkyRestOff[s][0] * sc, kSkyRestOff[s][1] * sc, kSkyRestOff[s][2] * sc};
        float rotOff[3];
        math::qrot(qP, off, rotOff);
        outSky[s][0] = outSky[p][0] + rotOff[0];
        outSky[s][1] = outSky[p][1] + rotOff[1];
        outSky[s][2] = outSky[p][2] + rotOff[2];
    }

    // L_PALM (22), R_PALM (23), HEAD_TOP (24)
    {
        const float* qLH = (pose.hasSlot[SLOT_L_HAND] != 0) ? pose.qDelta[SLOT_L_HAND] : qPelv;
        const float offL[3] = {
            kSkyRestOff[CJOINT_L_PALM][0] * sc,
            kSkyRestOff[CJOINT_L_PALM][1] * sc,
            kSkyRestOff[CJOINT_L_PALM][2] * sc,
        };
        float rotL[3];
        math::qrot(qLH, offL, rotL);
        outSky[CJOINT_L_PALM][0] = outSky[SLOT_L_HAND][0] + rotL[0];
        outSky[CJOINT_L_PALM][1] = outSky[SLOT_L_HAND][1] + rotL[1];
        outSky[CJOINT_L_PALM][2] = outSky[SLOT_L_HAND][2] + rotL[2];

        const float* qRH = (pose.hasSlot[SLOT_R_HAND] != 0) ? pose.qDelta[SLOT_R_HAND] : qPelv;
        const float offR[3] = {
            kSkyRestOff[CJOINT_R_PALM][0] * sc,
            kSkyRestOff[CJOINT_R_PALM][1] * sc,
            kSkyRestOff[CJOINT_R_PALM][2] * sc,
        };
        float rotR[3];
        math::qrot(qRH, offR, rotR);
        outSky[CJOINT_R_PALM][0] = outSky[SLOT_R_HAND][0] + rotR[0];
        outSky[CJOINT_R_PALM][1] = outSky[SLOT_R_HAND][1] + rotR[1];
        outSky[CJOINT_R_PALM][2] = outSky[SLOT_R_HAND][2] + rotR[2];

        const float* qHd = (pose.hasSlot[SLOT_HEAD] != 0) ? pose.qDelta[SLOT_HEAD] : pose.rootRotDelta;
        const float offH[3] = {
            kSkyRestOff[CJOINT_HEAD_TOP][0] * sc,
            kSkyRestOff[CJOINT_HEAD_TOP][1] * sc,
            kSkyRestOff[CJOINT_HEAD_TOP][2] * sc,
        };
        float rotH[3];
        math::qrot(qHd, offH, rotH);
        outSky[CJOINT_HEAD_TOP][0] = outSky[SLOT_HEAD][0] + rotH[0];
        outSky[CJOINT_HEAD_TOP][1] = outSky[SLOT_HEAD][1] + rotH[1];
        outSky[CJOINT_HEAD_TOP][2] = outSky[SLOT_HEAD][2] + rotH[2];
    }

    // Apply scene-local rotation (in-place around pelvis XY, matching applyActorTransform) & offset
    const float ox = sceneOff ? sceneOff[0] : 0.0f;
    const float oy = sceneOff ? sceneOff[1] : 0.0f;
    const float oz = sceneOff ? sceneOff[2] : 0.0f;
    if (std::fabs(sceneYawRad) > 1e-5f) {
        const float pivX = yawPivotXY ? yawPivotXY[0] : outSky[0][0];
        const float pivY = yawPivotXY ? yawPivotXY[1] : outSky[0][1];
        const float c = std::cos(sceneYawRad);
        const float s = std::sin(sceneYawRad);
        for (int j = 0; j < kContactJointCount; ++j) {
            const float rx = outSky[j][0] - pivX;
            const float ry = outSky[j][1] - pivY;
            outSky[j][0] = pivX + (c * rx - s * ry) + ox;
            outSky[j][1] = pivY + (s * rx + c * ry) + oy;
            outSky[j][2] += oz;
        }
    } else if (std::fabs(ox) > 1e-6f || std::fabs(oy) > 1e-6f || std::fabs(oz) > 1e-6f) {
        for (int j = 0; j < kContactJointCount; ++j) {
            outSky[j][0] += ox;
            outSky[j][1] += oy;
            outSky[j][2] += oz;
        }
    }
}

template <typename PoseT>
inline void evalGtaContactFK(const ActorPoseSlot& a,
                             const PoseT& pose,
                             float outGta[kContactJointCount][3],
                             float outShldr[2][3]   = nullptr,
                             float outElbow[2][3]   = nullptr,
                             float outWrist[2][3]   = nullptr,
                             float outUArmDir[2][3] = nullptr,
                             float outFArmDir[2][3] = nullptr) {
    const float S = (a.entityScale > 0.25f) ? a.entityScale : 1.0f;
    const ContactRigCache& rig = a.contactRig;

    float targetPelvChar[3];
    computeTargetPelvChar(a, pose.rootPos, pose.rootRotDelta, targetPelvChar);

    float nodeP[kContactNodeCount][3];
    float nodeQ[kContactNodeCount][4];

    // Node 0: SKEL_ROOT (placed at qBasis * targetPelvChar in GTA object-aligned world frame)
    math::qrot(a.qBasis, targetPelvChar, nodeP[0]);
    std::memcpy(nodeQ[0], rig.nodes[0].qEffBindObj, 16);

    const float* qPelvChar = (pose.hasSlot[SLOT_PELVIS] != 0) ? pose.qDelta[SLOT_PELVIS] : pose.rootRotDelta;

    // Same SKEL_Spine_Root translation as applyPoseToActor (pelvis & legs are siblings, so they stay put)
    float spShiftChar[3], spShiftObj[3] = {0.0f, 0.0f, 0.0f};
    if (a.spineRootSlot >= 0 && calcGtaSpineShift(a, pose, spShiftChar)) {
        math::qrot(a.qBasis, spShiftChar, spShiftObj);
    }

    for (int k = 1; k < kContactNodeCount; ++k) {
        const ContactNode& cn = rig.nodes[k];
        const int par = (cn.parNode >= 0 && cn.parNode < k) ? cn.parNode : 0;

        if (!cn.validBone) {
            std::memcpy(nodeP[k], nodeP[par], 12);
            std::memcpy(nodeQ[k], nodeQ[par], 16);
            continue;
        }

        const float scaledDefT[3] = {cn.defT[0] * S, cn.defT[1] * S, cn.defT[2] * S};
        float rotT[3];
        math::qrot(nodeQ[par], scaledDefT, rotT);
        nodeP[k][0] = nodeP[par][0] + rotT[0];
        nodeP[k][1] = nodeP[par][1] + rotT[1];
        nodeP[k][2] = nodeP[par][2] + rotT[2];
        if (cn.isSpineRoot) {
            for (int c = 0; c < 3; ++c) nodeP[k][c] += spShiftObj[c];
        }

        float qDeltaChar[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        bool  applyRot      = false;

        if (cn.isSpineRoot || cn.isPelvis) {
            std::memcpy(qDeltaChar, qPelvChar, 16);
            applyRot = true;
        } else {
            const bool hasA = (cn.slotA < PoseT::kSlotCount) && (pose.hasSlot[cn.slotA] != 0);
            const bool hasB = (cn.slotB < PoseT::kSlotCount) && (pose.hasSlot[cn.slotB] != 0);
            if (cn.slotA == cn.slotB) {
                if (hasA) {
                    std::memcpy(qDeltaChar, pose.qDelta[cn.slotA], 16);
                    applyRot = true;
                }
            } else {
                if (hasA && hasB) {
                    qmath::slerp(pose.qDelta[cn.slotA], pose.qDelta[cn.slotB], cn.blendT, qDeltaChar);
                    applyRot = true;
                } else if (hasA) {
                    std::memcpy(qDeltaChar, pose.qDelta[cn.slotA], 16);
                    applyRot = true;
                } else if (hasB) {
                    std::memcpy(qDeltaChar, pose.qDelta[cn.slotB], 16);
                    applyRot = true;
                }
            }
        }

        if (applyRot) {
            float tmp[4], qDeltaGta[4];
            math::qmul(a.qBasis, qDeltaChar, tmp);
            math::qmul(tmp, a.qBasisInv, qDeltaGta);
            math::qmul(qDeltaGta, cn.qEffBindObj, nodeQ[k]);
            qmath::normalize(nodeQ[k]);
        } else {
            std::memcpy(nodeQ[k], cn.qEffBindObj, 16);
        }
    }

    auto toChar = [&](const float objP[3], float outC[3]) {
        math::qrot(a.qBasisInv, objP, outC);
    };

    // Map 30 GTA nodes onto the 25 canonical contact joints (in actor's local char space)
    float hipObj[3];
    if (rig.nodes[22].validBone && rig.nodes[26].validBone) {
        hipObj[0] = 0.5f * (nodeP[22][0] + nodeP[26][0]);
        hipObj[1] = 0.5f * (nodeP[22][1] + nodeP[26][1]);
        hipObj[2] = 0.5f * (nodeP[22][2] + nodeP[26][2]);
    } else {
        std::memcpy(hipObj, nodeP[2], 12);
    }
    toChar(hipObj, outGta[SLOT_PELVIS]);

    // Fix #1: 0-bias anatomical height-matched spine interpolation for Spine0/1/2/Neck
    auto getSpineNodeObj = [&](int8_t idx) -> const float* {
        if (idx < 0) return hipObj;
        if (idx < kContactNodeCount && rig.nodes[idx].validBone) return nodeP[idx];
        return hipObj;
    };
    static constexpr uint8_t kSpineOutSlots[4] = {
        static_cast<uint8_t>(SLOT_SPINE0),
        static_cast<uint8_t>(SLOT_SPINE1),
        static_cast<uint8_t>(SLOT_SPINE2),
        static_cast<uint8_t>(SLOT_NECK),
    };
    for (int si = 0; si < 4; ++si) {
        const ContactSpineLerp& sl = rig.spineMap[si];
        const float* pA = getSpineNodeObj(sl.nodeA);
        const float* pB = getSpineNodeObj(sl.nodeB);
        const float a1 = 1.0f - sl.alpha;
        const float pObj[3] = {
            a1 * pA[0] + sl.alpha * pB[0],
            a1 * pA[1] + sl.alpha * pB[1],
            a1 * pA[2] + sl.alpha * pB[2],
        };
        toChar(pObj, outGta[kSpineOutSlots[si]]);
    }
    toChar(nodeP[13], outGta[SLOT_HEAD]);

    toChar(nodeP[14], outGta[SLOT_L_CLAVICLE]);
    toChar(nodeP[15], outGta[SLOT_L_UPPERARM]);
    toChar(nodeP[16], outGta[SLOT_L_FOREARM]);
    toChar(nodeP[17], outGta[SLOT_L_HAND]);

    toChar(nodeP[18], outGta[SLOT_R_CLAVICLE]);
    toChar(nodeP[19], outGta[SLOT_R_UPPERARM]);
    toChar(nodeP[20], outGta[SLOT_R_FOREARM]);
    toChar(nodeP[21], outGta[SLOT_R_HAND]);

    toChar(nodeP[22], outGta[SLOT_L_THIGH]);
    toChar(nodeP[23], outGta[SLOT_L_CALF]);
    toChar(nodeP[24], outGta[SLOT_L_FOOT]);
    toChar(nodeP[25], outGta[SLOT_L_TOE0]);

    toChar(nodeP[26], outGta[SLOT_R_THIGH]);
    toChar(nodeP[27], outGta[SLOT_R_CALF]);
    toChar(nodeP[28], outGta[SLOT_R_FOOT]);
    toChar(nodeP[29], outGta[SLOT_R_TOE0]);

    // L_PALM (22), R_PALM (23) from rigid hand-local palm offset scaled by S
    {
        const float lDef[3] = {rig.lPalmDefT[0] * S, rig.lPalmDefT[1] * S, rig.lPalmDefT[2] * S};
        float lRot[3];
        math::qrot(nodeQ[17], lDef, lRot);
        const float lObj[3] = {nodeP[17][0] + lRot[0], nodeP[17][1] + lRot[1], nodeP[17][2] + lRot[2]};
        toChar(lObj, outGta[CJOINT_L_PALM]);

        const float rDef[3] = {rig.rPalmDefT[0] * S, rig.rPalmDefT[1] * S, rig.rPalmDefT[2] * S};
        float rRot[3];
        math::qrot(nodeQ[21], rDef, rRot);
        const float rObj[3] = {nodeP[21][0] + rRot[0], nodeP[21][1] + rRot[1], nodeP[21][2] + rRot[2]};
        toChar(rObj, outGta[CJOINT_R_PALM]);
    }

    // HEAD_TOP (24): +headCrownOffset * S along head up axis
    {
        const float* qHd = (pose.hasSlot[SLOT_HEAD] != 0) ? pose.qDelta[SLOT_HEAD] : pose.rootRotDelta;
        const float crownLocal[3] = {0.0f, 0.0f, rig.headCrownOffset * S};
        float crownRot[3];
        math::qrot(qHd, crownLocal, crownRot);
        outGta[CJOINT_HEAD_TOP][0] = outGta[SLOT_HEAD][0] + crownRot[0];
        outGta[CJOINT_HEAD_TOP][1] = outGta[SLOT_HEAD][1] + crownRot[1];
        outGta[CJOINT_HEAD_TOP][2] = outGta[SLOT_HEAD][2] + crownRot[2];
    }

    // Transform into shared scene character frame (exact match to applyActorTransform:
    // entity rotates in-place by R_z(sceneLocalYawRad) around entityRootChar XY, then shifted by sceneLocalOff)
    const float ox = a.sceneLocalOff[0];
    const float oy = a.sceneLocalOff[1];
    const float oz = a.sceneLocalOff[2];
    if (std::fabs(a.sceneLocalYawRad) > 1e-5f) {
        const float pivX = a.useEntityRootPos ? a.entityRootChar[0] : 0.0f;
        const float pivY = a.useEntityRootPos ? a.entityRootChar[1] : 0.0f;
        const float c = std::cos(a.sceneLocalYawRad);
        const float s = std::sin(a.sceneLocalYawRad);
        for (int j = 0; j < kContactJointCount; ++j) {
            const float rx = outGta[j][0] - pivX;
            const float ry = outGta[j][1] - pivY;
            outGta[j][0] = pivX + (c * rx - s * ry) + ox;
            outGta[j][1] = pivY + (s * rx + c * ry) + oy;
            outGta[j][2] += oz;
        }
    } else if (std::fabs(ox) > 1e-6f || std::fabs(oy) > 1e-6f || std::fabs(oz) > 1e-6f) {
        for (int j = 0; j < kContactJointCount; ++j) {
            outGta[j][0] += ox;
            outGta[j][1] += oy;
            outGta[j][2] += oz;
        }
    }

    for (int side = 0; side < 2; ++side) {
        const int jSh = (side == 0) ? SLOT_L_UPPERARM : SLOT_R_UPPERARM;
        const int jEl = (side == 0) ? SLOT_L_FOREARM  : SLOT_R_FOREARM;
        const int jWr = (side == 0) ? SLOT_L_HAND     : SLOT_R_HAND;
        if (outShldr) std::memcpy(outShldr[side], outGta[jSh], 12);
        if (outElbow) std::memcpy(outElbow[side], outGta[jEl], 12);
        if (outWrist) std::memcpy(outWrist[side], outGta[jWr], 12);
        if (outUArmDir) {
            outUArmDir[side][0] = outGta[jEl][0] - outGta[jSh][0];
            outUArmDir[side][1] = outGta[jEl][1] - outGta[jSh][1];
            outUArmDir[side][2] = outGta[jEl][2] - outGta[jSh][2];
            math::vnorm(outUArmDir[side]);
        }
        if (outFArmDir) {
            outFArmDir[side][0] = outGta[jWr][0] - outGta[jEl][0];
            outFArmDir[side][1] = outGta[jWr][1] - outGta[jEl][1];
            outFArmDir[side][2] = outGta[jWr][2] - outGta[jEl][2];
            math::vnorm(outFArmDir[side]);
        }
    }
}

struct ContactSegDef {
    uint8_t jA;
    uint8_t jB;
    float   rFlesh;
    bool    isArm;    // true for L/R_FArm and L/R_Hand
    int8_t  armSide;  // 0 = left, 1 = right, -1 = non-arm
};

static constexpr int kPartnerSegCount = 16;
static constexpr ContactSegDef kPartnerSegs[kPartnerSegCount] = {
    { static_cast<uint8_t>(SLOT_HEAD),       static_cast<uint8_t>(CJOINT_HEAD_TOP), 0.11f,  false, -1 }, // 0: Head
    { static_cast<uint8_t>(SLOT_NECK),       static_cast<uint8_t>(SLOT_HEAD),       0.07f,  false, -1 }, // 1: Neck
    { static_cast<uint8_t>(SLOT_SPINE2),     static_cast<uint8_t>(SLOT_NECK),       0.135f, false, -1 }, // 2: UpperChest
    { static_cast<uint8_t>(SLOT_SPINE1),     static_cast<uint8_t>(SLOT_SPINE2),     0.14f,  false, -1 }, // 3: UpperTorso
    { static_cast<uint8_t>(SLOT_SPINE0),     static_cast<uint8_t>(SLOT_SPINE1),     0.13f,  false, -1 }, // 4: LowerTorso
    { static_cast<uint8_t>(SLOT_PELVIS),     static_cast<uint8_t>(SLOT_SPINE0),     0.15f,  false, -1 }, // 5: Pelvis
    { static_cast<uint8_t>(SLOT_L_UPPERARM), static_cast<uint8_t>(SLOT_L_FOREARM),  0.07f,  false, -1 }, // 6: L_UArm
    { static_cast<uint8_t>(SLOT_R_UPPERARM), static_cast<uint8_t>(SLOT_R_FOREARM),  0.07f,  false, -1 }, // 7: R_UArm
    { static_cast<uint8_t>(SLOT_L_FOREARM),  static_cast<uint8_t>(SLOT_L_HAND),     0.06f,  true,   0 }, // 8: L_FArm
    { static_cast<uint8_t>(SLOT_R_FOREARM),  static_cast<uint8_t>(SLOT_R_HAND),     0.06f,  true,   1 }, // 9: R_FArm
    { static_cast<uint8_t>(SLOT_L_HAND),     static_cast<uint8_t>(CJOINT_L_PALM),   0.06f,  true,   0 }, // 10: L_Hand
    { static_cast<uint8_t>(SLOT_R_HAND),     static_cast<uint8_t>(CJOINT_R_PALM),   0.06f,  true,   1 }, // 11: R_Hand
    { static_cast<uint8_t>(SLOT_L_THIGH),    static_cast<uint8_t>(SLOT_L_CALF),     0.11f,  false, -1 }, // 12: L_Thigh
    { static_cast<uint8_t>(SLOT_R_THIGH),    static_cast<uint8_t>(SLOT_R_CALF),     0.11f,  false, -1 }, // 13: R_Thigh
    { static_cast<uint8_t>(SLOT_L_CALF),     static_cast<uint8_t>(SLOT_L_FOOT),     0.07f,  false, -1 }, // 14: L_Calf
    { static_cast<uint8_t>(SLOT_R_CALF),     static_cast<uint8_t>(SLOT_R_FOOT),     0.07f,  false, -1 }, // 15: R_Calf
};

struct AvoidCapsule {
    float a[3];
    float b[3];
    float r;
};
static constexpr int kAvoidCapsPerPartner = 7;

inline void buildPartnerAvoidCapsules(const float joints[kContactJointCount][3],
                                      float posScale,
                                      float bodyScale,
                                      AvoidCapsule outCaps[kAvoidCapsPerPartner],
                                      const bodysurf::Rig* surf = nullptr,
                                      float entScale = 1.0f) {
    float hip[3], neck[3], p33[3], p67[3];
    for (int d = 0; d < 3; ++d) {
        hip[d]  = 0.5f * (joints[SLOT_L_THIGH][d] + joints[SLOT_R_THIGH][d]) * posScale;
        neck[d] = joints[SLOT_NECK][d] * posScale;
        const float span = neck[d] - hip[d];
        p33[d] = hip[d] + (1.0f / 3.0f) * span;
        p67[d] = hip[d] + (2.0f / 3.0f) * span;
    }
    const float S = (entScale > 0.25f) ? entScale : 1.0f;
    auto segRad = [&](int segIdx, float fallbackBase) -> float {
        if (surf && segIdx >= 0 && segIdx < bodysurf::kSegCount && surf->segs[segIdx].valid) {
            const int fam = bodysurf::kSegToFam[segIdx];
            if (fam >= 0) {
                return std::clamp(surf->segs[segIdx].c[0], bodysurf::kFamClamp[fam][0], bodysurf::kFamClamp[fam][1]) * S;
            }
        }
        return fallbackBase * bodyScale;
    };
    auto setCap = [&](int idx, const float pA[3], const float pB[3], float radius, bool preScaled) {
        for (int d = 0; d < 3; ++d) {
            outCaps[idx].a[d] = preScaled ? pA[d] : (pA[d] * posScale);
            outCaps[idx].b[d] = preScaled ? pB[d] : (pB[d] * posScale);
        }
        outCaps[idx].r = radius;
    };
    setCap(0, hip,                    p33,                     segRad(5,  0.140f), true);   // Pelvis
    setCap(1, p33,                    p67,                     segRad(3,  0.130f), true);   // MidTorso
    setCap(2, p67,                    neck,                    segRad(2,  0.125f), true);   // UpperChest
    setCap(3, joints[SLOT_L_UPPERARM], joints[SLOT_R_UPPERARM], 0.090f * bodyScale, false); // Shoulders
    setCap(4, joints[SLOT_HEAD],      joints[CJOINT_HEAD_TOP], 0.100f * bodyScale, false);  // Head
    setCap(5, joints[SLOT_L_THIGH],   joints[SLOT_L_CALF],     segRad(12, 0.090f), false);  // L_Thigh
    setCap(6, joints[SLOT_R_THIGH],   joints[SLOT_R_CALF],     segRad(13, 0.090f), false);  // R_Thigh
}

// C1-smooth excess-penetration push normal & magnitude (zero discontinuity at centerline crossing or onset)
inline bool computeCapsuleAvoidPush(const float c1G[3], const float c2G[3], float dG,
                                    const float c1S[3], const float c2S[3],
                                    float excess,
                                    float outDir[3],
                                    float& outMag) {
    const float wOn = math::smoothstep(0.002f, 0.012f, excess);
    if (wOn < 1e-4f) {
        outMag = 0.0f;
        return false;
    }
    const float vG[3] = {c1G[0] - c2G[0], c1G[1] - c2G[1], c1G[2] - c2G[2]};
    const float vS[3] = {c1S[0] - c2S[0], c1S[1] - c2S[1], c1S[2] - c2S[2]};
    const float nG = math::vlen(vG);
    const float nS = math::vlen(vS);
    const float wSky = math::smoothstep(0.008f, 0.020f, nS);

    if (wSky > 1e-4f) {
        const float invS = 1.0f / nS;
        const float dirS[3] = {vS[0] * invS, vS[1] * invS, vS[2] * invS};
        if (nG > 1e-4f) {
            const float invG = 1.0f / nG;
            const float dirG[3] = {vG[0] * invG, vG[1] * invG, vG[2] * invG};
            const float dotGS   = math::vdot(dirG, dirS);
            const float tCross  = math::smoothstep(0.35f, -0.05f, dotGS);
            const float tNear   = math::smoothstep(0.025f, 0.005f, nG);
            const float tDir    = std::max(tCross, tNear) * wSky;
            outDir[0] = (1.0f - tDir) * dirG[0] + tDir * dirS[0];
            outDir[1] = (1.0f - tDir) * dirG[1] + tDir * dirS[1];
            outDir[2] = (1.0f - tDir) * dirG[2] + tDir * dirS[2];
            if (!math::vnorm(outDir)) {
                outDir[0] = dirS[0]; outDir[1] = dirS[1]; outDir[2] = dirS[2];
            }
            const float magSame  = std::min(0.10f, excess);
            const float magCross = std::min(0.12f, excess + dG);
            const float tMag     = tCross * wSky;
            outMag = (magSame + tMag * (magCross - magSame)) * wOn;
        } else {
            outDir[0] = dirS[0]; outDir[1] = dirS[1]; outDir[2] = dirS[2];
            outMag = std::min(0.12f, excess + dG) * wOn;
        }
    } else {
        if (nG > 1e-4f) {
            const float invG = 1.0f / nG;
            outDir[0] = vG[0] * invG; outDir[1] = vG[1] * invG; outDir[2] = vG[2] * invG;
        } else {
            outDir[0] = 0.0f; outDir[1] = 0.0f; outDir[2] = 1.0f;
        }
        outMag = std::min(0.10f, excess) * wOn;
    }
    return outMag > 1e-5f;
}

inline void solveTwoBoneArmIK(const float pSh[3],
                              const float pEl[3],
                              const float pHa[3],
                              const float pTgt[3],
                              float L1,
                              float L2,
                              float weight,
                              float outEl[3],
                              float outHa[3],
                              float outQDu[4],
                              float outQDf[4],
                              const float* poleOverride = nullptr) {
    std::memcpy(outEl, pEl, 12);
    std::memcpy(outHa, pHa, 12);
    outQDu[0] = 0.0f; outQDu[1] = 0.0f; outQDu[2] = 0.0f; outQDu[3] = 1.0f;
    outQDf[0] = 0.0f; outQDf[1] = 0.0f; outQDf[2] = 0.0f; outQDf[3] = 1.0f;

    if (weight <= 1e-4f || L1 < 1e-4f || L2 < 1e-4f) return;

    const float tBlend[3] = {
        pHa[0] + weight * (pTgt[0] - pHa[0]),
        pHa[1] + weight * (pTgt[1] - pHa[1]),
        pHa[2] + weight * (pTgt[2] - pHa[2]),
    };
    float toT[3] = {tBlend[0] - pSh[0], tBlend[1] - pSh[1], tBlend[2] - pSh[2]};
    float dist   = math::vlen(toT);
    if (dist < 1e-5f || !std::isfinite(dist)) return;

    const float maxR = (L1 + L2) * 0.985f;
    const float minR = std::min(maxR * 0.5f, std::fabs(L1 - L2) + 0.04f);
    if (dist > maxR) {
        const float s = maxR / dist;
        toT[0] *= s; toT[1] *= s; toT[2] *= s;
        dist = maxR;
    } else if (dist < minR) {
        const float s = minR / dist;
        toT[0] *= s; toT[1] *= s; toT[2] *= s;
        dist = minR;
    }

    const float invDist = 1.0f / dist;
    const float dirT[3] = {toT[0] * invDist, toT[1] * invDist, toT[2] * invDist};

    const float cosA = std::clamp((L1 * L1 + dist * dist - L2 * L2) / (2.0f * L1 * dist), -1.0f, 1.0f);
    const float sinA = std::sqrt(std::max(0.0f, 1.0f - cosA * cosA));

    // Pole vector preserving current FK elbow bend plane (or overridden by capsule-avoidance pole deflection)
    const float fkU[3] = {pEl[0] - pSh[0], pEl[1] - pSh[1], pEl[2] - pSh[2]};
    const float fkF[3] = {pHa[0] - pEl[0], pHa[1] - pEl[1], pHa[2] - pEl[2]};
    const float fkH[3] = {pHa[0] - pSh[0], pHa[1] - pSh[1], pHa[2] - pSh[2]};
    const float fkHLen = math::vlen(fkH);

    float pole[3];
    if (poleOverride) {
        pole[0] = poleOverride[0];
        pole[1] = poleOverride[1];
        pole[2] = poleOverride[2];
    } else {
        float poleFk[3] = {0.0f, -1.0f, 0.0f};
        float fkHDir[3] = {0.0f,  0.0f, 0.0f};
        if (fkHLen > 1e-5f) {
            const float invH = 1.0f / fkHLen;
            fkHDir[0] = fkH[0] * invH; fkHDir[1] = fkH[1] * invH; fkHDir[2] = fkH[2] * invH;
            const float proj = math::vdot(fkU, fkHDir);
            poleFk[0] = fkU[0] - proj * fkHDir[0];
            poleFk[1] = fkU[1] - proj * fkHDir[1];
            poleFk[2] = fkU[2] - proj * fkHDir[2];
        }
        if (math::vlen(poleFk) > 1e-4f && fkHLen > 1e-5f) {
            float qSwing[4];
            math::shortestArcQuat(fkHDir, dirT, qSwing);
            math::qrot(qSwing, poleFk, pole);
        } else {
            pole[0] = 0.0f; pole[1] = -1.0f; pole[2] = -0.3f;
        }
    }

    const float pDot = math::vdot(pole, dirT);
    pole[0] -= pDot * dirT[0];
    pole[1] -= pDot * dirT[1];
    pole[2] -= pDot * dirT[2];
    if (!math::vnorm(pole)) {
        const float fb[3] = {
            0.0f,
            (std::fabs(dirT[1]) < 0.9f) ? -1.0f : 0.0f,
            (std::fabs(dirT[1]) < 0.9f) ?  0.0f : -1.0f,
        };
        const float fDot = math::vdot(fb, dirT);
        pole[0] = fb[0] - fDot * dirT[0];
        pole[1] = fb[1] - fDot * dirT[1];
        pole[2] = fb[2] - fDot * dirT[2];
        if (!math::vnorm(pole)) return;
    }

    const float newUDir[3] = {
        cosA * dirT[0] + sinA * pole[0],
        cosA * dirT[1] + sinA * pole[1],
        cosA * dirT[2] + sinA * pole[2],
    };
    outEl[0] = pSh[0] + L1 * newUDir[0];
    outEl[1] = pSh[1] + L1 * newUDir[1];
    outEl[2] = pSh[2] + L1 * newUDir[2];
    outHa[0] = pSh[0] + toT[0];
    outHa[1] = pSh[1] + toT[1];
    outHa[2] = pSh[2] + toT[2];

    float newFDir[3] = {outHa[0] - outEl[0], outHa[1] - outEl[1], outHa[2] - outEl[2]};
    if (!math::vnorm(newFDir)) return;

    math::shortestArcQuat(fkU, newUDir, outQDu);
    float fkFAfterU[3];
    math::qrot(outQDu, fkF, fkFAfterU);
    float qDfRel[4];
    math::shortestArcQuat(fkFAfterU, newFDir, qDfRel);
    math::qmul(qDfRel, outQDu, outQDf);
    qmath::normalize(outQDf);
}

// A lone actor gets contact IK (own body only) when a baked track of a solo scene is attached to it
inline bool soloContactIk(const ActorPoseSlot& a) {
    return a.contactTrack && a.contactTrack->actorCount == 1 && g_useContactTracks.load(std::memory_order_relaxed);
}
static_assert(contacts::kHandSegs == kPartnerSegCount && contacts::kMaxSlots == kMaxActors);

inline void clearFingerTurns(float q[2][5][3][4]) {
    for (int s = 0; s < 2; ++s)
        for (int f = 0; f < 5; ++f)
            for (int j = 0; j < 3; ++j) {
                q[s][f][j][0] = q[s][f][j][1] = q[s][f][j][2] = 0.0f;
                q[s][f][j][3] = 1.0f;
            }
}

}  // namespace ostim::skel

#include "body_ik.h"  // head/neck + leg IK (runs BEFORE hand contact IK + 7b/7c so legs/head never crash into arms!)

namespace ostim::skel {

// Compact worker-thread Contact IK solver (< 2.6 KB stack frame):
//   - Tracks up to kMaxIkActors=3 active actors (actorIdx at local slot 0 + up to 2 closest partners)
//   - Reuses a single posBuf[3][25][3] for skyPos then gtaPos (preserving only skyPalm[3][2][3])
//   - Uses lightweight 22-slot ContactPose (404 B) instead of 56-slot SampledPose (984 B)
__declspec(noinline) inline void solveActorContactIK(const ActivePoseState* st,
                                                     int actorIdx,
                                                     double nowSec,
                                                     const SampledPose& myPose,
                                                     float qIkClav[2][4],
                                                     float qIkUArm[2][4],
                                                     float qIkFArm[2][4],
                                                     float qIkHand[2][4],
                                                     float qIkFinger[2][5][3][4]) {
    clearFingerTurns(qIkFinger);
    for (int s = 0; s < 2; ++s) {
        qIkClav[s][0] = 0.0f; qIkClav[s][1] = 0.0f; qIkClav[s][2] = 0.0f; qIkClav[s][3] = 1.0f;
        qIkUArm[s][0] = 0.0f; qIkUArm[s][1] = 0.0f; qIkUArm[s][2] = 0.0f; qIkUArm[s][3] = 1.0f;
        qIkFArm[s][0] = 0.0f; qIkFArm[s][1] = 0.0f; qIkFArm[s][2] = 0.0f; qIkFArm[s][3] = 1.0f;
        qIkHand[s][0] = 0.0f; qIkHand[s][1] = 0.0f; qIkHand[s][2] = 0.0f; qIkHand[s][3] = 1.0f;
    }

    if (!g_enableContactIK.load(std::memory_order_relaxed)) return;
    if (!st || actorIdx < 0 || actorIdx >= st->actorCount || actorIdx >= kMaxActors) return;

    const int nActors = std::min(st->actorCount, kMaxActors);
    const ActorPoseSlot& me = st->actors[actorIdx];
    const bool useTracks = g_useContactTracks.load(std::memory_order_relaxed);
    const bool soloOk    = soloContactIk(me);
    if (nActors < 2 && !soloOk) return;
    if (!me.active || !me.clip || !me.contactRig.valid) return;

    static constexpr int kMaxIkActors  = 3;
    static constexpr int kMaxHandCands = 4;

    // Select actorIdx at local slot 0, plus up to (kMaxIkActors - 1) closest valid partners
    int   actorMap[kMaxIkActors]   = {actorIdx, -1, -1};
    float partnerDist2[kMaxIkActors] = {0.0f, 1e30f, 1e30f};
    int   localCount = 1;

    for (int i = 0; i < nActors; ++i) {
        if (i == actorIdx) continue;
        const ActorPoseSlot& a = st->actors[i];
        if (!a.active || !a.clip || !a.contactRig.valid) continue;
        const float dx = (a.entityRootChar[0] + a.sceneLocalOff[0]) - (me.entityRootChar[0] + me.sceneLocalOff[0]);
        const float dy = (a.entityRootChar[1] + a.sceneLocalOff[1]) - (me.entityRootChar[1] + me.sceneLocalOff[1]);
        const float dz = (a.entityRootChar[2] + a.sceneLocalOff[2]) - (me.entityRootChar[2] + me.sceneLocalOff[2]);
        float d2 = dx * dx + dy * dy + dz * dz;
        if (useTracks) d2 -= contacts::partnerPriority(me, a);  // a partner our hands hold beats a closer bystander
        if (localCount < kMaxIkActors) {
            actorMap[localCount]     = i;
            partnerDist2[localCount] = d2;
            ++localCount;
        } else {
            int farSlot = 1;
            for (int k = 2; k < kMaxIkActors; ++k) {
                if (partnerDist2[k] > partnerDist2[farSlot]) farSlot = k;
            }
            if (d2 < partnerDist2[farSlot]) {
                actorMap[farSlot]     = i;
                partnerDist2[farSlot] = d2;
            }
        }
    }
    if (localCount < 2 && !soloOk) return;

    // 1. Reconstruct Skyrim canonical poses into shared posBuf (reused for gtaPos after step 2!)
    float       posBuf[kMaxIkActors][kContactJointCount][3];
    float       skyPalm[kMaxIkActors][2][3];
    ContactPose cachedPartnerPose{};
    int         cachedPartnerLocal = -1;
    float       qPelvisAnim[kMaxIkActors][4] = {};  // clip pelvis rotation per local actor (fingertip surface fit)
    // Scene-space segment rotations for body_surface adaptation (12 compact slots -> 576 B on stack):
    // 0:HEAD, 1:NECK, 2:SPINE2, 3:SPINE1, 4:SPINE0, 5:PELVIS, 6:L_UARM, 7:R_UARM, 8:L_THIGH, 9:R_THIGH, 10:L_CALF, 11:R_CALF
    static constexpr int8_t kSegToRotBuf[kPartnerSegCount] = {
        0, 1, 2, 3, 4, 5, 6, 7, -1, -1, -1, -1, 8, 9, 10, 11,
    };
    static constexpr uint8_t kRotBufSlot[12] = {
        static_cast<uint8_t>(SLOT_HEAD),       static_cast<uint8_t>(SLOT_NECK),
        static_cast<uint8_t>(SLOT_SPINE2),     static_cast<uint8_t>(SLOT_SPINE1),
        static_cast<uint8_t>(SLOT_SPINE0),     static_cast<uint8_t>(SLOT_PELVIS),
        static_cast<uint8_t>(SLOT_L_UPPERARM), static_cast<uint8_t>(SLOT_R_UPPERARM),
        static_cast<uint8_t>(SLOT_L_THIGH),    static_cast<uint8_t>(SLOT_R_THIGH),
        static_cast<uint8_t>(SLOT_L_CALF),     static_cast<uint8_t>(SLOT_R_CALF),
    };
    float       qSegScene[kMaxIkActors][12][4] = {};
    float       qHandScene[kMaxIkActors][2][4] = {};

    auto makeYawQ = [](float yawRad, float qOut[4]) {
        const float h = 0.5f * yawRad;
        qOut[0] = 0.0f; qOut[1] = 0.0f; qOut[2] = std::sin(h); qOut[3] = std::cos(h);
    };
    auto fillSegRots = [&](int li, const auto& pSrc, float yawRad) {
        float qY[4];
        makeYawQ(yawRad, qY);
        const float* qP = (pSrc.hasSlot[SLOT_PELVIS] != 0) ? pSrc.qDelta[SLOT_PELVIS] : pSrc.rootRotDelta;
        for (int ri = 0; ri < 12; ++ri) {
            const uint8_t sl = kRotBufSlot[ri];
            const float* qS  = (pSrc.hasSlot[sl] != 0) ? pSrc.qDelta[sl] : qP;
            math::qmul(qY, qS, qSegScene[li][ri]);
            qmath::normalize(qSegScene[li][ri]);
        }
        for (int hs = 0; hs < 2; ++hs) {
            const uint8_t hsl = (hs == 0) ? static_cast<uint8_t>(SLOT_L_HAND) : static_cast<uint8_t>(SLOT_R_HAND);
            const float* qH   = (pSrc.hasSlot[hsl] != 0) ? pSrc.qDelta[hsl] : qP;
            math::qmul(qY, qH, qHandScene[li][hs]);
            qmath::normalize(qHandScene[li][hs]);
        }
    };

    for (int li = 0; li < localCount; ++li) {
        const ActorPoseSlot& a = st->actors[actorMap[li]];
        const float invSc = (a.sceneScale > 0.25f) ? (1.0f / a.sceneScale) : 1.0f;
        const float skyOff[3] = {
            a.sceneLocalOff[0] * invSc,
            a.sceneLocalOff[1] * invSc,
            a.sceneLocalOff[2] * invSc,
        };
        const float skyPiv[2] = {
            a.useEntityRootPos ? a.entityRootChar[0] * invSc : 0.0f,
            a.useEntityRootPos ? a.entityRootChar[1] * invSc : 0.0f,
        };
        if (li == 0) {
            reconstructSkyrimPose(myPose, a.actorScale, skyOff, a.sceneLocalYawRad, posBuf[0], skyPiv);
            std::memcpy(qPelvisAnim[0], myPose.hasSlot[SLOT_PELVIS] ? myPose.qDelta[SLOT_PELVIS] : myPose.rootRotDelta, 16);
            fillSegRots(0, myPose, a.sceneLocalYawRad);
        } else {
            cachedPartnerPose = ContactPose{};
            sampleActorContactPoseAt(a, nowSec, cachedPartnerPose);
            cachedPartnerLocal = li;
            reconstructSkyrimPose(cachedPartnerPose, a.actorScale, skyOff, a.sceneLocalYawRad, posBuf[li], skyPiv);
            std::memcpy(qPelvisAnim[li], cachedPartnerPose.hasSlot[SLOT_PELVIS] ? cachedPartnerPose.qDelta[SLOT_PELVIS]
                                                                                 : cachedPartnerPose.rootRotDelta, 16);
            fillSegRots(li, cachedPartnerPose, a.sceneLocalYawRad);
        }
        // Canonical Skyrim palm center (0.55 * knuckles, 0.852 female hand scale — matches bake_contacts.py & GTA 0.55 palm!)
        bodysurf::skyPalmCenter(0, a.penis.isMale, a.actorScale, posBuf[li][SLOT_L_HAND], qHandScene[li][0], skyPalm[li][0]);
        bodysurf::skyPalmCenter(1, a.penis.isMale, a.actorScale, posBuf[li][SLOT_R_HAND], qHandScene[li][1], skyPalm[li][1]);
    }

    // 2. Detect partner contact candidates per hand (check local slot 0 FIRST for fast no-contact early-out!)
    struct HandCand {
        int8_t  partnerLocal;
        uint8_t segIdx;
        uint8_t isArm;
        uint8_t pad;
        float   t;
        float   score;
        float   w;
        float   pOff[3];
    };

    HandCand cands[kMaxIkActors][2][kMaxHandCands];
    int      candCount[kMaxIkActors][2] = {};
    bool     domIsArm[kMaxIkActors][2]  = {};

    // Baked contacts per hand. Target, segment and strength come from the track; where along the segment and how far
    // off it is read from the live Skyrim pose, so strokes keep the animator's motion exactly.
    struct BakedCand {
        int8_t  local;
        uint8_t segIdx;
        uint8_t flags;   // contacts::ContactFlags
        float   w;
        float   t;
        float   pOff[3];
    };
    BakedCand baked[kMaxIkActors][2][contacts::kMaxHandTargets];
    uint8_t   bakedCount[kMaxIkActors][2] = {};
    bodysurf::SkySample bakedSurf[2][contacts::kMaxHandTargets] = {};  // Actor 0 only (144 B)
    const bool useBodySurf = bodysurf::g_enabled.load(std::memory_order_relaxed);
    auto addBaked = [&](int ai, int side, float clipSec) {
        contacts::HandTarget ht[contacts::kMaxHandTargets];
        const int n = contacts::gatherHandTargets(*st, actorMap[ai], nActors, side, nowSec, clipSec, ht);
        for (int k = 0; k < n; ++k) {
            int bl = -1;
            for (int li = 0; li < localCount; ++li) if (actorMap[li] == ht[k].actorIdx) bl = li;
            const ContactSegDef& seg = kPartnerSegs[ht[k].segment];
            if (bl < 0 || (bl == ai && seg.isArm)) continue;
            const int slotIdx = bakedCount[ai][side]++;
            BakedCand& b = baked[ai][side][slotIdx];
            b.local  = static_cast<int8_t>(bl);
            b.segIdx = ht[k].segment;
            b.flags  = ht[k].flags;
            b.w      = ht[k].w;
            // Anchor on canonical Skyrim palm center (matches GTA 0.55*knuckle center — eliminates +37mm forward shove!)
            const float* pPalm = skyPalm[ai][side];
            float cp[3];
            math::closestPointOnSegment(pPalm, posBuf[bl][seg.jA], posBuf[bl][seg.jB], cp, b.t);
            for (int d = 0; d < 3; ++d) b.pOff[d] = pPalm[d] - cp[d];

            // Capture Skyrim (s, theta, R_src, rhoSkin) for runtime surface seating & custom-body adaptation (Actor 0)
            if (ai == 0 && useBodySurf && (b.flags & contacts::CF_SURFACE_ADAPT) != 0) {
                const int8_t rbi = kSegToRotBuf[b.segIdx];
                if (rbi >= 0) {
                    const ActorPoseSlot& tgt = st->actors[actorMap[bl]];
                    const contacts::SurfaceProfile* srcSurf = contacts::actorSurface(tgt.contactTrack, tgt.sceneSlot);
                    if (!srcSurf) srcSurf = contacts::actorSurface(tgt.prevContactTrack, tgt.prevSceneSlot);
                    if (srcSurf && tgt.contactRig.surface.segs[b.segIdx].valid) {
                        const float* pWrist = posBuf[0][side == 0 ? SLOT_L_HAND : SLOT_R_HAND];
                        const bool isMLock  = (b.flags & contacts::CF_MOTION_LOCK) != 0;
                        bakedSurf[side][slotIdx] = bodysurf::sampleSkyrimContact(
                            b.segIdx, side, me.penis.isMale, me.actorScale,
                            pWrist, qHandScene[0][side],
                            posBuf[bl][seg.jA], qSegScene[bl][rbi],
                            tgt.actorScale, srcSurf, isMLock);
                    }
                }
            }
        }
    };

    // Unbaked-clip fallback only: when contact_tracks.bin v2 is present for this actor, the legacy distance-only
    // magnet is retired so intentionally hovering/free hands (and rejected floating outliers) are never grabbed!
    static constexpr int kSelfTargetSegs[4] = {5, 4, 12, 13};

    auto detectForActor = [&](int ai) {
        const ActorPoseSlot& self = st->actors[actorMap[ai]];
        const float clipSec = (self.contactTrack || self.prevContactTrack) ? evalActorClipTime(self, nowSec) : -1.0f;
        const bool hasTrack = useTracks && (self.contactTrack != nullptr || self.prevContactTrack != nullptr) && clipSec >= 0.0f;
        if (hasTrack) {
            for (int side = 0; side < 2; ++side) {
                candCount[ai][side] = 0;
                domIsArm[ai][side]  = false;
                addBaked(ai, side, clipSec);
            }
            return;
        }
        // Fallback for unbaked custom clips with no contact track (tight skin-band reach: 5.5 cm, never 14 cm)
        for (int side = 0; side < 2; ++side) {
            const float* pWrist = posBuf[ai][side == 0 ? SLOT_L_HAND : SLOT_R_HAND];
            const float* pPalm  = skyPalm[ai][side];
            int   cnt     = 0;
            float bestSc  = 1e9f;
            bool  bestArm = false;

            for (int bi = 0; bi < localCount; ++bi) {
                if (bi == ai) continue;
                for (int si = 0; si < kPartnerSegCount; ++si) {
                    const ContactSegDef& seg = kPartnerSegs[si];
                    const float* sA = posBuf[bi][seg.jA];
                    const float* sB = posBuf[bi][seg.jB];

                    float cpP[3], cpW[3], tP = 0.0f, tW = 0.0f;
                    math::closestPointOnSegment(pPalm,  sA, sB, cpP, tP);
                    math::closestPointOnSegment(pWrist, sA, sB, cpW, tW);

                    const float dPv[3] = {pPalm[0] - cpP[0], pPalm[1] - cpP[1], pPalm[2] - cpP[2]};
                    const float dWv[3] = {pWrist[0] - cpW[0], pWrist[1] - cpW[1], pWrist[2] - cpW[2]};
                    const float dp = math::vlen(dPv);
                    const float dw = math::vlen(dWv);

                    float dUse = dp, tUse = tP;
                    const float* cpUse = cpP;
                    if (dw < dp) { dUse = dw; tUse = tW; cpUse = cpW; }

                    const float clr = dUse - seg.rFlesh;
                    const float w   = 1.0f - math::smoothstep(0.015f, 0.055f, clr);
                    const float sc  = std::max(0.0f, clr) + 0.50f * dUse;

                    if (sc < bestSc) { bestSc = sc; bestArm = seg.isArm; }
                    if (w > 1e-4f) {
                        HandCand hc{};
                        hc.partnerLocal = static_cast<int8_t>(bi);
                        hc.segIdx       = static_cast<uint8_t>(si);
                        hc.isArm        = seg.isArm ? 1u : 0u;
                        hc.pad          = 0u;
                        hc.t            = tUse;
                        hc.score        = sc;
                        hc.w            = w;
                        hc.pOff[0]      = pPalm[0] - cpUse[0];
                        hc.pOff[1]      = pPalm[1] - cpUse[1];
                        hc.pOff[2]      = pPalm[2] - cpUse[2];
                        if (cnt < kMaxHandCands) {
                            cands[ai][side][cnt++] = hc;
                        } else {
                            int worstIdx = 0;
                            for (int k = 1; k < kMaxHandCands; ++k) {
                                if (cands[ai][side][k].score > cands[ai][side][worstIdx].score) worstIdx = k;
                            }
                            if (hc.score < cands[ai][side][worstIdx].score) cands[ai][side][worstIdx] = hc;
                        }
                    }
                }
            }
            if (ai == 0) {
                for (int sidx = 0; sidx < 4; ++sidx) {
                    const ContactSegDef& seg = kPartnerSegs[kSelfTargetSegs[sidx]];
                    const float* sA = posBuf[ai][seg.jA];
                    const float* sB = posBuf[ai][seg.jB];
                    float cpP[3], cpW[3], tP = 0.0f, tW = 0.0f;
                    math::closestPointOnSegment(pPalm,  sA, sB, cpP, tP);
                    math::closestPointOnSegment(pWrist, sA, sB, cpW, tW);
                    const float dPv[3] = {pPalm[0] - cpP[0], pPalm[1] - cpP[1], pPalm[2] - cpP[2]};
                    const float dWv[3] = {pWrist[0] - cpW[0], pWrist[1] - cpW[1], pWrist[2] - cpW[2]};
                    const float dp = math::vlen(dPv), dw = math::vlen(dWv);
                    float dUse = dp, tUse = tP;
                    const float* cpUse = cpP;
                    if (dw < dp) { dUse = dw; tUse = tW; cpUse = cpW; }
                    const float clr = dUse - seg.rFlesh;
                    const float w   = 1.0f - math::smoothstep(0.015f, 0.055f, clr);
                    if (w > 1e-4f) {
                        HandCand hc{};
                        hc.partnerLocal = static_cast<int8_t>(ai);
                        hc.segIdx       = static_cast<uint8_t>(kSelfTargetSegs[sidx]);
                        hc.isArm        = 0u;
                        hc.t            = tUse;
                        hc.score        = std::max(0.0f, clr) + 0.50f * dUse;
                        hc.w            = w;
                        hc.pOff[0]      = pPalm[0] - cpUse[0];
                        hc.pOff[1]      = pPalm[1] - cpUse[1];
                        hc.pOff[2]      = pPalm[2] - cpUse[2];
                        if (cnt < kMaxHandCands) cands[ai][side][cnt++] = hc;
                    }
                }
            }
            candCount[ai][side] = cnt;
            domIsArm[ai][side]  = (cnt > 0) ? bestArm : false;
        }
    };

    detectForActor(0);

    // Fix #4: Allow capsule avoidance even when candCount[0] == 0; only early-out when no partner is within 1.5m
    bool anyPartnerNear = (localCount < 2);  // solo: own body is always near
    const float mySceneSc = (me.sceneScale > 0.25f) ? me.sceneScale : 1.0f;
    for (int li = 1; li < localCount; ++li) {
        const float ptSc = (st->actors[actorMap[li]].sceneScale > 0.25f) ? st->actors[actorMap[li]].sceneScale : mySceneSc;
        const float dx = posBuf[li][SLOT_PELVIS][0] * ptSc - posBuf[0][SLOT_PELVIS][0] * mySceneSc;
        const float dy = posBuf[li][SLOT_PELVIS][1] * ptSc - posBuf[0][SLOT_PELVIS][1] * mySceneSc;
        const float dz = posBuf[li][SLOT_PELVIS][2] * ptSc - posBuf[0][SLOT_PELVIS][2] * mySceneSc;
        if (dx * dx + dy * dy + dz * dz <= 1.5f * 1.5f) {
            anyPartnerNear = true;
            break;
        }
    }
    auto hasContact = [&](int ai, int side) { return candCount[ai][side] > 0 || bakedCount[ai][side] > 0; };
    const bool hasMyContact = hasContact(0, 0) || hasContact(0, 1);
    if (!anyPartnerNear && !hasMyContact) {
        return;  // Fast early-out: no partner within 1.5m and neither hand near any partner segment
    }
    if (hasMyContact) {
        for (int li = 1; li < localCount; ++li) {
            detectForActor(li);
        }
    }

    // Preserve Actor 0's Skyrim*sceneScale wrist positions for self_touch before reusing posBuf!
    float skyMyHa[2][3];
    for (int side = 0; side < 2; ++side) {
        const int jHa = (side == 0) ? SLOT_L_HAND : SLOT_R_HAND;
        for (int d = 0; d < 3; ++d) skyMyHa[side][d] = posBuf[0][jHa][d] * mySceneSc;
    }

    // Geometric detection of authored Skyrim vaginal finger penetration (Index/Middle/Ring fingertips >1.5-3.8 cm
    // inside any female actor's Skyrim vaginal canal: 3BA Pussy02 = (0, -0.012, -0.060), axis = (0, +0.070, +0.998)).
    // Distinguishes true internal vaginal penetration (FFM 69) from exterior clitoral/pubic rubbing (self_touch)
    // and buttocks (FFM 69-5) purely from authored 3D geometry — works identically on naked & bikini peds!
    float vagPenW[2]     = {0.0f, 0.0f};
    int   vagPenLocal[2] = {-1, -1};
    {
        float qMyYaw[4];
        makeYawQ(me.sceneLocalYawRad, qMyYaw);
        const float hSc = ((me.actorScale > 0.25f) ? me.actorScale : 1.0f) *
                          (me.penis.isMale ? 1.0f : selftouch::kFemaleHandScale);
        for (int side = 0; side < 2; ++side) {
            const uint32_t jHa    = (side == 0) ? SLOT_L_HAND : SLOT_R_HAND;
            const uint32_t firstF = (side == 0) ? SLOT_L_THUMB0 : SLOT_R_THUMB0;
            const float    mx     = (side == 0) ? 1.0f : -1.0f;
            float tipScene[3][3], dirScene[3][3];
            for (int fi = 1; fi <= 3; ++fi) {
                const uint32_t fs = firstF + 3u * static_cast<uint32_t>(fi);
                float qF[3][4];
                for (int j = 0; j < 3; ++j) {
                    const uint32_t sl = fs + static_cast<uint32_t>(j);
                    if (myPose.hasSlot[sl] != 0) {
                        math::qmul(qMyYaw, myPose.qDelta[sl], qF[j]);
                        qmath::normalize(qF[j]);
                    } else {
                        std::memcpy(qF[j], (j == 0) ? qHandScene[0][side] : qF[j - 1], 16);
                    }
                }
                const float b[3]  = {mx * selftouch::kSkyBase[fi][0], selftouch::kSkyBase[fi][1], selftouch::kSkyBase[fi][2]};
                const float v0[3] = {mx * selftouch::kSkySeg[fi][0][0], selftouch::kSkySeg[fi][0][1], selftouch::kSkySeg[fi][0][2]};
                const float v1[3] = {mx * selftouch::kSkySeg[fi][1][0], selftouch::kSkySeg[fi][1][1], selftouch::kSkySeg[fi][1][2]};
                float rB[3], r0[3], r1[3], r2[3];
                math::qrot(qHandScene[0][side], b, rB);
                math::qrot(qF[0], v0, r0);
                math::qrot(qF[1], v1, r1);
                math::qrot(qF[2], v1, r2);
                for (int d = 0; d < 3; ++d) {
                    const float chord = r0[d] + r1[d] + selftouch::kTipFrac * r2[d];
                    tipScene[fi - 1][d] = posBuf[0][jHa][d] + hSc * (rB[d] + chord);
                    dirScene[fi - 1][d] = chord;
                }
                math::vnorm(dirScene[fi - 1]);
            }
            for (int bi = 0; bi < localCount; ++bi) {
                const ActorPoseSlot& b = st->actors[actorMap[bi]];
                if (b.penis.isMale) continue;
                const float bAct = (b.actorScale > 0.25f) ? b.actorScale : 1.0f;
                const float invB = 1.0f / bAct;
                float qPInv[4];
                math::qconj(qSegScene[bi][5], qPInv);
                float maxW = 0.0f;
                for (int ti = 0; ti < 3; ++ti) {
                    float diff[3], loc[3], dLoc[3];
                    for (int d = 0; d < 3; ++d) diff[d] = tipScene[ti][d] - posBuf[bi][SLOT_PELVIS][d];
                    math::qrot(qPInv, diff, loc);
                    math::qrot(qPInv, dirScene[ti], dLoc);
                    loc[0] *= invB; loc[1] *= invB; loc[2] *= invB;
                    // Skyrim 3BA Pussy02 opening = (0, -0.012, -0.060), canal axis = (0, +0.070, +0.998)
                    const float dx    = loc[0];
                    const float dy    = loc[1] + 0.012f;
                    const float dz    = loc[2] + 0.060f;
                    const float tAx   = 0.0697565f * dy + 0.9975641f * dz;
                    const float pPer  = 0.9975641f * dy - 0.0697565f * dz;
                    const float axDot = 0.0697565f * dLoc[1] + 0.9975641f * dLoc[2];
                    const float inX   = 1.0f - math::smoothstep(0.028f, 0.048f, std::fabs(dx));
                    const float inY   = 1.0f - math::smoothstep(0.022f, 0.038f, std::fabs(pPer));
                    const float inD   = math::smoothstep(0.015f, 0.038f, tAx)
                                      * (1.0f - math::smoothstep(0.115f, 0.155f, tAx));
                    const float inDir = math::smoothstep(0.15f, 0.50f, axDot);
                    maxW = std::max(maxW, inX * inY * inD * inDir);
                }
                if (maxW > vagPenW[side]) {
                    vagPenW[side]     = maxW;
                    vagPenLocal[side] = bi;
                }
            }
        }
    }
    // Hand on a woman's groin / belly: fit the fingertips instead of the knuckles (the marks are from a female body).
    // The touched body is her own (a woman's own hand) or a female partner's when the baked contact is genital
    // (fingering / rubbing, user item 7: the knuckle offset from the pelvis bone sank the fingertips ~4-5 cm into
    // the GTA body, whose pubis stands further in front of the hip joints than Skyrim's).
    const selftouch::Rig& handRig = me.contactRig.touch;
    auto yawOf = [&](int li) { return st->actors[actorMap[li]].sceneLocalYawRad; };
    auto toChar  = [](float yaw, const float v[3], float o[3]) {
        const float c = std::cos(yaw), s = std::sin(yaw);
        o[0] = c * v[0] + s * v[1]; o[1] = c * v[1] - s * v[0]; o[2] = v[2];
    };
    auto toScene = [](float yaw, const float v[3], float o[3]) {
        const float c = std::cos(yaw), s = std::sin(yaw);
        o[0] = c * v[0] - s * v[1]; o[1] = c * v[1] + s * v[0]; o[2] = v[2];
    };
    auto reYaw = [&](float fromYaw, float toYaw, float v[3]) {  // character axes of one actor -> of another
        if (std::fabs(fromYaw - toYaw) < 1e-5f) return;
        float s[3];
        toScene(fromYaw, v, s);
        toChar(toYaw, s, v);
    };
    int  touchLocal[2] = {-1, -1};  // local actor whose groin the hand touches
    auto isTouch = [&](const BakedCand& c, int side) {
        return c.local == touchLocal[side] && (c.segIdx == 4 || c.segIdx == 5);  // LowerTorso, Pelvis
    };
    selftouch::Hand touchHand[2];
    float           touchWrist[2][3] = {};            // Skyrim wrist from the hips, later the GTA wrist in the scene
    float           touchFit[2]      = {0.0f, 0.0f};  // how much the fingertip target replaces the knuckle one
    float           touchW[2]        = {0.0f, 0.0f};  // contact weight
    if (selftouch::g_enabled.load(std::memory_order_relaxed)) {
        for (int side = 0; side < 2; ++side) {
            float best = 0.0f;
            for (int k = 0; k < bakedCount[0][side]; ++k) {
                const BakedCand& c = baked[0][side][k];
                if (c.segIdx != 4 && c.segIdx != 5) continue;
                const ActorPoseSlot& b = st->actors[actorMap[c.local]];
                const bool okBody = !b.penis.isMale && b.contactRig.touch.pelvisOk &&
                                    (c.local == 0 ? !me.penis.isMale : (c.flags & contacts::CF_GENITAL) != 0);
                if (okBody && c.w > best) {
                    best             = c.w;
                    touchLocal[side] = c.local;
                }
            }
            if (touchLocal[side] < 0) continue;
            for (int k = 0; k < bakedCount[0][side]; ++k) {
                if (isTouch(baked[0][side][k], side)) touchW[side] += baked[0][side][k].w;
            }
            if (touchW[side] < 1e-4f) continue;
            const int   tl   = touchLocal[side];
            const float tlSc = (st->actors[actorMap[tl]].sceneScale > 0.25f) ? st->actors[actorMap[tl]].sceneScale : mySceneSc;
            selftouch::prepareHand(myPose, handRig, side, (me.actorScale > 0.25f) ? me.actorScale : 1.0f,
                                   (me.entityScale > 0.25f) ? me.entityScale : 1.0f, touchHand[side],
                                   me.penis.isMale ? 1.0f : selftouch::kFemaleHandScale);
            float v[3];
            for (int d = 0; d < 3; ++d) v[d] = skyMyHa[side][d] - posBuf[tl][SLOT_PELVIS][d] * tlSc;
            toChar(yawOf(tl), v, touchWrist[side]);
        }
    }

    // 3. Evaluate S_ent-scaled GTA FK in shared scene frame, reusing posBuf!
    //    CRITICAL: Apply each actor's cached BodyIK (head/neck + legs) BEFORE evalGtaContactFK AND refresh qSegScene
    //    so hand targets, Step 7b full-limb avoidance, and Step 7c finger un-curling ALL operate on the EXACT FINAL
    //    in-game head/chest/thigh/calf positions and orientations (prevents leg IK from crashing thighs into arms!).
    const uint32_t bMode = diag::off(diag::kIk) ? 0u : bodyIkMode();
    for (int li = 0; li < localCount; ++li) {
        const ActorPoseSlot& a = st->actors[actorMap[li]];
        if (li == 0) {
            if (bMode != 0u) {
                ContactPose myGta{};
                std::memcpy(myGta.rootPos,      myPose.rootPos,      12);
                std::memcpy(myGta.rootRotDelta, myPose.rootRotDelta, 16);
                std::memcpy(myGta.spine0Off,    myPose.spine0Off,    12);
                myGta.hasSpine0Off = myPose.hasSpine0Off;
                for (uint32_t sl = 0; sl < ContactPose::kSlotCount; ++sl) {
                    myGta.hasSlot[sl] = myPose.hasSlot[sl];
                    std::memcpy(myGta.qDelta[sl], myPose.qDelta[sl], 16);
                }
                BodyIkDeltas dB;
                solveActorBodyIKCached(st, actorMap[0], nowSec, bMode, myPose, dB);
                dB.applyTo(myGta);
                evalGtaContactFK(a, myGta, posBuf[0]);
                fillSegRots(0, myGta, a.sceneLocalYawRad);
            } else {
                evalGtaContactFK(a, myPose, posBuf[0]);
            }
        } else {
            if (li != cachedPartnerLocal) {
                cachedPartnerPose = ContactPose{};
                sampleActorContactPoseAt(a, nowSec, cachedPartnerPose);
                cachedPartnerLocal = li;
            }
            if (bMode != 0u) {
                BodyIkDeltas dB;
                solveActorBodyIKCached(st, actorMap[li], nowSec, bMode, cachedPartnerPose, dB);
                dB.applyTo(cachedPartnerPose);
                fillSegRots(li, cachedPartnerPose, a.sceneLocalYawRad);
            }
            evalGtaContactFK(a, cachedPartnerPose, posBuf[li]);
        }
    }

    for (int side = 0; side < 2; ++side) {
        if (!touchHand[side].ok) continue;
        const int            tl   = touchLocal[side];
        const ActorPoseSlot& body = st->actors[actorMap[tl]];
        const float bodySc  = (body.sceneScale > 0.25f) ? body.sceneScale : mySceneSc;
        const float bodyAct = (body.actorScale > 0.25f) ? body.actorScale : 1.0f;
        const float bodyEnt = (body.entityScale > 0.25f) ? body.entityScale : 1.0f;
        selftouch::Hand& h = touchHand[side];
        for (int f = 0; f < 5; ++f) {  // the marks live in the touched body's character axes
            reYaw(me.sceneLocalYawRad, yawOf(tl), h.skyTip[f]);
            reYaw(me.sceneLocalYawRad, yawOf(tl), h.gtaBase[f]);
            reYaw(me.sceneLocalYawRad, yawOf(tl), h.gtaTip[f]);
        }
        touchFit[side] = selftouch::aim(h, body.contactRig.touch, qPelvisAnim[tl], touchWrist[side], mySceneSc,
                                        bodySc * bodyAct, bodyEnt);
        // Smoothly yield exterior pubis/clitoris self_touch when authored fingers penetrate INSIDE the vaginal canal!
        if (vagPenLocal[side] == tl) {
            touchFit[side] *= (1.0f - vagPenW[side]);
        }
        if (touchFit[side] < 1e-4f) {
            h.ok = false;
            continue;
        }
        float wrist[3], w[3];
        selftouch::wristFromTips(h, wrist);
        toScene(yawOf(tl), wrist, w);
        for (int d = 0; d < 3; ++d) touchWrist[side][d] = w[d] + posBuf[tl][SLOT_PELVIS][d];
        for (int f = 0; f < 5; ++f) {  // back to our own axes for turnFingers (targets stay from the body's hips)
            reYaw(yawOf(tl), me.sceneLocalYawRad, h.gtaBase[f]);
            reYaw(yawOf(tl), me.sceneLocalYawRad, h.gtaTip[f]);
            reYaw(yawOf(tl), me.sceneLocalYawRad, h.target[f]);
        }
    }

    float ikHand[kMaxIkActors][2][3];
    float ikElbow[kMaxIkActors][2][3];
    float ikPalm[kMaxIkActors][2][3];
    for (int li = 0; li < localCount; ++li) {
        std::memcpy(ikHand[li][0],  posBuf[li][SLOT_L_HAND],   12);
        std::memcpy(ikHand[li][1],  posBuf[li][SLOT_R_HAND],   12);
        std::memcpy(ikElbow[li][0], posBuf[li][SLOT_L_FOREARM], 12);
        std::memcpy(ikElbow[li][1], posBuf[li][SLOT_R_FOREARM], 12);
        std::memcpy(ikPalm[li][0],  posBuf[li][CJOINT_L_PALM], 12);
        std::memcpy(ikPalm[li][1],  posBuf[li][CJOINT_R_PALM], 12);
    }

    auto curPos = [&](int ai, uint8_t jointIdx) -> const float* {
        if (jointIdx == SLOT_L_HAND)    return ikHand[ai][0];
        if (jointIdx == SLOT_R_HAND)    return ikHand[ai][1];
        if (jointIdx == SLOT_L_FOREARM) return ikElbow[ai][0];
        if (jointIdx == SLOT_R_FOREARM) return ikElbow[ai][1];
        if (jointIdx == CJOINT_L_PALM)  return ikPalm[ai][0];
        if (jointIdx == CJOINT_R_PALM)  return ikPalm[ai][1];
        return posBuf[ai][jointIdx];
    };

    float qClavScene[2][4]     = {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    float qUArmScene[2][4]     = {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    float qFArmScene[2][4]     = {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    float qHandTiltScene[2][4] = {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};

    // Post-clavicle-assist reference FK arm for Actor 0 (consumed by Fix #4 pole-deflected re-solve!)
    float shUsed[2][3], elFkShifted[2][3], haFkShifted[2][3];
    for (int side = 0; side < 2; ++side) {
        std::memcpy(shUsed[side],      posBuf[0][side == 0 ? SLOT_L_UPPERARM : SLOT_R_UPPERARM], 12);
        std::memcpy(elFkShifted[side], posBuf[0][side == 0 ? SLOT_L_FOREARM  : SLOT_R_FOREARM],  12);
        std::memcpy(haFkShifted[side], posBuf[0][side == 0 ? SLOT_L_HAND     : SLOT_R_HAND],     12);
    }

    // Shared live body-surface SDF helpers (used both for partner-arm 7b preview before Pass 2 and for Actor 0's 7b/7c)
    auto capsuleSDF = [](const float pt[3], const float a[3], const float b[3], float r, float outN[3]) -> float {
        float cp[3], t = 0.0f;
        math::closestPointOnSegment(pt, a, b, cp, t);
        float d[3] = {pt[0] - cp[0], pt[1] - cp[1], pt[2] - cp[2]};
        const float len = math::vlen(d);
        if (len > 1e-4f) {
            const float inv = 1.0f / len;
            outN[0] = d[0] * inv; outN[1] = d[1] * inv; outN[2] = d[2] * inv;
        } else {
            outN[0] = 0.0f; outN[1] = 0.0f; outN[2] = 1.0f;
        }
        return len - r;
    };

    // Query smooth minimum signed distance from scene-space `pt` to all nearby actors' live body surfaces.
    // `selfLocal` identifies the actor whose limb is being tested (uses self-check seg list without own arms).
    // Partner arms (6..9) query LIVE post-Pass-1/2 `curPos` capsules with measured tapered radius;
    // genital opening uses the exact anatomical anterior-inferior vulva cone on Pelvis (never masks buttocks!).
    auto queryBodiesSDFFor = [&](int selfLocal, const float pt[3], int genAct, bool allowGenital,
                                 int skipActA, int skipMaskA,
                                 int skipActB, int skipMaskB, float outN[3],
                                 float approachCorridorW = 0.0f) -> float {
        static constexpr float kSoftTau = 0.012f;
        float bestD = 1e9f;
        float nSum[3] = {0.0f, 0.0f, 0.0f};
        float wSum = 0.0f;
        float bestN[3] = {0.0f, 0.0f, 1.0f};
        static constexpr int kPartnerCheckSegs[14] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 12, 13, 14, 15};
        static constexpr int kSelfCheckSegs[8]     = {0, 3, 4, 5, 12, 13, 14, 15};

        for (int bi = 0; bi < localCount; ++bi) {
            const ActorPoseSlot& b = st->actors[actorMap[bi]];
            const float bEntSc = (b.entityScale > 0.25f) ? b.entityScale : 1.0f;
            const int* segList = (bi == selfLocal) ? kSelfCheckSegs : kPartnerCheckSegs;
            const int  segCnt  = (bi == selfLocal) ? 8 : 14;
            const int  skipM   = ((bi == skipActA) ? skipMaskA : 0) | ((bi == skipActB) ? skipMaskB : 0);
            const bool genHere = allowGenital && (bi == genAct);

            for (int idx = 0; idx < segCnt; ++idx) {
                const int si = segList[idx];
                if ((skipM & (1 << si)) != 0) continue;
                const ContactSegDef& seg = kPartnerSegs[si];
                float nTmp[3];
                float sd = 1.0f;
                const int8_t rbi = kSegToRotBuf[si];
                if (bi != selfLocal && (si == 6 || si == 7 || si == 8 || si == 9)) {
                    const float* pA = curPos(bi, seg.jA);
                    const float* pB = curPos(bi, seg.jB);
                    float cp[3], tArm = 0.5f;
                    math::closestPointOnSegment(pt, pA, pB, cp, tArm);
                    float rArm = ((si == 6 || si == 7) ? 0.048f : 0.036f) * bEntSc;
                    if (useBodySurf && b.contactRig.surface.segs[si].valid) {
                        const bodysurf::SegFit& sf = b.contactRig.surface.segs[si];
                        const float sc = std::clamp(tArm, 0.05f, 0.95f) - 0.5f;
                        rArm = std::clamp((sf.c[0] + sf.c[1] * sc) * bEntSc, 0.022f * bEntSc, 0.085f * bEntSc);
                    }
                    float dv[3] = {pt[0] - cp[0], pt[1] - cp[1], pt[2] - cp[2]};
                    const float dLen = math::vlen(dv);
                    if (dLen > 1e-4f) {
                        const float inv = 1.0f / dLen;
                        nTmp[0] = dv[0] * inv; nTmp[1] = dv[1] * inv; nTmp[2] = dv[2] * inv;
                    } else {
                        nTmp[0] = 0.0f; nTmp[1] = 0.0f; nTmp[2] = 1.0f;
                    }
                    sd = dLen - rArm;
                } else if (useBodySurf && rbi >= 0 && b.contactRig.surface.segs[si].valid) {
                    sd = bodysurf::evalSegSDF(pt, si, posBuf[bi][seg.jA], qSegScene[bi][rbi],
                                              b.contactRig.surface, bEntSc, nTmp, false);
                    // Anatomical 3D vaginal canal cavity on Pelvis (5) AND overlapping medial edges of L/R_Thigh (12, 13):
                    // strictly midline narrow cylinder — buttocks, outer hips, front thighs & belly stay 100% solid!
                    const float canalClr = 0.038f * bEntSc;
                    if (genHere && !b.penis.isMale && (si == 5 || si == 12 || si == 13) && sd < canalClr) {
                        const float wCanal = bodysurf::evalVaginalCanalWeight(
                            pt, posBuf[bi][SLOT_PELVIS], qSegScene[bi][5], bEntSc, approachCorridorW);
                        if (wCanal > 1e-4f) {
                            sd += wCanal * (canalClr - sd);
                        }
                    }
                } else if (si == 0) {
                    sd = capsuleSDF(pt, posBuf[bi][SLOT_HEAD], posBuf[bi][CJOINT_HEAD_TOP], 0.095f * bEntSc, nTmp);
                } else {
                    sd = capsuleSDF(pt, posBuf[bi][seg.jA], posBuf[bi][seg.jB], seg.rFlesh * bEntSc, nTmp);
                }
                if (sd < bestD) {
                    const float diff = sd - bestD;
                    const float decay = (wSum > 0.0f && diff > -0.10f) ? std::exp(diff / kSoftTau) : 0.0f;
                    nSum[0] = nSum[0] * decay + nTmp[0];
                    nSum[1] = nSum[1] * decay + nTmp[1];
                    nSum[2] = nSum[2] * decay + nTmp[2];
                    wSum    = wSum * decay + 1.0f;
                    bestD   = sd;
                    std::memcpy(bestN, nTmp, 12);
                } else if (sd - bestD < 0.06f) {
                    const float w = std::exp(-(sd - bestD) / kSoftTau);
                    nSum[0] += w * nTmp[0]; nSum[1] += w * nTmp[1]; nSum[2] += w * nTmp[2];
                    wSum += w;
                }
            }
        }
        if (wSum > 1e-6f && math::vnorm(nSum)) {
            std::memcpy(outN, nSum, 12);
        } else {
            std::memcpy(outN, bestN, 12);
        }
        return bestD;
    };

    if (hasMyContact) {
        // 4. Identify symmetric mutual arm-to-arm pairs (w_me > 0.3 && w_pt > 0.3)
        int8_t mutualActor[kMaxIkActors][2];
        int8_t mutualSide[kMaxIkActors][2];
        for (int li = 0; li < kMaxIkActors; ++li) {
            mutualActor[li][0] = -1; mutualActor[li][1] = -1;
            mutualSide[li][0]  = -1; mutualSide[li][1]  = -1;
        }
        for (int ai = 0; ai < localCount; ++ai) {
            for (int side = 0; side < 2; ++side) {
                const int cntA = candCount[ai][side];
                if (cntA == 0) continue;
                bool found = false;
                for (int bi = 0; bi < localCount && !found; ++bi) {
                    if (bi == ai) continue;
                    for (int ps = 0; ps < 2; ++ps) {
                        float wMe = 0.0f;
                        for (int k = 0; k < cntA; ++k) {
                            const HandCand& c = cands[ai][side][k];
                            if (c.partnerLocal == bi && kPartnerSegs[c.segIdx].isArm &&
                                kPartnerSegs[c.segIdx].armSide == ps) {
                                wMe = std::max(wMe, c.w);
                            }
                        }
                        if (wMe <= 0.3f) continue;
                        float wPt = 0.0f;
                        const int cntB = candCount[bi][ps];
                        for (int k = 0; k < cntB; ++k) {
                            const HandCand& c = cands[bi][ps][k];
                            if (c.partnerLocal == ai && kPartnerSegs[c.segIdx].isArm &&
                                kPartnerSegs[c.segIdx].armSide == side) {
                                wPt = std::max(wPt, c.w);
                            }
                        }
                        if (wPt > 0.3f) {
                            mutualActor[ai][side] = static_cast<int8_t>(bi);
                            mutualSide[ai][side]  = static_cast<int8_t>(ps);
                            found = true;
                            break;
                        }
                    }
                }
            }
        }

        // Two palms holding each other meet halfway (matched 0.55 palm centers on both GTA actors)
        auto mutualPalmTarget = [&](int ai, int side, int bi, int ps, float sceneSc, float outPalm[3]) {
            const float* wA = posBuf[ai][side == 0 ? SLOT_L_HAND   : SLOT_R_HAND];
            const float* kA = posBuf[ai][side == 0 ? CJOINT_L_PALM : CJOINT_R_PALM];
            const float* wB = posBuf[bi][ps   == 0 ? SLOT_L_HAND   : SLOT_R_HAND];
            const float* kB = posBuf[bi][ps   == 0 ? CJOINT_L_PALM : CJOINT_R_PALM];
            for (int d = 0; d < 3; ++d) {
                const float pA = wA[d] + 0.55f * (kA[d] - wA[d]);
                const float pB = wB[d] + 0.55f * (kB[d] - wB[d]);
                outPalm[d] = 0.5f * (pA + pB) + 0.5f * (skyPalm[ai][side][d] - skyPalm[bi][ps][d]) * sceneSc;
            }
        };

        // 5. Softmax blended wrist target (matched 0.55 palm center in both Skyrim & GTA — zero knuckle-length bias!)
        auto computeBlendedTarget = [&](int ai, int side, int mutBi, int mutPs,
                                        float outTgt[3], float& outW) -> bool {
            const int cnt = candCount[ai][side];
            if (!hasContact(ai, side)) return false;

            const float* pMyPalmFk  = posBuf[ai][side == 0 ? CJOINT_L_PALM : CJOINT_R_PALM];
            const float* pMyWristFk = posBuf[ai][side == 0 ? SLOT_L_HAND   : SLOT_R_HAND];
            const float  gtaPalmOff[3] = {
                0.55f * (pMyPalmFk[0] - pMyWristFk[0]),
                0.55f * (pMyPalmFk[1] - pMyWristFk[1]),
                0.55f * (pMyPalmFk[2] - pMyWristFk[2]),
            };

            float minSc = 1e9f;
            for (int k = 0; k < cnt; ++k) {
                minSc = std::min(minSc, cands[ai][side][k].score);
            }

            constexpr float kInvTau = 1.0f / 0.018f;
            const float sceneSc = st->actors[actorMap[ai]].sceneScale;
            float num[3] = {0.0f, 0.0f, 0.0f};
            float den    = 0.0f;
            float wMax   = 0.0f;

            for (int k = 0; k < cnt; ++k) {
                const HandCand& c = cands[ai][side][k];
                const ContactSegDef& seg = kPartnerSegs[c.segIdx];
                const float alpha = c.w * std::exp(-(c.score - minSc) * kInvTau);
                float desPalm[3];

                if (mutBi >= 0 && c.partnerLocal == mutBi && seg.isArm && seg.armSide == mutPs) {
                    mutualPalmTarget(ai, side, mutBi, mutPs, sceneSc, desPalm);
                } else {
                    // A paired hand always works from FK (in pass 1 that is what curPos returns anyway)
                    const float* gA = (mutBi >= 0) ? posBuf[c.partnerLocal][seg.jA] : curPos(c.partnerLocal, seg.jA);
                    const float* gB = (mutBi >= 0) ? posBuf[c.partnerLocal][seg.jB] : curPos(c.partnerLocal, seg.jB);
                    const float oneMinusT = 1.0f - c.t;
                    for (int d = 0; d < 3; ++d) {
                        const float gCp = oneMinusT * gA[d] + c.t * gB[d];
                        desPalm[d] = gCp + c.pOff[d] * sceneSc;
                    }
                }

                num[0] += alpha * (desPalm[0] - gtaPalmOff[0]);
                num[1] += alpha * (desPalm[1] - gtaPalmOff[1]);
                num[2] += alpha * (desPalm[2] - gtaPalmOff[2]);
                den    += alpha;
                wMax    = std::max(wMax, c.w);
            }

            if (den < 1e-8f || wMax < 1e-4f) {
                den = 1.0f;
                wMax = num[0] = num[1] = num[2] = 0.0f;
            }
            const float invDen = 1.0f / den;
            outTgt[0] = num[0] * invDen;
            outTgt[1] = num[1] * invDen;
            outTgt[2] = num[2] * invDen;
            outW      = wMax;

            // Baked contacts take over in proportion to their strength. The hand moves by w * (target - FK), so
            // mixing the weighted targets is continuous through every fade.
            float bSum = 0.0f, bNum[3] = {0.0f, 0.0f, 0.0f};
            for (int k = 0; k < bakedCount[ai][side]; ++k) {
                const BakedCand& c = baked[ai][side][k];
                const ContactSegDef& seg = kPartnerSegs[c.segIdx];
                const float* gA = curPos(c.local, seg.jA);
                const float* gB = curPos(c.local, seg.jB);
                float desPalm[3];
                for (int d = 0; d < 3; ++d) desPalm[d] = gA[d] + c.t * (gB[d] - gA[d]) + c.pOff[d] * sceneSc;
                // Adapt contact radially from reconstructed Skyrim body surface R_src to live GTA NPC GM_* surface R_GTA
                const bool isVagPen = (ai == 0 && vagPenW[side] > 1e-4f && c.local == vagPenLocal[side] &&
                                       (c.segIdx == 5 || c.segIdx == 4 || c.segIdx == 12 || c.segIdx == 13));
                if (ai == 0 && bakedSurf[side][k].ok) {
                    const int8_t rbi = kSegToRotBuf[c.segIdx];
                    if (rbi >= 0) {
                        const ActorPoseSlot& tgt = st->actors[actorMap[c.local]];
                        const float tgtSc    = (tgt.sceneScale > 0.25f) ? tgt.sceneScale : sceneSc;
                        const float tgtAct   = (tgt.actorScale > 0.25f) ? tgt.actorScale : 1.0f;
                        const bool  isST     = touchHand[side].ok && isTouch(c, side);
                        float atten          = isST ? std::clamp(1.0f - touchFit[side], 0.0f, 1.0f) : 1.0f;
                        if (isVagPen) atten *= (1.0f - vagPenW[side]);
                        float surfShift[3];
                        if (bodysurf::computeGtaShift(bakedSurf[side][k], c.segIdx, tgt.contactRig.surface,
                                                      qSegScene[c.local][rbi], tgt.entityScale,
                                                      tgtSc * tgtAct, atten, surfShift)) {
                            for (int d = 0; d < 3; ++d) desPalm[d] += surfShift[d];
                        }
                    }
                }
                // For authored internal vaginal penetration, align Skyrim's 3BA Pussy02 entrance (0, -0.012, -0.060)
                // smoothly to GTA VI's exact anatomical kVaginalSite (0, +0.022, -0.066) so depth matches 1:1 on naked & bikini peds!
                if (isVagPen) {
                    const ActorPoseSlot& tgt = st->actors[actorMap[c.local]];
                    const float tgtEnt = (tgt.entityScale > 0.25f) ? tgt.entityScale : 1.0f;
                    const float tgtSc  = (tgt.sceneScale > 0.25f) ? tgt.sceneScale : sceneSc;
                    const float tgtAct = (tgt.actorScale > 0.25f) ? tgt.actorScale : 1.0f;
                    const float skyB   = tgtSc * tgtAct;
                    const float vulvLoc[3] = {
                        0.0f,
                        kVaginalSite.point[1] * tgtEnt - (-0.012f * skyB),
                        kVaginalSite.point[2] * tgtEnt - (-0.060f * skyB),
                    };
                    float vulvScene[3];
                    math::qrot(qSegScene[c.local][5], vulvLoc, vulvScene);
                    for (int d = 0; d < 3; ++d) desPalm[d] += vagPenW[side] * vulvScene[d];
                }
                if (ai == 0 && touchHand[side].ok && isTouch(c, side)) {
                    for (int d = 0; d < 3; ++d) desPalm[d] += touchFit[side] * (touchWrist[side][d] + gtaPalmOff[d] - desPalm[d]);
                }
                if (seg.isArm) {  // the held hand holds back: meet halfway, as far as both tracks say so
                    float m = 0.0f;
                    for (int j = 0; j < bakedCount[c.local][seg.armSide]; ++j) {
                        const BakedCand& o = baked[c.local][seg.armSide][j];
                        if (o.local == ai && kPartnerSegs[o.segIdx].isArm && kPartnerSegs[o.segIdx].armSide == side) {
                            m = std::max(m, std::min(c.w, o.w));
                        }
                    }
                    if (m > 0.0f) {
                        float mid[3];
                        mutualPalmTarget(ai, side, c.local, seg.armSide, sceneSc, mid);
                        for (int d = 0; d < 3; ++d) desPalm[d] += m * (mid[d] - desPalm[d]);
                    }
                }
                for (int d = 0; d < 3; ++d) bNum[d] += c.w * (desPalm[d] - gtaPalmOff[d]);
                bSum += c.w;
            }
            if (bSum > 1e-4f) {
                const float b  = std::min(1.0f, bSum);
                const float wL = (1.0f - b) * wMax;
                outW = wL + b;
                for (int d = 0; d < 3; ++d) outTgt[d] = (wL * outTgt[d] + b * bNum[d] / bSum) / outW;
            }
            return outW >= 1e-4f;
        };

        auto solveOneArm = [&](int ai, int side, const float tgt[3], float w) {
            const ActorPoseSlot& a = st->actors[actorMap[ai]];
            const float S = (a.entityScale > 0.25f) ? a.entityScale : 1.0f;
            const float* pCl = posBuf[ai][side == 0 ? SLOT_L_CLAVICLE : SLOT_R_CLAVICLE];
            float pSh[3], pEl[3], pHa[3];
            std::memcpy(pSh, posBuf[ai][side == 0 ? SLOT_L_UPPERARM : SLOT_R_UPPERARM], 12);
            std::memcpy(pEl, posBuf[ai][side == 0 ? SLOT_L_FOREARM  : SLOT_R_FOREARM],  12);
            std::memcpy(pHa, posBuf[ai][side == 0 ? SLOT_L_HAND     : SLOT_R_HAND],     12);

            const float L1 = ((side == 0) ? a.contactRig.armLenL[0] : a.contactRig.armLenR[0]) * S;
            const float L2 = ((side == 0) ? a.contactRig.armLenL[1] : a.contactRig.armLenR[1]) * S;

            // Smooth clavicle reach assist (up to 8 deg when dist > 0.88 * (L1 + L2))
            // Universal floor-plane respect: never let a contact shift drive an above-floor wrist underground!
            float tgtSafe[3] = {tgt[0], tgt[1], tgt[2]};
            const float floorZ = std::min(pHa[2], 0.052f * S);
            if (tgtSafe[2] < floorZ) tgtSafe[2] = floorZ;

            float qDc[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            const float tBlend[3] = {
                pHa[0] + w * (tgtSafe[0] - pHa[0]),
                pHa[1] + w * (tgtSafe[1] - pHa[1]),
                pHa[2] + w * (tgtSafe[2] - pHa[2]),
            };
            const float dRawVec[3] = {tBlend[0] - pSh[0], tBlend[1] - pSh[1], tBlend[2] - pSh[2]};
            const float dRaw = math::vlen(dRawVec);
            constexpr float kClavAssistRad = 8.0f * (3.14159265358979323846f / 180.0f);

            if (dRaw > 0.88f * (L1 + L2)) {
                const float needFrac = math::smoothstep(0.88f * (L1 + L2), 1.05f * (L1 + L2), dRaw);
                const float vClSh[3] = {pSh[0] - pCl[0], pSh[1] - pCl[1], pSh[2] - pCl[2]};
                const float vClT[3]  = {tBlend[0] - pCl[0], tBlend[1] - pCl[1], tBlend[2] - pCl[2]};
                float qFull[4];
                math::shortestArcQuat(vClSh, vClT, qFull);
                const float angRad = 2.0f * std::acos(std::clamp(std::fabs(qFull[3]), 0.0f, 1.0f));
                if (angRad > 1e-4f) {
                    const float tCl = std::min(1.0f, (kClavAssistRad * needFrac) / angRad);
                    const float idQ[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                    qmath::slerp(idQ, qFull, tCl, qDc);
                    float rotClSh[3];
                    math::qrot(qDc, vClSh, rotClSh);
                    const float newSh[3] = {pCl[0] + rotClSh[0], pCl[1] + rotClSh[1], pCl[2] + rotClSh[2]};
                    const float shift[3] = {newSh[0] - pSh[0], newSh[1] - pSh[1], newSh[2] - pSh[2]};
                    for (int d = 0; d < 3; ++d) {
                        pSh[d]  = newSh[d];
                        pEl[d] += shift[d];
                        pHa[d] += shift[d];
                    }
                }
            }

            float nEl[3], nHa[3], qDu[4], qDf[4];
            solveTwoBoneArmIK(pSh, pEl, pHa, tgtSafe, L1, L2, w, nEl, nHa, qDu, qDf);

            const float* fkPalm  = posBuf[ai][side == 0 ? CJOINT_L_PALM : CJOINT_R_PALM];
            const float* fkWrist = posBuf[ai][side == 0 ? SLOT_L_HAND   : SLOT_R_HAND];
            std::memcpy(ikElbow[ai][side], nEl, 12);
            std::memcpy(ikHand[ai][side],  nHa, 12);
            ikPalm[ai][side][0] = nHa[0] + (fkPalm[0] - fkWrist[0]);
            ikPalm[ai][side][1] = nHa[1] + (fkPalm[1] - fkWrist[1]);
            ikPalm[ai][side][2] = nHa[2] + (fkPalm[2] - fkWrist[2]);

            if (ai == 0) {
                std::memcpy(qClavScene[side], qDc, 16);
                std::memcpy(qUArmScene[side], qDu, 16);
                std::memcpy(qFArmScene[side], qDf, 16);
                std::memcpy(shUsed[side],      pSh, 12);
                std::memcpy(elFkShifted[side], pEl, 12);
                std::memcpy(haFkShifted[side], pHa, 12);
            }
        };

        // 6. Pass 1: non-arm dominant targets + symmetric mutual arm-arm pairs
        float p1Tgt[kMaxIkActors][2][3];
        float p1W[kMaxIkActors][2]   = {};
        bool  hasP1[kMaxIkActors][2] = {};

        for (int ai = 0; ai < localCount; ++ai) {
            for (int side = 0; side < 2; ++side) {
                if (!hasContact(ai, side)) continue;
                if (mutualActor[ai][side] >= 0) {
                    if (computeBlendedTarget(ai, side, mutualActor[ai][side], mutualSide[ai][side],
                                             p1Tgt[ai][side], p1W[ai][side])) {
                        hasP1[ai][side] = true;
                    }
                } else if (!domIsArm[ai][side] || bakedCount[ai][side] > 0) {  // baked: solving order never flips
                    if (computeBlendedTarget(ai, side, -1, -1, p1Tgt[ai][side], p1W[ai][side])) {
                        hasP1[ai][side] = true;
                    }
                }
            }
        }
        for (int ai = 0; ai < localCount; ++ai) {
            for (int side = 0; side < 2; ++side) {
                if (hasP1[ai][side]) {
                    solveOneArm(ai, side, p1Tgt[ai][side], p1W[ai][side]);
                }
            }
        }

        // 6b. Partner-arm 7b avoidance preview (before Pass 2 & Actor 0's 7b/7c!):
        //     Whenever Actor 0 holds or targets a partner's arm, preview that partner arm's 7b elbow/forearm
        //     avoidance against bodies so Pass 2 AND Actor 0's fingers operate on the partner arm's EXACT final pose!
        for (int bi = 1; bi < localCount; ++bi) {
            bool needArm[2] = {false, false};
            int  skipA0Mask[2] = {0, 0};
            for (int side = 0; side < 2; ++side) {
                for (int k = 0; k < bakedCount[0][side]; ++k) {
                    const BakedCand& c = baked[0][side][k];
                    if (c.local == bi && c.w > 0.20f && (c.segIdx >= 6 && c.segIdx <= 11)) {
                        const int ps = (c.segIdx == 6 || c.segIdx == 8 || c.segIdx == 10) ? 0 : 1;
                        needArm[ps] = true;
                        skipA0Mask[ps] |= (side == 0) ? ((1 << 6) | (1 << 8)) : ((1 << 7) | (1 << 9));
                    }
                }
                for (int k = 0; k < candCount[0][side]; ++k) {
                    const HandCand& c = cands[0][side][k];
                    if (c.partnerLocal == bi && c.w > 0.25f && (c.segIdx >= 6 && c.segIdx <= 11)) {
                        const int ps = (c.segIdx == 6 || c.segIdx == 8 || c.segIdx == 10) ? 0 : 1;
                        needArm[ps] = true;
                        skipA0Mask[ps] |= (side == 0) ? ((1 << 6) | (1 << 8)) : ((1 << 7) | (1 << 9));
                    }
                }
            }
            const ActorPoseSlot& pb = st->actors[actorMap[bi]];
            const float Sb = (pb.entityScale > 0.25f) ? pb.entityScale : 1.0f;
            for (int ps = 0; ps < 2; ++ps) {
                if (!needArm[ps]) continue;
                const float L1p = ((ps == 0) ? pb.contactRig.armLenL[0] : pb.contactRig.armLenR[0]) * Sb;
                const float L2p = ((ps == 0) ? pb.contactRig.armLenL[1] : pb.contactRig.armLenR[1]) * Sb;
                const float* pShP = posBuf[bi][ps == 0 ? SLOT_L_UPPERARM : SLOT_R_UPPERARM];
                const float* pElFk = posBuf[bi][ps == 0 ? SLOT_L_FOREARM : SLOT_R_FOREARM];
                const float* pHaFk = posBuf[bi][ps == 0 ? SLOT_L_HAND    : SLOT_R_HAND];
                const float* pPaFk = posBuf[bi][ps == 0 ? CJOINT_L_PALM  : CJOINT_R_PALM];
                float cEl[3], cHa[3];
                std::memcpy(cEl, ikElbow[bi][ps], 12);
                std::memcpy(cHa, ikHand[bi][ps],  12);
                auto evalArmRp = [&](int segI, float u, float defR, float lo, float hi, float distalCap) -> float {
                    const bodysurf::SegFit& sf = pb.contactRig.surface.segs[segI];
                    float r = sf.valid
                        ? std::clamp((sf.c[0] + sf.c[1] * (std::clamp(u, 0.05f, 0.95f) - 0.5f)) * Sb, lo * Sb, hi * Sb)
                        : (defR * Sb);
                    if (distalCap > 0.0f) {
                        const float td = math::smoothstep(0.65f, 1.00f, u);
                        r += td * (distalCap - r);
                    }
                    return r;
                };
                for (int it = 0; it < 3; ++it) {
                    float pEl[3] = {0, 0, 0}, pHa[3] = {0, 0, 0};
                    for (int mode = 0; mode < 2; ++mode) {
                        const float* sA = (mode == 0) ? pShP : cEl;
                        const float* sB = (mode == 0) ? cEl  : cHa;
                        float maxP = 0.0f, worstU = 0.5f, nBest[3] = {0, 0, 1};
                        for (int si = 0; si < 5; ++si) {
                            const float u = (mode == 0) ? (0.20f + 0.18f * static_cast<float>(si))
                                                        : (0.14f + 0.175f * static_cast<float>(si));
                            const float rad = (mode == 0) ? evalArmRp(6 + ps, u, 0.044f, 0.028f, 0.068f, 0.0f)
                                                          : evalArmRp(8 + ps, u, 0.034f, 0.020f, 0.055f, 0.016f * Sb);
                            const float pt[3] = {sA[0]+u*(sB[0]-sA[0]), sA[1]+u*(sB[1]-sA[1]), sA[2]+u*(sB[2]-sA[2])};
                            const int selfSk = (mode == 0 && u < 0.45f) ? ((1 << 3) | (1 << 4)) : 0;
                            float nT[3];
                            const float pen = rad - queryBodiesSDFFor(bi, pt, -1, false, bi, selfSk, 0, skipA0Mask[ps], nT);
                            if (pen > maxP) { maxP = pen; worstU = u; std::memcpy(nBest, nT, 12); }
                        }
                        if (maxP > 0.002f) {
                            const float mag = maxP * math::smoothstep(0.002f, 0.012f, maxP);
                            if (mode == 0) {
                                const float em = mag / std::max(0.35f, worstU);
                                for (int d = 0; d < 3; ++d) pEl[d] += nBest[d] * em;
                            } else {
                                const float wHa = 0.60f * math::smoothstep(0.35f, 0.85f, worstU);
                                const float wEl = std::clamp((1.0f - worstU * wHa) / std::max(0.28f, 1.0f - worstU), 0.0f, 1.85f);
                                for (int d = 0; d < 3; ++d) { pEl[d] += nBest[d] * (mag * wEl); pHa[d] += nBest[d] * (mag * wHa); }
                            }
                        }
                    }
                    if (math::vlen(pEl) < 0.001f && math::vlen(pHa) < 0.001f) break;
                    const float newTgt[3] = {cHa[0] + pHa[0], cHa[1] + pHa[1], std::max(cHa[2] + pHa[2], std::min(pHaFk[2], 0.052f * Sb))};
                    const float pole[3]   = {(cEl[0] + pEl[0]) - pShP[0], (cEl[1] + pEl[1]) - pShP[1], (cEl[2] + pEl[2]) - pShP[2]};
                    float nEl[3], nHa[3], qDuT[4], qDfT[4];
                    solveTwoBoneArmIK(pShP, pElFk, pHaFk, newTgt, L1p, L2p, 1.0f, nEl, nHa, qDuT, qDfT, pole);
                    std::memcpy(cEl, nEl, 12); std::memcpy(cHa, nHa, 12);
                    std::memcpy(ikElbow[bi][ps], nEl, 12); std::memcpy(ikHand[bi][ps], nHa, 12);
                    for (int d = 0; d < 3; ++d) ikPalm[bi][ps][d] = nHa[d] + (pPaFk[d] - pHaFk[d]);
                }
            }
        }

        // 7. Pass 2: non-mutual hands that target/blend any partner forearm/hand (reads Pass-1 + 6b updated positions!)
        for (int ai = 0; ai < localCount; ++ai) {
            for (int side = 0; side < 2; ++side) {
                const int cnt = candCount[ai][side];
                // A baked contact on an arm follows where pass 1 left that arm (also for hands paired above)
                bool bakedOnArm = false;
                for (int k = 0; k < bakedCount[ai][side]; ++k) {
                    const ContactSegDef& seg = kPartnerSegs[baked[ai][side][k].segIdx];
                    bakedOnArm |= seg.isArm || seg.jB == SLOT_L_FOREARM || seg.jB == SLOT_R_FOREARM;
                }
                const int mutBi = mutualActor[ai][side];
                if (!hasContact(ai, side) || (mutBi >= 0 && !bakedOnArm)) continue;
                bool anyArm = bakedOnArm || !hasP1[ai][side];
                if (!anyArm) {
                    for (int k = 0; k < cnt; ++k) {
                        if (cands[ai][side][k].isArm != 0u) {
                            anyArm = true;
                            break;
                        }
                    }
                }
                if (anyArm) {
                    float tgt[3], w = 0.0f;
                    if (computeBlendedTarget(ai, side, mutBi, mutualSide[ai][side], tgt, w)) {
                        solveOneArm(ai, side, tgt, w);
                    }
                }
            }
        }
    }

    // 7b. Universal Full-Limb Avoidance (UpperArm + Forearm + Knuckles) against live directional bodysurf::Rig
    //     Replaces legacy fixed-radius capsules (90/140mm) & ad-hoc self-cap workarounds:
    //     - Uses each actor's real measured GM_* body surface R_GTA(s, theta) (adapts live to slim/heavy/morphed bodies).
    //     - Checks UpperArm [Sh -> El] (deflecting elbow + gentle clavicle <= 16 deg while keeping hand seated),
    //       Forearm [El -> Wr], and Knuckles P0[0..4] (skipping intentional genital penetration & held arms).
    {
        const float S0 = (me.entityScale > 0.25f) ? me.entityScale : 1.0f;

        auto queryBodiesSDF = [&](const float pt[3], int genAct, bool allowGenital,
                                  int skipActA, int skipMaskA,
                                  int skipActB, int skipMaskB, float outN[3],
                                  float approachCorridorW = 0.0f) -> float {
            return queryBodiesSDFFor(0, pt, genAct, allowGenital, skipActA, skipMaskA, skipActB, skipMaskB, outN, approachCorridorW);
        };

        // Precompute yaw quaternions for scene <-> local-char conversion (used by 7c and step 8)
        const bool hasYawPre = std::fabs(me.sceneLocalYawRad) > 1e-5f;
        float qYawPre[4]    = {0.0f, 0.0f, 0.0f, 1.0f};
        float qYawPreInv[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        if (hasYawPre) {
            const float half = 0.5f * me.sceneLocalYawRad;
            qYawPre[2]    = std::sin(half);
            qYawPre[3]    = std::cos(half);
            qYawPreInv[2] = -qYawPre[2];
            qYawPreInv[3] =  qYawPre[3];
        }

        for (int side = 0; side < 2; ++side) {
            const float L1 = ((side == 0) ? me.contactRig.armLenL[0] : me.contactRig.armLenR[0]) * S0;
            const float L2 = ((side == 0) ? me.contactRig.armLenL[1] : me.contactRig.armLenR[1]) * S0;
            const int   jCl = (side == 0) ? SLOT_L_CLAVICLE : SLOT_R_CLAVICLE;
            const int   jSh = (side == 0) ? SLOT_L_UPPERARM : SLOT_R_UPPERARM;
            const int   jEl = (side == 0) ? SLOT_L_FOREARM  : SLOT_R_FOREARM;
            const int   jHa = (side == 0) ? SLOT_L_HAND     : SLOT_R_HAND;
            const int   jPa = (side == 0) ? CJOINT_L_PALM   : CJOINT_R_PALM;

            const float* pCl    = posBuf[0][jCl];
            const float* pShFk0 = posBuf[0][jSh];
            const float* pElFk0 = posBuf[0][jEl];
            const float* pHaFk0 = posBuf[0][jHa];

            // Tapered arm cross-section radius from Actor 0's live bodysurf::Rig (distal forearm tapers to wrist thickness!)
            const int uaSegIdx = 6 + side;
            const int faSegIdx = 8 + side;
            const float rKnuck     = 0.009f * S0;
            const float rThumbBase = 0.005f * S0;  // SKEL_L/R_Finger00 sits ~15-19 mm palmar inside soft thenar pad
            const float rWrist     = 0.013f * S0;
            const float rPalm      = 0.010f * S0;
            auto evalMyArmR = [&](int segI, float u, float defR, float lo, float hi, float distalCap) -> float {
                const bodysurf::SegFit& sf = me.contactRig.surface.segs[segI];
                float r = sf.valid
                    ? std::clamp((sf.c[0] + sf.c[1] * (std::clamp(u, 0.05f, 0.95f) - 0.5f)) * S0, lo * S0, hi * S0)
                    : (defR * S0);
                if (distalCap > 0.0f) {
                    const float td = math::smoothstep(0.65f, 1.00f, u);
                    r += td * (distalCap - r);
                }
                return r;
            };

            const float touchHold = touchHand[side].ok ? std::clamp(touchW[side] * touchFit[side], 0.0f, 1.0f) : 0.0f;

            // Identify intentional genital target (baked CF_GENITAL on Pelvis/LowerTorso/Thighs OR geometric vaginal penetration)
            int genitalLocal = (vagPenW[side] > 0.25f) ? vagPenLocal[side] : (touchHand[side].ok ? touchLocal[side] : -1);
            int heldArmLocal = -1;
            int heldArmMask  = 0;
            bool hasBakedOnSide = false;
            for (int k = 0; k < bakedCount[0][side]; ++k) {
                const BakedCand& c = baked[0][side][k];
                if (c.w > 0.25f) {
                    hasBakedOnSide = true;
                    if ((c.flags & contacts::CF_GENITAL) != 0 &&
                        (c.segIdx == 5 || c.segIdx == 4 || c.segIdx == 12 || c.segIdx == 13) && genitalLocal < 0) {
                        genitalLocal = c.local;
                    }
                    if (kPartnerSegs[c.segIdx].isArm || c.segIdx == 6 || c.segIdx == 7) {
                        heldArmLocal = c.local;
                        const bool isLeftHeld = (c.segIdx == 6 || c.segIdx == 8 || c.segIdx == 10);
                        heldArmMask |= isLeftHeld ? ((1 << 6) | (1 << 8)) : ((1 << 7) | (1 << 9));
                    }
                }
            }
            const bool  hasGenital    = (genitalLocal >= 0);
            const float vagCorridorW  = (hasGenital && genitalLocal == vagPenLocal[side]) ? vagPenW[side] : 0.0f;

            float curSh[3], curEl[3], curHa[3], curElFk[3], curHaFk[3];
            std::memcpy(curSh,   shUsed[side],      12);
            std::memcpy(curEl,   ikElbow[0][side],  12);
            std::memcpy(curHa,   ikHand[0][side],   12);
            std::memcpy(curElFk, elFkShifted[side], 12);
            std::memcpy(curHaFk, haFkShifted[side], 12);
            const float origHa[3] = {curHa[0], curHa[1], curHa[2]};
            const float maxTotalHaPush = (hasBakedOnSide ? 0.135f : 0.155f) * S0;
            constexpr float kMaxClavAvoidRad = 18.0f * (3.14159265358979323846f / 180.0f);
            constexpr float kMaxHandTiltRad  = 38.0f * (3.14159265358979323846f / 180.0f);
            const float     vagHold          = std::clamp(vagCorridorW, 0.0f, 1.0f);

            // Anatomical wrist surface compliance state: smoothly rotates the palm flat onto curved skin around `curHa`
            // (<= 38 deg) BEFORE translating the wrist outward, eliminating rigid-prosthetic 6-14 cm palm hover gaps!
            float qHandCur[4];
            std::memcpy(qHandCur, qHandScene[0][side], 16);
            auto applyHandTilt = [&](const float omega[3], float maxStepRad) -> float {
                const float ang = math::vlen(omega);
                if (!(ang > 1e-4f) || !std::isfinite(ang)) return 0.0f;
                const float curAng = 2.0f * std::acos(std::clamp(std::fabs(qHandTiltScene[side][3]), 0.0f, 1.0f));
                const float remCap = std::max(0.0f, kMaxHandTiltRad - curAng);
                const float step   = std::min({ang, maxStepRad, remCap});
                if (step <= 1e-5f) return 0.0f;
                const float invA = 1.0f / ang;
                const float ax[3] = {omega[0] * invA, omega[1] * invA, omega[2] * invA};
                float qStep[4], qCand[4];
                qmath::fromAxisAngle(ax, step, qStep);
                math::qmul(qStep, qHandTiltScene[side], qCand);
                qmath::normalize(qCand);
                const float candAng = 2.0f * std::acos(std::clamp(std::fabs(qCand[3]), 0.0f, 1.0f));
                if (candAng > kMaxHandTiltRad && candAng > 1e-4f) {
                    const float idQ[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                    qmath::slerp(idQ, qCand, kMaxHandTiltRad / candAng, qHandTiltScene[side]);
                    qmath::normalize(qHandTiltScene[side]);
                } else {
                    std::memcpy(qHandTiltScene[side], qCand, 16);
                }
                math::qmul(qHandTiltScene[side], qHandScene[0][side], qHandCur);
                qmath::normalize(qHandCur);
                return step;
            };
            // Biomechanical palm-pivot compensation: rotating a tilted hand flat around a floating wrist swings the
            // palm center outward off the skin. When the wrist itself has ample free clearance above skin, pull the
            // wrist gently inward by the outward palm-center swing (never closer than rWrist + 12 mm) so the palm
            // stays planted flush on curved hips/waist/thighs while the fingers lay flat!
            auto palmCenterOffset = [&](const float qH[4], float outOff[3]) {
                outOff[0] = outOff[1] = outOff[2] = 0.0f;
                for (int f = 1; f < 5; ++f) {
                    float bRot[3];
                    math::qrot(qH, handRig.base[side][f], bRot);
                    for (int d = 0; d < 3; ++d) outOff[d] += (0.55f * 0.25f) * bRot[d] * S0;
                }
            };

            auto applyClavShift = [&](const float pushDir[3], float pushAmt) -> bool {
                if (!(pushAmt > 0.002f)) return false;
                const float v0[3] = {pShFk0[0] - pCl[0], pShFk0[1] - pCl[1], pShFk0[2] - pCl[2]};
                const float v1[3] = {
                    (curSh[0] + pushDir[0] * pushAmt) - pCl[0],
                    (curSh[1] + pushDir[1] * pushAmt) - pCl[1],
                    (curSh[2] + pushDir[2] * pushAmt) - pCl[2],
                };
                float qFull[4];
                math::shortestArcQuat(v0, v1, qFull);
                const float ang = 2.0f * std::acos(std::clamp(std::fabs(qFull[3]), 0.0f, 1.0f));
                if (!(ang > 1e-4f)) return false;
                const float tCl = std::min(1.0f, kMaxClavAvoidRad / ang);
                const float idQ[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                float qNewCl[4], rotSh[3];
                qmath::slerp(idQ, qFull, tCl, qNewCl);
                math::qrot(qNewCl, v0, rotSh);
                const float newSh[3] = {pCl[0] + rotSh[0], pCl[1] + rotSh[1], pCl[2] + rotSh[2]};
                const float dsh[3] = {newSh[0] - curSh[0], newSh[1] - curSh[1], newSh[2] - curSh[2]};
                for (int d = 0; d < 3; ++d) {
                    curSh[d]   = newSh[d];
                    curElFk[d] = pElFk0[d] + (newSh[d] - pShFk0[d]);
                    curHaFk[d] = pHaFk0[d] + (newSh[d] - pShFk0[d]);
                    curEl[d]  += dsh[d];
                }
                std::memcpy(qClavScene[side], qNewCl, 16);
                return true;
            };

            auto commitArmPush = [&](const float pushEl[3], const float pushHa[3]) {
                float pEl[3] = {pushEl[0], pushEl[1], pushEl[2]};
                const float ne = math::vlen(pEl);
                if (ne > 0.22f) {
                    const float sc = 0.22f / ne;
                    for (int d = 0; d < 3; ++d) pEl[d] *= sc;
                }
                float newTgtHa[3] = {curHa[0] + pushHa[0], curHa[1] + pushHa[1], curHa[2] + pushHa[2]};
                const float floorHaZ = std::min(pHaFk0[2], 0.052f * S0);
                if (newTgtHa[2] < floorHaZ) {
                    const float blockedZ = floorHaZ - newTgtHa[2];
                    newTgtHa[2] = floorHaZ;
                    const float hxy = std::sqrt(pushHa[0] * pushHa[0] + pushHa[1] * pushHa[1]);
                    if (hxy > 1e-4f) {
                        const float redir = 0.45f * blockedZ / hxy;
                        newTgtHa[0] += pushHa[0] * redir;
                        newTgtHa[1] += pushHa[1] * redir;
                    }
                }
                const float totD[3] = {newTgtHa[0] - origHa[0], newTgtHa[1] - origHa[1], newTgtHa[2] - origHa[2]};
                const float totL = math::vlen(totD);
                if (totL > maxTotalHaPush && totL > 1e-6f) {
                    const float sc = maxTotalHaPush / totL;
                    for (int d = 0; d < 3; ++d) newTgtHa[d] = origHa[d] + totD[d] * sc;
                    if (newTgtHa[2] < floorHaZ) newTgtHa[2] = floorHaZ;
                }
                const float poleVec[3] = {
                    (curEl[0] + pEl[0]) - curSh[0],
                    (curEl[1] + pEl[1]) - curSh[1],
                    (curEl[2] + pEl[2]) - curSh[2],
                };
                float nEl[3], nHa[3], qDuNew[4], qDfNew[4];
                solveTwoBoneArmIK(curSh, curElFk, curHaFk, newTgtHa, L1, L2, 1.0f, nEl, nHa, qDuNew, qDfNew, poleVec);
                std::memcpy(qUArmScene[side], qDuNew, 16);
                std::memcpy(qFArmScene[side], qDfNew, 16);
                std::memcpy(curEl, nEl, 12);
                std::memcpy(curHa, nHa, 12);
                std::memcpy(ikElbow[0][side], nEl, 12);
                std::memcpy(ikHand[0][side],  nHa, 12);
                const float palmOff[3] = {
                    posBuf[0][jPa][0] - posBuf[0][jHa][0],
                    posBuf[0][jPa][1] - posBuf[0][jHa][1],
                    posBuf[0][jPa][2] - posBuf[0][jHa][2],
                };
                for (int d = 0; d < 3; ++d) ikPalm[0][side][d] = nHa[d] + palmOff[d];
            };

            for (int iter = 0; iter < 6; ++iter) {
                float pushEl[3] = {0.0f, 0.0f, 0.0f};
                float pushHa[3] = {0.0f, 0.0f, 0.0f};
                bool  clavMoved = false;
                bool  handTilted = false;

                // 1) UpperArm [curSh -> curEl]: tapered cross-section + smooth softmax refN
                {
                    float sPen[7] = {}, sU[7] = {}, sN[7][3] = {};
                    float maxPen = 0.0f;
                    for (int si = 0; si < 7; ++si) {
                        const float u = 0.18f + (0.82f / 6.0f) * static_cast<float>(si);
                        sU[si] = u;
                        const float pt[3] = {
                            curSh[0] + u * (curEl[0] - curSh[0]),
                            curSh[1] + u * (curEl[1] - curSh[1]),
                            curSh[2] + u * (curEl[2] - curSh[2]),
                        };
                        const int selfSkipUA = (u < 0.45f) ? ((1 << 3) | (1 << 4)) : 0;
                        const float rU = evalMyArmR(uaSegIdx, u, 0.044f, 0.028f, 0.068f, 0.0f);
                        const float pen = rU - queryBodiesSDF(pt, -1, false, 0, selfSkipUA, heldArmLocal, heldArmMask, sN[si]);
                        sPen[si] = pen;
                        if (pen > maxPen) maxPen = pen;
                    }
                    if (maxPen > 0.002f) {
                        float refN[3] = {0.0f, 0.0f, 0.0f};
                        for (int si = 0; si < 7; ++si) {
                            if (sPen[si] <= 0.002f) continue;
                            const float wr = std::exp((sPen[si] - maxPen) / 0.006f);
                            refN[0] += wr * sN[si][0]; refN[1] += wr * sN[si][1]; refN[2] += wr * sN[si][2];
                        }
                        if (!math::vnorm(refN)) { refN[0] = 0.0f; refN[1] = 0.0f; refN[2] = 1.0f; }
                        float wSum = 0.0f, uSum = 0.0f, nSum[3] = {0.0f, 0.0f, 0.0f};
                        for (int si = 0; si < 7; ++si) {
                            if (sPen[si] <= 0.002f) continue;
                            const float align = math::smoothstep(-0.15f, 0.25f, math::vdot(sN[si], refN));
                            const float w = sPen[si] * math::smoothstep(0.002f, 0.012f, sPen[si]) * (0.15f + 0.85f * align);
                            wSum += w; uSum += w * sU[si];
                            nSum[0] += w * (align * sN[si][0] + (1.0f - align) * refN[0]);
                            nSum[1] += w * (align * sN[si][1] + (1.0f - align) * refN[1]);
                            nSum[2] += w * (align * sN[si][2] + (1.0f - align) * refN[2]);
                        }
                        if (wSum > 1e-6f && math::vnorm(nSum)) {
                            const float worstU = uSum / wSum;
                            const float mag = maxPen * math::smoothstep(0.002f, 0.012f, maxPen);
                            const float wSh = std::max(0.0f, 1.0f - worstU) * 0.70f;
                            if (wSh > 0.05f && applyClavShift(nSum, mag * wSh)) clavMoved = true;
                            const float elMag = mag / std::max(0.35f, worstU);
                            for (int d = 0; d < 3; ++d) pushEl[d] += nSum[d] * elMag;
                        }
                    }
                }

                // 2) Forearm [curEl -> curHa]: tapered radius to wrist + exact partition-of-unity lever split!
                {
                    float sPen[7] = {}, sU[7] = {}, sN[7][3] = {};
                    float maxPen = 0.0f;
                    for (int si = 0; si < 7; ++si) {
                        const float u = 0.12f + (0.73f / 6.0f) * static_cast<float>(si);  // [0.12 .. 0.85]
                        sU[si] = u;
                        const float pt[3] = {
                            curEl[0] + u * (curHa[0] - curEl[0]),
                            curEl[1] + u * (curHa[1] - curEl[1]),
                            curEl[2] + u * (curHa[2] - curEl[2]),
                        };
                        const float rF = evalMyArmR(faSegIdx, u, 0.034f, 0.020f, 0.055f, rWrist);
                        const bool allowFaGen = hasGenital && (u > 0.45f || vagCorridorW > 0.25f);
                        const float pen = rF - queryBodiesSDF(pt, genitalLocal, allowFaGen,
                                                              -1, 0, heldArmLocal, heldArmMask, sN[si], vagCorridorW);
                        sPen[si] = pen;
                        if (pen > maxPen) maxPen = pen;
                    }
                    if (maxPen > 0.002f) {
                        float refN[3] = {0.0f, 0.0f, 0.0f};
                        for (int si = 0; si < 7; ++si) {
                            if (sPen[si] <= 0.002f) continue;
                            const float wr = std::exp((sPen[si] - maxPen) / 0.006f);
                            refN[0] += wr * sN[si][0]; refN[1] += wr * sN[si][1]; refN[2] += wr * sN[si][2];
                        }
                        if (!math::vnorm(refN)) { refN[0] = 0.0f; refN[1] = 0.0f; refN[2] = 1.0f; }
                        float wSum = 0.0f, uSum = 0.0f, nSum[3] = {0.0f, 0.0f, 0.0f};
                        for (int si = 0; si < 7; ++si) {
                            if (sPen[si] <= 0.002f) continue;
                            const float align = math::smoothstep(-0.15f, 0.25f, math::vdot(sN[si], refN));
                            const float w = sPen[si] * math::smoothstep(0.002f, 0.012f, sPen[si]) * (0.15f + 0.85f * align);
                            wSum += w; uSum += w * sU[si];
                            nSum[0] += w * (align * sN[si][0] + (1.0f - align) * refN[0]);
                            nSum[1] += w * (align * sN[si][1] + (1.0f - align) * refN[1]);
                            nSum[2] += w * (align * sN[si][2] + (1.0f - align) * refN[2]);
                        }
                        if (wSum > 1e-6f && math::vnorm(nSum)) {
                            const float worstU = uSum / wSum;
                            const float mag = maxPen * math::smoothstep(0.002f, 0.012f, maxPen);
                            const float shHa[3] = {curHa[0] - curSh[0], curHa[1] - curSh[1], curHa[2] - curSh[2]};
                            const float reachFrac = math::vlen(shHa) / std::max(0.05f, L1 + L2);
                            // Only let taut-arm reach yield a seated wrist when nearly locked (>92%) AND deep penetration (>14 mm)
                            const float tautW = math::smoothstep(0.92f, 0.99f, reachFrac)
                                              * math::smoothstep(0.014f * S0, 0.028f * S0, maxPen);
                            const float wSh = std::max(0.0f, 0.55f - worstU) * 0.85f;
                            if (wSh > 0.05f && applyClavShift(nSum, mag * wSh)) clavMoved = true;
                            const float wHaBase = hasBakedOnSide
                                                      ? (0.55f * math::smoothstep(0.45f, 0.88f, worstU))
                                                      : (0.75f * worstU);
                            const float wHa = std::max(wHaBase, 0.70f * tautW) * (1.0f - touchHold) * (1.0f - vagHold);
                            const float wEl = std::clamp((1.0f - worstU * wHa) / std::max(0.28f, 1.0f - worstU), 0.0f, 1.85f);
                            for (int d = 0; d < 3; ++d) {
                                pushEl[d] += nSum[d] * (mag * wEl);
                                pushHa[d] += nSum[d] * (mag * wHa);
                            }
                        }
                    }
                }

                // 3) Wrist + Palm Center + Knuckles P0[0..4] clearance with C1-smooth Anatomical Wrist Surface Compliance:
                //    When the wrist itself is outside skin while angled knuckles dive into skin, smoothly pitch the palm
                //    flat onto the skin around curHa (<= 38 deg, roll-damped) BEFORE translating the wrist outward!
                //    Attenuated smoothly by (1 - vagHold) during active internal vaginal penetration so outer digits never eject the hand.
                if (handRig.handOk[side] && touchHold < 0.5f && vagHold < 0.999f) {
                    const float freeScale = 1.0f - vagHold;
                    float nWr[3];
                    const float sdWr    = queryBodiesSDF(curHa, genitalLocal, hasGenital, -1, 0, -1, 0, nWr, vagCorridorW);
                    const float penWr   = rWrist - sdWr;
                    const float wrFreeW = math::smoothstep(0.000f, 0.010f * S0, sdWr);

                    float knuckAvg[3] = {0.0f, 0.0f, 0.0f};
                    float p0All[5][3];
                    for (int f = 0; f < 5; ++f) {
                        float bRot[3];
                        math::qrot(qHandCur, handRig.base[side][f], bRot);
                        for (int d = 0; d < 3; ++d) p0All[f][d] = curHa[d] + bRot[d] * S0;
                        if (f > 0) for (int d = 0; d < 3; ++d) knuckAvg[d] += 0.25f * p0All[f][d];
                    }
                    float palmBack[3] = {bodysurf::kSkyHandBackDir[side][0], bodysurf::kSkyHandBackDir[side][1], bodysurf::kSkyHandBackDir[side][2]};
                    math::qrot(qHandCur, palmBack, palmBack);
                    const bool hasPBack = math::vnorm(palmBack);
                    float palmFwd[3] = {knuckAvg[0] - curHa[0], knuckAvg[1] - curHa[1], knuckAvg[2] - curHa[2]};
                    if (hasPBack) {
                        const float dpb = math::vdot(palmFwd, palmBack);
                        for (int d = 0; d < 3; ++d) palmFwd[d] -= dpb * palmBack[d];
                    }
                    const bool hasPFwd = math::vnorm(palmFwd);

                    float maxKPen = 0.0f, kWSum = 0.0f, kNSum[3] = {0.0f, 0.0f, 0.0f}, kTorq[3] = {0.0f, 0.0f, 0.0f};
                    auto accumDistal = [&](const float pt[3], float rad) {
                        float nTmp[3];
                        const float pen = rad - queryBodiesSDF(pt, genitalLocal, hasGenital, -1, 0, -1, 0, nTmp, vagCorridorW);
                        if (pen > 0.002f) {
                            const float ramp = math::smoothstep(0.002f, 0.010f, pen);
                            const float w    = pen * ramp;
                            if (pen > maxKPen) maxKPen = pen;
                            kWSum += w;
                            kNSum[0] += w * nTmp[0]; kNSum[1] += w * nTmp[1]; kNSum[2] += w * nTmp[2];
                            const float rv[3] = {pt[0] - curHa[0], pt[1] - curHa[1], pt[2] - curHa[2]};
                            float ax[3];
                            math::vcross(rv, nTmp, ax);
                            const float axLen = math::vlen(ax);
                            if (axLen > 0.020f * S0) {
                                const float angNeed = std::min(0.40f, pen / axLen) * ramp;
                                const float invAx   = 1.0f / axLen;
                                float om[3] = {angNeed * ax[0] * invAx, angNeed * ax[1] * invAx, angNeed * ax[2] * invAx};
                                if (hasPFwd) {
                                    const float rollC = math::vdot(om, palmFwd);
                                    for (int d = 0; d < 3; ++d) om[d] -= 0.45f * rollC * palmFwd[d];
                                }
                                if (hasPBack) {
                                    const float yawC = math::vdot(om, palmBack);
                                    for (int d = 0; d < 3; ++d) om[d] -= 0.85f * yawC * palmBack[d];
                                }
                                kTorq[0] += w * om[0]; kTorq[1] += w * om[1]; kTorq[2] += w * om[2];
                            }
                        }
                    };
                    for (int f = 0; f < 5; ++f) accumDistal(p0All[f], (f == 0) ? rThumbBase : rKnuck);
                    const float palmMid[3] = {
                        0.5f * (curHa[0] + knuckAvg[0]),
                        0.5f * (curHa[1] + knuckAvg[1]),
                        0.5f * (curHa[2] + knuckAvg[2]),
                    };
                    accumDistal(palmMid, rPalm);

                    float tiltUsedFrac = 0.0f;
                    float palmPivotIn[3] = {0.0f, 0.0f, 0.0f};
                    if (wrFreeW > 1e-3f && maxKPen > 0.002f && kWSum > 1e-6f) {
                        const float invKW = 1.0f / kWSum;
                        const float scT   = invKW * wrFreeW * freeScale;
                        const float om[3] = {kTorq[0] * scT, kTorq[1] * scT, kTorq[2] * scT};
                        const float reqAng = math::vlen(om);
                        const float curAngBefore = 2.0f * std::acos(std::clamp(std::fabs(qHandTiltScene[side][3]), 0.0f, 1.0f));
                        const float remBefore    = std::max(0.0f, kMaxHandTiltRad - curAngBefore);
                        float pOffPre[3];
                        palmCenterOffset(qHandCur, pOffPre);
                        const float didAng = applyHandTilt(om, 0.42f);
                        if (didAng > 1e-4f) {
                            handTilted = true;
                            const float wrExtra = sdWr - (rWrist + 0.012f * S0);
                            if (wrExtra > 0.002f * S0) {
                                float pOffPost[3];
                                palmCenterOffset(qHandCur, pOffPost);
                                const float dP[3] = {pOffPost[0] - pOffPre[0], pOffPost[1] - pOffPre[1], pOffPost[2] - pOffPre[2]};
                                const float outSwing = math::vdot(dP, nWr);
                                if (outSwing > 0.0005f) {
                                    const float wIn = math::smoothstep(0.002f * S0, 0.018f * S0, wrExtra);
                                    const float pull = std::min(outSwing, wrExtra * 0.70f) * wIn * freeScale;
                                    for (int d = 0; d < 3; ++d) palmPivotIn[d] = -nWr[d] * pull;
                                }
                            }
                        }
                        const float tiltAbsorb  = (reqAng > 1e-4f) ? std::clamp(didAng / reqAng, 0.0f, 1.0f) : 0.0f;
                        const float capHeadroom = (iter < 3) ? math::smoothstep(0.0f, 0.08f, remBefore - didAng) : 0.0f;
                        tiltUsedFrac = std::max(tiltAbsorb, capHeadroom) * wrFreeW;
                    }

                    // Translate wrist out smoothly for wrist penetration PLUS any distal residual unabsorbed by wrist tilt
                    const float distPushW = 1.0f - tiltUsedFrac;
                    float maxPen = 0.0f, wSum = 0.0f, nSum[3] = {0.0f, 0.0f, 0.0f};
                    if (penWr > 0.002f) {
                        const float w = penWr * math::smoothstep(0.002f, 0.010f, penWr);
                        maxPen = penWr;
                        wSum += w;
                        nSum[0] += w * nWr[0]; nSum[1] += w * nWr[1]; nSum[2] += w * nWr[2];
                    }
                    if (distPushW > 1e-3f && maxKPen > 0.002f && kWSum > 1e-6f) {
                        const float effKPen = maxKPen * distPushW;
                        if (effKPen > maxPen) maxPen = effKPen;
                        wSum += kWSum * distPushW;
                        nSum[0] += kNSum[0] * distPushW;
                        nSum[1] += kNSum[1] * distPushW;
                        nSum[2] += kNSum[2] * distPushW;
                    }
                    if (maxPen > 0.002f && wSum > 1e-6f && math::vnorm(nSum)) {
                        const float mag = freeScale * maxPen * math::smoothstep(0.002f, 0.010f, maxPen);
                        for (int d = 0; d < 3; ++d) pushHa[d] += nSum[d] * mag;
                    } else if (math::vlen(palmPivotIn) > 0.0005f) {
                        for (int d = 0; d < 3; ++d) pushHa[d] += palmPivotIn[d];
                    }
                }

                const float nh = math::vlen(pushHa);
                const float ne = math::vlen(pushEl);
                if (!clavMoved && !handTilted && nh < 0.0005f && ne < 0.0005f) break;
                if (nh >= 0.0005f || ne >= 0.0005f) {
                    commitArmPush(pushEl, pushHa);
                }
            }

            // 7c. Universal 1-DOF Finger Adaptation + Wrist Surface Compliance + Minimal Residual Normal Wrist-Lift:
            //     - Female exterior groin touch (self_touch): preserve fingertip aiming on vulva/pubis.
            //     - All other hands: pure 1-DOF sagittal un-curling + gentle dorsal drape (ZERO sideways wobble!).
            //       If any finger STILL penetrates after uncurling:
            //         1) FIRST conform the wrist rotation `qHandTiltScene` (<= 38 deg) around `curHa` when wrist is near/outside
            //            skin so the palm lays flush on curved hips/waist/thighs with 0 mm hover gap!
            //         2) ONLY lift the wrist along the outward skin normal for any tiny remaining residual!
            if (touchHand[side].ok) {
                float v[3], wrist[3], qSelfF[5][4];
                for (int f = 0; f < 5; ++f) {
                    qSelfF[f][0] = qSelfF[f][1] = qSelfF[f][2] = 0.0f; qSelfF[f][3] = 1.0f;
                }
                for (int d = 0; d < 3; ++d) v[d] = ikHand[0][side][d] - posBuf[touchLocal[side]][SLOT_PELVIS][d];
                toChar(me.sceneLocalYawRad, v, wrist);
                selftouch::turnFingers(touchHand[side], wrist, touchW[side] * touchFit[side], qSelfF);
                for (int f = 0; f < 5; ++f)
                    for (int j = 0; j < 3; ++j)
                        std::memcpy(qIkFinger[side][f][j], qSelfF[f], 16);
            } else if (handRig.handOk[side] && useBodySurf) {
                const uint32_t firstF = (side == 0) ? SLOT_L_THUMB0 : SLOT_R_THUMB0;
                float qAnimScene[5][3][4];
                for (int f = 0; f < 5; ++f) {
                    for (int j = 0; j < 3; ++j) {
                        const uint32_t sl = firstF + 3u * static_cast<uint32_t>(f) + static_cast<uint32_t>(j);
                        if (myPose.hasSlot[sl] != 0) {
                            if (hasYawPre) {
                                math::qmul(qYawPre, myPose.qDelta[sl], qAnimScene[f][j]);
                                qmath::normalize(qAnimScene[f][j]);
                            } else {
                                std::memcpy(qAnimScene[f][j], myPose.qDelta[sl], 16);
                            }
                        } else {
                            std::memcpy(qAnimScene[f][j], (j == 0) ? qHandScene[0][side] : qAnimScene[f][j - 1], 16);
                        }
                    }
                }
                auto fingerQuery = [&](const float pt[3], float outN[3]) -> float {
                    return queryBodiesSDF(pt, genitalLocal, hasGenital, -1, 0, -1, 0, outN, vagCorridorW);
                };
                float qFingerScene[5][3][4];
                for (int fPass = 0; fPass < 5; ++fPass) {
                    float resPen = 0.0f;
                    float resN[3] = {0.0f, 0.0f, 1.0f};
                    float resTorq[3] = {0.0f, 0.0f, 0.0f};
                    bodysurf::uncurlFingers(
                        side, ikHand[0][side], qHandCur,
                        handRig.base[side], handRig.seg[side],
                        qAnimScene, S0, fingerQuery, qFingerScene,
                        &resPen, resN, qHandScene[0][side], resTorq);
                    if (fPass < 4 && resPen > 0.001f && touchHold < 0.5f && vagHold < 0.999f) {
                        // First smoothly conform wrist pitch around curHa when wrist is outside skin!
                        const float freeScale = 1.0f - vagHold;
                        float nWrTmp[3];
                        const float sdWr    = fingerQuery(curHa, nWrTmp);
                        const float wrFreeW = math::smoothstep(0.000f, 0.010f * S0, sdWr);
                        float tiltUsedFrac  = 0.0f;
                        float palmPivotIn[3] = {0.0f, 0.0f, 0.0f};
                        if (wrFreeW > 1e-3f) {
                            const float scT = wrFreeW * freeScale;
                            const float om[3] = {resTorq[0] * scT, resTorq[1] * scT, resTorq[2] * scT};
                            const float reqAng = math::vlen(om);
                            const float curAngBefore = 2.0f * std::acos(std::clamp(std::fabs(qHandTiltScene[side][3]), 0.0f, 1.0f));
                            const float remBefore    = std::max(0.0f, kMaxHandTiltRad - curAngBefore);
                            float pOffPre[3];
                            palmCenterOffset(qHandCur, pOffPre);
                            const float didAng = applyHandTilt(om, 0.42f);
                            if (didAng > 1e-4f) {
                                const float wrExtra = sdWr - (rWrist + 0.012f * S0);
                                if (wrExtra > 0.002f * S0) {
                                    float pOffPost[3];
                                    palmCenterOffset(qHandCur, pOffPost);
                                    const float dP[3] = {pOffPost[0] - pOffPre[0], pOffPost[1] - pOffPre[1], pOffPost[2] - pOffPre[2]};
                                    const float outSwing = math::vdot(dP, nWrTmp);
                                    if (outSwing > 0.0005f) {
                                        const float wIn  = math::smoothstep(0.002f * S0, 0.018f * S0, wrExtra);
                                        const float pull = std::min(outSwing, wrExtra * 0.70f) * wIn * freeScale;
                                        for (int d = 0; d < 3; ++d) palmPivotIn[d] = -nWrTmp[d] * pull;
                                    }
                                }
                            }
                            const float tiltAbsorb  = (reqAng > 1e-4f) ? std::clamp(didAng / reqAng, 0.0f, 1.0f) : 0.0f;
                            const float capHeadroom = (fPass < 3) ? math::smoothstep(0.0f, 0.08f, remBefore - didAng) : 0.0f;
                            tiltUsedFrac = std::max(tiltAbsorb, capHeadroom) * wrFreeW;
                        }
                        const float remW = (1.0f - tiltUsedFrac) * freeScale;
                        const float liftMag = remW * (resPen - 0.0005f) * math::smoothstep(0.001f, 0.005f, resPen);
                        if (liftMag > 0.0005f) {
                            const float shHa[3] = {curHa[0] - curSh[0], curHa[1] - curSh[1], curHa[2] - curSh[2]};
                            if (math::vlen(shHa) > 0.85f * (L1 + L2)) {
                                applyClavShift(resN, liftMag * 0.65f);
                            }
                            const float zEl[3] = {0.0f, 0.0f, 0.0f};
                            const float liftHa[3] = {resN[0] * liftMag, resN[1] * liftMag, resN[2] * liftMag};
                            commitArmPush(zEl, liftHa);
                            continue;
                        }
                        if (math::vlen(palmPivotIn) > 0.0005f) {
                            const float zEl[3] = {0.0f, 0.0f, 0.0f};
                            commitArmPush(zEl, palmPivotIn);
                            continue;
                        }
                        if (tiltUsedFrac > 0.05f) continue;
                    }
                    break;
                }
                for (int f = 0; f < 5; ++f) {
                    for (int j = 0; j < 3; ++j) {
                        if (hasYawPre) {
                            float tmp[4];
                            math::qmul(qYawPreInv, qFingerScene[f][j], tmp);
                            math::qmul(tmp, qYawPre, qIkFinger[side][f][j]);
                            qmath::normalize(qIkFinger[side][f][j]);
                        } else {
                            std::memcpy(qIkFinger[side][f][j], qFingerScene[f][j], 16);
                        }
                        if (!std::isfinite(qIkFinger[side][f][j][0] + qIkFinger[side][f][j][1] +
                                           qIkFinger[side][f][j][2] + qIkFinger[side][f][j][3])) {
                            qIkFinger[side][f][j][0] = qIkFinger[side][f][j][1] = qIkFinger[side][f][j][2] = 0.0f;
                            qIkFinger[side][f][j][3] = 1.0f;
                        }
                    }
                }
            }
        }
    }

    // 8. Convert scene-space IK deltas into actorIdx's local character space via inv(qYaw) * qScene * qYaw
    const bool hasYaw = std::fabs(me.sceneLocalYawRad) > 1e-5f;
    float qYaw[4]    = {0.0f, 0.0f, 0.0f, 1.0f};
    float qYawInv[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    if (hasYaw) {
        const float half = 0.5f * me.sceneLocalYawRad;
        qYaw[2]    = std::sin(half);
        qYaw[3]    = std::cos(half);
        qYawInv[2] = -qYaw[2];
        qYawInv[3] =  qYaw[3];
    }

    auto toLocalCharQ = [&](const float qScene[4], float outLocal[4]) {
        if (hasYaw) {
            float tmp[4];
            math::qmul(qYawInv, qScene, tmp);
            math::qmul(tmp, qYaw, outLocal);
            qmath::normalize(outLocal);
        } else {
            std::memcpy(outLocal, qScene, 16);
        }
        if (!std::isfinite(outLocal[0] + outLocal[1] + outLocal[2] + outLocal[3])) {
            outLocal[0] = 0.0f; outLocal[1] = 0.0f; outLocal[2] = 0.0f; outLocal[3] = 1.0f;
        }
    };

    for (int side = 0; side < 2; ++side) {
        toLocalCharQ(qClavScene[side],     qIkClav[side]);
        toLocalCharQ(qUArmScene[side],     qIkUArm[side]);
        toLocalCharQ(qFArmScene[side],     qIkFArm[side]);
        toLocalCharQ(qHandTiltScene[side], qIkHand[side]);
    }
}

// Lock-free 250 Hz (4 ms) per-actor Contact IK cache with universal temporal damping & angular slew-rate guard:
//   - Prevents high-frequency hand/finger jitter & cut-locus magnet flips across all animations.
//   - Only damps the IK *correction delta* (never lags authored animation FK!), and resets instantaneously on scene/clip change.
struct alignas(64) ContactIkCache {
    std::atomic<uint32_t> seq{0};  // even = stable, odd = writer holds slot
    uint32_t              publishGen  = 0;
    uint64_t              timeBucket  = 0;
    double                lastSec     = -1.0;
    const OAnimClip*      myClip      = nullptr;
    const OAnimClip*      partnerClip = nullptr;
    int                   actorCount  = 0;
    uint32_t              bodyMode    = 0;
    bool                  hasSmooth   = false;
    float                 qClav[2][4] = {};
    float                 qUArm[2][4] = {};
    float                 qFArm[2][4] = {};
    float                 qHand[2][4] = {};
    float                 qFinger[2][5][3][4] = {};
};
inline ContactIkCache g_ikCache[kMaxActors];

inline void dampContactIkQuat(const float qPrev[4],
                              const float qRaw[4],
                              float dtSec,
                              float tauSec,
                              float maxRateRadSec,
                              float qOut[4]) {
    float qr[4] = {qRaw[0], qRaw[1], qRaw[2], qRaw[3]};
    float dot = qPrev[0] * qr[0] + qPrev[1] * qr[1] + qPrev[2] * qr[2] + qPrev[3] * qr[3];
    if (dot < 0.0f) {
        dot = -dot;
        qr[0] = -qr[0]; qr[1] = -qr[1]; qr[2] = -qr[2]; qr[3] = -qr[3];
    }
    const float ang = 2.0f * std::acos(std::clamp(dot, 0.0f, 1.0f));
    if (ang < 1e-5f) {
        std::memcpy(qOut, qr, 16);
        return;
    }
    const float expFrac = 1.0f - std::exp(-dtSec / std::max(1e-3f, tauSec));
    const float slewFrac = std::min(1.0f, (maxRateRadSec * dtSec) / ang);
    const float t = std::min(expFrac, slewFrac);
    qmath::slerp(qPrev, qr, t, qOut);
    qmath::normalize(qOut);
}

inline void solveActorContactIKCached(const ActivePoseState* st,
                                      int actorIdx,
                                      double nowSec,
                                      const SampledPose& myPose,
                                      float qIkClav[2][4],
                                      float qIkUArm[2][4],
                                      float qIkFArm[2][4],
                                      float qIkHand[2][4],
                                      float qIkFinger[2][5][3][4]) {
    if (!g_enableContactIK.load(std::memory_order_relaxed) ||
        !st || actorIdx < 0 || actorIdx >= st->actorCount || actorIdx >= kMaxActors ||
        (st->actorCount < 2 && !soloContactIk(st->actors[actorIdx]))) {
        clearFingerTurns(qIkFinger);
        for (int s = 0; s < 2; ++s) {
            qIkClav[s][0] = 0.0f; qIkClav[s][1] = 0.0f; qIkClav[s][2] = 0.0f; qIkClav[s][3] = 1.0f;
            qIkUArm[s][0] = 0.0f; qIkUArm[s][1] = 0.0f; qIkUArm[s][2] = 0.0f; qIkUArm[s][3] = 1.0f;
            qIkFArm[s][0] = 0.0f; qIkFArm[s][1] = 0.0f; qIkFArm[s][2] = 0.0f; qIkFArm[s][3] = 1.0f;
            qIkHand[s][0] = 0.0f; qIkHand[s][1] = 0.0f; qIkHand[s][2] = 0.0f; qIkHand[s][3] = 1.0f;
        }
        return;
    }

    const uint32_t         pubGen     = st->publishGen;
    const uint64_t         timeBucket = (nowSec >= 0.0) ? static_cast<uint64_t>(nowSec * 250.0) : 0ULL;
    const OAnimClip*       myClip     = st->actors[actorIdx].clip;
    const OAnimClip*       ptClip     = nullptr;
    const int              nActors    = std::min(st->actorCount, kMaxActors);
    for (int i = 0; i < nActors; ++i) {
        if (i != actorIdx && st->actors[i].active && st->actors[i].clip) {
            ptClip = st->actors[i].clip;
            break;
        }
    }

    const uint32_t curBodyMode = diag::off(diag::kIk) ? 0u : bodyIkMode();
    ContactIkCache& cache = g_ikCache[actorIdx];
    bool   havePrev = false;
    double prevSec  = -1.0;
    float  prevClav[2][4], prevUArm[2][4], prevFArm[2][4], prevHand[2][4], prevFinger[2][5][3][4];

    const uint32_t s1 = cache.seq.load(std::memory_order_acquire);
    if ((s1 & 1u) == 0u && s1 != 0u) {
        const bool sameScene = (cache.myClip == myClip &&
                                cache.partnerClip == ptClip &&
                                cache.actorCount == nActors &&
                                cache.bodyMode == curBodyMode);
        const bool exactHit  = sameScene && (cache.publishGen == pubGen && cache.timeBucket == timeBucket);
        float c[2][4], u[2][4], f[2][4], h[2][4], g[2][5][3][4];
        const double lSec = cache.lastSec;
        const bool   hSm  = cache.hasSmooth;
        std::memcpy(c, cache.qClav, sizeof(c));
        std::memcpy(u, cache.qUArm, sizeof(u));
        std::memcpy(f, cache.qFArm, sizeof(f));
        std::memcpy(h, cache.qHand, sizeof(h));
        std::memcpy(g, cache.qFinger, sizeof(g));
        std::atomic_thread_fence(std::memory_order_acquire);
        if (cache.seq.load(std::memory_order_relaxed) == s1) {
            if (exactHit) {
                std::memcpy(qIkClav, c, sizeof(c));
                std::memcpy(qIkUArm, u, sizeof(u));
                std::memcpy(qIkFArm, f, sizeof(f));
                std::memcpy(qIkHand, h, sizeof(h));
                std::memcpy(qIkFinger, g, sizeof(g));
                return;
            }
            if (sameScene && hSm && nowSec > lSec && (nowSec - lSec) < 0.25) {
                havePrev = true;
                prevSec  = lSec;
                std::memcpy(prevClav, c, sizeof(c));
                std::memcpy(prevUArm, u, sizeof(u));
                std::memcpy(prevFArm, f, sizeof(f));
                std::memcpy(prevHand, h, sizeof(h));
                std::memcpy(prevFinger, g, sizeof(g));
            }
        }
    }

    solveActorContactIK(st, actorIdx, nowSec, myPose, qIkClav, qIkUArm, qIkFArm, qIkHand, qIkFinger);

    if (havePrev) {
        const float dt = static_cast<float>(std::clamp(nowSec - prevSec, 0.001, 0.25));
        constexpr float kTauArm     = 0.020f;    // 20 ms responsive smoothing (zero 2 Hz thrust lag)
        constexpr float kRateClav   = 4.18879f;  // 240 deg/s clavicle anti-jump cap
        constexpr float kRateUArm   = 6.28319f;  // 360 deg/s upper-arm anti-jump cap
        constexpr float kRateFArm   = 10.47198f; // 600 deg/s forearm cap (matches ~2x two-bone elbow ratio)
        constexpr float kTauHand    = 0.055f;    // 55 ms smooth anatomical wrist compliance
        constexpr float kRateHand   = 1.83260f;  // 105 deg/s (~1.75 deg/frame @ 60 FPS) anti-snap cap
        constexpr float kTauFinger  = 0.060f;    // 60 ms smooth finger adaptation
        constexpr float kRateFinger = 2.09440f;  // 120 deg/s (~2.0 deg/frame @ 60 FPS) relative finger cap
        const float tArmExp = 1.0f - std::exp(-dt / kTauArm);
        auto armFrac = [&](const float qPrev[4], const float qNew[4], float maxRate) -> float {
            const float dot = std::clamp(std::fabs(qPrev[0] * qNew[0] + qPrev[1] * qNew[1] +
                                                   qPrev[2] * qNew[2] + qPrev[3] * qNew[3]), 0.0f, 1.0f);
            const float ang = 2.0f * std::acos(dot);
            return (ang > 1e-4f) ? std::min(tArmExp, (maxRate * dt) / ang) : 1.0f;
        };
        for (int s = 0; s < 2; ++s) {
            float rawHandInv[4], prevHandInv[4];
            math::qconj(qIkHand[s],  rawHandInv);
            math::qconj(prevHand[s], prevHandInv);
            const float tArm = std::min({armFrac(prevClav[s], qIkClav[s], kRateClav),
                                         armFrac(prevUArm[s], qIkUArm[s], kRateUArm),
                                         armFrac(prevFArm[s], qIkFArm[s], kRateFArm)});
            qmath::slerp(prevClav[s], qIkClav[s], tArm, qIkClav[s]);
            qmath::slerp(prevUArm[s], qIkUArm[s], tArm, qIkUArm[s]);
            qmath::slerp(prevFArm[s], qIkFArm[s], tArm, qIkFArm[s]);
            qmath::normalize(qIkClav[s]);
            qmath::normalize(qIkUArm[s]);
            qmath::normalize(qIkFArm[s]);
            dampContactIkQuat(prevHand[s], qIkHand[s], dt, kTauHand, kRateHand, qIkHand[s]);
            for (int f = 0; f < 5; ++f) {
                for (int j = 0; j < 3; ++j) {
                    float prevRel[4], rawRel[4], dampRel[4];
                    math::qmul(prevHandInv, prevFinger[s][f][j], prevRel);
                    qmath::normalize(prevRel);
                    math::qmul(rawHandInv, qIkFinger[s][f][j], rawRel);
                    qmath::normalize(rawRel);
                    dampContactIkQuat(prevRel, rawRel, dt, kTauFinger, kRateFinger, dampRel);
                    math::qmul(qIkHand[s], dampRel, qIkFinger[s][f][j]);
                    qmath::normalize(qIkFinger[s][f][j]);
                }
            }
        }
    }

    uint32_t exp = cache.seq.load(std::memory_order_relaxed);
    if ((exp & 1u) == 0u &&
        cache.seq.compare_exchange_strong(exp, exp + 1u, std::memory_order_acquire, std::memory_order_relaxed)) {
        cache.publishGen  = pubGen;
        cache.timeBucket  = timeBucket;
        cache.lastSec     = nowSec;
        cache.myClip      = myClip;
        cache.partnerClip = ptClip;
        cache.actorCount  = nActors;
        cache.bodyMode    = curBodyMode;
        cache.hasSmooth   = true;
        std::memcpy(cache.qClav, qIkClav, sizeof(cache.qClav));
        std::memcpy(cache.qUArm, qIkUArm, sizeof(cache.qUArm));
        std::memcpy(cache.qFArm, qIkFArm, sizeof(cache.qFArm));
        std::memcpy(cache.qHand, qIkHand, sizeof(cache.qHand));
        std::memcpy(cache.qFinger, qIkFinger, sizeof(cache.qFinger));
        cache.seq.store(exp + 2u, std::memory_order_release);
    }
}

struct alignas(64) OralAimState {
    uintptr_t skelObj       = 0;
    float     pitchDeltaDeg = 0.0f;  // EMA-smoothed oral pitch delta (deg)
    float     yawRad        = 0.0f;  // EMA-smoothed oral yaw delta (rad) around MH_C_PenisBase local +Y
    float     lenBoost      = 1.0f;  // EMA-smoothed gentle oral length boost (1.0 .. 1.12)
    double    lastSec       = 0.0;
    int8_t    oralPartner   = -1;    // Oral: actor whose mouth is on the shaft (release hysteresis)
    uint16_t  gripMask      = 0;     // Handjob: palms gripping the shaft, bit = actor*2 + (0 left, 1 right)
};
static_assert(kMaxActors * 2 <= 16, "OralAimState::gripMask holds two palms per actor");
inline OralAimState g_oralAim[kMaxActors];

// Lock-free seqlock cache of each actor's COMPLETED post-guardedSkelUpdate world mouth & palm centers.
// Eliminates cross-thread skeleton tearing when Actor 0 queries Actor 1's mouth/hands while Actor 1 is mid-pose!
struct alignas(64) ActorContactCache {
    std::atomic<uint32_t> seq{0};
    uintptr_t skelObj     = 0;
    float     mouthPos[3] = {0.0f, 0.0f, 0.0f};
    float     headFwdW[3] = {0.0f, 1.0f, 0.0f};
    float     lipUpW[3]   = {0.0f, 0.0f, 1.0f};
    float     lPalmPos[3] = {0.0f, 0.0f, 0.0f};
    float     rPalmPos[3] = {0.0f, 0.0f, 0.0f};
    float     minBodyZ    = 1e9f;
    float     hipMidPos[3] = {0.0f, 0.0f, 0.0f};        // midpoint of the hip joints
    float     hipQ[4]     = {0.0f, 0.0f, 0.0f, 1.0f};   // character axes (right, forward, up) of the pelvis in world
    float     hipSpan     = 0.0f;                       // distance between the hip joints (body scale included)
    double    updatedSec  = 0.0;
    uint8_t   hasMouth    = 0;
    uint8_t   hasFaceFwd  = 0;
    uint8_t   hasLipUp    = 0;
    uint8_t   hasLPalm    = 0;
    uint8_t   hasRPalm    = 0;
    uint8_t   hasMinBodyZ = 0;
    uint8_t   hasHips     = 0;
};
inline ActorContactCache    g_actorContactCache[kMaxActors];
inline std::atomic<double>  g_geoOralGiverSec[kMaxActors];

inline bool isGeoOralGiver(int actorIdx) {
    if (actorIdx < 0 || actorIdx >= kMaxActors) return false;
    const double t = g_geoOralGiverSec[actorIdx].load(std::memory_order_acquire);
    return (t > 0.0) && ((math::qpcSeconds() - t) < 0.35);
}

// Lock-free query of minimum world-space body skin Z across all active scene actors (fresh within 0.25s).
inline bool querySceneMinBodyZ(float& outMinZ) {
    const ActivePoseState* st = g_liveState.load(std::memory_order_acquire);
    if (!st || st->actorCount <= 0) return false;
    const int nAct = std::min(st->actorCount, kMaxActors);
    const double nowSec = math::qpcSeconds();

    float sceneMin = 1e9f;
    int   validCnt = 0;
    for (int i = 0; i < nAct; ++i) {
        const ActorPoseSlot& a = st->actors[i];
        if (!a.active || a.skelObj < 0x10000) continue;
        const ActorContactCache& cc = g_actorContactCache[i];
        float  mz = 1e9f;
        double ts = 0.0;
        uint8_t hasMz = 0;
        bool ok = false;
        for (int att = 0; att < 3; ++att) {
            const uint32_t s0 = cc.seq.load(std::memory_order_acquire);
            if ((s0 & 1u) != 0u) continue;
            if (cc.skelObj != a.skelObj) break;
            mz    = cc.minBodyZ;
            ts    = cc.updatedSec;
            hasMz = cc.hasMinBodyZ;
            std::atomic_thread_fence(std::memory_order_acquire);
            if (cc.seq.load(std::memory_order_acquire) == s0) {
                ok = true;
                break;
            }
        }
        if (ok && hasMz && std::isfinite(mz) && (nowSec - ts) <= 0.25) {
            sceneMin = std::min(sceneMin, mz);
            ++validCnt;
        }
    }
    if (validCnt <= 0 || !std::isfinite(sceneMin)) return false;
    outMinZ = sceneMin;
    return true;
}

// Separate noinline pass so curObjQ[96][4] (1.5 KB) never overlaps solveActorContactIK's stack frame!
__declspec(noinline) inline int applyRetargetedBonesPass(const ActorPoseSlot& actor,
                                                         int actorIdx,
                                                         const SampledPose& pose,
                                                         const float qIkClav[2][4],
                                                         const float qIkUArm[2][4],
                                                         const float qIkFArm[2][4],
                                                         const float qIkHand[2][4],
                                                         const float qIkFinger[2][5][3][4],
                                                         const float qSpRootObj[4],
                                                         bool wroteSpRoot,
                                                         uintptr_t buf,
                                                         int n,
                                                         bool syncFrame,
                                                         uintptr_t frame,
                                                         uintptr_t map,
                                                         ActorFrameSync* fs) {
    float curObjQ[kMaxMappedBones][4];
    bool  wroteBone[kMaxMappedBones] = {};
    int   authoredQCount = 0;

    for (int i = 0; i < actor.boneCount; ++i) {
        const MappedBoneEntry& e = actor.bones[i];
        if (e.slotIdx < 0 || e.slotIdx >= n) continue;

        const bool hasA = (e.oanimSlotA < SLOT_COUNT) && (pose.hasSlot[e.oanimSlotA] != 0);
        const bool hasB = (e.oanimSlotB < SLOT_COUNT) && (pose.hasSlot[e.oanimSlotB] != 0);

        float qDeltaChar[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        bool  applyRot      = false;

        if (e.oanimSlotA == e.oanimSlotB) {
            if (hasA) {
                std::memcpy(qDeltaChar, pose.qDelta[e.oanimSlotA], 16);
                applyRot = true;
            } else if (e.oanimSlotA == SLOT_PELVIS) {
                std::memcpy(qDeltaChar, pose.rootRotDelta, 16);
                applyRot = true;
            }
        } else {
            if (hasA && hasB) {
                qmath::slerp(pose.qDelta[e.oanimSlotA], pose.qDelta[e.oanimSlotB], e.blendT, qDeltaChar);
                applyRot = true;
            } else if (hasA) {
                std::memcpy(qDeltaChar, pose.qDelta[e.oanimSlotA], 16);
                applyRot = true;
            } else if (hasB) {
                std::memcpy(qDeltaChar, pose.qDelta[e.oanimSlotB], 16);
                applyRot = true;
            }
        }

        if (!applyRot) {
            std::memcpy(curObjQ[i], e.qBindObj, 16);
            continue;
        }

        // Apply 2-Actor Contact IK deltas in actor's local character space (Clavicle, UpperArm, Forearm only;
        // Hand & fingers automatically preserve exact FK world orientation!)
        if (e.oanimSlotA == e.oanimSlotB) {
            const float* qIk = nullptr;
            if      (e.oanimSlotA == SLOT_L_CLAVICLE) qIk = qIkClav[0];
            else if (e.oanimSlotA == SLOT_R_CLAVICLE) qIk = qIkClav[1];
            else if (e.oanimSlotA == SLOT_L_UPPERARM) qIk = qIkUArm[0];
            else if (e.oanimSlotA == SLOT_R_UPPERARM) qIk = qIkUArm[1];
            else if (e.oanimSlotA == SLOT_L_FOREARM)  qIk = qIkFArm[0];
            else if (e.oanimSlotA == SLOT_R_FOREARM)  qIk = qIkFArm[1];
            else if (e.oanimSlotA == SLOT_L_HAND)     qIk = qIkHand[0];
            else if (e.oanimSlotA == SLOT_R_HAND)     qIk = qIkHand[1];
            else if (e.oanimSlotA >= SLOT_L_THUMB0 && e.oanimSlotA <= SLOT_R_PINKY2) {
                const int fi = e.oanimSlotA - SLOT_L_THUMB0;  // 2 hands x 5 fingers x 3 joints
                qIk = qIkFinger[fi / 15][(fi % 15) / 3][fi % 3];
            }
            if (qIk && std::fabs(qIk[3]) < 0.9999995f) {
                float qCombined[4];
                math::qmul(qIk, qDeltaChar, qCombined);
                qmath::normalize(qCombined);
                std::memcpy(qDeltaChar, qCombined, 16);
            }
        }

        // Retarget character-space delta into GTA VI object space:
        //   Q_delta_gta_obj = C * Q_delta_char * inv(C)
        //   Q_gta_obj       = Q_delta_gta_obj * Q_gta_bind_obj
        float tmp[4], qDeltaGtaObj[4], qGtaObj[4];
        math::qmul(actor.qBasis, qDeltaChar, tmp);
        math::qmul(tmp, actor.qBasisInv, qDeltaGtaObj);
        math::qmul(qDeltaGtaObj, e.qBindObj, qGtaObj);
        qmath::normalize(qGtaObj);
        std::memcpy(curObjQ[i], qGtaObj, 16);
        wroteBone[i] = true;

        // Compute parent object-space orientation from nearest mapped ancestor (NEVER read stale objSlot()!)
        float qParObj[4];
        if (e.mappedAncestorEntry >= 0 && e.mappedAncestorEntry < i && wroteBone[e.mappedAncestorEntry]) {
            math::qmul(curObjQ[e.mappedAncestorEntry], e.qRelFromAncestorBind, qParObj);
            qmath::normalize(qParObj);
        } else if (wroteSpRoot && actor.spineRootBoneIdx >= 0 && e.parentBoneIdx == actor.spineRootBoneIdx) {
            // SKEL_Spine0's parent SKEL_Spine_Root is now driven by SLOT_PELVIS orientation above
            std::memcpy(qParObj, qSpRootObj, 16);
        } else {
            // Roots (SKEL_Pelvis under SKEL_ROOT) were reset to bind above!
            std::memcpy(qParObj, e.qParentBindObj, 16);
        }

        // Q_gta_local = inv(Q_gta_parent_obj) * Q_gta_obj
        float qParInv[4], qLocal[4];
        math::qconj(qParObj, qParInv);
        math::qmul(qParInv, qGtaObj, qLocal);
        qmath::normalize(qLocal);

        float* dst = reinterpret_cast<float*>(buf + static_cast<size_t>(e.slotIdx) * 48);
        dst[0] = qLocal[0];
        dst[1] = qLocal[1];
        dst[2] = qLocal[2];
        dst[3] = qLocal[3];
        if (fs && fs->boneCount < kMaxMappedBones) {
            const int fi = fs->boneCount++;
            fs->boneIdx[fi] = e.boneIdx;
            std::memcpy(fs->boneQ[fi], qLocal, 16);
        }
        if (syncFrame) {
            int wroteQ = 0;
            uint16_t sq = 0;
            guardedWriteFrameBone(frame, map, e.boneIdx, actor.totalBones, 0, qLocal, nullptr, &wroteQ, nullptr, &sq, nullptr);
            if (wroteQ) {
                ++authoredQCount;
                if (fs) fs->pushOverride(sq, true, qLocal);
            } else if (actorIdx == 1 && g_authDiag.ready.load(std::memory_order_relaxed) == 0 &&
                       g_authDiag.unauthCount < 16) {
                g_authDiag.unauthBoneIdx[g_authDiag.unauthCount] = e.boneIdx;
                g_authDiag.unauthSlot[g_authDiag.unauthCount]    = e.oanimSlotA;
                ++g_authDiag.unauthCount;
            }
            if (actorIdx == 1 && g_authDiag.ready.load(std::memory_order_relaxed) == 0) {
                if (e.oanimSlotA == SLOT_PELVIS && e.oanimSlotB == SLOT_PELVIS) g_authDiag.pelvQAuth = wroteQ;
                else if (e.oanimSlotA == SLOT_SPINE0 && e.blendT < 0.01f)       g_authDiag.sp0QAuth  = wroteQ;
                else if (e.oanimSlotA == SLOT_SPINE0 && e.blendT > 0.20f && e.blendT < 0.50f) g_authDiag.sp1QAuth = wroteQ;
                else if (e.oanimSlotB == SLOT_SPINE2 && (e.oanimSlotA == SLOT_SPINE2 || e.blendT > 0.95f)) g_authDiag.sp6QAuth = wroteQ;
                else if (e.oanimSlotA == SLOT_HEAD && e.oanimSlotB == SLOT_HEAD) g_authDiag.headQAuth = wroteQ;
            }
        }
    }
    return authoredQCount;
}

// ============================================================================
//  SkeletonPose (0x04DA5740) Real-Time Retargeting Callback
// ============================================================================
// Pitch/yaw correction (relative to sosBend) that points the shaft at the mapped receiver's opening.
// Leaves the outputs at 0 (= plain sosBend) when the receiver is missing, stale, out of reach or facing away.
__declspec(noinline) inline void calcPenetrationAim(const ActivePoseState* state,
                                                    int actorIdx,
                                                    const ActorPoseSlot& actor,
                                                    uintptr_t skelObj,
                                                    int parIdx,
                                                    double nowSec,
                                                    float& outPitchDeltaDeg,
                                                    float& outYawRad) {
    const int ti = actor.facial.penisTargetIdx;
    if (!g_enablePenetrationAim.load(std::memory_order_relaxed) || !state || ti < 0 || ti == actorIdx ||
        ti >= std::min(state->actorCount, kMaxActors) || parIdx < 0 ||
        actor.penis.sosBend <= -10 || actor.penis.shaftLen <= 0.0f) return;
    const ActorPoseSlot& rcv = state->actors[ti];
    if (!rcv.active || rcv.skelObj < 0x10000) return;

    // Seqlock read of the receiver's completed hip frame
    const ActorContactCache& cc = g_actorContactCache[ti];
    float hip[3] = {}, hipQ[4] = {}, hipSpan = 0.0f;
    bool  ok = false;
    for (int att = 0; att < 2 && !ok; ++att) {
        const uint32_t s0 = cc.seq.load(std::memory_order_acquire);
        if ((s0 & 1u) != 0u) continue;
        if (cc.skelObj != rcv.skelObj || !cc.hasHips) return;
        std::memcpy(hip, cc.hipMidPos, 12);
        std::memcpy(hipQ, cc.hipQ, 16);
        hipSpan = cc.hipSpan;
        const double ts = cc.updatedSec;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (cc.seq.load(std::memory_order_acquire) != s0) continue;
        if ((nowSec - ts) > 0.25) return;
        ok = true;
    }
    float base[3] = {}, qPar[4] = {};
    if (!ok || !guardedWorldPos(skelObj, actor.penis.boneIdx[0], base) || !guardedWorldRot(skelObj, parIdx, qPar)) return;

    const PenetrationSite& site = (actor.facial.penisTargetMode == PenisTargetMode::Anal) ? kAnalSite : kVaginalSite;
    const float sc = std::clamp(hipSpan / kRefHipSpan, 0.70f, 1.40f);
    const float pt[3] = {site.point[0] * sc, site.point[1] * sc, site.point[2] * sc};
    float ptW[3], dirW[3];
    math::qrot(hipQ, pt, ptW);
    math::qrot(hipQ, site.dir, dirW);

    // Aim at the opening while the tip is outside; once inside, shift the target deeper along the canal
    // so the direction stays well defined (and steady) when the base reaches the opening.
    float v[3] = {hip[0] + ptW[0] - base[0], hip[1] + ptW[1] - base[1], hip[2] + ptW[2] - base[2]};
    const float dist  = math::vlen(v);
    const float len   = actor.penis.shaftLen * ((actor.entityScale > 0.25f) ? actor.entityScale : 1.0f);
    const float inner = kPenInnerFrac * std::max(0.0f, len - dist);
    for (int k = 0; k < 3; ++k) v[k] += dirW[k] * inner;
    if (!math::vnorm(v)) return;

    float w = 1.0f - math::smoothstep(len + kPenRangeFull, len + kPenRangeZero, dist);
    w *= math::smoothstep(kPenFacingZero, kPenFacingFull, math::vdot(v, dirW));
    if (w <= 0.0f) return;

    constexpr float kRadToDeg = 180.0f / 3.14159265358979323846f;
    float qParInv[4], vp[3];
    math::qconj(qPar, qParInv);
    math::qrot(qParInv, v, vp);  // parent axes: +X down, +Y forward, +Z right
    const float basePitchDeg = std::clamp(static_cast<float>(actor.penis.sosBend), -9.0f, 9.0f) * 8.0f + 5.0f;
    float dPitch = (std::atan2(vp[1], vp[0]) * kRadToDeg - 90.0f - actor.penis.chordOffsetDeg) / actor.penis.chordSlope
                   - basePitchDeg;
    if (dPitch < -180.0f) dPitch += 360.0f;
    const float dYaw = -std::asin(std::clamp(vp[2], -1.0f, 1.0f)) * kRadToDeg;
    w *= 1.0f - math::smoothstep(kPenMaxPitchDeg, kPenMaxPitchDeg + kPenFadeDeg, std::fabs(dPitch));
    w *= 1.0f - math::smoothstep(kPenMaxYawDeg, kPenMaxYawDeg + kPenFadeDeg, std::fabs(dYaw));
    outPitchDeltaDeg = std::clamp(dPitch, -kPenMaxPitchDeg, kPenMaxPitchDeg) * w;
    outYawRad        = std::clamp(dYaw, -kPenMaxYawDeg, kPenMaxYawDeg) * w / kRadToDeg;
}

inline void applyPoseToActor(const ActivePoseState* state,
                             int actorIdx,
                             const ActorPoseSlot& actor,
                             uintptr_t skelObj,
                             uintptr_t buf,
                             int n,
                             uintptr_t frame,
                             uintptr_t map) {
    if (!actor.active || !actor.clip || actor.boneCount <= 0 || n != actor.posedSlots) return;

    const double nowSec = math::qpcSeconds();

    SampledPose pose{};
    sampleActorPoseAt(actor, nowSec, pose);

    float qIkClav[2][4], qIkUArm[2][4], qIkFArm[2][4], qIkHand[2][4], qIkFinger[2][5][3][4];
    solveActorContactIKCached(state, actorIdx, nowSec, pose, qIkClav, qIkUArm, qIkFArm, qIkHand, qIkFinger);
    if (!diag::off(diag::kIk)) {
        if (g_enableContactIK.load(std::memory_order_relaxed)) {
            applyBodyIKPoseOnly(state, actorIdx, nowSec, pose);
        } else {
            applyBodyIK(state, actorIdx, nowSec, pose, qIkUArm, qIkFArm);
        }
    }

    auto localSlot = [&](int slotIdx) -> float* {
        return reinterpret_cast<float*>(buf + static_cast<size_t>(slotIdx) * 48);
    };

    const bool syncFrame = !diag::off(diag::kFrame) &&
                           (frame > 0x10000 && map > 0x10000 && (frame & 15u) == 0 && actor.totalBones > 0);
    ActorFrameSync* fs = (actorIdx >= 0 && actorIdx < kMaxActors) ? &g_frameSync[actorIdx] : nullptr;
    if (fs) {
        fs->skelObj.store(skelObj, std::memory_order_relaxed);
        if (syncFrame) {
            fs->map.store(map, std::memory_order_relaxed);
            fs->noteWorkFrame(frame);
        }
        const uint32_t s = fs->seq.load(std::memory_order_relaxed);
        fs->seq.store((s + 1u) | 1u, std::memory_order_release);
        fs->totalBones       = actor.totalBones;
        fs->rootBoneIdx      = -1;
        fs->spineRootBoneIdx = -1;
        fs->pelvisBoneIdx    = -1;
        fs->boneCount        = 0;
        fs->clearOverrides();
    }

    // 1. Move SKEL_ROOT [0] to posed rootPos and reset SKEL_ROOT / SKEL_Spine_Root / SKEL_Pelvis locals.
    //    CRITICAL: In GTA VI, SKEL_Pelvis [1] and SKEL_Spine_Root [108] are SIBLINGS under SKEL_ROOT [0]!
    //    When useEntityRootPos is active, CPed itself is already placed at entityRootChar*sceneScale so
    //    strand hair, cloth, and shadows stay glued to the head/body, and SKEL_ROOT only carries the tiny
    //    sub-frame residual (typically < 1cm) for silky 60+ FPS interpolation!
    if (actor.rootSlot >= 0 && actor.rootSlot < n) {
        const float S    = (actor.entityScale > 0.25f) ? actor.entityScale : 1.0f;
        const float invS = 1.0f / S;
        float targetPelvChar[3];
        computeTargetPelvChar(actor, pose.rootPos, pose.rootRotDelta, targetPelvChar);
        float rootChar[3];
        if (actor.useEntityRootPos) {
            rootChar[0] = ((targetPelvChar[0] - actor.entityRootChar[0]) + actor.offsetX) * invS;
            rootChar[1] = ((targetPelvChar[1] - actor.entityRootChar[1]) + actor.offsetY) * invS;
            rootChar[2] = ((targetPelvChar[2] - actor.entityRootChar[2]) + actor.heightOffset) * invS;
        } else {
            rootChar[0] = (targetPelvChar[0] + actor.offsetX) * invS;
            rootChar[1] = (targetPelvChar[1] + actor.offsetY) * invS;
            rootChar[2] = ((targetPelvChar[2] - S * actor.gtaPelvisHeight) + actor.heightOffset) * invS;
        }
        float rootObj[3];
        math::qrot(actor.qBasis, rootChar, rootObj);

        float* rt = localSlot(actor.rootSlot);
        rt[0] = actor.rootBindRot[0];
        rt[1] = actor.rootBindRot[1];
        rt[2] = actor.rootBindRot[2];
        rt[3] = actor.rootBindRot[3];
        rt[4] = actor.rootBindT[0] + rootObj[0];
        rt[5] = actor.rootBindT[1] + rootObj[1];
        rt[6] = actor.rootBindT[2] + rootObj[2];
        if (fs) {
            fs->rootBoneIdx = actor.rootBoneIdx;
            std::memcpy(fs->rootQ, rt, 16);
            std::memcpy(fs->rootT, rt + 4, 12);
        }
        if (syncFrame) {
            int wq = 0, wt = 0;
            uint16_t sq = 0, st = 0;
            guardedWriteFrameBone(frame, map, actor.rootBoneIdx, actor.totalBones, 0, rt, rt + 4, &wq, &wt, &sq, &st);
            if (fs && wq) fs->pushOverride(sq, true, rt);
            if (fs && wt) fs->pushOverride(st, false, rt + 4);
            if (actorIdx == 1 && g_authDiag.ready.load(std::memory_order_relaxed) == 0) {
                g_authDiag.rootQAuth = wq;
                g_authDiag.rootTAuth = wt;
            }
        }
    }
    // Drive SKEL_Spine_Root [108] with SLOT_PELVIS orientation so SKEL_Spine0 local twist stays small (~4-10 deg)
    // instead of 180 deg when facing away/reclining — prevents RAGE crExpressions from exploding BM_*/SEC_* torso bones!
    float qSpRootObj[4] = {
        actor.spineRootBindObjQ[0], actor.spineRootBindObjQ[1],
        actor.spineRootBindObjQ[2], actor.spineRootBindObjQ[3],
    };
    bool wroteSpRoot = false;
    if (actor.spineRootSlot >= 0 && actor.spineRootSlot < n) {
        const float* qDeltaPelvChar = (pose.hasSlot[SLOT_PELVIS] != 0)
                                          ? pose.qDelta[SLOT_PELVIS]
                                          : pose.rootRotDelta;
        float tmpPelv[4], qDeltaPelvGtaObj[4];
        math::qmul(actor.qBasis, qDeltaPelvChar, tmpPelv);
        math::qmul(tmpPelv, actor.qBasisInv, qDeltaPelvGtaObj);
        math::qmul(qDeltaPelvGtaObj, actor.spineRootBindObjQ, qSpRootObj);
        qmath::normalize(qSpRootObj);

        float qSpParInv[4], qSpRootLocal[4];
        math::qconj(actor.spineRootParBindObjQ, qSpParInv);
        math::qmul(qSpParInv, qSpRootObj, qSpRootLocal);
        qmath::normalize(qSpRootLocal);

        float* sr = localSlot(actor.spineRootSlot);
        sr[0] = qSpRootLocal[0];
        sr[1] = qSpRootLocal[1];
        sr[2] = qSpRootLocal[2];
        sr[3] = qSpRootLocal[3];
        sr[4] = actor.spineRootBindT[0];
        sr[5] = actor.spineRootBindT[1];
        sr[6] = actor.spineRootBindT[2];
        // Authored pelvis<->spine slide (v2 clips): char -> object -> parent (SKEL_ROOT) local, entity scale removed
        float spShiftChar[3];
        if (calcGtaSpineShift(actor, pose, spShiftChar)) {
            const float invS = 1.0f / ((actor.entityScale > 0.25f) ? actor.entityScale : 1.0f);
            float shObj[3], shLocal[3];
            math::qrot(actor.qBasis, spShiftChar, shObj);
            math::qrot(qSpParInv, shObj, shLocal);
            for (int k = 0; k < 3; ++k) sr[4 + k] += shLocal[k] * invS;
        }
        wroteSpRoot = true;
        if (fs) {
            fs->spineRootBoneIdx = actor.spineRootBoneIdx;
            std::memcpy(fs->spineRootQ, sr, 16);
            std::memcpy(fs->spineRootT, sr + 4, 12);
        }
        if (syncFrame) {
            int wq = 0, wt = 0;
            uint16_t sq = 0, st = 0;
            guardedWriteFrameBone(frame, map, actor.spineRootBoneIdx, actor.totalBones, 0, sr, sr + 4, &wq, &wt, &sq, &st);
            if (fs && wq) fs->pushOverride(sq, true, sr);
            if (fs && wt) fs->pushOverride(st, false, sr + 4);
            if (actorIdx == 1 && g_authDiag.ready.load(std::memory_order_relaxed) == 0) {
                g_authDiag.spRootQAuth = wq;
                g_authDiag.spRootTAuth = wt;
            }
        }
    }
    if (actor.pelvisSlot >= 0 && actor.pelvisSlot < n) {
        float* pelv = localSlot(actor.pelvisSlot);
        pelv[4] = actor.pelvisBindT[0];
        pelv[5] = actor.pelvisBindT[1];
        pelv[6] = actor.pelvisBindT[2];
        if (fs) {
            fs->pelvisBoneIdx = actor.pelvisBoneIdx;
            std::memcpy(fs->pelvisT, pelv + 4, 12);
        }
        if (syncFrame) {
            int wt = 0;
            uint16_t st = 0;
            guardedWriteFrameBone(frame, map, actor.pelvisBoneIdx, actor.totalBones, 0, nullptr, pelv + 4, nullptr, &wt, nullptr, &st);
            if (fs && wt) fs->pushOverride(st, false, pelv + 4);
            if (actorIdx == 1 && g_authDiag.ready.load(std::memory_order_relaxed) == 0) {
                g_authDiag.pelvTAuth = wt;
            }
        }
    }

    // 2. Retarget all mapped bones in topological order (noinline keeps curObjQ off stack during Contact IK!)
    const int authoredQCount = applyRetargetedBonesPass(
        actor, actorIdx, pose, qIkClav, qIkUArm, qIkFArm, qIkHand, qIkFinger,
        qSpRootObj, wroteSpRoot, buf, n, syncFrame, frame, map, fs);

    if (syncFrame && actorIdx == 1) {
        g_frameAuthoredLast.store(static_cast<uint32_t>(authoredQCount), std::memory_order_relaxed);
        g_frameMappedLast.store(static_cast<uint32_t>(actor.boneCount), std::memory_order_relaxed);
        int exp = 0;
        g_authDiag.ready.compare_exchange_strong(exp, 2, std::memory_order_release);
    }

    if (fs) {
        const uint32_t s = fs->seq.load(std::memory_order_relaxed);
        fs->seq.store((s + 1u) & ~1u, std::memory_order_release);
    }

    // 3. Additive facial bone offsets (jaw, eyeball gaze pitch/yaw, eyelids, brows, tongue)
    const FacialControlState& fc = actor.facial;
    const float retargetJawAmt = std::max(fc.jawOpen, fc.oralJawExtra);
    if (actor.retargetJawSlot >= 0 && actor.retargetJawSlot < n && retargetJawAmt > 0.001f) {
        const float axRight[3] = {1.0f, 0.0f, 0.0f};
        float qAdd[4], qOut[4];
        qmath::fromAxisAngle(axRight, std::clamp(retargetJawAmt, 0.0f, 1.0f) * 0.46f, qAdd);
        float* jaw = localSlot(actor.retargetJawSlot);
        math::qmul(jaw, qAdd, qOut);
        qmath::normalize(qOut);
        std::memcpy(jaw, qOut, 16);
        if (syncFrame && actor.retargetJawBoneIdx >= 0) {
            guardedWriteFrameBone(frame, map, actor.retargetJawBoneIdx, actor.totalBones, 0, qOut, nullptr);
        }
    }
    // Additive LOD0 FB_Jaw boost (~10.3 deg on top of FaceEngine's full jaw_y=-1.0 -> anatomic ~30-33 deg total)
    // + synchronous parting of non-FB_Jaw lip bones so the lip aperture itself opens wide with the jaw!
    if (fc.oralJawExtra > 0.001f) {
        const float wOral = std::clamp(fc.oralJawExtra, 0.0f, 1.0f);
        if (actor.jawSlot >= 0 && actor.jawSlot < n) {
            float qAdd[4], qOut[4];
            qmath::fromAxisAngle(actor.jawOpenAxisLocal, wOral * 0.18f, qAdd);
            float* jaw = localSlot(actor.jawSlot);
            math::qmul(jaw, qAdd, qOut);
            qmath::normalize(qOut);
            std::memcpy(jaw, qOut, 16);
            if (syncFrame && actor.jawBoneIdx >= 0) {
                guardedWriteFrameBone(frame, map, actor.jawBoneIdx, actor.totalBones, 0, qOut, nullptr);
            }
        }
        for (int li = 0; li < actor.oralLipCount && li < ActorPoseSlot::kMaxOralLipBones; ++li) {
            const int16_t sIdx = actor.oralLipSlot[li];
            if (sIdx < 0 || sIdx >= n) continue;
            float* lp = localSlot(sIdx);
            lp[4] += actor.oralLipDeltaT[li][0] * wOral;
            lp[5] += actor.oralLipDeltaT[li][1] * wOral;
            lp[6] += actor.oralLipDeltaT[li][2] * wOral;
            if (syncFrame && actor.oralLipBoneIdx[li] >= 0) {
                guardedWriteFrameBone(frame, map, actor.oralLipBoneIdx[li], actor.totalBones, 0, nullptr, lp + 4);
            }
        }
    }

    if ((std::fabs(fc.eyeYaw) > 0.001f || std::fabs(fc.eyePitch) > 0.001f)) {
        // Verified GTA VI FB_L/R_Eyeball local axes: +Y = Up (yaw), +X = Left (pitch)
        const float axUp[3]   = {0.0f, 1.0f, 0.0f};
        const float axLeft[3] = {1.0f, 0.0f, 0.0f};
        float qY[4], qP[4], qEye[4];
        qmath::fromAxisAngle(axUp,   +std::clamp(fc.eyeYaw,   -1.0f, 1.0f) * 0.35f, qY);
        qmath::fromAxisAngle(axLeft, -std::clamp(fc.eyePitch, -1.0f, 1.0f) * 0.28f, qP);
        math::qmul(qY, qP, qEye);

        auto applyEye = [&](int16_t slot, int16_t boneIdx) {
            if (slot < 0 || slot >= n) return;
            float* e = localSlot(slot);
            float qOut[4];
            math::qmul(e, qEye, qOut);
            qmath::normalize(qOut);
            std::memcpy(e, qOut, 16);
            if (syncFrame) {
                guardedWriteFrameBone(frame, map, boneIdx, actor.totalBones, 0, qOut, nullptr);
            }
        };
        applyEye(actor.lEyeSlot, actor.lEyeBoneIdx);
        applyEye(actor.rEyeSlot, actor.rEyeBoneIdx);
    }

    if (fc.blink > 0.001f) {
        const float drop = std::clamp(fc.blink, 0.0f, 1.0f) * 0.008f;
        const int   axis = actor.lidIsRetarget ? 1 : 2;  // FB_Retargeting_* has local +Y up
        if (actor.lLidUpperSlot >= 0 && actor.lLidUpperSlot < n) {
            float* lid = localSlot(actor.lLidUpperSlot);
            lid[4 + axis] = actor.lLidBindT[axis] - drop;
            if (syncFrame) {
                guardedWriteFrameBone(frame, map, actor.lLidBoneIdx, actor.totalBones, 0, nullptr, lid + 4);
            }
        }
        if (actor.rLidUpperSlot >= 0 && actor.rLidUpperSlot < n) {
            float* lid = localSlot(actor.rLidUpperSlot);
            lid[4 + axis] = actor.rLidBindT[axis] - drop;
            if (syncFrame) {
                guardedWriteFrameBone(frame, map, actor.rLidBoneIdx, actor.totalBones, 0, nullptr, lid + 4);
            }
        }
    }

    if (std::fabs(fc.brow) > 0.001f) {
        const float shift = std::clamp(fc.brow, -1.0f, 1.0f) * 0.005f;
        if (actor.lBrowSlot >= 0 && actor.lBrowSlot < n) {
            float* br = localSlot(actor.lBrowSlot);
            br[5] = actor.lBrowBindT[1] + shift;
            if (syncFrame) {
                guardedWriteFrameBone(frame, map, actor.lBrowBoneIdx, actor.totalBones, 0, nullptr, br + 4);
            }
        }
        if (actor.rBrowSlot >= 0 && actor.rBrowSlot < n) {
            float* br = localSlot(actor.rBrowSlot);
            br[5] = actor.rBrowBindT[1] + shift;
            if (syncFrame) {
                guardedWriteFrameBone(frame, map, actor.rBrowBoneIdx, actor.totalBones, 0, nullptr, br + 4);
            }
        }
    }

    // Tongue protrusion (FB_Tongue00..02) ONLY when mouth is opened by native mood (never clip closed lips!)
    if (fc.tongueOut > 0.05f && fc.moodDrivesJaw) {
        const float tOut = std::clamp(fc.tongueOut, 0.0f, 1.0f);
        const float axZ[3] = {0.0f, 0.0f, 1.0f};
        float qCurl[4];
        qmath::fromAxisAngle(axZ, -0.10f * tOut, qCurl);
        for (int k = 0; k < 3; ++k) {
            const int16_t sIdx = actor.tongueSlot[k];
            if (sIdx < 0 || sIdx >= n) continue;
            float* tg = localSlot(sIdx);
            float qOut[4];
            math::qmul(actor.tongueDefQ[k], qCurl, qOut);
            qmath::normalize(qOut);
            std::memcpy(tg, qOut, 16);
            tg[4] = actor.tongueDefT[k][0];
            tg[5] = actor.tongueDefT[k][1] + 0.005f * tOut;
            tg[6] = actor.tongueDefT[k][2];
            if (syncFrame && actor.tongueBoneIdx[k] >= 0) {
                guardedWriteFrameBone(frame, map, actor.tongueBoneIdx[k], actor.totalBones, 0, qOut, tg + 4);
            }
        }
    }

    // 3b. Male genital erection, sosBend + EMA-smoothed Oral Aim + scrotum tuck (single pass BEFORE guardedSkelUpdate!)
    //     NOTE: SkeletonUpdateBone multiplies scale cumulatively down the hierarchy, so apply
    //     erect scale ONLY on k==1 (MH_C_Penis01) and 1.0 on all others!
    //     Applying oralAim here (instead of mutating bones in Step 4b) ensures zero tearing/jitter across all passes.
    if (actor.penis.hasPenis) {
        constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
        const float erect = (actor.penis.sosBend > -10) ? 1.0f : 0.0f;
        if (erect > 0.001f) {
            const float basePitchDeg = std::clamp(static_cast<float>(actor.penis.sosBend), -9.0f, 9.0f) * 8.0f + 5.0f;
            float aimPitchDeg = 0.0f;
            float aimYawRad   = 0.0f;
            float aimLenBoost = 1.0f;
            if (actorIdx >= 0 && actorIdx < kMaxActors && g_oralAim[actorIdx].skelObj == skelObj) {
                aimPitchDeg = g_oralAim[actorIdx].pitchDeltaDeg;
                aimYawRad   = g_oralAim[actorIdx].yawRad;
                aimLenBoost = g_oralAim[actorIdx].lenBoost;
            }
            const float pitchDeg = std::clamp(basePitchDeg + aimPitchDeg, -78.0f, 88.0f);
            // Erect penis pivots 85% at base + 15% subtle natural curve along shaft so the tip chord
            // reaches ~93.5% of pitchDeg (eliminating the ~9-12 deg chord under-rotation in lying/Femdom poses!)
            const float targetAng[PenisRig::kBoneCount] = {
                (90.0f + kErectBendFrac[0] * pitchDeg) * kDegToRad,
                (kErectBendFrac[1] * pitchDeg) * kDegToRad,
                (kErectBendFrac[2] * pitchDeg) * kDegToRad,
                (kErectBendFrac[3] * pitchDeg) * kDegToRad,
                0.0f,
                0.0f,
            };
            const float transLenMult = kErectShaftLenMult * std::clamp(aimLenBoost, 1.0f, 1.12f);
            for (int k = 0; k < PenisRig::kBoneCount; ++k) {
                const int16_t sIdx = actor.penis.slotIdx[k];
                if (sIdx < 0 || sIdx >= n) continue;
                const float half = targetAng[k] * 0.5f;
                float q[4] = {0.0f, 0.0f, std::sin(half), std::cos(half)};
                if (k == 0 && std::fabs(aimYawRad) > 0.002f) {
                    const float yHalf = aimYawRad * 0.5f;
                    const float qYaw[4] = {0.0f, std::sin(yHalf), 0.0f, std::cos(yHalf)};
                    float qComb[4];
                    math::qmul(q, qYaw, qComb);
                    qmath::normalize(qComb);
                    std::memcpy(q, qComb, 16);
                }
                float* dst = localSlot(sIdx);
                dst[0] = q[0];
                dst[1] = q[1];
                dst[2] = q[2];
                dst[3] = q[3];
                // Physically lengthen the shaft by scaling child segment translations (k=1..5) along the chain!
                // (RAGE skinning ignores/clamps non-uniform bone scale on MH_C_Penis*, whereas bone trans is exact.)
                const float tMul = (k >= 1) ? transLenMult : 1.0f;
                dst[4] = actor.penis.defTrans[k][0] * tMul;
                dst[5] = actor.penis.defTrans[k][1] * tMul;
                dst[6] = actor.penis.defTrans[k][2] * tMul;
                if (k == 1) {
                    dst[8] = kErectGirthScale[0]; dst[9] = kErectGirthScale[1]; dst[10] = kErectGirthScale[2];
                } else {
                    dst[8] = 1.0f; dst[9] = 1.0f; dst[10] = 1.0f;
                }
                if (syncFrame && actor.penis.boneIdx[k] >= 0) {
                    guardedWriteFrameBone(frame, map, actor.penis.boneIdx[k], actor.totalBones, 0, q, dst + 4);
                }
            }
            if (actor.penis.scrotumSlot >= 0 && actor.penis.scrotumSlot < n) {
                float* sc = localSlot(actor.penis.scrotumSlot);
                // Keep scrotum cleanly outside pelvis skin (+Y forward, -X slightly up toward shaft root)
                // without touching the shaft; fade back to bind pose on steep downward pitch (e.g. 69).
                const float downFade = 1.0f - math::smoothstep(15.0f, 55.0f, -pitchDeg);
                sc[0] = actor.penis.scrotumDefQ[0];
                sc[1] = actor.penis.scrotumDefQ[1];
                sc[2] = actor.penis.scrotumDefQ[2];
                sc[3] = actor.penis.scrotumDefQ[3];
                sc[4] = actor.penis.scrotumDefT[0] - 0.008f * downFade;
                sc[5] = actor.penis.scrotumDefT[1] + 0.006f * downFade;
                sc[6] = actor.penis.scrotumDefT[2];
                sc[8] = 1.0f; sc[9] = 1.0f; sc[10] = 1.0f;
                if (syncFrame && actor.penis.scrotumBoneIdx >= 0) {
                    guardedWriteFrameBone(frame, map, actor.penis.scrotumBoneIdx, actor.totalBones, 0, sc, sc + 4);
                }
            }
        } else {
            for (int k = 0; k < PenisRig::kBoneCount; ++k) {
                const int16_t sIdx = actor.penis.slotIdx[k];
                if (sIdx < 0 || sIdx >= n) continue;
                float* dst = localSlot(sIdx);
                dst[0] = actor.penis.defRot[k][0];
                dst[1] = actor.penis.defRot[k][1];
                dst[2] = actor.penis.defRot[k][2];
                dst[3] = actor.penis.defRot[k][3];
                dst[4] = actor.penis.defTrans[k][0];
                dst[5] = actor.penis.defTrans[k][1];
                dst[6] = actor.penis.defTrans[k][2];
                dst[8] = 1.0f; dst[9] = 1.0f; dst[10] = 1.0f;
                if (syncFrame && actor.penis.boneIdx[k] >= 0) {
                    guardedWriteFrameBone(frame, map, actor.penis.boneIdx[k], actor.totalBones, 0,
                                          actor.penis.defRot[k], actor.penis.defTrans[k]);
                }
            }
            if (actor.penis.scrotumSlot >= 0 && actor.penis.scrotumSlot < n) {
                float* sc = localSlot(actor.penis.scrotumSlot);
                sc[0] = actor.penis.scrotumDefQ[0];
                sc[1] = actor.penis.scrotumDefQ[1];
                sc[2] = actor.penis.scrotumDefQ[2];
                sc[3] = actor.penis.scrotumDefQ[3];
                sc[4] = actor.penis.scrotumDefT[0];
                sc[5] = actor.penis.scrotumDefT[1];
                sc[6] = actor.penis.scrotumDefT[2];
                sc[8] = 1.0f; sc[9] = 1.0f; sc[10] = 1.0f;
                if (syncFrame && actor.penis.scrotumBoneIdx >= 0) {
                    guardedWriteFrameBone(frame, map, actor.penis.scrotumBoneIdx, actor.totalBones, 0, sc, sc + 4);
                }
            }
        }
    }

    // 3c. Lock SEC_*/BM_*/MH_*/RB_* soft-tissue local rot+trans to bind pose + low-pass damp scale!
    // Twist first: the learned wrist/elbow rules read the hand and forearm it leaves behind.
    distributeForearmTwist(actor, buf, n);
    // Helpers are not written to the frame: strand hair reads the skeleton itself (palette), not the frame.
    lockSoftTissueBones(actor, actorIdx, skelObj, buf, n, nowSec);
    applyBoneProbe(skelObj, buf, n);

    // 4. Recompute all object-space transforms from the modified local pose buffer
    guardedSkelUpdate(skelObj);

    // 4a. Publish this actor's COMPLETED post-guardedSkelUpdate world mouth & palm centers
    //     into g_actorContactCache (seqlock) so partners never read a mid-pose skeleton!
    if (actorIdx >= 0 && actorIdx < kMaxActors) {
        float mPos[3] = {}, hFwd[3] = {0.0f, 1.0f, 0.0f}, lUp[3] = {0.0f, 0.0f, 1.0f};
        float lpPos[3] = {}, rpPos[3] = {};
        bool gotM = false, gotFwd = false, gotLipUp = false, gotLP = false, gotRP = false;
        if (actor.lipUpperBoneIdx >= 0 && actor.lipLowerBoneIdx >= 0) {
            float pUp[3] = {}, pLo[3] = {};
            if (guardedWorldPos(skelObj, actor.lipUpperBoneIdx, pUp) &&
                guardedWorldPos(skelObj, actor.lipLowerBoneIdx, pLo)) {
                // Aim at the true center of the open lip aperture (52% LipUpper + 48% LipLower):
                // 84/16 placed the shaft centerline only ~7 mm below the upper lip, so the ~18 mm shaft radius
                // clipped through the upper lip into the nose while leaving a wide gap above the lower lip.
                for (int k = 0; k < 3; ++k) mPos[k] = 0.52f * pUp[k] + 0.48f * pLo[k];
                float lipUp[3] = {pUp[0] - pLo[0], pUp[1] - pLo[1], pUp[2] - pLo[2]};
                if (math::vlen(lipUp) > 0.005f && math::vnorm(lipUp)) {
                    std::memcpy(lUp, lipUp, 12);
                    gotLipUp = true;
                }
                float pHd[3] = {};
                if (actor.headBoneIdx >= 0 && guardedWorldPos(skelObj, actor.headBoneIdx, pHd)) {
                    float fwd[3] = {mPos[0] - pHd[0], mPos[1] - pHd[1], mPos[2] - pHd[2]};
                    if (gotLipUp) {
                        const float proj = math::vdot(fwd, lUp);
                        fwd[0] -= lUp[0] * proj;
                        fwd[1] -= lUp[1] * proj;
                        fwd[2] -= lUp[2] * proj;
                    }
                    if (math::vnorm(fwd)) {
                        std::memcpy(hFwd, fwd, 12);
                        gotFwd = true;
                    }
                }
                gotM = true;
            }
        } else if (actor.headBoneIdx >= 0) {
            gotM = guardedWorldPos(skelObj, actor.headBoneIdx, mPos);
        }

        auto computeFingerRing = [&](int16_t thumbIdx, int16_t indexIdx, int16_t midIdx, int16_t handIdx, float outP[3]) -> bool {
            float pTh[3] = {}, pIn[3] = {}, pMd[3] = {};
            const bool gTh = (thumbIdx >= 0) && guardedWorldPos(skelObj, thumbIdx, pTh);
            const bool gIn = (indexIdx >= 0) && guardedWorldPos(skelObj, indexIdx, pIn);
            const bool gMd = (midIdx   >= 0) && guardedWorldPos(skelObj, midIdx,   pMd);
            if (gTh && gIn && gMd) {
                // Exact geometric center of the curled gripping finger ring (never the wrist!)
                for (int k = 0; k < 3; ++k) outP[k] = 0.40f * pTh[k] + 0.30f * pIn[k] + 0.30f * pMd[k];
                return true;
            }
            if (gTh && gIn) {
                for (int k = 0; k < 3; ++k) outP[k] = 0.50f * pTh[k] + 0.50f * pIn[k];
                return true;
            }
            if (gMd) {
                std::memcpy(outP, pMd, 12);
                return true;
            }
            return (handIdx >= 0) && guardedWorldPos(skelObj, handIdx, outP);
        };
        gotLP = computeFingerRing(actor.lThumbBoneIdx, actor.lIndexBoneIdx, actor.lMidFingerBoneIdx, actor.lHandBoneIdx, lpPos);
        gotRP = computeFingerRing(actor.rThumbBoneIdx, actor.rIndexBoneIdx, actor.rMidFingerBoneIdx, actor.rHandBoneIdx, rpPos);

        // Measure lowest world-space skin Z across key body bones for Auto Ground-Floor Lift
        float minZ = 1e9f;
        bool  gotMinZ = false;
        for (int fi = 0; fi < actor.floorBoneCount && fi < ActorPoseSlot::kMaxFloorBones; ++fi) {
            float bp[3] = {};
            if (guardedWorldPos(skelObj, actor.floorBoneIdx[fi], bp)) {
                const float skinZ = bp[2] - actor.floorBoneRad[fi];
                if (skinZ < minZ) {
                    minZ    = skinZ;
                    gotMinZ = true;
                }
            }
        }

        // Hip frame for a partner's penetration aim
        float hipP[3] = {}, hipQ[4] = {}, hipSpan = 0.0f;
        bool  gotHips = false;
        {
            float lh[3] = {}, rh[3] = {}, qp[4] = {};
            if (actor.aimHipBoneIdx[0] >= 0 && actor.aimHipBoneIdx[1] >= 0 && actor.pelvisBoneIdx >= 0 &&
                guardedWorldPos(skelObj, actor.aimHipBoneIdx[0], lh) &&
                guardedWorldPos(skelObj, actor.aimHipBoneIdx[1], rh) &&
                guardedWorldRot(skelObj, actor.pelvisBoneIdx, qp)) {
                float d[3];
                for (int k = 0; k < 3; ++k) {
                    hipP[k] = 0.5f * (lh[k] + rh[k]);
                    d[k]    = rh[k] - lh[k];
                }
                math::qmul(qp, actor.aimPelvBindToChar, hipQ);
                qmath::normalize(hipQ);
                hipSpan = math::vlen(d);
                gotHips = true;
            }
        }

        if (gotM || gotLP || gotRP || gotMinZ || gotHips) {
            ActorContactCache& cc = g_actorContactCache[actorIdx];
            const uint32_t s = cc.seq.load(std::memory_order_relaxed);
            cc.seq.store((s + 1u) | 1u, std::memory_order_release);
            cc.skelObj     = skelObj;
            cc.updatedSec  = nowSec;
            cc.hasMouth    = gotM     ? 1 : 0;
            cc.hasFaceFwd  = gotFwd   ? 1 : 0;
            cc.hasLipUp    = gotLipUp ? 1 : 0;
            cc.hasLPalm    = gotLP    ? 1 : 0;
            cc.hasRPalm    = gotRP    ? 1 : 0;
            cc.hasMinBodyZ = gotMinZ  ? 1 : 0;
            cc.hasHips     = gotHips  ? 1 : 0;
            if (gotM)     std::memcpy(cc.mouthPos, mPos, 12);
            if (gotM)     std::memcpy(cc.headFwdW, hFwd, 12);
            if (gotLipUp) std::memcpy(cc.lipUpW,   lUp,  12);
            if (gotLP)   std::memcpy(cc.lPalmPos, lpPos, 12);
            if (gotRP)   std::memcpy(cc.rPalmPos, rpPos, 12);
            if (gotMinZ) cc.minBodyZ = minZ;
            if (gotHips) {
                std::memcpy(cc.hipMidPos, hipP, 12);
                std::memcpy(cc.hipQ, hipQ, 16);
                cc.hipSpan = hipSpan;
            }
            cc.seq.store((s + 2u) & ~1u, std::memory_order_release);
        }
    }

    // 4b. Mode-Aware 3D Closed-Form Penis Aim (ZERO FEEDBACK LOOP):
    //     - Oral:    aims strictly at closest oral giver mouth cavity ([-75°, +88°], ±25° yaw, gentle lenBoost)
    //     - Handjob: aims strictly at closest gripping palm center (NO mouth aim, NO oral open, NO lenBoost!)
    //     - Vaginal/Anal: aims at the mapped receiver's opening (calcPenetrationAim), limited correction, NO lenBoost!
    //     - Other:   disabled (boobjob/footjob/thighjob/etc. use pure sosBend; NEVER pulls to mouth!)
    //     - None:    strict close-range (<0.16m, faceDot > 0.35) oral fallback only
    if (actorIdx >= 0 && actorIdx < kMaxActors && actor.penis.hasPenis) {
        OralAimState& aim = g_oralAim[actorIdx];
        if (aim.skelObj != skelObj) {
            aim.skelObj       = skelObj;
            aim.pitchDeltaDeg = 0.0f;
            aim.yawRad        = 0.0f;
            aim.lenBoost      = 1.0f;
            aim.lastSec       = nowSec;
            aim.oralPartner   = -1;
            aim.gripMask      = 0;
        }
        const float dt = static_cast<float>(std::clamp(nowSec - aim.lastSec, 0.0, 0.05));
        if (dt >= 0.002f) {
            aim.lastSec = nowSec;
            constexpr float kAimTauFollow  = 0.028f;  // following a mouth/hand that is on the shaft (fast, low lag)
            constexpr float kAimTauRelease = 0.16f;   // drifting back to the rest bend after it came off
            float aimTau = kAimTauFollow;

            bool  oralHardRim        = false;  // lips physically push the shaft when mouth is already on it
            bool  oralHardChin       = false;  // chin/neck floor hit: zero EMA lag on pitch so tip never peeks out
            float oralMaxLagPitchDeg = 0.0f;
            float oralMaxLagYawRad   = 0.0f;

            float tgtPitchDelta = 0.0f;
            float tgtYawRad     = 0.0f;
            float tgtLenBoost   = 1.0f;

            const PenisTargetMode mode = fc.penisTargetMode;
            const int16_t parIdx = (actor.penis.parentBoneIdx >= 0) ? actor.penis.parentBoneIdx : actor.pelvisBoneIdx;
            const int16_t tipIdx = (actor.penis.boneIdx[5] >= 0) ? actor.penis.boneIdx[5]
                                 : (actor.penis.boneIdx[4] >= 0) ? actor.penis.boneIdx[4]
                                 : actor.penis.boneIdx[3];

            const bool penetration = (mode == PenisTargetMode::Vaginal || mode == PenisTargetMode::Anal);
            if (penetration) {
                calcPenetrationAim(state, actorIdx, actor, skelObj, parIdx, nowSec, tgtPitchDelta, tgtYawRad);
            } else if (mode != PenisTargetMode::Other && actor.penis.sosBend > -10 &&
                state && actor.penis.boneIdx[0] >= 0 && parIdx >= 0) {
                float pBase[3] = {}, qParW[4] = {};
                if (guardedWorldPos(skelObj, actor.penis.boneIdx[0], pBase) &&
                    guardedWorldRot(skelObj, parIdx, qParW)) {
                    float qParInv[4];
                    math::qconj(qParW, qParInv);
                    constexpr float kRadToDeg = 180.0f / 3.14159265358979323846f;
                    const float basePitchDeg = std::clamp(static_cast<float>(actor.penis.sosBend), -9.0f, 9.0f) * 8.0f + 5.0f;
                    const int nAct = std::min(state->actorCount, kMaxActors);

                    auto readCache = [&](int pi, float outM[3], float outFwd[3], float outLP[3], float outRP[3],
                                         uint8_t& hasM, uint8_t& hasFwd, uint8_t& hasLP, uint8_t& hasRP,
                                         float* outUp = nullptr, uint8_t* hasUp = nullptr) -> bool {
                        const ActorPoseSlot& p = state->actors[pi];
                        if (!p.active || p.skelObj < 0x10000) return false;
                        const ActorContactCache& cc = g_actorContactCache[pi];
                        double mSec = 0.0;
                        for (int att = 0; att < 2; ++att) {
                            const uint32_t s0 = cc.seq.load(std::memory_order_acquire);
                            if ((s0 & 1u) != 0u) continue;
                            if (cc.skelObj != p.skelObj) return false;
                            std::memcpy(outM,   cc.mouthPos, 12);
                            std::memcpy(outFwd, cc.headFwdW, 12);
                            if (outUp) std::memcpy(outUp, cc.lipUpW, 12);
                            std::memcpy(outLP,  cc.lPalmPos, 12);
                            std::memcpy(outRP,  cc.rPalmPos, 12);
                            mSec   = cc.updatedSec;
                            hasM   = cc.hasMouth;
                            hasFwd = cc.hasFaceFwd;
                            if (hasUp) *hasUp = cc.hasLipUp;
                            hasLP  = cc.hasLPalm;
                            hasRP  = cc.hasRPalm;
                            std::atomic_thread_fence(std::memory_order_acquire);
                            if (cc.seq.load(std::memory_order_acquire) == s0) {
                                return (nowSec - mSec) <= 0.25;
                            }
                        }
                        return false;
                    };

                    auto aimAtClosestFingerRing = [&](float maxPalmDist, bool allowSelf) -> bool {
                        float bestDist2 = maxPalmDist * maxPalmDist;
                        bool  foundPalm = false;
                        float bestVDesP[3] = {};

                        const int maxPasses = allowSelf ? 2 : 1;
                        for (int pass = 0; pass < maxPasses && !foundPalm; ++pass) {
                            for (int pi = 0; pi < nAct; ++pi) {
                                if (pass == 0 && pi == actorIdx) continue;
                                if (pass == 1 && pi != actorIdx) continue;
                                float mPos[3], hFwd[3], lp[3], rp[3];
                                uint8_t hM = 0, hF = 0, hL = 0, hR = 0;
                                if (!readCache(pi, mPos, hFwd, lp, rp, hM, hF, hL, hR)) continue;

                                const float* palms[2] = {hL ? lp : nullptr, hR ? rp : nullptr};
                                for (int s = 0; s < 2; ++s) {
                                    if (!palms[s]) continue;
                                    const float dx = palms[s][0] - pBase[0];
                                    const float dy = palms[s][1] - pBase[1];
                                    const float dz = palms[s][2] - pBase[2];
                                    const float d2 = dx * dx + dy * dy + dz * dz;
                                    if (d2 < (0.03f * 0.03f) || d2 >= bestDist2) continue;

                                    float vDes[3] = {dx, dy, dz};
                                    if (!math::vnorm(vDes)) continue;
                                    float vDesPar[3];
                                    math::qrot(qParInv, vDes, vDesPar);
                                    const float absPitchDeg = std::atan2(vDesPar[1], vDesPar[0]) * kRadToDeg - 90.0f;
                                    if (absPitchDeg < -70.0f || absPitchDeg > 80.0f || std::fabs(vDesPar[2]) > 0.60f) continue;

                                    bestDist2 = d2;
                                    foundPalm = true;
                                    std::memcpy(bestVDesP, vDesPar, 12);
                                }
                            }
                        }

                        if (foundPalm) {
                            const float dist  = std::sqrt(bestDist2);
                            const float wDist = 1.0f - math::smoothstep(maxPalmDist * 0.75f, maxPalmDist, dist);
                            const float absPitchDeg = (std::atan2(bestVDesP[1], bestVDesP[0]) * kRadToDeg - 90.0f) / 0.935f;
                            tgtPitchDelta = std::clamp((absPitchDeg - basePitchDeg) * wDist, -65.0f, 75.0f);
                            tgtYawRad     = std::clamp(-std::asin(std::clamp(bestVDesP[2], -0.55f, 0.55f)) * wDist, -0.40f, 0.40f);
                        }
                        return foundPalm;
                    };

                    // Shaft line of the CURRENT pose (step 3b already applied this frame's aim): base -> tip.
                    // Oral/Handjob decide "still on the shaft" against it (user item 5).
                    float shaftU[3]  = {};
                    float shaftL0    = 0.0f;   // shaft length without the oral length boost
                    float shaftLmax  = 0.0f;   // longest the shaft can get (max boost 1.12)
                    bool  haveShaft  = false;
                    {
                        float pTipS[3] = {};
                        if (tipIdx >= 0 && guardedWorldPos(skelObj, tipIdx, pTipS)) {
                            shaftU[0] = pTipS[0] - pBase[0];
                            shaftU[1] = pTipS[1] - pBase[1];
                            shaftU[2] = pTipS[2] - pBase[2];
                            const float curLen = math::vlen(shaftU);
                            if (std::isfinite(curLen) && curLen > 0.05f && math::vnorm(shaftU)) {
                                shaftL0   = curLen / std::max(aim.lenBoost, 1.0f);
                                shaftLmax = shaftL0;  // constant length (no dynamic lenBoost)
                                haveShaft = true;
                            }
                        }
                    }
                    const float chordSlope = (actor.penis.chordSlope > 0.1f) ? actor.penis.chordSlope : 1.0f;

                    // World direction -> pitch delta over the rest bend (measured tip chord) + base yaw.
                    auto dirToAim = [&](const float v[3], float& outDP, float& outYaw) -> bool {
                        float vd[3] = {v[0], v[1], v[2]};
                        if (!math::vnorm(vd)) return false;
                        float vp[3];
                        math::qrot(qParInv, vd, vp);
                        float dP = (std::atan2(vp[1], vp[0]) * kRadToDeg - 90.0f - actor.penis.chordOffsetDeg) / chordSlope
                                   - basePitchDeg;
                        if (dP < -180.0f) dP += 360.0f;
                        outDP  = dP;
                        outYaw = -std::asin(std::clamp(vp[2], -0.58f, 0.58f));
                        return std::isfinite(dP + outYaw);
                    };

                    // Handjob rings (user item 5b): every palm that grips the shaft (near the shaft line, within its
                    // length) counts, and the shaft aims along the sum of their directions -> passes through both
                    // hands of a two-handed / two-girl handjob, not just the lower one. A palm merely lying nearby
                    // (off the shaft line) never joins. Acquire with the old rule (closest in-window palm) when none grips.
                    auto aimAtGrips = [&](bool allowSelf) -> bool {
                        constexpr float kGripRadIn  = 0.035f, kGripConeIn  = 0.30f, kGripReachIn  = 0.03f;
                        constexpr float kGripRadOut = 0.05f,  kGripConeOut = 0.40f, kGripReachOut = 0.06f;
                        struct Ring { float v[3]; float d; float along; float perp; uint16_t bit; bool win; };
                        Ring rings[kMaxActors * 2];
                        int  nR = 0;
                        const int maxPasses = allowSelf ? 2 : 1;
                        for (int pass = 0; pass < maxPasses && nR == 0; ++pass) {
                            for (int pi = 0; pi < nAct; ++pi) {
                                if (pass == 0 && pi == actorIdx) continue;
                                if (pass == 1 && pi != actorIdx) continue;
                                float mPos[3], hFwd[3], lp[3], rp[3];
                                uint8_t hM = 0, hF = 0, hL = 0, hR = 0;
                                if (!readCache(pi, mPos, hFwd, lp, rp, hM, hF, hL, hR)) continue;
                                const float* palms[2] = {hL ? lp : nullptr, hR ? rp : nullptr};
                                for (int s = 0; s < 2; ++s) {
                                    if (!palms[s]) continue;
                                    Ring& r = rings[nR];
                                    r.v[0] = palms[s][0] - pBase[0];
                                    r.v[1] = palms[s][1] - pBase[1];
                                    r.v[2] = palms[s][2] - pBase[2];
                                    r.d = math::vlen(r.v);
                                    if (!std::isfinite(r.d) || r.d < 0.02f || r.d > shaftLmax + kGripReachOut) continue;
                                    r.along = math::vdot(r.v, shaftU);
                                    const float pv[3] = {r.v[0] - r.along * shaftU[0], r.v[1] - r.along * shaftU[1],
                                                         r.v[2] - r.along * shaftU[2]};
                                    r.perp = math::vlen(pv);
                                    r.bit  = static_cast<uint16_t>(1u << (pi * 2 + s));
                                    float vd[3] = {r.v[0] / r.d, r.v[1] / r.d, r.v[2] / r.d}, vp[3];
                                    math::qrot(qParInv, vd, vp);
                                    const float ap = std::atan2(vp[1], vp[0]) * kRadToDeg - 90.0f;
                                    r.win = ap >= -70.0f && ap <= 80.0f && std::fabs(vp[2]) <= 0.60f;
                                    ++nR;
                                }
                            }
                        }
                        uint16_t mask = 0;
                        float    sum[3] = {};
                        float    farD = 0.0f;
                        for (int i = 0; i < nR; ++i) {
                            const Ring& r = rings[i];
                            const bool ok = (aim.gripMask & r.bit)
                                ? (r.along >= 0.0f && r.along <= shaftLmax + kGripReachOut &&
                                   r.perp <= kGripRadOut + kGripConeOut * r.along)
                                : (r.win && r.along >= 0.02f && r.along <= shaftLmax + kGripReachIn &&
                                   r.perp <= kGripRadIn + kGripConeIn * r.along);
                            if (!ok) continue;
                            mask |= r.bit;
                            sum[0] += r.v[0]; sum[1] += r.v[1]; sum[2] += r.v[2];
                            farD = std::max(farD, r.d);
                        }
                        if (mask == 0) {
                            int   pick = -1;
                            float bestAng = 1e9f;
                            for (int i = 0; i < nR; ++i) {
                                const Ring& r = rings[i];
                                if (!r.win || r.d > shaftLmax + kGripReachIn) continue;
                                const float ang = std::atan2(r.perp, r.along);
                                if (ang < bestAng) { bestAng = ang; pick = i; }
                            }
                            if (pick >= 0) {
                                mask = rings[pick].bit;
                                std::memcpy(sum, rings[pick].v, 12);
                                farD = rings[pick].d;
                            }
                        }
                        aim.gripMask = mask;
                        if (mask == 0) return false;
                        float dP = 0.0f, yaw = 0.0f;
                        if (!dirToAim(sum, dP, yaw)) return false;
                        const float w = 1.0f - math::smoothstep(shaftLmax + 0.01f, shaftLmax + kGripReachOut, farD);
                        tgtPitchDelta = std::clamp(dP, -65.0f, 75.0f) * w;
                        tgtYawRad     = std::clamp(yaw, -0.40f, 0.40f) * w;
                        aimTau        = kAimTauFollow;
                        return true;
                    };

                    if (mode == PenisTargetMode::Handjob) {
                        if (haveShaft) {
                            aim.oralPartner = -1;
                            aimTau = kAimTauRelease;
                            aimAtGrips(true);
                        } else {
                            aimAtClosestFingerRing(0.30f, true);
                        }
                    } else if (mode == PenisTargetMode::Oral && haveShaft) {
                        // Oral (user item 5a): while her mouth is within the shaft's reach of its base it is ON the
                        // shaft -> full aim, the shaft follows her head when she pulls back. Only once the mouth is
                        // past the tip (+gap, wider gap to let go than to engage) does the aim fade out, slowly.
                        constexpr float kOralEngageGap   = 0.02f;
                        constexpr float kOralReleaseGap  = 0.05f;
                        constexpr float kOralApproachEnd = 0.12f;  // approach aim fades to 0 this far past the tip
                        constexpr float kOralHoldDist    = 0.04f;  // mouth at the base: direction is noise, hold
                        aimTau = kAimTauRelease;
                        int   bPi = -1;
                        bool  bOn = false, bWas = false, bHasFwd = false, bHasUp = false;
                        float bD = 0.0f;
                        float bV[3] = {}, bFwd[3] = {}, bUp[3] = {};
                        for (int pi = 0; pi < nAct; ++pi) {
                            if (pi == actorIdx) continue;
                            float mPos[3], hFwd[3], lUp[3], lp[3], rp[3];
                            uint8_t hM = 0, hF = 0, hU = 0, hL = 0, hR = 0;
                            if (!readCache(pi, mPos, hFwd, lp, rp, hM, hF, hL, hR, lUp, &hU) || !hM) continue;
                            const float v[3] = {mPos[0] - pBase[0], mPos[1] - pBase[1], mPos[2] - pBase[2]};
                            const float d = math::vlen(v);
                            if (!std::isfinite(d) || d < 1e-3f) continue;
                            const bool  was     = (aim.oralPartner == pi);
                            const bool  tagged  = state->actors[pi].facial.isGivingOral;
                            const float faceDot = hF ? (-math::vdot(hFwd, v) / d) : 0.0f;
                            bool onShaft = d <= shaftLmax + (was ? kOralReleaseGap : kOralEngageGap);
                            if (onShaft && !was && !tagged && faceDot < -0.10f) onShaft = false;
                            if (!onShaft) {
                                if (d >= shaftLmax + kOralApproachEnd || d < 0.02f) continue;
                                const float vd[3] = {v[0] / d, v[1] / d, v[2] / d};
                                float vp[3];
                                math::qrot(qParInv, vd, vp);
                                const float ap = std::atan2(vp[1], vp[0]) * kRadToDeg - 90.0f;
                                if (ap < -75.0f || ap > 88.0f || std::fabs(vp[2]) > 0.60f) continue;
                                const float minFaceDot = (d < 0.28f) ? -0.10f : 0.15f;
                                if (!tagged && faceDot < minFaceDot) continue;
                            }
                            // priority: on the shaft > current partner > nearest
                            const bool better = (bPi < 0) || (onShaft != bOn ? onShaft : (was != bWas ? was : d < bD));
                            if (!better) continue;
                            bPi = pi; bOn = onShaft; bWas = was; bD = d; bHasFwd = (hF != 0); bHasUp = (hU != 0);
                            std::memcpy(bV, v, 12);
                            if (hF) std::memcpy(bFwd, hFwd, 12);
                            if (hU) std::memcpy(bUp,  lUp,  12);
                        }
                        const bool engaged = (bPi >= 0) && bOn;
                        bool handled = false;
                        if (engaged) {
                            aim.gripMask = 0;
                        } else {
                            aim.oralPartner = -1;
                            // mouth not on the shaft yet (e.g. foreplay handjob stage): a gripping ring wins
                            handled = aimAtGrips(false) || bPi < 0;
                        }
                        if (!handled) {
                            const float w = engaged ? 1.0f
                                : (1.0f - math::smoothstep(shaftLmax + kOralEngageGap, shaftLmax + kOralApproachEnd, bD));
                            // Priority 1 (no-exit constraint): keep the straight shaft's tip strictly inside the
                            // chin/jaw/neck skin (never poking out below the chin).
                            // Priority 2 (mouth entry): aim straight at the lip center (bV), lifting ONLY by the
                            // minimum amount needed if the predicted tip would drop below the chin floor.
                            float aimV[3] = {bV[0], bV[1], bV[2]};
                            float aimDist = bD;
                            if (engaged && bHasFwd && bHasUp && bD < shaftL0 && bD > 1e-3f) {
                                const float invD = 1.0f / bD;
                                const float u[3] = {bV[0] * invD, bV[1] * invD, bV[2] * invD};
                                const float past = shaftL0 - bD;
                                const float tipRel[3] = {u[0] * past, u[1] * past, u[2] * past};
                                const float tipBack = -math::vdot(tipRel, bFwd);
                                const float tipUp   =  math::vdot(tipRel, bUp);
                                constexpr float kChinFloor = +0.004f;  // +4 mm above lip center -> absorbs glans radius + 1-frame head velocity
                                if (tipBack > 0.01f && tipUp < kChinFloor) {
                                    const float lift = kChinFloor - tipUp;
                                    aimV[0] = u[0] * shaftL0 + bUp[0] * lift;
                                    aimV[1] = u[1] * shaftL0 + bUp[1] * lift;
                                    aimV[2] = u[2] * shaftL0 + bUp[2] * lift;
                                    aimDist = math::vlen(aimV);
                                    oralHardChin = true;
                                }
                            }
                            float dP = 0.0f, yaw = 0.0f;
                            if (engaged && aimDist < kOralHoldDist) {
                                tgtPitchDelta = aim.pitchDeltaDeg;
                                tgtYawRad     = aim.yawRad;
                            } else if (dirToAim(aimV, dP, yaw)) {
                                tgtPitchDelta = std::clamp(dP, -75.0f, 85.0f) * w;
                                tgtYawRad     = std::clamp(yaw, -0.44f, 0.44f) * w;
                            }
                            aim.oralPartner = engaged ? static_cast<int8_t>(bPi) : static_cast<int8_t>(-1);
                            aimTau = engaged ? kAimTauFollow : kAimTauRelease;
                            if (engaged && bWas && aimDist >= kOralHoldDist) {
                                // Mouth-rim hard clamp: lips/chin allow ~8 mm of soft play, beyond that they push the shaft
                                constexpr float kMouthRimPlay = 0.008f;
                                const float maxLagRad = std::clamp(kMouthRimPlay / std::max(aimDist, kOralHoldDist), 0.03f, 0.14f);
                                oralHardRim        = true;
                                oralMaxLagYawRad   = maxLagRad;
                                oralMaxLagPitchDeg = maxLagRad * kRadToDeg / std::max(actor.penis.chordSlope, 0.5f);
                            }
                            g_geoOralGiverSec[bPi].store(nowSec, std::memory_order_release);
                        }
                    } else {
                        // Oral (explicit) or None (ultra-strict close-range < 0.16 m oral fallback only)
                        const bool  explicitOral = (mode == PenisTargetMode::Oral);
                        const float maxRange     = explicitOral ? 0.42f : 0.16f;
                        float bestDist2    = maxRange * maxRange;
                        int   bestPartner  = -1;
                        float bestVDesP[3] = {};

                        for (int pi = 0; pi < nAct; ++pi) {
                            if (pi == actorIdx) continue;
                            float mPos[3], hFwd[3], lp[3], rp[3];
                            uint8_t hM = 0, hF = 0, hL = 0, hR = 0;
                            if (!readCache(pi, mPos, hFwd, lp, rp, hM, hF, hL, hR) || !hM) continue;

                            const float dx = mPos[0] - pBase[0];
                            const float dy = mPos[1] - pBase[1];
                            const float dz = mPos[2] - pBase[2];
                            const float d2 = dx * dx + dy * dy + dz * dz;
                            if (d2 < (0.02f * 0.02f) || d2 >= bestDist2) continue;

                            float vDes[3] = {dx, dy, dz};
                            if (!math::vnorm(vDes)) continue;
                            float vDesPar[3];
                            math::qrot(qParInv, vDes, vDesPar);

                            const float absPitchDeg = std::atan2(vDesPar[1], vDesPar[0]) * kRadToDeg - 90.0f;
                            if (absPitchDeg < -75.0f || absPitchDeg > 88.0f || std::fabs(vDesPar[2]) > 0.60f) continue;

                            const bool  taggedOral = explicitOral && state->actors[pi].facial.isGivingOral;
                            const float faceDot    = hF ? (-math::vdot(hFwd, vDes)) : 0.0f;
                            const float minFaceDot = explicitOral
                                                         ? ((d2 < (0.28f * 0.28f)) ? -0.10f : 0.15f)
                                                         : 0.35f;
                            if (!taggedOral && faceDot < minFaceDot) continue;

                            bestDist2   = d2;
                            bestPartner = pi;
                            std::memcpy(bestVDesP, vDesPar, 12);
                        }

                        // In Oral scenes where the mouth is still >0.25m away (e.g. foreplay handjob stage),
                        // if a partner's gripping finger ring is right at the shaft (<0.22m), aim through the ring!
                        const bool mouthTooFarForOral = (bestPartner < 0) || (bestDist2 > (0.25f * 0.25f));
                        if (explicitOral && mouthTooFarForOral && aimAtClosestFingerRing(0.22f, false)) {
                            // Handled by finger-ring aim (no mouth opening forced)
                        } else if (bestPartner >= 0) {
                            const float dist  = std::sqrt(bestDist2);
                            const float wDist = explicitOral
                                                    ? (1.0f - math::smoothstep(0.32f, 0.42f, dist))
                                                    : (1.0f - math::smoothstep(0.11f, 0.16f, dist));
                            const float absPitchDeg = (std::atan2(bestVDesP[1], bestVDesP[0]) * kRadToDeg - 90.0f) / 0.935f;
                            tgtPitchDelta = std::clamp((absPitchDeg - basePitchDeg) * wDist, -75.0f, 85.0f);
                            tgtYawRad     = std::clamp(-std::asin(std::clamp(bestVDesP[2], -0.58f, 0.58f)) * wDist, -0.44f, 0.44f);
                            g_geoOralGiverSec[bestPartner].store(nowSec, std::memory_order_release);
                        }
                    }
                }
            }

            const float emaAlpha = 1.0f - std::exp(-dt / aimTau);
            aim.pitchDeltaDeg += (tgtPitchDelta - aim.pitchDeltaDeg) * emaAlpha;
            aim.yawRad        += (tgtYawRad     - aim.yawRad)        * emaAlpha;
            aim.lenBoost      += (tgtLenBoost   - aim.lenBoost)      * emaAlpha;
            if (oralHardRim) {
                const float maxP = oralHardChin ? 0.0f : oralMaxLagPitchDeg;
                aim.pitchDeltaDeg = std::clamp(aim.pitchDeltaDeg,
                                               tgtPitchDelta - maxP,
                                               tgtPitchDelta + maxP);
                aim.yawRad        = std::clamp(aim.yawRad,
                                               tgtYawRad - oralMaxLagYawRad,
                                               tgtYawRad + oralMaxLagYawRad);
            }
        }
    }

    // 5. Re-attach Watch_Root (direct child of SKEL_ROOT) to the posed left wrist so watches never float at hip!
    if (actor.watchRootSlot >= 0 && actor.watchRootSlot < n &&
        actor.lWristSlot >= 0 && actor.lWristSlot < n &&
        actor.rootSlot >= 0 && actor.rootSlot < n) {
        const float* wObj = reinterpret_cast<const float*>(buf + static_cast<size_t>(n + 1 + actor.lWristSlot) * 48);
        const float* rObj = reinterpret_cast<const float*>(buf + static_cast<size_t>(n + 1 + actor.rootSlot) * 48);
        if (std::isfinite(wObj[0] + wObj[1] + wObj[2] + wObj[3] + wObj[4] + wObj[5] + wObj[6] +
                          rObj[0] + rObj[1] + rObj[2] + rObj[3] + rObj[4] + rObj[5] + rObj[6])) {
            float qRootInv[4], wLocQ[4], wLocT[3];
            math::qconj(rObj, qRootInv);
            math::qmul(qRootInv, wObj, wLocQ);
            qmath::normalize(wLocQ);
            const float dT[3] = {wObj[4] - rObj[4], wObj[5] - rObj[5], wObj[6] - rObj[6]};
            math::qrot(qRootInv, dT, wLocT);
            if (std::isfinite(wLocQ[0] + wLocQ[1] + wLocQ[2] + wLocQ[3] + wLocT[0] + wLocT[1] + wLocT[2])) {
                float* wt = localSlot(actor.watchRootSlot);
                std::memcpy(wt, wLocQ, 16);
                wt[4] = wLocT[0];
                wt[5] = wLocT[1];
                wt[6] = wLocT[2];
                if (syncFrame && actor.watchRootBoneIdx >= 0) {
                    guardedWriteFrameBone(frame, map, actor.watchRootBoneIdx, actor.totalBones, 0, wLocQ, wLocT);
                }
                guardedSkelUpdate(skelObj);
            }
        }
    }
}

inline void poseHookDispatch(uintptr_t skelObj, uintptr_t frame, uintptr_t map) {
    const ActivePoseState* st = g_liveState.load(std::memory_order_acquire);
    if (!st || st->actorCount <= 0 || skelObj < 0x10000) return;

    const uintptr_t buf = *reinterpret_cast<const uintptr_t*>(skelObj);
    const int32_t   n   = *reinterpret_cast<const int32_t*>(skelObj + 0x1D8);
    if (buf < 0x10000 || n <= 0 || n > 2048) return;

    const int count = (st->actorCount <= kMaxActors) ? st->actorCount : kMaxActors;
    for (int i = 0; i < count; ++i) {
        if (st->actors[i].active && st->actors[i].skelObj == skelObj) {
            diag::scan(0, i, buf, n);
            if (!diag::off(diag::kBones)) applyPoseToActor(st, i, st->actors[i], skelObj, buf, n, frame, map);
            diag::scan(1, i, buf, n);
            return;
        }
    }
    // Check if another skeleton (e.g., separate hair/cloth/face skeleton) uses one of our actors' workFrames!
    if (frame > 0x10000) {
        for (int i = 0; i < count; ++i) {
            if (st->actors[i].active && g_frameSync[i].isWorkFrame(frame)) {
                g_otherSkelSameFrame.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        }
    }
}

// Pure-C SEH entry point registered with hooks::pose_hook::setCallback().
// Zero C++ objects with destructors in this function!
inline void poseHookCallback(uintptr_t skelObj, uintptr_t frame, uintptr_t map) {
    if (g_poseFaults.load(std::memory_order_relaxed) >= 4) return;
    __try {
        poseHookDispatch(skelObj, frame, map);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_poseFaults.fetch_add(1, std::memory_order_relaxed);
    }
}

inline void poseJobDispatch(uintptr_t job) {
    if (job < 0x10000) return;
    const ActivePoseState* st = g_liveState.load(std::memory_order_acquire);
    if (!st || st->actorCount <= 0) return;
    const uintptr_t skel  = *reinterpret_cast<const uintptr_t*>(job + 0x30);
    if (skel < 0x10000) return;
    const int count = (st->actorCount <= kMaxActors) ? st->actorCount : kMaxActors;
    for (int i = 0; i < count; ++i) {
        if (st->actors[i].active && st->actors[i].skelObj == skel) {
            g_frameSync[i].skelObj.store(skel, std::memory_order_relaxed);
            g_frameSync[i].noteWorkFrame(*reinterpret_cast<const uintptr_t*>(job + 0x28));
            g_frameSync[i].map.store(*reinterpret_cast<const uintptr_t*>(job + 0x38), std::memory_order_relaxed);
            g_frameSync[i].owner.store(*reinterpret_cast<const uintptr_t*>(job + 0x40), std::memory_order_release);
            return;
        }
    }
}

inline void copyJobDispatch(uintptr_t job) {
    if (job < 0x10000 || diag::off(diag::kBones | diag::kFrame)) return;
    const ActivePoseState* st = g_liveState.load(std::memory_order_acquire);
    if (!st || st->actorCount <= 0) return;
    const uintptr_t owner = *reinterpret_cast<const uintptr_t*>(job + 0x58);
    if (owner < 0x10000) return;

    const uint8_t   plain = *reinterpret_cast<const uint8_t*>(job + 0x40);
    const uintptr_t to    = *reinterpret_cast<const uintptr_t*>(job + 0x28);
    const uintptr_t from  = *reinterpret_cast<const uintptr_t*>(job + 0x30);
    const size_t    lim   = static_cast<size_t>(*reinterpret_cast<const uint32_t*>(job + 0x50));
    if (to < 0x10000 || (to & 15u) != 0 || lim < 16) return;

    const int count = (st->actorCount <= kMaxActors) ? st->actorCount : kMaxActors;
    for (int i = 0; i < count; ++i) {
        if (!st->actors[i].active) continue;
        ActorFrameSync& fs = g_frameSync[i];
        if (fs.owner.load(std::memory_order_acquire) != owner) continue;
        g_copyJobTotal.fetch_add(1, std::memory_order_relaxed);

        auto recordEv = [&](char k) {
            if (i == 1) {
                const int idx = g_authDiag.evCount.fetch_add(1, std::memory_order_relaxed);
                if (idx >= 0 && idx < 16) {
                    g_authDiag.evKind[idx] = k;
                    g_authDiag.evLim[idx]  = static_cast<uint32_t>(lim);
                }
            }
        };

        if (plain == 0) {
            g_copyJobMapped.fetch_add(1, std::memory_order_relaxed);
            recordEv('M');
            // Patch the mapped subset output frame (e.g. M:1584 hair/lashes/cloth frame) using
            // the CopyJob pair table at [job + 0x38]!
            const uintptr_t pairMap = *reinterpret_cast<const uintptr_t*>(job + 0x38);
            const uint32_t s0 = fs.seq.load(std::memory_order_acquire);
            if ((s0 & 1u) == 0 && fs.ovCount > 0 && pairMap > 0x10000) {
                MappedCopyDiag md{};
                const bool wantDiag = (i == 1 && g_authDiag.m1584Captured.load(std::memory_order_relaxed) == 0);
                const int hits = guardedPatchMappedCopyFrame(to, lim, pairMap, fs.ov, fs.ovCount, fs.ovLookup, ActorFrameSync::kLookupWords, wantDiag ? &md : nullptr);
                if (wantDiag) {
                    int expM = 0;
                    if (g_authDiag.m1584Captured.compare_exchange_strong(expM, 1, std::memory_order_acq_rel)) {
                        g_authDiag.m1584FromWf = fs.isWorkFrame(from) ? 1 : 0;
                        g_authDiag.m1584ToWf   = fs.isWorkFrame(to) ? 1 : 0;
                        g_authDiag.m1584       = md;
                        g_authDiag.m1584Captured.store(2, std::memory_order_release);
                    }
                }
                if (hits > 0) {
                    g_copyJobMappedHits.fetch_add(static_cast<uint32_t>(hits), std::memory_order_relaxed);
                }
            }
            return;
        }

        const uintptr_t map = fs.map.load(std::memory_order_relaxed);
        if (map < 0x10000) return;

        // Classify copy role identically to Kerosene bodyshape.cpp (lines 1224-1248):
        //   role 3: to in workFrames (OR from == known storedState -> immediately register new scratch workFrame!)
        //           -> input copy from storedState (record storedState, skip!)
        //   role 2: to == storedState -> saving pose state (also register new `from` workFrame; MUST PATCH!)
        //   role 1: output copy (from in workFrames) -> hair, lashes & cloth (MUST PATCH!)
        const uintptr_t knownStored = fs.storedState.load(std::memory_order_acquire);
        if (fs.isWorkFrame(to) || (knownStored > 0x10000 && from == knownStored)) {
            fs.noteWorkFrame(to);
            fs.storedState.store(from, std::memory_order_release);
            g_copyJobSkippedIn.fetch_add(1, std::memory_order_relaxed);
            recordEv('I');
            return;
        }
        const bool isStored = (knownStored > 0x10000 && to == knownStored);
        if (isStored && from > 0x10000) {
            fs.noteWorkFrame(from);
        }
        if (!fs.isWorkFrame(from)) {
            recordEv('X');
            return;
        }

        // Wait briefly for any concurrent applyPoseToActor() seqlock write (~2 us) instead of
        // silently dropping a hair/cloth frame (which causes intermittent 1-frame twitches!).
        for (int attempt = 0; attempt < 2; ++attempt) {
            uint32_t s0 = fs.seq.load(std::memory_order_acquire);
            for (int spin = 0; (s0 & 1u) != 0u && spin < 64; ++spin) {
                YieldProcessor();
                s0 = fs.seq.load(std::memory_order_acquire);
            }
            if ((s0 & 1u) != 0u || fs.boneCount <= 0) return;

            const int total = fs.totalBones;
            const int bc    = fs.boneCount;
            if (fs.rootBoneIdx >= 0) {
                guardedWriteFrameBone(to, map, fs.rootBoneIdx, total, lim, fs.rootQ, fs.rootT);
            }
            if (fs.spineRootBoneIdx >= 0) {
                guardedWriteFrameBone(to, map, fs.spineRootBoneIdx, total, lim, fs.spineRootQ, fs.spineRootT);
            }
            if (fs.pelvisBoneIdx >= 0) {
                guardedWriteFrameBone(to, map, fs.pelvisBoneIdx, total, lim, nullptr, fs.pelvisT);
            }
            bool torn = false;
            for (int b = 0; b < bc && b < kMaxMappedBones; ++b) {
                if (fs.seq.load(std::memory_order_acquire) != s0) {
                    torn = true;
                    break;
                }
                guardedWriteFrameBone(to, map, fs.boneIdx[b], total, lim, fs.boneQ[b], nullptr);
            }
            if (!torn && fs.seq.load(std::memory_order_acquire) == s0) {
                g_copyJobSynced.fetch_add(1, std::memory_order_relaxed);
                recordEv(isStored ? 'S' : 'O');
                return;
            }
        }
        return;
    }
}

inline void poseJobCallback(uintptr_t job) {
    if (g_jobFaults.load(std::memory_order_relaxed) >= 4) return;
    __try {
        poseJobDispatch(job);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_jobFaults.fetch_add(1, std::memory_order_relaxed);
    }
}

inline void copyJobCallback(uintptr_t job) {
    if (g_jobFaults.load(std::memory_order_relaxed) >= 4) return;
    __try {
        copyJobDispatch(job);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_jobFaults.fetch_add(1, std::memory_order_relaxed);
    }
}

inline bool g_hairColHookOk  = false;
inline bool g_exprHookOk     = false;

inline bool ensurePoseHookInstalled(bool* outChained = nullptr,
                                    bool* outHairColOk = nullptr,
                                    hooks::expr_hook::ExprCallback exprCb = nullptr,
                                    bool* outExprOk = nullptr,
                                    bool* outExprChained = nullptr) {
    if (!isReady()) return false;
    bool hairOk = false;
    bool exprOk = false;
    if (!hooks::installAllHooksBatch(
            g_base,
            &poseHookCallback,
            &poseJobCallback,
            &copyJobCallback,
            &hair::onAfterHairCollect,
            outChained,
            &hairOk,
            exprCb,
            &exprOk,
            outExprChained)) {
        return false;
    }
    g_hairColHookOk = hairOk;
    g_exprHookOk    = exprOk;
    if (outHairColOk) *outHairColOk = g_hairColHookOk;
    if (outExprOk)    *outExprOk    = g_exprHookOk;
    return true;
}

inline void shutdown(bool processTerminating) {
    // STEP 1: Detach ALL 5 game worker hooks FIRST & drain inFlight == 0 so zero worker
    // threads can enter DLL code while we tear down state.
    hooks::expr_hook::detach(g_base, !processTerminating);
    hooks::job_hook::detachSlot(hooks::job_hook::g_hairCollectJob, g_base, !processTerminating);
    hooks::job_hook::detachSlot(hooks::job_hook::g_copyJob, g_base, !processTerminating);
    hooks::job_hook::detachSlot(hooks::job_hook::g_poseJob, g_base, !processTerminating);
    hooks::pose_hook::detach(g_base, !processTerminating);

    // STEP 2: Clear hair targets, frame-sync, and triple-buffer ring with ZERO allocations
    // (never call clearAllActors() / new ActivePoseState() inside DllMain!).
    hair::clearTargets();
    clearFrameSyncAll();
    g_liveState.store(nullptr, std::memory_order_release);
    if (!processTerminating) {
        for (int i = 0; i < 3; ++i) {
            delete g_ring[i];
            g_ring[i] = nullptr;
        }
    } else {
        for (int i = 0; i < 3; ++i) {
            g_ring[i] = nullptr;
        }
    }
    g_nextRing = 0;

    // STEP 3: Restore original body sizes ONLY if each CPed still matches our appliedScale.
    if (!processTerminating) {
        restoreAllOrigBodySizesOnUnload();
    } else {
        clearAllOrigBodySizeForReload();
    }
}

// ============================================================================
//  SkeletonManager — Script-Thread Multi-Actor Controller Over Triple Buffer
// ============================================================================
class SkeletonManager {
public:
    bool setActorAnim(int actorSlot,
                      Ped ped,
                      const std::shared_ptr<const OAnimClip>& clip,
                      float phaseSec,
                      float speed,
                      bool looping,
                      bool crossfade,
                      const contacts::Track* contactTrack = nullptr) {
        if (!isReady() || !ped.valid() || !clip || !clip->valid()) return false;
        if (actorSlot < 0 || actorSlot >= kMaxActors) return false;

        // Find existing entry for this ped (if roles swapped, move cleanly)
        int idx = findByPed(ped);
        if (idx < 0) {
            idx = actorSlot;
            if (slots_[idx].occupied && !(slots_[idx].ped == ped)) {
                idx = findFreeSlot();
                if (idx < 0) return false;
            }
        }

        ManagedActor& ma = slots_[idx];
        SkelView curSv{};
        if (!openSkeleton(ped, curSv)) return false;

        const bool needBind = !ma.occupied || !(ma.ped == ped) ||
                              ma.pose.skelObj != curSv.obj || ma.pose.posedSlots != curSv.n ||
                              ma.pose.totalBones != static_cast<int>(curSv.totalBones) ||
                              !ma.pose.active;

        const double nowSec = math::qpcSeconds();
        std::shared_ptr<const OAnimClip> prevClip;
        float prevTime = 0.0f;
        const bool samePed             = ma.occupied && (ma.ped == ped);
        FacialControlState savedFacial = ma.pose.facial;
        const float savedEntityScale   = samePed ? ma.pose.entityScale : 1.0f;
        const float savedActorScale    = samePed ? ma.pose.actorScale  : 1.0f;
        const float savedSceneScale    = samePed ? ma.pose.sceneScale  : 0.96f;
        const float savedAlignScale    = samePed ? ma.pose.alignScale  : 1.0f;
        const float savedSceneOffX     = samePed ? ma.pose.sceneLocalOff[0] : 0.0f;
        const float savedSceneOffY     = samePed ? ma.pose.sceneLocalOff[1] : 0.0f;
        const float savedSceneOffZ     = samePed ? ma.pose.sceneLocalOff[2] : 0.0f;
        const float savedSceneYawRad   = samePed ? ma.pose.sceneLocalYawRad : 0.0f;
        const int   savedSosBend       = samePed ? ma.pose.penis.sosBend : 0;
        const bool  savedIsMale        = samePed ? ma.pose.penis.isMale : false;
        const contacts::Track* const oldTrack     = samePed ? ma.pose.contactTrack : nullptr;
        const int8_t                 oldSceneSlot = samePed ? ma.pose.sceneSlot : int8_t{-1};

        if (!needBind && crossfade && ma.clip) {
            prevClip = ma.clip;
            prevTime = evalActorClipTime(ma.pose, nowSec);
        }

        if (needBind) {
            CalibratedBasis basis{};
            if (!bindActorSkeleton(ped, ma.pose, &basis, &ma.liveSurf)) {
                return false;
            }
            if (samePed) {
                ma.pose.facial           = savedFacial;
                ma.pose.entityScale      = savedEntityScale;
                ma.pose.actorScale       = savedActorScale;
                ma.pose.sceneScale       = savedSceneScale;
                ma.pose.alignScale       = savedAlignScale;
                ma.pose.sceneLocalOff[0] = savedSceneOffX;
                ma.pose.sceneLocalOff[1] = savedSceneOffY;
                ma.pose.sceneLocalOff[2] = savedSceneOffZ;
                ma.pose.sceneLocalYawRad = savedSceneYawRad;
                ma.pose.penis.sosBend    = savedSosBend;
                ma.pose.penis.isMale     = savedIsMale;
            }
        }

        ma.occupied            = true;
        ma.ped                 = ped;
        ma.clip                = clip;
        ma.prevClip            = (crossfade && prevClip) ? prevClip : nullptr;
        ma.pose.active         = true;
        ma.pose.clip           = ma.clip.get();
        ma.pose.prevClip       = ma.prevClip ? ma.prevClip.get() : nullptr;
        ma.pose.anchorQpcSec   = nowSec;
        ma.pose.anchorClipTime = std::max(0.0f, phaseSec);
        ma.pose.prevClipTime   = prevTime;
        ma.pose.fadeStartQpcSec = nowSec;
        ma.pose.fadeDurationSec = ma.prevClip ? 0.25f : 0.0f;
        ma.pose.speed          = std::max(0.05f, speed);
        ma.pose.looping        = looping;
        ma.pose.playing        = true;
        // A track baked from another version of this clip would fire at the wrong times: drop it
        const bool trackOk = contactTrack && actorSlot < contactTrack->actorCount &&
                             std::fabs(contactTrack->actors[actorSlot].durationSec - clip->duration()) < 0.02f;
        ma.pose.contactTrack     = trackOk ? contactTrack : nullptr;
        ma.pose.sceneSlot        = trackOk ? static_cast<int8_t>(actorSlot) : int8_t{-1};
        ma.pose.prevContactTrack = ma.prevClip ? oldTrack : nullptr;
        ma.pose.prevSceneSlot    = ma.prevClip ? oldSceneSlot : int8_t{-1};
        // Keep per-actor alignment offsets at 0 because OStimThread positions entities directly
        ma.pose.offsetX          = 0.0f;
        ma.pose.offsetY          = 0.0f;
        ma.pose.heightOffset     = 0.0f;
        ma.pose.useEntityRootPos = true;

        // Anchor CPed at the clip's STATIC mean target pelvis (scaled & hip-pivot compensated) so
        // SET_ENTITY_COORDS is called ONCE per scene while SKEL_ROOT smoothly animates sub-frame deltas!
        recomputeEntityRootMean(ma);

        publishAll();
        return true;
    }

    // Returns the actor's static clip-mean target pelvis in char space (already scaled & hip-pivot
    // compensated) and world-scaled SKEL_ROOT bind translation (rootBindT * entityScale).
    bool queryAndSyncActorRoot(Ped ped, float outTargetChar[3], float outRootBindT[3]) {
        const int idx = findByPed(ped);
        if (idx < 0 || !slots_[idx].occupied || !slots_[idx].pose.active || !slots_[idx].pose.clip) {
            return false;
        }
        const ManagedActor& ma = slots_[idx];
        const float S = (ma.pose.entityScale > 0.25f) ? ma.pose.entityScale : 1.0f;
        outTargetChar[0] = ma.pose.entityRootChar[0];
        outTargetChar[1] = ma.pose.entityRootChar[1];
        outTargetChar[2] = ma.pose.entityRootChar[2];
        outRootBindT[0]  = ma.pose.rootBindT[0] * S;
        outRootBindT[1]  = ma.pose.rootBindT[1] * S;
        outRootBindT[2]  = ma.pose.rootBindT[2] * S;
        return true;
    }

    void setActorScaleParams(Ped ped, float entityScale, float actorScale, float sceneScale, float alignScale) {
        const int idx = findByPed(ped);
        if (idx < 0 || !slots_[idx].occupied) return;
        ManagedActor& ma = slots_[idx];
        const float eS  = std::clamp(entityScale, 0.80f, 1.25f);
        const float aS  = std::clamp(actorScale,  0.80f, 1.25f);
        const float sS  = std::clamp(sceneScale,  0.75f, 1.15f);
        const float alS = std::clamp(alignScale,  0.70f, 1.30f);
        if (std::fabs(ma.pose.entityScale - eS)  < 1e-4f &&
            std::fabs(ma.pose.actorScale  - aS)  < 1e-4f &&
            std::fabs(ma.pose.sceneScale  - sS)  < 1e-4f &&
            std::fabs(ma.pose.alignScale  - alS) < 1e-4f) {
            return;
        }
        ma.pose.entityScale = eS;
        ma.pose.actorScale  = aS;
        ma.pose.sceneScale  = sS;
        ma.pose.alignScale  = alS;
        recomputeEntityRootMean(ma);
        publishAll();
    }

    bool getActorBindMetrics(Ped ped, float& outBindHeadH, float& outBindMouthH, float& outBindHipToSole) const {
        const int idx = findByPed(ped);
        if (idx < 0 || !slots_[idx].occupied || !slots_[idx].pose.active) return false;
        const ActorPoseSlot& p = slots_[idx].pose;
        outBindHeadH     = p.bindHeadHeight;
        outBindMouthH    = p.bindMouthHeight;
        outBindHipToSole = p.hipToSole;
        return true;
    }

    bool getActorSlotWorldPos(Ped ped, int slot, Vector3& outPos) const {
        if (!isReady() || slot < 0) return false;
        const int idx = findByPed(ped);
        if (idx < 0 || !slots_[idx].occupied || !slots_[idx].pose.active) return false;
        const ActorPoseSlot& p = slots_[idx].pose;
        if (p.skelObj < 0x10000) return false;
        int boneIdx = -1;
        for (int b = 0; b < p.boneCount; ++b) {
            const MappedBoneEntry& e = p.bones[b];
            if (static_cast<int>(e.oanimSlotA) == slot && static_cast<int>(e.oanimSlotB) == slot) {
                boneIdx = e.boneIdx;
                break;
            }
        }
        if (boneIdx < 0) return false;
        float pos[3] = {};
        if (!guardedWorldPos(p.skelObj, boneIdx, pos)) return false;
        if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2])) return false;
        outPos = {pos[0], pos[1], pos[2]};
        return true;
    }

    bool getActorHeadWorldPos(Ped ped, Vector3& outPos) const {
        if (!isReady()) return false;
        const int idx = findByPed(ped);
        if (idx < 0 || !slots_[idx].occupied || !slots_[idx].pose.active) return false;
        const ActorPoseSlot& p = slots_[idx].pose;
        if (p.skelObj < 0x10000) return false;
        int headBoneIdx = -1;
        for (int b = 0; b < p.boneCount; ++b) {
            const MappedBoneEntry& e = p.bones[b];
            if (e.oanimSlotA == SLOT_HEAD && e.oanimSlotB == SLOT_HEAD) {
                headBoneIdx = e.boneIdx;
                break;
            }
        }
        if (headBoneIdx < 0) return false;
        float pos[3] = {};
        if (!guardedWorldPos(p.skelObj, headBoneIdx, pos)) return false;
        if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2])) return false;
        outPos = {pos[0], pos[1], pos[2]};
        return true;
    }

    void setActorScale(Ped ped, float scale) {
        const int idx = findByPed(ped);
        if (idx < 0 || !slots_[idx].occupied) return;
        const float clamped = std::clamp(scale, 0.5f, 1.5f);
        if (std::fabs(slots_[idx].pose.alignScale - clamped) < 1e-4f) return;
        slots_[idx].pose.alignScale = clamped;
        recomputeEntityRootMean(slots_[idx]);
        publishAll();
    }

    void setActorSceneTransform(Ped ped, float offX, float offY, float offZ, float yawRad) {
        const int idx = findByPed(ped);
        if (idx < 0 || !slots_[idx].occupied) return;
        ActorPoseSlot& p = slots_[idx].pose;
        if (!std::isfinite(offX) || !std::isfinite(offY) || !std::isfinite(offZ) || !std::isfinite(yawRad)) {
            return;
        }
        if (std::fabs(p.sceneLocalOff[0] - offX)   < 1e-4f &&
            std::fabs(p.sceneLocalOff[1] - offY)   < 1e-4f &&
            std::fabs(p.sceneLocalOff[2] - offZ)   < 1e-4f &&
            std::fabs(p.sceneLocalYawRad - yawRad) < 1e-4f) {
            return;
        }
        p.sceneLocalOff[0] = offX;
        p.sceneLocalOff[1] = offY;
        p.sceneLocalOff[2] = offZ;
        p.sceneLocalYawRad = yawRad;
        publishAll();
    }

    void setActorSosBend(Ped ped, int sosBend) {
        const int idx = findByPed(ped);
        if (idx < 0 || !slots_[idx].occupied) return;
        const int clamped = std::clamp(sosBend, -10, 9);
        if (slots_[idx].pose.penis.sosBend == clamped) return;
        slots_[idx].pose.penis.sosBend = clamped;
        publishAll();
    }

    // Rebinds any active actor whose crSkeleton pointer or bone/slot count changed (e.g. after undress/anatomy equip).
    // Uses member scratchPose_ so fiber stack stays < 1 KB (eliminating 17.1 KB ActorPoseSlot stack copies).
    void syncActorSkeletons() {
        if (!isReady()) return;
        bool changed = false;
        for (int i = 0; i < kMaxActors; ++i) {
            ManagedActor& ma = slots_[i];
            if (!ma.occupied || !ma.ped.valid() || !ma.clip) continue;
            SkelView curSv{};
            if (!openSkeleton(ma.ped, curSv)) continue;
            if (curSv.obj != ma.pose.skelObj ||
                curSv.n != ma.pose.posedSlots ||
                static_cast<int>(curSv.totalBones) != ma.pose.totalBones) {
                // Save only scalar playback/transform/facial state (~100 B) before rebinding into scratchPose_
                const double             anchorQpcSec     = ma.pose.anchorQpcSec;
                const float              anchorClipTime   = ma.pose.anchorClipTime;
                const float              prevClipTime     = ma.pose.prevClipTime;
                const double             fadeStartQpcSec  = ma.pose.fadeStartQpcSec;
                const float              fadeDurationSec  = ma.pose.fadeDurationSec;
                const float              speed            = ma.pose.speed;
                const bool               looping          = ma.pose.looping;
                const bool               playing          = ma.pose.playing;
                const FacialControlState facial           = ma.pose.facial;
                const float              offsetX          = ma.pose.offsetX;
                const float              offsetY          = ma.pose.offsetY;
                const float              heightOffset     = ma.pose.heightOffset;
                const float              entityScale      = ma.pose.entityScale;
                const float              actorScale       = ma.pose.actorScale;
                const float              sceneScale       = ma.pose.sceneScale;
                const float              alignScale       = ma.pose.alignScale;
                const float              sceneOff0        = ma.pose.sceneLocalOff[0];
                const float              sceneOff1        = ma.pose.sceneLocalOff[1];
                const float              sceneOff2        = ma.pose.sceneLocalOff[2];
                const float              sceneYaw         = ma.pose.sceneLocalYawRad;
                const bool               useEntityRootPos = ma.pose.useEntityRootPos;
                const int                sosBend          = ma.pose.penis.sosBend;
                const bool               isMale           = ma.pose.penis.isMale;
                const contacts::Track*   track            = ma.pose.contactTrack;
                const contacts::Track*   prevTrack        = ma.pose.prevContactTrack;
                const int8_t             sceneSlot        = ma.pose.sceneSlot;
                const int8_t             prevSceneSlot    = ma.pose.prevSceneSlot;

                if (!bindActorSkeleton(ma.ped, scratchPose_, nullptr, &ma.liveSurf)) continue;
                scratchPose_.clip             = ma.clip.get();
                scratchPose_.prevClip         = ma.prevClip ? ma.prevClip.get() : nullptr;
                scratchPose_.anchorQpcSec     = anchorQpcSec;
                scratchPose_.anchorClipTime   = anchorClipTime;
                scratchPose_.prevClipTime     = prevClipTime;
                scratchPose_.fadeStartQpcSec  = fadeStartQpcSec;
                scratchPose_.fadeDurationSec  = fadeDurationSec;
                scratchPose_.speed            = speed;
                scratchPose_.looping          = looping;
                scratchPose_.playing          = playing;
                scratchPose_.facial           = facial;
                scratchPose_.offsetX          = offsetX;
                scratchPose_.offsetY          = offsetY;
                scratchPose_.heightOffset     = heightOffset;
                scratchPose_.entityScale      = entityScale;
                scratchPose_.actorScale       = actorScale;
                scratchPose_.sceneScale       = sceneScale;
                scratchPose_.alignScale       = alignScale;
                scratchPose_.sceneLocalOff[0] = sceneOff0;
                scratchPose_.sceneLocalOff[1] = sceneOff1;
                scratchPose_.sceneLocalOff[2] = sceneOff2;
                scratchPose_.sceneLocalYawRad = sceneYaw;
                scratchPose_.useEntityRootPos = useEntityRootPos;
                scratchPose_.penis.sosBend    = sosBend;
                scratchPose_.penis.isMale     = isMale;
                scratchPose_.contactTrack     = track;
                scratchPose_.prevContactTrack = prevTrack;
                scratchPose_.sceneSlot        = sceneSlot;
                scratchPose_.prevSceneSlot    = prevSceneSlot;
                ma.pose = scratchPose_;
                recomputeEntityRootMean(ma);
                changed = true;
            } else if (ma.liveSurf.valid && ma.liveSurf.skelObj == curSv.obj &&
                       bodysurf::g_enabled.load(std::memory_order_relaxed)) {
                // Live mid-animation body morph / Body Studio / Kerosene slider tracking (~4 Hz on script thread):
                // Reads ONLY pose-invariant part-0 BM_*/SEC_* bone scales (dst[8..10], immune to animation/twist/jiggle!),
                // guaranteeing 13/13 valid segments on naked, bikini, and clothed peds with zero false triggers.
                const double nowSec = math::qpcSeconds();
                if (nowSec - ma.liveSurf.lastProbeSec >= 0.25) {
                    ma.liveSurf.lastProbeSec = nowSec;
                    float candScale[LiveSurfCache::kMorphBoneCount][3];
                    float maxScaleDelta = 0.0f;
                    for (int mi = 0; mi < LiveSurfCache::kMorphBoneCount; ++mi) {
                        std::memcpy(candScale[mi], ma.liveSurf.morphLastScale[mi], 12);
                        const int16_t sl = ma.liveSurf.morphSlot[mi];
                        if (sl < 0 || sl >= curSv.n) continue;
                        float liveS[3] = {1.0f, 1.0f, 1.0f};
                        if (hooks::guardedPeek(curSv.buf + static_cast<size_t>(sl) * 48 + 32, liveS, sizeof(liveS)) &&
                            std::isfinite(liveS[0] + liveS[1] + liveS[2])) {
                            for (int d = 0; d < 3; ++d) {
                                const float defD = (ma.liveSurf.morphDefScale[mi][d] > 0.1f) ? ma.liveSurf.morphDefScale[mi][d] : 1.0f;
                                candScale[mi][d] = std::clamp(liveS[d] / defD, 0.35f, 2.5f);
                                const float diff = std::fabs(candScale[mi][d] - ma.liveSurf.morphLastScale[mi][d]);
                                if (diff > maxScaleDelta) maxScaleDelta = diff;
                            }
                        }
                    }
                    if (maxScaleDelta > 0.015f) {
                        for (int mi = 0; mi < LiveSurfCache::kMorphBoneCount; ++mi) {
                            for (int d = 0; d < 3; ++d) {
                                ma.liveSurf.morphLastScale[mi][d] =
                                    0.65f * candScale[mi][d] + 0.35f * ma.liveSurf.morphLastScale[mi][d];
                            }
                        }
                        const bodysurf::MorphScales newMorph =
                            computeMorphScalesFromTable(ma.liveSurf.morphLastScale, ma.liveSurf.isMale);
                        auto getStaticChar = [&](const char* name, float out[3]) -> bool {
                            for (int pi = 0; pi < ma.liveSurf.probeCount; ++pi) {
                                if (ma.liveSurf.probes[pi].name && std::strcmp(ma.liveSurf.probes[pi].name, name) == 0) {
                                    std::memcpy(out, ma.liveSurf.probes[pi].staticCharP, 12);
                                    return true;
                                }
                            }
                            return false;
                        };
                        bodysurf::Rig newRig{};
                        bodysurf::buildRig(getStaticChar, ma.liveSurf.spineChar,
                                           ma.liveSurf.gtaPelvisHeight, ma.liveSurf.qAlignArmsChar,
                                           newRig, ma.liveSurf.isMale, newMorph);
                        if (newRig.validCount >= 11) {
                            ma.pose.contactRig.surface = newRig;
                            ma.liveSurf.lastMorph      = newMorph;
                            changed = true;
                            if (nowSec - ma.liveSurf.lastLogSec >= 3.0) {
                                ma.liveSurf.lastLogSec = nowSec;
                                char logBuf[160];
                                std::snprintf(logBuf, sizeof(logBuf),
                                              "[OStimGTA] BodySurface live morph update[slot=%d]: dS=%.3f butt=%.2f thigh=%.2f valid=%d/13",
                                              i, maxScaleDelta, newMorph.butt, 0.5f * (newMorph.thighL + newMorph.thighR),
                                              newRig.validCount);
                                skelLog(logBuf);
                            }
                        }
                    }
                }
            }
        }
        if (changed) {
            publishAll();
        }
    }

    // Receiver for PenisTargetMode::Vaginal/Anal; published by the setActorFacial call that follows
    void setActorPenisTarget(Ped ped, Ped target) {
        const int idx = findByPed(ped);
        if (idx >= 0) slots_[idx].penisTargetPed = target;
    }

    void setActorFacial(Ped ped,
                        float jawOpen,
                        float eyePitch,
                        float eyeYaw,
                        float blink,
                        float brow = 0.0f,
                        float tongueOut = 0.0f,
                        bool moodDrivesJaw = false,
                        float oralJawExtra = 0.0f,
                        bool isGivingOral = false,
                        bool isReceivingOral = false,
                        PenisTargetMode penisTargetMode = PenisTargetMode::None,
                        bool isKissing = false) {
        const int idx = findByPed(ped);
        if (idx < 0) return;
        FacialControlState& fc = slots_[idx].pose.facial;
        fc.jawOpen         = std::clamp(jawOpen, 0.0f, 1.0f);
        fc.oralJawExtra    = std::clamp(oralJawExtra, 0.0f, 1.0f);
        fc.eyePitch        = std::clamp(eyePitch, -1.0f, 1.0f);
        fc.eyeYaw          = std::clamp(eyeYaw, -1.0f, 1.0f);
        fc.blink           = std::clamp(blink, 0.0f, 1.0f);
        fc.brow            = std::clamp(brow, -1.0f, 1.0f);
        fc.tongueOut       = std::clamp(tongueOut, 0.0f, 1.0f);
        fc.moodDrivesJaw   = moodDrivesJaw;
        fc.isGivingOral    = isGivingOral;
        fc.isReceivingOral = isReceivingOral;
        fc.penisTargetMode = penisTargetMode;
        const float mouthAction = (isGivingOral || isKissing) ? 1.0f : 0.0f;
        if (mouthAction != fc.mouthActionTo) {
            const double nowSec = math::qpcSeconds();
            fc.mouthActionFrom  = bodyik::mouthActionGain(fc, nowSec);
            fc.mouthActionTo    = mouthAction;
            fc.mouthActionSec   = nowSec;
        }
        publishAll();
    }

    void updateHairFloors(const Ped* peds, const hair::Floor* floors, int count) {
        if (!peds || !floors || count <= 0) {
            hair::clearTargets();
            return;
        }
        hair::ActorFloor targets[hair::kMaxActors];
        int outCount = 0;
        const int limit = (count < hair::kMaxActors) ? count : hair::kMaxActors;
        for (int i = 0; i < limit; ++i) {
            const uintptr_t cped = resolvePed(peds[i]);
            if (cped <= 0x10000) continue;
            targets[outCount].cped  = cped;
            targets[outCount].floor = floors[i];
            ++outCount;
        }
        hair::publishTargets(targets, outCount);
    }

    void clearHairFloors() {
        hair::clearTargets();
    }

    void clearActor(Ped ped) {
        const int idx = findByPed(ped);
        if (idx < 0) return;
        slots_[idx].reset();
        publishAll();
        clearFrameSyncAll();
        resetSoftDamperAll();
    }

    void clearAll() {
        for (int i = 0; i < kMaxActors; ++i) {
            slots_[i].reset();
        }
        clearAllActors();
        resetSoftDamperAll();
        clearHairFloors();
        clearAllOrigBodySizeForReload();
    }

    uintptr_t getActorSkelObj(Ped ped) const {
        const int idx = findByPed(ped);
        if (idx < 0 || !slots_[idx].occupied || !slots_[idx].pose.active) return 0;
        return slots_[idx].pose.skelObj;
    }

    int activeActorCount() const {
        int c = 0;
        for (int i = 0; i < kMaxActors; ++i) {
            if (slots_[i].occupied && slots_[i].pose.active && slots_[i].clip) ++c;
        }
        return c;
    }

private:
    struct ManagedActor {
        bool                             occupied = false;
        Ped                              ped{};
        ActorPoseSlot                    pose{};
        std::shared_ptr<const OAnimClip> clip;
        std::shared_ptr<const OAnimClip> prevClip;
        Ped                              penisTargetPed{};  // Vaginal/Anal receiver
        LiveSurfCache                    liveSurf{};

        void reset() {
            occupied = false;
            ped      = Ped{};
            penisTargetPed = Ped{};
            liveSurf = LiveSurfCache{};
            new (&pose) ActorPoseSlot();
            clip.reset();
            prevClip.reset();
        }
    };

    static void recomputeEntityRootMean(ManagedActor& ma) {
        if (!ma.clip || !ma.clip->valid()) {
            const float S = (ma.pose.entityScale > 0.25f) ? ma.pose.entityScale : 1.0f;
            ma.pose.entityRootChar[0] = 0.0f;
            ma.pose.entityRootChar[1] = 0.0f;
            ma.pose.entityRootChar[2] = ma.pose.gtaPelvisHeight * S;
            return;
        }
        const uint32_t nf = ma.clip->header.numFrames;
        double sx = 0.0, sy = 0.0, sz = 0.0;
        for (uint32_t f = 0; f < nf; ++f) {
            const float* rp = &ma.clip->rootPos[static_cast<size_t>(f) * 3];
            const float* rr = &ma.clip->rootRotDelta[static_cast<size_t>(f) * 4];
            float tp[3];
            computeTargetPelvChar(ma.pose, rp, rr, tp);
            sx += tp[0];
            sy += tp[1];
            sz += tp[2];
        }
        const double inv = 1.0 / static_cast<double>(nf);
        ma.pose.entityRootChar[0] = static_cast<float>(sx * inv);
        ma.pose.entityRootChar[1] = static_cast<float>(sy * inv);
        ma.pose.entityRootChar[2] = static_cast<float>(sz * inv);
    }

    int findByPed(Ped ped) const {
        if (!ped.valid()) return -1;
        for (int i = 0; i < kMaxActors; ++i) {
            if (slots_[i].occupied && slots_[i].ped == ped) return i;
        }
        return -1;
    }

    int findFreeSlot() const {
        for (int i = 0; i < kMaxActors; ++i) {
            if (!slots_[i].occupied) return i;
        }
        return -1;
    }

    void publishAll() {
        ActivePoseState* state = acquireWriteBuffer();
        state->actorCount = 0;
        for (auto& sp : state->keepAlive) sp.reset();

        int outIdx = 0;
        Ped outPed[kMaxActors]{}, outTarget[kMaxActors]{};
        for (int i = 0; i < kMaxActors && outIdx < kMaxActors; ++i) {
            const ManagedActor& ma = slots_[i];
            if (!ma.occupied || !ma.pose.active || !ma.clip) continue;
            state->actors[outIdx]            = ma.pose;
            state->keepAlive[outIdx * 2]     = ma.clip;
            state->keepAlive[outIdx * 2 + 1] = ma.prevClip;
            outPed[outIdx]                   = ma.ped;
            outTarget[outIdx]                = ma.penisTargetPed;
            ++outIdx;
        }
        // Thread slots and engine indices differ after a role swap, so the receiver is resolved by ped here
        for (int i = 0; i < outIdx; ++i) {
            int8_t& ti = state->actors[i].facial.penisTargetIdx;
            ti = -1;
            for (int j = 0; j < outIdx && outTarget[i].valid(); ++j) {
                if (j != i && outPed[j] == outTarget[i]) ti = static_cast<int8_t>(j);
            }
        }
        state->actorCount = outIdx;
        publishState(state);
    }

    ManagedActor  slots_[kMaxActors];
    ActorPoseSlot scratchPose_{};
};

}  // namespace ostim::skel
