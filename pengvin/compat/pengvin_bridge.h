// pengvin/compat/pengvin_bridge.h — Internal C++ bridge between PengVIn host ABI
// (pengvin_host.cpp) and OStimGTA's #ifdef OSTIM_PENGVIN platform adapters.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

extern "C" {

// ---- Mod lifecycle entry points exported inside the .so (implemented in OStimGTA.cpp) ----
void ostim_pengvin_attach(void* modHandle);
void ostim_pengvin_detach(void* modHandle, bool processTerminating);

// ---- Paths from PengVIn host ----
const char* pv_get_mod_dir();
const char* pv_get_data_dir();
const char* pv_get_title_dir();
const char* pv_get_so_dir();

// Publish only complete UI frames, including an empty frame when the menu closes.
void pv_commit_ui_frame();

// ---- Input / keyboard filter bridge ----
using PvShouldBlockKeyFn = bool (*)(uint8_t vk);
void pv_kb_set_blocker(PvShouldBlockKeyFn fn);
void pv_kb_set_block_mask(uint32_t pengvinBlockMask);
void pv_kb_set_want_text(bool want);
void pv_kb_consume_raw_mouse(int32_t* outDx, int32_t* outDy, uint64_t* outLastMoveMs);
int32_t pv_kb_consume_wheel_delta();
bool pv_is_key_down(uint8_t vk);
bool pv_is_capslock_on();
void pv_get_screen_size(int* outW, int* outH);
bool pv_get_cursor_pos(int* outX, int* outY);

// ---- Detour installation via PengVIn host->detours (v1.6 chains) / host->hooks (v1.2+) ----
// Installs a Win64 (__attribute__((ms_abi))) detour on `target`.
// Writes trampoline address to `*outOriginal` BEFORE activating the detour.
// Returns non-zero opaque handle on success, 0 on failure.
uint64_t pv_detour_install(uintptr_t target,
                           const uint8_t* expected,
                           size_t expectedLen,
                           uintptr_t detourFn,
                           uintptr_t* outOriginal);
bool pv_detour_remove(uint64_t handle, uintptr_t target);
bool pv_detour_set_enabled(uint64_t handle, uintptr_t target, bool enabled);

// ---- Guarded memory reads & VirtualQuery via PengVIn host ----
bool pv_mem_read(uintptr_t addr, void* out, size_t len);
bool pv_mem_is_readable(uintptr_t addr, size_t len);
bool pv_mem_query_region(uintptr_t addr,
                         uintptr_t* outBase,
                         uintptr_t* outAllocBase,
                         uint64_t* outRegionSize,
                         uint32_t* outState,
                         uint32_t* outProtect,
                         uint32_t* outAllocProtect,
                         uint32_t* outType);

// ---- Spatial 3D audio bridge via PengVIn host->audio ----
void pv_audio_set_listener(float x, float y, float z, float yawRad);
uint32_t pv_audio_play_spatial(const float* samples,
                               size_t sampleCount,
                               uint32_t sampleRate,
                               uint16_t channels,
                               float x,
                               float y,
                               float z,
                               float nearDist,
                               float farDist,
                               float volume);
bool pv_audio_stop_voice(uint32_t voiceId);
bool pv_audio_is_playing(uint32_t voiceId);

}  // extern "C"

namespace ostim::pv {

// Normalizes Windows-style backslashes to POSIX forward slashes for Linux file I/O.
inline std::string normPath(std::string p) {
    for (char& c : p) {
        if (c == '\\') c = '/';
    }
    return p;
}

}  // namespace ostim::pv
