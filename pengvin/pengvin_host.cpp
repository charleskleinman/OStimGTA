// pengvin/pengvin_host.cpp — Native Linux PengVIn host runtime for OStimGTA.
// Bridges PengVIn's ABI v1.2–v1.6 (fibers, natives, overlay, input, spatial audio,
// detour chains, memory/regions, Win64 engine calls) to OStimGTA's ViceHook SDK & Win32 shim.

#include <pengvin_mod.h>
#include "compat/windows.h"
#include "compat/pengvin_bridge.h"
#include "../sdk/main.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <errno.h>
#include <filesystem>
#include <fstream>
#include <link.h>
#include <mutex>
#include <string>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

// ---- Sentinel HMODULEs ----
char g_mod_sentinel   = 0;
char g_title_sentinel = 0;
char g_vh_sentinel    = 0;

// ---- Build 1.0.2.1 spawn constants (same as PengVIn ViceHook port) ----
constexpr uint32_t kHookVersion       = 0x001D02u;
constexpr uint32_t kBuild1021         = 1794606036u;
constexpr uint64_t kPinRva            = 0x381A110ull;
constexpr uint64_t kUnpinRva          = 0x205D410ull;
constexpr uint64_t kObjectTask        = 0x5A67CA801EB43EC7ull;
constexpr uint64_t kVehicleTask       = 0xB160382E3F59FF92ull;
constexpr uint64_t kPedTask           = 0x50C400F33D4A0D55ull;
constexpr uint64_t kCreateObject      = 0xB5D931480F975EE7ull;
constexpr uint64_t kCreateVehicle     = 0xE964952958DEF7B3ull;
constexpr uint64_t kCreatePed         = 0x84FAC91ED5FE7B56ull;
constexpr uint64_t kSetEntityVisible  = 0x37B27ED0E86B4B03ull;
constexpr int      kMaxSpawnFrames    = 300;

// ---- Host state ----
std::atomic<const pengvin_host_api_t*> g_host{nullptr};
std::atomic<bool> g_shutting_down{false};
std::atomic<bool> g_fibers_spawned{false};
std::atomic<bool> g_gameplay_ready{false};

std::string g_mod_dir;
std::string g_data_dir;
std::string g_title_dir;
std::string g_so_dir;

bool hasAbiV12(const pengvin_host_api_t* h) {
    return h && h->size >= offsetof(pengvin_host_api_t, natives_ext) + sizeof(h->natives_ext);
}
bool hasAbiV16TitleDir(const pengvin_host_api_t* h) {
    return h && h->size >= offsetof(pengvin_host_api_t, title_dir) + sizeof(h->title_dir);
}
bool hasAbiV16Regions(const pengvin_host_api_t* h) {
    return h && h->size >= offsetof(pengvin_host_api_t, regions) + sizeof(h->regions);
}
bool hasAbiV16Detours(const pengvin_host_api_t* h) {
    return h && h->size >= offsetof(pengvin_host_api_t, detours) + sizeof(h->detours);
}

std::string utf8ToStr(pengvin_utf8_t u) {
    if (!u.data || u.len == 0) return {};
    return std::string(reinterpret_cast<const char*>(u.data), u.len);
}
pengvin_utf8_t strToUtf8(const char* s) {
    if (!s) return pengvin_utf8_t{nullptr, 0};
    return pengvin_utf8_t{reinterpret_cast<const uint8_t*>(s), std::strlen(s)};
}
pengvin_utf8_t strToUtf8(const std::string& s) {
    return pengvin_utf8_t{reinterpret_cast<const uint8_t*>(s.data()), s.size()};
}

// ============================================================================
//  Chained SIGSEGV/SIGBUS Fault Guard for __try / __except (PvSehGuard)
// ============================================================================
thread_local PvSehGuard* volatile g_sehScope __attribute__((tls_model("initial-exec"))) = nullptr;

struct ExecRange {
    uintptr_t lo = 0;
    uintptr_t hi = 0;
};
constexpr int kMaxExecRanges = 32;
ExecRange g_execRanges[kMaxExecRanges];
int       g_execRangeCount = 0;
uintptr_t g_titleLo = 0;
uintptr_t g_titleHi = 0;
struct sigaction g_prevSig[2] = {};  // 0 = SIGSEGV, 1 = SIGBUS
bool      g_sehInstalled = false;

[[noreturn]] __attribute__((force_align_arg_pointer, noinline)) void resumeSehGuard() {
    siglongjmp(g_sehScope->state, 1);
}

bool pcInGuardedCode(uintptr_t pc) {
    if (pc >= g_titleLo && pc < g_titleHi) return true;
    for (int i = 0; i < g_execRangeCount; ++i) {
        if (pc >= g_execRanges[i].lo && pc < g_execRanges[i].hi) return true;
    }
    return false;
}

bool sehTakesFault(int sig, const siginfo_t* info, const ucontext_t* uc) {
    if (!info || info->si_code <= 0) return false;
    const bool isWrite = (uc->uc_mcontext.gregs[REG_ERR] & 2) != 0;
    // Never steal write-watch faults that belong to PengVIn's own memory watchpoints.
    if (isWrite && ((sig == SIGSEGV && info->si_code == SEGV_ACCERR) ||
                    (sig == SIGBUS && info->si_code == BUS_ADRERR))) {
        return false;
    }
    return pcInGuardedCode(static_cast<uintptr_t>(uc->uc_mcontext.gregs[REG_RIP]));
}

void chainPrevSignal(int sig, siginfo_t* info, void* ucv) {
    const struct sigaction& prev = g_prevSig[sig == SIGBUS ? 1 : 0];
    if (prev.sa_flags & SA_SIGINFO) {
        if (reinterpret_cast<void*>(prev.sa_sigaction) != reinterpret_cast<void*>(SIG_DFL) &&
            reinterpret_cast<void*>(prev.sa_sigaction) != reinterpret_cast<void*>(SIG_IGN)) {
            prev.sa_sigaction(sig, info, ucv);
            return;
        }
    } else if (prev.sa_handler != SIG_DFL && prev.sa_handler != SIG_IGN) {
        prev.sa_handler(sig);
        return;
    }
    struct sigaction dfl {};
    dfl.sa_handler = SIG_DFL;
    sigaction(sig, &dfl, nullptr);
    if (!info || info->si_code <= 0) raise(sig);
}

void onSehSignal(int sig, siginfo_t* info, void* ucv) {
    const int savedErrno = errno;
    auto* uc = static_cast<ucontext_t*>(ucv);
    PvSehGuard* g = g_sehScope;
    if (g && g->armed && info && uc && sehTakesFault(sig, info, uc)) {
        g->armed = false;
        uc->uc_mcontext.gregs[REG_RIP] = static_cast<greg_t>(reinterpret_cast<uintptr_t>(&resumeSehGuard));
        errno = savedErrno;
        return;
    }
    chainPrevSignal(sig, info, ucv);
    errno = savedErrno;
}

int collectOwnExecPhdrs(struct dl_phdr_info* info, size_t, void* self) {
    const char* name = info->dlpi_name ? info->dlpi_name : "";
    bool mine = false;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const auto& ph = info->dlpi_phdr[i];
        const uintptr_t lo = info->dlpi_addr + ph.p_vaddr;
        if (ph.p_type == PT_LOAD && reinterpret_cast<uintptr_t>(self) >= lo &&
            reinterpret_cast<uintptr_t>(self) < lo + ph.p_memsz) {
            mine = true;
        }
    }
    const bool runtime = std::strstr(name, "/libc.so") || std::strstr(name, "/libstdc++.so") ||
                         std::strstr(name, "/libm.so") || std::strstr(name, "/libgcc_s.so");
    if (!mine && !runtime) return 0;
    for (int i = 0; i < info->dlpi_phnum && g_execRangeCount < kMaxExecRanges; ++i) {
        const auto& ph = info->dlpi_phdr[i];
        if (ph.p_type == PT_LOAD && (ph.p_flags & PF_X)) {
            const uintptr_t lo = info->dlpi_addr + ph.p_vaddr;
            g_execRanges[g_execRangeCount++] = {lo, lo + ph.p_memsz};
        }
    }
    return 0;
}

void installSehGuard(const pengvin_host_api_t* h) {
    if (g_sehInstalled) return;
    // Pin our .so in memory so signal handlers never point into unmapped pages.
    Dl_info self{};
    if (dladdr(reinterpret_cast<void*>(&installSehGuard), &self) && self.dli_fname) {
        dlopen(self.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE);
    }
    g_titleLo = h ? h->title_base : 0;
    g_titleHi = (h && h->title_base) ? (h->title_base + h->title_image_size) : 0;
    g_execRangeCount = 0;
    dl_iterate_phdr(collectOwnExecPhdrs, reinterpret_cast<void*>(&installSehGuard));

    const int sigs[2] = {SIGSEGV, SIGBUS};
    for (int i = 0; i < 2; ++i) {
        struct sigaction prev {};
        if (sigaction(sigs[i], nullptr, &prev) != 0) continue;
        g_prevSig[i] = prev;
        struct sigaction act {};
        act.sa_sigaction = onSehSignal;
        act.sa_flags     = SA_SIGINFO | SA_ONSTACK | SA_NODEFER | (prev.sa_flags & SA_RESTART);
        act.sa_mask      = prev.sa_mask;
        sigaction(sigs[i], &act, nullptr);
    }
    g_sehInstalled = true;
}

// ============================================================================
//  Fibers (scriptRegister / scriptUnregister / scriptWait)
// ============================================================================
struct ScriptEntry {
    void (*fn)()   = nullptr;
    uint64_t handle = 0;
};

std::mutex               g_scripts_mtx;
std::vector<ScriptEntry> g_scripts;

// Script stacks can resume on a different worker. Never cache a TLS address
// across a yield or use thread-local identity to decide whether to yield.
__attribute__((noipa)) PvSehGuard* swapSehScope(PvSehGuard* next) {
    auto* previous = g_sehScope;
    g_sehScope = next;
    return previous;
}

bool yieldFiber(const pengvin_host_api_t* h, double ms) {
    if (!h || !h->fibers.wait) return false;
    auto* guard = swapSehScope(nullptr);
    // PengVIn resumes existing fibers even when tick reports no player. Keep
    // their stacks suspended here during a reload, including nested WAITs.
    bool resumed;
    do {
        resumed = h->fibers.wait(h->fibers.ctx, ms);
        ms = 0;
    } while (resumed && !g_gameplay_ready.load(std::memory_order_acquire) &&
             !g_shutting_down.load(std::memory_order_acquire));
    swapSehScope(guard);
    return resumed;
}

// ============================================================================
//  2D Overlay Command Queue (double-buffered across uiScriptMain -> on_overlay)
// ============================================================================
struct DrawCmd {
    enum Kind { Rect, Text, Image } kind = Rect;
    float       x = 0, y = 0, w = 0, h = 0;
    float       size = 0;   // fontSize (Text) or opacity (Image)
    uint8_t     r = 255, g = 255, b = 255, a = 255;
    int         align = 0;
    int         texId = -1;
    std::string text;
};

struct TextureEntry {
    std::string path;
    int         width  = 0;
    int         height = 0;
};

std::mutex                g_draw_mtx;
std::vector<DrawCmd>      g_back_cmds;
std::vector<DrawCmd>      g_front_cmds;
std::atomic<float>        g_overlay_w{1920.0f};
std::atomic<float>        g_overlay_h{1080.0f};
std::atomic<float>        g_base_text_h{18.0f};

std::mutex                g_tex_mtx;
std::vector<TextureEntry> g_textures;

// Lightweight PNG/JPEG header parser to compute aspect ratio when drawImage is called with h <= 0.
void probeImageSize(const std::string& path, int& outW, int& outH) {
    outW = 0;
    outH = 0;
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) return;
    uint8_t hdr[24] = {};
    f.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
    if (f.gcount() >= 24 && hdr[0] == 0x89 && hdr[1] == 'P' && hdr[2] == 'N' && hdr[3] == 'G') {
        outW = (int(hdr[16]) << 24) | (int(hdr[17]) << 16) | (int(hdr[18]) << 8) | int(hdr[19]);
        outH = (int(hdr[20]) << 24) | (int(hdr[21]) << 16) | (int(hdr[22]) << 8) | int(hdr[23]);
        return;
    }
    // JPEG SOF0/SOF2 probe
    if (f.gcount() >= 2 && hdr[0] == 0xFF && hdr[1] == 0xD8) {
        f.seekg(2);
        while (f.good()) {
            uint8_t b = 0;
            if (!f.read(reinterpret_cast<char*>(&b), 1)) break;
            if (b != 0xFF) continue;
            uint8_t marker = 0;
            do {
                if (!f.read(reinterpret_cast<char*>(&marker), 1)) return;
            } while (marker == 0xFF);
            if (marker == 0xD9 || marker == 0xDA) break;
            uint8_t lenBuf[2] = {};
            if (!f.read(reinterpret_cast<char*>(lenBuf), 2)) break;
            const uint16_t segLen = static_cast<uint16_t>((lenBuf[0] << 8) | lenBuf[1]);
            if (segLen < 2) break;
            if ((marker >= 0xC0 && marker <= 0xC3) || (marker >= 0xC5 && marker <= 0xC7) ||
                (marker >= 0xC9 && marker <= 0xCB) || (marker >= 0xCD && marker <= 0xCF)) {
                uint8_t sof[5] = {};
                if (f.read(reinterpret_cast<char*>(sof), 5)) {
                    outH = (int(sof[1]) << 8) | int(sof[2]);
                    outW = (int(sof[3]) << 8) | int(sof[4]);
                }
                return;
            }
            f.seekg(static_cast<std::streamoff>(segLen - 2), std::ios::cur);
        }
    }
}

void fiberTrampoline(uintptr_t rawFn) {
    reinterpret_cast<void (*)()>(rawFn)();
}

// ============================================================================
//  Input State (Keyboard, Mouse, Gamepad)
// ============================================================================
std::mutex                       g_kb_mtx;
std::vector<KeyboardHandler>     g_kb_handlers;
std::atomic<PvShouldBlockKeyFn>  g_kb_blocker{nullptr};
std::atomic<uint32_t>            g_kb_filter_block_mask{0};
std::atomic<uint32_t>            g_vh_block_mask{0};
std::atomic<bool>                g_key_down[256] = {};
std::atomic<bool>                g_consumed_down[256] = {};
std::atomic<bool>                g_caps_on{false};

std::atomic<int32_t>             g_raw_mouse_dx{0};
std::atomic<int32_t>             g_raw_mouse_dy{0};
std::atomic<uint64_t>            g_raw_mouse_last_ms{0};
std::atomic<int32_t>             g_mouse_wheel{0};
std::atomic<uint8_t>             g_mouse_buttons{0};

std::mutex                       g_pad_mtx;
pengvin_pad_t                    g_pads[4] = {};
bool                             g_pad_connected[4] = {};

void applyCombinedBlockMask() {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h || !h->input.block_title) return;
    const uint32_t vh = g_vh_block_mask.load(std::memory_order_relaxed);
    uint32_t pvMask   = g_kb_filter_block_mask.load(std::memory_order_relaxed);
    if (vh & VH_BLOCK_KEYBOARD) pvMask |= PENGVIN_BLOCK_KEYBOARD;
    if (vh & VH_BLOCK_PAD_NAV)  pvMask |= PENGVIN_BLOCK_PAD_NAV;
    h->input.block_title(h->input.ctx, pvMask);
}

// ============================================================================
//  Native Invoker State (thread-local per fiber)
// ============================================================================
constexpr size_t kMaxNativeArgs = 32;
thread_local uint64_t g_native_hash = 0;
thread_local uint64_t g_native_args[kMaxNativeArgs] = {};
thread_local size_t   g_native_argc = 0;
thread_local uint64_t g_native_res[8] = {};

// ============================================================================
//  Engine Memory & Win64 Spawn Helpers (for spawnPed / spawnVehicle / spawnObject)
// ============================================================================
bool hostReadable(uint64_t p, size_t n) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h || !h->memory.is_readable || p < 0x10000ull || p + n < p) return false;
    return h->memory.is_readable(static_cast<uintptr_t>(p), n);
}
bool hostRd(uint64_t p, void* out, size_t n) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h || !h->memory.read || p < 0x10000ull || p + n < p) return false;
    return h->memory.read(static_cast<uintptr_t>(p), static_cast<uint8_t*>(out), n);
}
uint64_t hostRd64(uint64_t p) { uint64_t v = 0; return hostRd(p, &v, 8) ? v : 0; }
uint32_t hostRd32(uint64_t p) { uint32_t v = 0; return hostRd(p, &v, 4) ? v : 0; }

bool hostCallWin64(uint64_t fn, const uint64_t* args, size_t argc, uint64_t* outRax = nullptr) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h || !h->memory.call_win64 || fn < 0x10000ull) return false;
    uint64_t rax = 0;
    uint32_t sig = 0;
    if (!h->memory.call_win64(static_cast<uintptr_t>(fn), args, argc, &rax, &sig)) return false;
    if (outRax) *outRax = rax;
    return true;
}

bool inTitleImage(uint64_t addr) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h || !h->title_base || !h->title_image_size) return false;
    const uint64_t base = static_cast<uint64_t>(h->title_base);
    return addr >= base && addr < base + static_cast<uint64_t>(h->title_image_size);
}

uint64_t activeScriptProgram() {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h || !h->memory.title_tls_block) return 0;
    const uint64_t blk = static_cast<uint64_t>(h->memory.title_tls_block());
    if (!blk) return 0;
    const uint64_t ctx = hostRd64(blk + 0x1478ull);
    if (!ctx) return 0;
    const uint64_t vt = hostRd64(ctx);
    if (!inTitleImage(vt)) return 0;
    const uint64_t f4 = hostRd64(vt + 0x20ull);
    if (!inTitleImage(f4)) return 0;
    uint64_t prog = 0;
    uint64_t args[1] = {ctx};
    if (!hostCallWin64(f4, args, 1, &prog) || !prog) return 0;
    const uint32_t count = hostRd32(prog + 0x144ull);
    const uint64_t tab   = hostRd64(prog + 0x148ull);
    if (!count || !hostReadable(tab, 24)) return 0;
    return prog;
}

uint32_t tokenFor(uint64_t typeHash) {
    const uint64_t prog = activeScriptProgram();
    if (!prog) return 0;
    static uint64_t cProg = 0, cHash = 0;
    static uint32_t cTok  = 0;
    if (prog == cProg && typeHash == cHash) return cTok;
    const uint64_t tab   = hostRd64(prog + 0x148ull);
    const uint32_t count = hostRd32(prog + 0x144ull);
    for (uint32_t i = 0; i < count && i < 64; ++i) {
        const uint64_t e = tab + i * 24ull;
        if (!hostReadable(e, 24)) break;
        const uint64_t mod  = hostRd64(e);
        const uint64_t recs = mod ? hostRd64(mod + 0x30ull) : 0;
        const uint32_t base = hostRd32(e + 0x10ull);
        const uint32_t end  = hostRd32(e + 0x14ull);
        if (!recs || end <= base || end - base > 200000) continue;
        for (uint32_t first = base; first < end; first += 1024) {
            const uint32_t n   = std::min<uint32_t>(1024, end - first);
            const uint64_t blk = recs + uint64_t(first - base) * 136ull;
            if (!hostReadable(blk, size_t(n) * 136ull)) break;
            for (uint32_t t = 0; t < n; ++t) {
                const uint64_t hval = hostRd64(blk + uint64_t(t) * 136ull + 0x10ull);
                if (hval == typeHash) {
                    cProg = prog;
                    cHash = typeHash;
                    cTok  = first + t;
                    return cTok;
                }
            }
        }
    }
    return 0;
}

uint64_t resolveStrong(uint32_t handle) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h || !h->memory.title_tls_block) return 0;
    const uint64_t blk  = static_cast<uint64_t>(h->memory.title_tls_block());
    const uint64_t heap = blk ? hostRd64(blk + 0x1470ull) : 0;
    if (!heap) return 0;
    const uint64_t slots  = hostRd64(heap + 0x1610ull);
    const uint32_t stride = hostRd32(heap + 0x161Cull);
    if (!slots || stride < 8 || stride > 0x1000) return 0;
    return hostRd64(slots + uint64_t((handle >> 4) & 0xFFFFFFu) * stride) & 0x00FFFFFFFFFFFFFFull;
}

bool engineCall2(uint64_t base, uint64_t rva, void* a, void* b) {
    uint64_t args[2] = {reinterpret_cast<uint64_t>(a), reinterpret_cast<uint64_t>(b)};
    return hostCallWin64(base + rva, args, 2);
}

BOOL finishSpawnTask(uint64_t base, uint64_t task, Entity* out) {
    if (out) *out = Entity{};
    uint64_t holder[4] = {};
    if (!hostReadable(task, 0x40) ||
        !engineCall2(base, kPinRva, holder, reinterpret_cast<void*>(task)) ||
        !static_cast<uint32_t>(holder[0])) {
        return FALSE;
    }
    const auto* h = g_host.load(std::memory_order_acquire);
    uint64_t q[8] = {};
    for (int frame = 0; frame < kMaxSpawnFrames; ++frame) {
        const uint64_t at = resolveStrong(static_cast<uint32_t>(holder[0]));
        if (at && hostRd(at, q, sizeof(q)) && ((q[2] >> 16) & 0xFF) == 5) {
            engineCall2(base, kUnpinRva, holder, nullptr);
            if (q[4]) return FALSE;
            if (!out) return TRUE;
            out->a = q[5];
            out->b = q[6];
            return out->valid() ? TRUE : FALSE;
        }
        if (!yieldFiber(h, 0.0)) {
            engineCall2(base, kUnpinRva, holder, nullptr);
            return FALSE;
        }
    }
    engineCall2(base, kUnpinRva, holder, nullptr);
    return FALSE;
}

// ============================================================================
//  PengVIn Host Callbacks
// ============================================================================
// player_ready only means the player pointer is non-null. Match PengVIn's
// world-load checks without looking up any entity while the world is changing.
bool gameplayReady(const pengvin_host_api_t* h) {
    constexpr uint64_t loadingScreen = 0x6F9A64F38E2B40A7ull;
    constexpr uint64_t loadingScene  = 0x3888A0D530BA20AFull;
    constexpr uint64_t playerSwitch  = 0xAD6886E212DF34E0ull;
    constexpr uint64_t cutscene      = 0x5729033625EDA6F2ull;
    constexpr uint64_t fadedIn       = 0x0430B50DC8065BD9ull;
    auto matches = [h](uint64_t hash, bool expected) {
        uint64_t result = 0;
        return h->natives.invoke(hash, nullptr, 0, &result, 1) && ((result & 0xff) != 0) == expected;
    };
    return matches(loadingScreen, false) && matches(loadingScene, false) &&
           matches(playerSwitch, false) && matches(cutscene, false) && matches(fadedIn, true);
}

void onTick(uintptr_t, uint32_t frame, double, bool playerReady) {
    if (g_shutting_down.load(std::memory_order_acquire)) return;
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h) return;

    const bool ready = playerReady && gameplayReady(h);
    if (ready != g_gameplay_ready.load(std::memory_order_relaxed)) {
        g_gameplay_ready.store(ready, std::memory_order_release);
        char line[96];
        std::snprintf(line, sizeof(line), "[OStimGTA] %s at frame %u",
                      ready ? "Gameplay ready" : "Suspending scripts for transition", frame);
        logLine(line);
    }
    if (!ready) return;
    applyCombinedBlockMask();

    if (!g_fibers_spawned.exchange(true, std::memory_order_acq_rel)) {
        installSehGuard(h);
        std::lock_guard<std::mutex> lk(g_scripts_mtx);
        for (auto& s : g_scripts) {
            s.handle = h->fibers.spawn(h->fibers.ctx, fiberTrampoline, reinterpret_cast<uintptr_t>(s.fn));
        }
    }
}

void onOverlay(uintptr_t, const pengvin_overlay_t* surface) {
    if (g_shutting_down.load(std::memory_order_acquire) || !surface ||
        !g_gameplay_ready.load(std::memory_order_acquire)) return;
    const float W = surface->width  > 1.0f ? surface->width  : 1920.0f;
    const float H = surface->height > 1.0f ? surface->height : 1080.0f;
    g_overlay_w.store(W, std::memory_order_relaxed);
    g_overlay_h.store(H, std::memory_order_relaxed);

    if (surface->measure) {
        float mw = 0.0f, mh = 0.0f;
        surface->measure(surface->ctx, PENGVIN_UTF8_LIT("Mg"), 1.0f, &mw, &mh);
        if (mh > 4.0f && mh < 120.0f) {
            g_base_text_h.store(mh, std::memory_order_relaxed);
        }
    }
    const float baseH = g_base_text_h.load(std::memory_order_relaxed);

    std::vector<DrawCmd> cmds;
    {
        std::lock_guard<std::mutex> lk(g_draw_mtx);
        cmds = g_front_cmds;
    }

    for (const auto& cmd : cmds) {
        const float r = cmd.r / 255.0f;
        const float g = cmd.g / 255.0f;
        const float b = cmd.b / 255.0f;
        const float a = cmd.a / 255.0f;
        if (cmd.kind == DrawCmd::Rect) {
            if (surface->rect && a > 0.0f) {
                surface->rect(surface->ctx, cmd.x * W, cmd.y * H, cmd.w * W, cmd.h * H, r, g, b, a, 0.0f);
            }
        } else if (cmd.kind == DrawCmd::Text) {
            if (surface->text && a > 0.0f && !cmd.text.empty()) {
                const float pxH   = std::max(8.0f, cmd.size * H);
                const float scale = std::clamp(pxH / baseH, 0.45f, 4.0f);
                surface->text(surface->ctx, cmd.x * W, cmd.y * H, strToUtf8(cmd.text),
                              scale, r, g, b, a, cmd.align);
            }
        } else if (cmd.kind == DrawCmd::Image) {
            if (surface->image && cmd.texId >= 0) {
                std::string path;
                int tw = 0, th = 0;
                {
                    std::lock_guard<std::mutex> lk(g_tex_mtx);
                    if (static_cast<size_t>(cmd.texId) < g_textures.size()) {
                        path = g_textures[static_cast<size_t>(cmd.texId)].path;
                        tw   = g_textures[static_cast<size_t>(cmd.texId)].width;
                        th   = g_textures[static_cast<size_t>(cmd.texId)].height;
                    }
                }
                if (!path.empty()) {
                    const float iw = cmd.w * W;
                    const float ih = (cmd.h > 0.0f)
                                         ? (cmd.h * H)
                                         : ((tw > 0 && th > 0) ? (iw * (static_cast<float>(th) / static_cast<float>(tw)))
                                                               : (iw * (9.0f / 16.0f)));
                    surface->image(surface->ctx, strToUtf8(path), cmd.x * W, cmd.y * H, iw, ih,
                                   1.0f, 1.0f, 1.0f, std::clamp(cmd.size, 0.0f, 1.0f));
                }
            }
        }
    }
}

bool onKeyEvent(uintptr_t, uint8_t vk, bool down, uint16_t repeats, uint8_t modifiers) {
    if (g_shutting_down.load(std::memory_order_acquire)) return false;

    // Still release keys pressed before a transition.
    if (!g_gameplay_ready.load(std::memory_order_acquire) &&
        (down || !g_key_down[vk].load(std::memory_order_relaxed))) return false;
    const bool wasDown = g_key_down[vk].exchange(down, std::memory_order_relaxed);
    if (vk == VK_CAPITAL && down && !wasDown) {
        g_caps_on.store(!g_caps_on.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }

    // Dispatch to registered ViceHook keyboard handlers (OStimGTA's onKey).
    std::vector<KeyboardHandler> handlers;
    {
        std::lock_guard<std::mutex> lk(g_kb_mtx);
        handlers = g_kb_handlers;
    }
    const BOOL isAlt   = (modifiers & PENGVIN_MOD_ALT) != 0 ? TRUE : FALSE;
    const BOOL isUpNow = down ? FALSE : TRUE;
    for (auto fn : handlers) {
        if (fn) {
            fn(static_cast<DWORD>(vk), static_cast<WORD>(repeats), 0, FALSE, isAlt,
               wasDown ? TRUE : FALSE, isUpNow);
        }
    }

    // Ask OStimGTA's kb_filter whether this key should be consumed (blocked from reaching the game).
    if (!down) {
        return g_consumed_down[vk].exchange(false, std::memory_order_acq_rel);
    }
    PvShouldBlockKeyFn blocker = g_kb_blocker.load(std::memory_order_acquire);
    const bool consume = blocker ? blocker(vk) : false;
    if (consume) {
        g_consumed_down[vk].store(true, std::memory_order_release);
    }
    return consume;
}

bool onMouseEvent(uintptr_t, uint8_t buttons, int32_t dx, int32_t dy, int32_t wheel) {
    if (g_shutting_down.load(std::memory_order_acquire)) return false;
    if (!g_gameplay_ready.load(std::memory_order_acquire)) return false;
    g_mouse_buttons.store(buttons, std::memory_order_relaxed);
    if (dx != 0 || dy != 0) {
        g_raw_mouse_dx.fetch_add(dx, std::memory_order_relaxed);
        g_raw_mouse_dy.fetch_add(dy, std::memory_order_relaxed);
        g_raw_mouse_last_ms.store(GetTickCount64(), std::memory_order_relaxed);
    }
    if (wheel != 0) {
        g_mouse_wheel.fetch_add(wheel * 120, std::memory_order_relaxed);
    }
    const uint32_t pv = g_kb_filter_block_mask.load(std::memory_order_relaxed);
    return (pv & PENGVIN_BLOCK_MOUSE) != 0;
}

uint32_t onGamepadEvent(uintptr_t, uint32_t slot, bool connected, pengvin_pad_t* pad) {
    if (g_shutting_down.load(std::memory_order_acquire) || !pad ||
        !g_gameplay_ready.load(std::memory_order_acquire)) return 0;
    if (slot < 4) {
        std::lock_guard<std::mutex> lk(g_pad_mtx);
        g_pad_connected[slot] = connected;
        g_pads[slot]          = connected ? *pad : pengvin_pad_t{};
    }
    const uint32_t pv = g_kb_filter_block_mask.load(std::memory_order_relaxed);
    if (pv & PENGVIN_BLOCK_ALL_PAD) return PENGVIN_PAD_ALL_BUTTONS;
    if (pv & PENGVIN_BLOCK_PAD_NAV) return PENGVIN_PAD_NAV_MASK;
    return 0;
}

void onShutdown(uintptr_t) {
    if (g_shutting_down.exchange(true, std::memory_order_acq_rel)) return;
    ostim_pengvin_detach(&g_mod_sentinel, true);

    const auto* h = g_host.load(std::memory_order_acquire);
    if (h && hasAbiV12(h) && h->fibers.cancel) {
        std::lock_guard<std::mutex> lk(g_scripts_mtx);
        for (auto& s : g_scripts) {
            if (s.handle != 0) {
                h->fibers.cancel(h->fibers.ctx, s.handle);
                s.handle = 0;
            }
        }
        g_scripts.clear();
    }
    g_host.store(nullptr, std::memory_order_release);
}

}  // namespace

// ============================================================================
//  PvSehGuard ctor / dtor
// ============================================================================
PvSehGuard::PvSehGuard() noexcept : previous(g_sehScope), armed(false) {
    g_sehScope = this;
}
PvSehGuard::~PvSehGuard() noexcept {
    armed = false;
    g_sehScope = previous;
}

// ============================================================================
//  Internal PengVIn Bridge Functions (pengvin_bridge.h)
// ============================================================================
extern "C" {

void pv_commit_ui_frame() {
    std::lock_guard<std::mutex> lk(g_draw_mtx);
    g_front_cmds.swap(g_back_cmds);
    g_back_cmds.clear();
}

const char* pv_get_mod_dir()   { return g_mod_dir.c_str(); }
const char* pv_get_data_dir()  { return g_data_dir.c_str(); }
const char* pv_get_title_dir() { return g_title_dir.c_str(); }
const char* pv_get_so_dir()    { return g_so_dir.c_str(); }

void pv_kb_set_blocker(PvShouldBlockKeyFn fn) {
    g_kb_blocker.store(fn, std::memory_order_release);
}

void pv_kb_set_block_mask(uint32_t pengvinBlockMask) {
    g_kb_filter_block_mask.store(pengvinBlockMask, std::memory_order_relaxed);
    applyCombinedBlockMask();
}

void pv_kb_set_want_text(bool want) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (h && hasAbiV12(h) && h->input_ext.set_want_text) {
        h->input_ext.set_want_text(h->input_ext.ctx, want);
    }
}

void pv_kb_consume_raw_mouse(int32_t* outDx, int32_t* outDy, uint64_t* outLastMoveMs) {
    if (outDx) *outDx = g_raw_mouse_dx.exchange(0, std::memory_order_relaxed);
    if (outDy) *outDy = g_raw_mouse_dy.exchange(0, std::memory_order_relaxed);
    if (outLastMoveMs) *outLastMoveMs = g_raw_mouse_last_ms.load(std::memory_order_relaxed);
}

int32_t pv_kb_consume_wheel_delta() {
    return g_mouse_wheel.exchange(0, std::memory_order_relaxed);
}

bool pv_is_key_down(uint8_t vk) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (h && h->input.window_focused && !h->input.window_focused()) return false;
    if (vk == VK_LBUTTON) return (g_mouse_buttons.load(std::memory_order_relaxed) & 1u) != 0;
    if (vk == VK_RBUTTON) return (g_mouse_buttons.load(std::memory_order_relaxed) & 2u) != 0;
    if (vk == VK_MBUTTON) return (g_mouse_buttons.load(std::memory_order_relaxed) & 4u) != 0;
    if (h && h->input.is_key_down) {
        if (vk == VK_SHIFT)   return h->input.is_key_down(VK_LSHIFT) || h->input.is_key_down(VK_RSHIFT) || h->input.is_key_down(VK_SHIFT);
        if (vk == VK_CONTROL) return h->input.is_key_down(VK_LCONTROL) || h->input.is_key_down(VK_RCONTROL) || h->input.is_key_down(VK_CONTROL);
        if (vk == VK_MENU)    return h->input.is_key_down(VK_LMENU) || h->input.is_key_down(VK_RMENU) || h->input.is_key_down(VK_MENU);
        return h->input.is_key_down(vk);
    }
    return g_key_down[vk].load(std::memory_order_relaxed);
}

bool pv_is_capslock_on() {
    return g_caps_on.load(std::memory_order_relaxed);
}

void pv_get_screen_size(int* outW, int* outH) {
    if (outW) *outW = static_cast<int>(g_overlay_w.load(std::memory_order_relaxed));
    if (outH) *outH = static_cast<int>(g_overlay_h.load(std::memory_order_relaxed));
}

bool pv_get_cursor_pos(int* outX, int* outY) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h || !h->input.pointer_pos) return false;
    float x = 0.0f, y = 0.0f;
    if (!h->input.pointer_pos(&x, &y)) return false;
    if (outX) *outX = static_cast<int>(x);
    if (outY) *outY = static_cast<int>(y);
    return true;
}

uint64_t pv_detour_install(uintptr_t target,
                           const uint8_t* expected,
                           size_t expectedLen,
                           uintptr_t detourFn,
                           uintptr_t* outOriginal) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h || !target || !detourFn) return 0;

    // Prefer ABI v1.6 detour chains (supports multiple hooks on the same RVA, e.g. 0x04EDDD90).
    if (hasAbiV16Detours(h) && h->detours.install) {
        pengvin_detour_desc_t desc{};
        desc.size         = sizeof(pengvin_detour_desc_t);
        desc.flags        = 0;
        desc.target       = target;
        desc.expected     = expected;
        desc.expected_len = expectedLen;
        desc.detour       = detourFn;
        desc.out_original = outOriginal;
        uint64_t handle   = 0;
        const uint32_t rc = h->detours.install(h->detours.ctx, &desc, &handle);
        if (rc == PENGVIN_HOOK_OK && handle != 0) {
            return handle;
        }
        // If expected bytes already changed (e.g. chained), retry without expected check.
        if (rc == PENGVIN_HOOK_BYTES_DIFFER && expected != nullptr) {
            desc.expected     = nullptr;
            desc.expected_len = 0;
            if (h->detours.install(h->detours.ctx, &desc, &handle) == PENGVIN_HOOK_OK && handle != 0) {
                return handle;
            }
        }
    }

    // Fallback: ABI v1.2 single-owner install_detour
    if (h->hooks.install_detour) {
        uintptr_t tramp = 0;
        if (h->hooks.install_detour(h->hooks.ctx, target, expected, expectedLen, detourFn, &tramp)) {
            if (outOriginal) *outOriginal = tramp;
            return static_cast<uint64_t>(target);
        }
    }
    return 0;
}

bool pv_detour_remove(uint64_t handle, uintptr_t target) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h || !handle) return false;
    if (hasAbiV16Detours(h) && h->detours.remove && handle != static_cast<uint64_t>(target)) {
        return h->detours.remove(h->detours.ctx, handle) == PENGVIN_HOOK_OK;
    }
    if (h->hooks.remove_detour && target) {
        return h->hooks.remove_detour(h->hooks.ctx, target);
    }
    return false;
}

bool pv_detour_set_enabled(uint64_t handle, uintptr_t target, bool enabled) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h || !handle) return false;
    if (hasAbiV16Detours(h) && h->detours.set_enabled && handle != static_cast<uint64_t>(target)) {
        return h->detours.set_enabled(h->detours.ctx, handle, enabled) == PENGVIN_HOOK_OK;
    }
    if (hasAbiV16Detours(h) && h->detours.set_target_enabled && target) {
        return h->detours.set_target_enabled(h->detours.ctx, target, enabled) == PENGVIN_HOOK_OK;
    }
    return false;
}

bool pv_mem_read(uintptr_t addr, void* out, size_t len) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h || !h->memory.read || !out || len == 0 || addr < 0x10000u) return false;
    return h->memory.read(addr, static_cast<uint8_t*>(out), len);
}

bool pv_mem_is_readable(uintptr_t addr, size_t len) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h || !h->memory.is_readable || len == 0 || addr < 0x10000u) return false;
    return h->memory.is_readable(addr, len);
}

bool pv_mem_query_region(uintptr_t addr,
                         uintptr_t* outBase,
                         uintptr_t* outAllocBase,
                         uint64_t* outRegionSize,
                         uint32_t* outState,
                         uint32_t* outProtect,
                         uint32_t* outAllocProtect,
                         uint32_t* outType) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (h && hasAbiV16Regions(h) && h->regions.query) {
        pengvin_memory_region_t reg{};
        reg.size = sizeof(pengvin_memory_region_t);
        if (h->regions.query(h->regions.ctx, addr, &reg)) {
            if (outBase)         *outBase         = reg.base;
            if (outAllocBase)    *outAllocBase    = reg.allocation_base;
            if (outRegionSize)   *outRegionSize   = reg.region_size;
            if (outState)        *outState        = reg.state;
            if (outProtect)      *outProtect      = reg.protect;
            if (outAllocProtect) *outAllocProtect = reg.allocation_protect;
            if (outType)         *outType         = reg.kind;
            return true;
        }
    }
    return false;
}

void pv_audio_set_listener(float x, float y, float z, float yawRad) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (h && h->audio.spatial_set_listener) {
        h->audio.spatial_set_listener(h->audio.ctx, x, y, z, yawRad);
    }
}

uint32_t pv_audio_play_spatial(const float* samples,
                               size_t sampleCount,
                               uint32_t sampleRate,
                               uint16_t channels,
                               float x,
                               float y,
                               float z,
                               float nearDist,
                               float farDist,
                               float volume) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h || !h->audio.spatial_play_at || !samples || sampleCount == 0) return 0;
    return h->audio.spatial_play_at(h->audio.ctx, samples, sampleCount, sampleRate, channels,
                                    x, y, z, nearDist, farDist, volume);
}

bool pv_audio_stop_voice(uint32_t voiceId) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h || !h->audio.spatial_stop_voice || voiceId == 0) return false;
    return h->audio.spatial_stop_voice(h->audio.ctx, voiceId);
}

bool pv_audio_is_playing(uint32_t voiceId) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h || !h->audio.spatial_is_playing || voiceId == 0) return false;
    return h->audio.spatial_is_playing(h->audio.ctx, voiceId);
}

}  // extern "C"

// ============================================================================
//  Win32 Compat Functions (declared in pengvin/compat/windows.h)
// ============================================================================
HMODULE GetModuleHandleW(LPCWSTR name) {
    if (!name || !*name) return &g_title_sentinel;
    if (_wcsicmp(name, L"ViceHook.dll") == 0 || _wcsicmp(name, L"ViceHook") == 0) return &g_vh_sentinel;
    return nullptr;
}
HMODULE GetModuleHandleA(LPCSTR name) {
    if (!name || !*name) return &g_title_sentinel;
    if (_stricmp(name, "ViceHook.dll") == 0 || _stricmp(name, "ViceHook") == 0) return &g_vh_sentinel;
    return nullptr;
}

DWORD GetModuleFileNameA(HMODULE hMod, LPSTR buf, DWORD cap) {
    if (!buf || cap == 0) return 0;
    std::string out;
    if (hMod == nullptr || hMod == &g_title_sentinel) {
        out = g_title_dir.empty() ? std::string("./GTA6.exe") : (g_title_dir + "/GTA6.exe");
    } else {
        out = g_mod_dir.empty() ? std::string("./libostimgta.so") : (g_mod_dir + "/libostimgta.so");
    }
    const size_t n = std::min(out.size(), static_cast<size_t>(cap - 1));
    std::memcpy(buf, out.data(), n);
    buf[n] = '\0';
    return static_cast<DWORD>(n);
}

DWORD GetModuleFileNameW(HMODULE hMod, LPWSTR buf, DWORD cap) {
    if (!buf || cap == 0) return 0;
    char tmp[MAX_PATH] = {};
    if (GetModuleFileNameA(hMod, tmp, sizeof(tmp)) == 0) return 0;
    const int n = MultiByteToWideChar(CP_UTF8, 0, tmp, -1, buf, static_cast<int>(cap));
    return n > 0 ? static_cast<DWORD>(n - 1) : 0;
}

FARPROC GetProcAddress(HMODULE hMod, LPCSTR name) {
    if (hMod == &g_vh_sentinel && name) {
        if (std::strcmp(name, "getPadState") == 0)         return reinterpret_cast<FARPROC>(&getPadState);
        if (std::strcmp(name, "gameInView") == 0)          return reinterpret_cast<FARPROC>(&gameInView);
        if (std::strcmp(name, "getHookKey") == 0)          return reinterpret_cast<FARPROC>(&getHookKey);
        if (std::strcmp(name, "setHookKey") == 0)          return reinterpret_cast<FARPROC>(&setHookKey);
        if (std::strcmp(name, "requestPluginReload") == 0) return reinterpret_cast<FARPROC>(&requestPluginReload);
    }
    return nullptr;
}
HMODULE LoadLibraryW(LPCWSTR)           { return nullptr; }

SHORT GetAsyncKeyState(int vk) {
    if (vk <= 0 || vk >= 256) return 0;
    return pv_is_key_down(static_cast<uint8_t>(vk)) ? static_cast<SHORT>(0x8000) : 0;
}
SHORT GetKeyState(int vk) {
    if (vk == VK_CAPITAL) {
        return pv_is_capslock_on() ? 1 : 0;
    }
    return GetAsyncKeyState(vk);
}
BOOL GetCursorPos(POINT* pt) {
    if (!pt) return FALSE;
    int x = 0, y = 0;
    if (!pv_get_cursor_pos(&x, &y)) return FALSE;
    pt->x = x;
    pt->y = y;
    return TRUE;
}
HWND GetForegroundWindow() {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (h && h->input.window_focused && !h->input.window_focused()) return nullptr;
    return reinterpret_cast<HWND>(static_cast<uintptr_t>(1));
}
DWORD GetWindowThreadProcessId(HWND hwnd, DWORD* outPid) {
    if (outPid) *outPid = hwnd ? GetCurrentProcessId() : 0;
    return hwnd ? GetCurrentThreadId() : 0;
}
int GetSystemMetrics(int index) {
    int w = 1920, h = 1080;
    pv_get_screen_size(&w, &h);
    if (index == SM_CXSCREEN) return w > 0 ? w : 1920;
    if (index == SM_CYSCREEN) return h > 0 ? h : 1080;
    return 0;
}
LANGID GetUserDefaultUILanguage() {
    const char* env = std::getenv("LC_ALL");
    if (!env || !*env) env = std::getenv("LANG");
    if (!env || !*env) return LANG_ENGLISH;
    if (_strnicmp(env, "ru", 2) == 0) return LANG_RUSSIAN;
    if (_strnicmp(env, "fr", 2) == 0) return LANG_FRENCH;
    if (_strnicmp(env, "de", 2) == 0) return LANG_GERMAN;
    if (_strnicmp(env, "it", 2) == 0) return LANG_ITALIAN;
    if (_strnicmp(env, "es", 2) == 0) return LANG_SPANISH;
    if (_strnicmp(env, "pt", 2) == 0) return LANG_PORTUGUESE;
    if (_strnicmp(env, "pl", 2) == 0) return LANG_POLISH;
    if (_strnicmp(env, "ko", 2) == 0) return LANG_KOREAN;
    if (_strnicmp(env, "ja", 2) == 0) return LANG_JAPANESE;
    if (_strnicmp(env, "zh_TW", 5) == 0 || _strnicmp(env, "zh_HK", 5) == 0 || _strnicmp(env, "zh_MO", 5) == 0) {
        return static_cast<LANGID>(LANG_CHINESE | (SUBLANG_CHINESE_TRADITIONAL << 10));
    }
    if (_strnicmp(env, "zh", 2) == 0) return LANG_CHINESE;
    return LANG_ENGLISH;
}

size_t VirtualQuery(LPCVOID addr, MEMORY_BASIC_INFORMATION* out, size_t len) {
    if (!out || len < sizeof(MEMORY_BASIC_INFORMATION)) return 0;
    std::memset(out, 0, sizeof(*out));
    const uintptr_t p = reinterpret_cast<uintptr_t>(addr);

    uintptr_t base = 0, allocBase = 0;
    uint64_t  regSize = 0;
    uint32_t  state = 0, protect = 0, allocProt = 0, kind = 0;
    if (pv_mem_query_region(p, &base, &allocBase, &regSize, &state, &protect, &allocProt, &kind)) {
        out->BaseAddress       = reinterpret_cast<LPVOID>(base);
        out->AllocationBase    = reinterpret_cast<LPVOID>(allocBase);
        out->RegionSize        = static_cast<size_t>(regSize);
        out->State             = state;
        out->Protect           = protect;
        out->AllocationProtect = allocProt;
        out->Type              = kind;
        return sizeof(MEMORY_BASIC_INFORMATION);
    }

    // Fallback: parse /proc/self/maps (works even on older ABI v1.2 hosts and unit tests)
    std::ifstream maps("/proc/self/maps");
    std::string line;
    while (std::getline(maps, line)) {
        unsigned long long lo = 0, hi = 0;
        char perms[8] = {};
        if (std::sscanf(line.c_str(), "%llx-%llx %4s", &lo, &hi, perms) != 3) continue;
        if (p < lo) {
            out->BaseAddress = reinterpret_cast<LPVOID>(p & ~uintptr_t(0xFFF));
            out->RegionSize  = static_cast<size_t>(lo - (p & ~uintptr_t(0xFFF)));
            out->State       = MEM_FREE;
            out->Protect     = PAGE_NOACCESS;
            return sizeof(MEMORY_BASIC_INFORMATION);
        }
        if (p >= lo && p < hi) {
            const bool r = perms[0] == 'r';
            const bool w = perms[1] == 'w';
            const bool x = perms[2] == 'x';
            DWORD prot = PAGE_NOACCESS;
            if (x && w)      prot = PAGE_EXECUTE_READWRITE;
            else if (x && r) prot = PAGE_EXECUTE_READ;
            else if (x)      prot = PAGE_EXECUTE;
            else if (w)      prot = PAGE_READWRITE;
            else if (r)      prot = PAGE_READONLY;
            out->BaseAddress       = reinterpret_cast<LPVOID>(static_cast<uintptr_t>(lo));
            out->AllocationBase    = out->BaseAddress;
            out->RegionSize        = static_cast<size_t>(hi - lo);
            out->State             = MEM_COMMIT;
            out->Protect           = prot;
            out->AllocationProtect = prot;
            out->Type              = MEM_PRIVATE;
            return sizeof(MEMORY_BASIC_INFORMATION);
        }
    }
    return 0;
}

BOOL VirtualProtect(LPVOID addr, size_t len, DWORD newProt, DWORD* oldProt) {
    if (!addr || len == 0) return FALSE;
    const size_t ps = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    const uintptr_t p = reinterpret_cast<uintptr_t>(addr);
    const uintptr_t aligned = p & ~(ps - 1);
    const size_t    span    = ((p + len - aligned) + ps - 1) & ~(ps - 1);
    int prot = PROT_NONE;
    if (newProt == PAGE_READONLY) prot = PROT_READ;
    else if (newProt == PAGE_READWRITE || newProt == PAGE_WRITECOPY) prot = PROT_READ | PROT_WRITE;
    else if (newProt == PAGE_EXECUTE) prot = PROT_EXEC;
    else if (newProt == PAGE_EXECUTE_READ) prot = PROT_READ | PROT_EXEC;
    else if (newProt == PAGE_EXECUTE_READWRITE || newProt == PAGE_EXECUTE_WRITECOPY) prot = PROT_READ | PROT_WRITE | PROT_EXEC;
    if (oldProt) *oldProt = PAGE_EXECUTE_READWRITE;
    return mprotect(reinterpret_cast<void*>(aligned), span, prot) == 0 ? TRUE : FALSE;
}

// ============================================================================
//  ViceHook SDK C API Implementation (sdk/main.h)
// ============================================================================
VH_API void scriptRegister(HMODULE, void (*scriptMain)()) {
    if (!scriptMain) return;
    std::lock_guard<std::mutex> lk(g_scripts_mtx);
    for (const auto& s : g_scripts) {
        if (s.fn == scriptMain) return;
    }
    g_scripts.push_back(ScriptEntry{scriptMain, 0});
    // If fibers were already started, spawn immediately
    if (g_fibers_spawned.load(std::memory_order_acquire)) {
        const auto* h = g_host.load(std::memory_order_acquire);
        if (h && hasAbiV12(h) && h->fibers.spawn) {
            g_scripts.back().handle =
                h->fibers.spawn(h->fibers.ctx, fiberTrampoline, reinterpret_cast<uintptr_t>(scriptMain));
        }
    }
}

VH_API void scriptUnregister(HMODULE) {
    const auto* h = g_host.load(std::memory_order_acquire);
    std::lock_guard<std::mutex> lk(g_scripts_mtx);
    if (h && hasAbiV12(h) && h->fibers.cancel) {
        for (auto& s : g_scripts) {
            if (s.handle != 0) {
                h->fibers.cancel(h->fibers.ctx, s.handle);
                s.handle = 0;
            }
        }
    }
    g_scripts.clear();
}

VH_API void scriptWait(DWORD ms) {
    yieldFiber(g_host.load(std::memory_order_acquire), static_cast<double>(ms));
}

VH_API void nativeInit(uint64_t hash) {
    g_native_hash = hash;
    g_native_argc = 0;
    std::memset(g_native_res, 0, sizeof(g_native_res));
}

VH_API void nativePush64(uint64_t val) {
    if (g_native_argc < kMaxNativeArgs) {
        g_native_args[g_native_argc++] = val;
    }
}

VH_API uint64_t* nativeCall() {
    std::memset(g_native_res, 0, sizeof(g_native_res));
    const auto* h = g_host.load(std::memory_order_acquire);
    if (h && h->natives.invoke && g_native_hash != 0) {
        h->natives.invoke(g_native_hash, g_native_args, g_native_argc, g_native_res, 8);
    }
    return g_native_res;
}

VH_API BOOL nativeExists(uint64_t hash) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!h || !h->natives.exists) return FALSE;
    return h->natives.exists(hash) ? TRUE : FALSE;
}

VH_API void keyboardHandlerRegister(KeyboardHandler handler) {
    if (!handler) return;
    std::lock_guard<std::mutex> lk(g_kb_mtx);
    if (std::find(g_kb_handlers.begin(), g_kb_handlers.end(), handler) == g_kb_handlers.end()) {
        g_kb_handlers.push_back(handler);
    }
}

VH_API void keyboardHandlerUnregister(KeyboardHandler handler) {
    std::lock_guard<std::mutex> lk(g_kb_mtx);
    g_kb_handlers.erase(std::remove(g_kb_handlers.begin(), g_kb_handlers.end(), handler), g_kb_handlers.end());
}

VH_API void blockGameInput(uint32_t mask) {
    g_vh_block_mask.store(mask, std::memory_order_relaxed);
    applyCombinedBlockMask();
}

VH_API BOOL getPadState(VhPad* out) {
    if (!out) return FALSE;
    std::memset(out, 0, sizeof(*out));

    bool anyConnected = false;
    uint32_t mergedBtns = 0;
    float maxLT = 0.0f, maxRT = 0.0f;
    float bestLX = 0.0f, bestLY = 0.0f, bestRX = 0.0f, bestRY = 0.0f;

    const auto* h = g_host.load(std::memory_order_acquire);
    for (uint32_t slot = 0; slot < 4; ++slot) {
        pengvin_pad_t pad{};
        bool connected = false;
        if (h && h->input.pad_state && h->input.pad_state(slot, &pad)) {
            connected = true;
        } else {
            std::lock_guard<std::mutex> lk(g_pad_mtx);
            connected = g_pad_connected[slot];
            pad       = g_pads[slot];
        }
        if (!connected) continue;
        anyConnected = true;
        mergedBtns |= pad.buttons;
        maxLT = std::max(maxLT, pad.left_trigger);
        maxRT = std::max(maxRT, pad.right_trigger);
        if (std::fabs(pad.left_x) > std::fabs(bestLX))  bestLX = pad.left_x;
        if (std::fabs(pad.left_y) > std::fabs(bestLY))  bestLY = pad.left_y;
        if (std::fabs(pad.right_x) > std::fabs(bestRX)) bestRX = pad.right_x;
        if (std::fabs(pad.right_y) > std::fabs(bestRY)) bestRY = pad.right_y;
    }
    if (!anyConnected) return FALSE;

    WORD btns = 0;
    if (mergedBtns & PENGVIN_PAD_DPAD_UP)        btns |= XINPUT_GAMEPAD_DPAD_UP;
    if (mergedBtns & PENGVIN_PAD_DPAD_DOWN)      btns |= XINPUT_GAMEPAD_DPAD_DOWN;
    if (mergedBtns & PENGVIN_PAD_DPAD_LEFT)      btns |= XINPUT_GAMEPAD_DPAD_LEFT;
    if (mergedBtns & PENGVIN_PAD_DPAD_RIGHT)     btns |= XINPUT_GAMEPAD_DPAD_RIGHT;
    if (mergedBtns & PENGVIN_PAD_MENU)           btns |= XINPUT_GAMEPAD_START;
    if (mergedBtns & PENGVIN_PAD_VIEW)           btns |= XINPUT_GAMEPAD_BACK;
    if (mergedBtns & PENGVIN_PAD_LEFT_THUMB)     btns |= XINPUT_GAMEPAD_LEFT_THUMB;
    if (mergedBtns & PENGVIN_PAD_RIGHT_THUMB)    btns |= XINPUT_GAMEPAD_RIGHT_THUMB;
    if (mergedBtns & PENGVIN_PAD_LEFT_SHOULDER)  btns |= XINPUT_GAMEPAD_LEFT_SHOULDER;
    if (mergedBtns & PENGVIN_PAD_RIGHT_SHOULDER) btns |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
    if (mergedBtns & PENGVIN_PAD_A)              btns |= XINPUT_GAMEPAD_A;
    if (mergedBtns & PENGVIN_PAD_B)              btns |= XINPUT_GAMEPAD_B;
    if (mergedBtns & PENGVIN_PAD_X)              btns |= XINPUT_GAMEPAD_X;
    if (mergedBtns & PENGVIN_PAD_Y)              btns |= XINPUT_GAMEPAD_Y;

    auto toTrig = [](float v) -> BYTE {
        return static_cast<BYTE>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
    };
    auto toAxis = [](float v) -> SHORT {
        return static_cast<SHORT>(std::clamp(v, -1.0f, 1.0f) * 32767.0f);
    };

    out->buttons      = btns;
    out->leftTrigger  = toTrig(maxLT);
    out->rightTrigger = toTrig(maxRT);
    out->thumbLX      = toAxis(bestLX);
    out->thumbLY      = toAxis(bestLY);
    out->thumbRX      = toAxis(bestRX);
    out->thumbRY      = toAxis(bestRY);
    return TRUE;
}

VH_API BOOL gameInView() {
    const auto* h = g_host.load(std::memory_order_acquire);
    return (h && h->input.window_focused && h->input.window_focused()) ? TRUE : FALSE;
}

VH_API int  getHookKey(int) { return 0; }
VH_API BOOL setHookKey(int, int) { return FALSE; }
VH_API void requestPluginReload() {}

VH_API void drawRect(float x, float y, float w, float h, uint32_t rgba) {
    const uint8_t a = static_cast<uint8_t>(rgba & 0xFFu);
    if (a == 0) return;
    std::lock_guard<std::mutex> lk(g_draw_mtx);
    DrawCmd c{};
    c.kind = DrawCmd::Rect;
    c.x = x; c.y = y; c.w = w; c.h = h;
    c.r = static_cast<uint8_t>((rgba >> 24) & 0xFFu);
    c.g = static_cast<uint8_t>((rgba >> 16) & 0xFFu);
    c.b = static_cast<uint8_t>((rgba >> 8)  & 0xFFu);
    c.a = a;
    g_back_cmds.push_back(std::move(c));
}

VH_API void drawText(const char* text, float x, float y, float size, uint32_t rgba, int align) {
    if (!text || !*text) return;
    const uint8_t a = static_cast<uint8_t>(rgba & 0xFFu);
    if (a == 0) return;
    std::lock_guard<std::mutex> lk(g_draw_mtx);
    DrawCmd c{};
    c.kind  = DrawCmd::Text;
    c.x = x; c.y = y; c.size = size;
    c.r = static_cast<uint8_t>((rgba >> 24) & 0xFFu);
    c.g = static_cast<uint8_t>((rgba >> 16) & 0xFFu);
    c.b = static_cast<uint8_t>((rgba >> 8)  & 0xFFu);
    c.a = a;
    c.align = align;
    c.text  = text;
    g_back_cmds.push_back(std::move(c));
}

VH_API int createTexture(const char* utf8Path) {
    if (!utf8Path || !*utf8Path) return -1;
    std::string norm = ostim::pv::normPath(utf8Path);
    std::error_code ec;
    fs::path p(norm);
    if (!p.is_absolute()) {
        if (!g_mod_dir.empty() && fs::is_regular_file(fs::path(g_mod_dir) / p, ec)) {
            norm = (fs::path(g_mod_dir) / p).string();
        } else if (!g_data_dir.empty() && fs::is_regular_file(fs::path(g_data_dir) / p, ec)) {
            norm = (fs::path(g_data_dir) / p).string();
        }
    }
    if (!fs::is_regular_file(norm, ec)) return -1;

    std::lock_guard<std::mutex> lk(g_tex_mtx);
    for (size_t i = 0; i < g_textures.size(); ++i) {
        if (g_textures[i].path == norm) return static_cast<int>(i);
    }
    int w = 0, h = 0;
    probeImageSize(norm, w, h);
    g_textures.push_back(TextureEntry{std::move(norm), w, h});
    return static_cast<int>(g_textures.size() - 1);
}

VH_API void drawImage(int id, float x, float y, float w, float h, float opacity) {
    if (id < 0) return;
    std::lock_guard<std::mutex> lk(g_draw_mtx);
    DrawCmd c{};
    c.kind  = DrawCmd::Image;
    c.texId = id;
    c.x = x; c.y = y; c.w = w; c.h = h;
    c.size  = opacity;
    g_back_cmds.push_back(std::move(c));
}

VH_API void showNotification(const char* text) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (h && h->toast && text && *text) {
        h->toast(h->ctx, strToUtf8(text), 4000u);
    }
}

VH_API BOOL spawnObject(uint64_t modelKey, Vector3 pos, Object* out) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!out || !h || !h->title_base || !h->natives.on_script_thread || !h->natives.on_script_thread()) {
        return FALSE;
    }
    const uint32_t token = tokenFor(kObjectTask);
    if (!token) return FALSE;
    uint64_t cells[11] = {modelKey, 0, 0, 0, 0, 0, 0, 0, 0, 0, token};
    std::memcpy(&cells[1], &pos, 12);
    nativeInit(kCreateObject);
    for (uint64_t c : cells) nativePush64(c);
    return finishSpawnTask(static_cast<uint64_t>(h->title_base), nativeCall()[0], out);
}

VH_API BOOL spawnPed(uint64_t modelKey, Vector3 pos, float heading, Ped* out) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!out || !h || !h->title_base || !h->natives.on_script_thread || !h->natives.on_script_thread()) {
        return FALSE;
    }
    const uint32_t token = tokenFor(kPedTask);
    if (!token) return FALSE;
    uint64_t cells[14] = {
        modelKey, 0, 0, 0, 1, 0, 1, 0, 0,
        static_cast<uint32_t>(-15793149), 1, 0, 0, token
    };
    std::memcpy(&cells[1], &pos, 16);
    std::memcpy(&cells[3], &heading, 4);
    nativeInit(kCreatePed);
    for (uint64_t c : cells) nativePush64(c);
    if (!finishSpawnTask(static_cast<uint64_t>(h->title_base), nativeCall()[0], out)) {
        return FALSE;
    }
    nativeInit(kSetEntityVisible);
    nativePush64(out->a);
    nativePush64(out->b);
    nativePush64(1);
    nativeCall();
    return TRUE;
}

VH_API BOOL spawnVehicle(uint64_t modelKey, Vector3 pos, float heading, Vehicle* out) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (!out || !h || !h->title_base || !h->natives.on_script_thread || !h->natives.on_script_thread()) {
        return FALSE;
    }
    const uint32_t token = tokenFor(kVehicleTask);
    if (!token) return FALSE;
    uint64_t cells[14] = {modelKey, 0, 0, 0xFFFFFFFF00000000ull};
    std::memcpy(&cells[4], &pos, 12);
    std::memcpy(&cells[6], &heading, 4);
    cells[7]  = 0x10100;
    cells[10] = 0xBF80000000000000ull;
    cells[13] = token;
    nativeInit(kCreateVehicle);
    for (uint64_t c : cells) nativePush64(c);
    return finishSpawnTask(static_cast<uint64_t>(h->title_base), nativeCall()[0], out);
}

VH_API uint32_t getGameVersion() {
    const auto* h = g_host.load(std::memory_order_acquire);
    return (h && h->title_timestamp) ? h->title_timestamp : kBuild1021;
}

VH_API uint32_t getHookVersion() { return kHookVersion; }

VH_API void logLine(const char* text) {
    const auto* h = g_host.load(std::memory_order_acquire);
    if (h && h->log && text) {
        h->log(h->ctx, PENGVIN_LOG_INFO, strToUtf8(text));
    }
}

VH_API void* getGameBase() {
    const auto* h = g_host.load(std::memory_order_acquire);
    return h ? reinterpret_cast<void*>(h->title_base) : nullptr;
}

// ============================================================================
//  PengVIn Native Mod Entrypoint (ABI v1.2–v1.6)
// ============================================================================
extern "C" __attribute__((visibility("default"))) bool pengvin_mod_entry(
    const pengvin_host_api_t* host,
    pengvin_mod_callbacks_t* callbacks) {
    if (!host || !callbacks) return false;
    if (host->abi_version != PENGVIN_MOD_ABI_VERSION) return false;
    if (!hasAbiV12(host) || !host->natives.invoke || !host->fibers.spawn || !host->fibers.wait) return false;

    g_gameplay_ready.store(false, std::memory_order_release);
    g_shutting_down.store(false, std::memory_order_release);
    g_fibers_spawned.store(false, std::memory_order_release);
    g_host.store(host, std::memory_order_release);

    g_mod_dir   = utf8ToStr(host->mod_dir);
    g_data_dir  = utf8ToStr(host->data_dir);
    g_title_dir = hasAbiV16TitleDir(host) ? utf8ToStr(host->title_dir) : std::string();
    g_so_dir.clear();
    Dl_info selfInfo{};
    if (dladdr(reinterpret_cast<void*>(&pengvin_mod_entry), &selfInfo) &&
        selfInfo.dli_fname && *selfInfo.dli_fname) {
        std::error_code ec;
        fs::path soPath = fs::weakly_canonical(fs::path(selfInfo.dli_fname), ec);
        if (ec) soPath = fs::path(selfInfo.dli_fname);
        g_so_dir = soPath.parent_path().string();
    }
    if (g_mod_dir.empty()) g_mod_dir = !g_so_dir.empty() ? g_so_dir : g_data_dir;

    // Enable PengVIn's gamepad-to-VK_GAMEPAD_* edge delivery (matches ViceHook's KeyboardHandler).
    if (host->input_ext.set_pad_keys) {
        host->input_ext.set_pad_keys(host->input_ext.ctx, true);
    }

    // Register OStimGTA's fibers (scriptMain, uiScriptMain) and keyboard handler (onKey).
    ostim_pengvin_attach(&g_mod_sentinel);

    callbacks->size       = sizeof(pengvin_mod_callbacks_t);
    callbacks->user       = 0;
    callbacks->tick       = onTick;
    callbacks->overlay    = onOverlay;
    callbacks->on_key     = onKeyEvent;
    callbacks->on_mouse   = onMouseEvent;
    callbacks->on_gamepad = onGamepadEvent;
    callbacks->shutdown   = onShutdown;

    logLine("[OStimGTA] PengVIn native Linux module loaded (ABI v1); waiting for gameplay");
    return true;
}
