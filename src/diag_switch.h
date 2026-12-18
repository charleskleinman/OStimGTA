#pragma once
// Black-screen diagnostics. Active only when built with /DOSTIM_DIAG; a normal build compiles it all out.
#include <atomic>
#include <cmath>
#include <cstdint>

namespace diag {

enum Part : uint32_t {
    kBones = 1u,   // skeleton pose + frame-copy hooks
    kFrame = 2u,   // writes into the animation frame (hair / lashes / cloth copies)
    kHair  = 4u,   // hair floor collider
    kFace  = 8u,   // face channels
    kIk    = 16u,  // contact / body IK and aim
    kCam   = 32u,  // scripted-scene camera mode
    kAll   = 63u,
};

#ifdef OSTIM_DIAG
inline std::atomic<uint32_t> g_off{0};
inline bool off(uint32_t part) { return (g_off.load(std::memory_order_relaxed) & part) != 0; }

// First bad bone seen, kept until the script thread logs it. [0] = before our write, [1] = after.
struct BadBone {
    std::atomic<uint32_t> count{0};
    std::atomic<int>      state{0};  // 0 free, 1 writing, 2 ready
    int   actor = 0, slot = 0, space = 0, n = 0;
    float v[10] = {};
};
inline BadBone g_bad[2];
inline std::atomic<uint32_t> g_scans{0};

inline void scan(int when, int actor, uintptr_t buf, int n) {
    g_scans.fetch_add(1, std::memory_order_relaxed);
    for (int space = 0; space < 2; ++space) {
        for (int i = 0; i < n; ++i) {
            const float* f = reinterpret_cast<const float*>(buf + static_cast<size_t>(i + (space ? n + 1 : 0)) * 48);
            const float q2 = f[0] * f[0] + f[1] * f[1] + f[2] * f[2] + f[3] * f[3];
            const float t2 = f[4] * f[4] + f[5] * f[5] + f[6] * f[6];
            const bool  ok = q2 > 0.5f && q2 < 2.0f && t2 < 400.0f && std::isfinite(f[8] + f[9] + f[10]);
            if (ok) continue;
            BadBone& b = g_bad[when];
            b.count.fetch_add(1, std::memory_order_relaxed);
            int expected = 0;
            if (b.state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
                b.actor = actor;
                b.slot  = i;
                b.space = space;
                b.n     = n;
                for (int k = 0; k < 7; ++k) b.v[k] = f[k];
                for (int k = 0; k < 3; ++k) b.v[7 + k] = f[8 + k];
                b.state.store(2, std::memory_order_release);
            }
            return;
        }
    }
}
#else
inline constexpr bool off(uint32_t) { return false; }
inline void scan(int, int, uintptr_t, int) {}
#endif

}  // namespace diag
